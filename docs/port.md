# Porting the engine to C++: infrastructure and conventions

The real engine (`core/engine/*`, `docs/engine.md`) is the default engine; the stub `core/EngineStub.cpp` stays for the
shell tests. It is a port of the Python reference implementation in
`../proto/nazori` (the **oracle**; never edited from here), checked module by module and then end to end. This file
describes what the port is built on, the rules every module follows, and how a module and its parity test are added.

Source of truth for the algorithms: `../DESIGN.md`, `../proto/reports/f0.md`, `align.md`, `integration.md`, and the
Python itself. Versions the oracle runs with (and that every "bit for bit" below was measured against): numpy 1.26.4,
scipy 1.17.1, numba 0.63.1, CPython 3.11, Windows 11 x64.

## 1. What is here

| Part | Files | What it gives |
|---|---|---|
| numpy / scipy semantics | `core/dsp/Numeric.{h,cpp}` | sums in numpy's, numba's and Python's orders, median, percentile, interp, the two roundings, Python `//` and `%`, sinc, I0, Hann, linspace, argmax / max with numpy's NaN rules, nanmean, sort / searchsorted / digitize, scipy `sosfilt`, `np.convolve` |
| floating-point model | `core/dsp/FloatingPoint.{h,cpp}` | included first by every `core/dsp` header: contraction (FMA) off by pragma, fast math refused at compile time, run-time probes for the build check (section 2) |
| SSE2 pairs | `core/dsp/Simd2.h` | the eight SSE2 double-pair operations that F0 (lag sums, partials) and the plan (vibrato sums) use: the intrinsics on x86, a scalar stand-in with the same names and lane-wise arithmetic on other architectures (AArch64: not built here; `docs/engine.md` 9) |
| common.py | `core/dsp/Common.{h,cpp}` | the constants (`kAnalysisSr`, `kF0HopS`, `kFeatHopS`, `kCoarseHopS`, `kMapStepS`, `kF0MinHz`, `kF0MaxHz`, frame classes), `hzToCents`, `centsToHz`, `frameTime`, `monoMix`, `monoMixRange` (the same mix of a range of samples into a given buffer: the engine mixes a take in polled pieces) |
| resampling | `core/dsp/Resample.{h,cpp}` | `common.resample` = `scipy.signal.resample_poly` with its own filter design (`kaiserWindow`, `firwinKaiserLowpass`, `PolyphaseResampler`, `resample`) |
| FFT | `core/dsp/Fft.{h,cpp}` | `RealFft` (np.fft.rfft / irfft layout and scaling), `ComplexFft` (fft / unscaled ifft), any size |
| array dumps | `core/io/ArrayDump.{h,cpp}`, `tools/parity/arraydump.py` | named float64 / int64 / uint8 / float32 / int32 / int8 / bool / string arrays in a small binary file (`.nzd`), written and read by both sides |
| dump tool | `tools/NazoriDump.cpp`, `tools/DumpTool.h`, `tools/dump_*.cpp` | `NazoriDump <command> in.nzd out.nzd`: one `tools/dump_<module>.cpp` per module registers its commands |
| parity helpers | `tools/parity/common.py` | run NazoriDump, import the oracle without writing into `proto/`, compare arrays, print a parity table |
| infrastructure check | `tools/parity/check_infra.py` | everything above against numpy / scipy / numba / the oracle, and the floating-point model of the build (section 6) |

The playback resampler of the shell (`core/Resampler`) is a different filter and is not part of the port.

Build: every `core/**/*.cpp` is compiled into `nazori_core` and every `tools/dump_*.cpp` into `NazoriDump` by CMake
globs with `CONFIGURE_DEPENDS`, so adding a file needs no edit of `CMakeLists.txt` (the next build re-runs CMake).
Keep only library sources under `core/`. `NazoriDump` links `nazori_core` only (no JUCE) and the static runtime.

```
cmake --build build --config Release --parallel 8 --target NazoriDump
python tools/parity/check_infra.py            # about 10 s; --only resample,fft,numeric,libm,dump,build
python tests/check_shell.py                   # the shell must keep passing (about 1 min)
```

## 2. Rules for ported code

- **Same algorithm, same constants, same conventions.** Frame k of a hop-h grid is centred at k·h (first frame at
  t = 0); time in seconds, pitch in MIDI cents (NaN = unvoiced), sample positions int64 at the source rate. Copy
  constants from the Python with their names in a comment; cite the Python function each C++ function mirrors
  (`// mirrors f0._refine`).
- **float64 wherever Python uses float64** (all of numpy's default arithmetic). float32 only where the Python casts.
- **No FMA, no reassociation.** An expression evaluates exactly as written, each operation rounded to double, like
  numpy's and numba's scalar code (numba is `fastmath=False`). Keep the operation order of the Python expression
  (`a * b - c + d` is `((a * b) - c) + d`); do not "simplify" it. This is enforced in the source, not left to
  compiler defaults (section 2.1).

### 2.1 The floating-point model in the build (`core/dsp/FloatingPoint.h`)

Compiler defaults allow **contraction** (`a * b + c` fused into one FMA, rounded once): MSVC before VS 2022 17.0
(this house's VS 2019, MSVC 19.29) under `/fp:precise` (`fp_contract` defaults to on), Clang with its documented
default `-ffp-contract=on` (Apple clang included: arm64 always has FMA, so the arm64 half of the macOS universal
binary would fuse), GCC in GNU modes with `-ffp-contract=fast`. Today's Windows build cannot fuse only because the
default x64 target has no FMA instruction. So:

- `FloatingPoint.h` is included first by every `core/dsp` header (`Common.h`, `Numeric.h`, `Fft.h`, `Resample.h`), so
  every translation unit of the port gets it before its own code. It issues `#pragma fp_contract (off)` (MSVC) /
  `#pragma clang fp contract (off)` (Clang, honoured under its default `-ffp-contract=on`) for the rest of the unit,
  refuses `-ffast-math` (`__FAST_MATH__`) and `/fp:fast` (`_M_FP_FAST`) with `#error`, and requires
  `FLT_EVAL_METHOD == 0` and IEEE doubles. A new `core/` .cpp of the port must include a `dsp` header before it
  defines any function that computes in floating point.
- The pragma cannot undo `-ffp-contract=fast` (Clang ignores contract pragmas then) and GCC has no such pragma, so
  the build files should also say it: `-fno-fast-math -ffp-contract=off` for non-MSVC compilers on `nazori_core`
  (in that order: `-fno-fast-math` alone sets `-ffp-contract=on`). `CMakeLists.txt` belongs to the shell and does not
  say it yet (open issue); the probes below catch the result either way.
- **Build check** (`check_infra.py --only build`, 4 rows): `NazoriDump fpinfo` runs `dsp::probeMultiplyAdd` (a loop
  `out[i] = a[i] * b[i] + c[i]` inside `nazori_core` with a = b = 1 + 2^-30, c = -(1 + 2^-29): 0 when rounded twice,
  2^-60 when fused; the loop is needed because MSVC fuses in its vectorised loops: without the pragma 1024 of 1027
  elements fused, the scalar tail not, and the same expression as a scalar function not at all) and
  `dsp::probeAddSubtract` ((2^53 + 1) - 2^53: 0 as written, 1 if reassociated), prints the settings from the
  library's predefined macros, and counts FMA instructions in the disassembled `nazori_core` library (dumpbin on
  Windows; objdump or otool elsewhere: x86 `vf[n]madd*`/`vf[n]msub*`, arm64 `fmadd`/`fmsub`/`fnmadd`/`fnmsub`/
  `fmla`/`fmls`).

Measured on this machine (2026-12-20), MSVC 19.29, the same sources also built with `/arch:AVX2` (scratch build, not
the house build):

| build | FMA in nazori_core | probe | check_infra | check_f0 --quick | check_align |
|---|---|---|---|---|---|
| default x64 (house build) | 0 of 148 751 | 0 fused | 164 / 164 | 33 / 33 | 201 / 201 |
| /arch:AVX2, no pragma (before) | 56 `vfmadd231pd` (F0.cpp: `lagSumsBatch` 44, `stage1Frame` 8, a lambda 4) | 1024 of 1027 fused (standalone build of FloatingPoint.cpp) | not run | **25 / 33**: f0_cents up to 0.00168 c (tolerance 0.001 c), 18 stage-1 candidate flips, marks up to 3.6e-5 smp, 4749 differences "not explained"; voicing and path cells still 100 % | not run |
| /arch:AVX2 with the pragma | 0 of 148 532 | 0 fused | 164 / 164 | 33 / 33 | 201 / 201 |

With the pragma the `/arch:AVX2` build's tables of `check_infra`, `check_f0 --quick` and `check_align` are identical
row for row to the default build's (only timings differ), bit-identical counts included.

**Not verified: macOS (Clang, arm64 and x86_64), not built or tested here.** No Clang was available on the build
machine. Before parity is claimed on macOS, build `NazoriDump` there and run, against that build,
`NAZORI_DUMP=<build>/NazoriDump python tools/parity/check_infra.py` (the `build` section must show 0 fused and 0
FMA instructions; its disassembly branch for objdump / otool is untested), then `check_f0.py` and `check_align.py`
the same way. `NAZORI_DUMP` selects the executable for every parity script (`common.nazori_dump_path`); the
`build` section looks for the `nazori_core` library next to it or one directory up.
- **Discrete decisions** (voicing, chosen candidate / octave, number and position of marks, frame classes, DTW path
  cells, anchors) must agree on at least 99.9 % of items on the parity set, and every disagreement is inspected and
  explained (expected only where the Python value sits within numerical noise of a threshold). Continuous values
  carry a stated tolerance with the reason for it.
- **Ties** are broken as Python does: `np.argmax` / `argmin` take the first extreme (a NaN wins), `np.sort` puts NaN
  last, `np.searchsorted` / `np.digitize` as in `Numeric.h`. `np.argsort` (quicksort) is not stable: if a module
  ever needs it with ties, change the Python to `kind="stable"` first (report it; do not edit `proto/` yourself).
- **No exceptions escape the library**: no `throw`, no `.at()`. Helpers may throw only `std::bad_alloc` (documented
  where they allocate); every `Engine.h` entry point catches everything and returns a `Status`.
- **No global mutable state** in `core/` (function-local statics included). Plans and tables are members of objects
  the caller owns. **Deterministic**: threads only where the result cannot depend on scheduling (e.g. disjoint output
  ranges, each computed in a fixed order). No JUCE in `core/`.
- **Speed**: at least as fast as the Python + numba version on the same input (each parity script measures it).
- **Denormals**: the plug-in runs jobs with flush-to-zero (`ScopedNoDenormals`, DESIGN.md section 8); the parity
  tools do not. Results can differ only where values below 2.2e-308 occur; do not rely on denormals.

### Rounding: check which one each Python line uses

| Python | C++ |
|---|---|
| `round(x)`, `np.round`, `np.rint` (ties to even) | `dsp::roundHalfEven` / `iroundHalfEven` |
| `np.floor(x + 0.5)`, `math.floor(x + 0.5)`, `align._iround` / `_rint` (ties up) | `dsp::roundHalfUp` / `iroundHalfUp` |
| `int(x)`, `.astype(np.int64)` (toward zero) | `(int64_t) x` |
| `a // b`, `a % b` on ints | `dsp::floorDiv`, `dsp::floorMod` (C++ `/` and `%` truncate) |
| `a // b`, `a % b` on floats (Python or numpy) | `dsp::pyFloorDiv`, `dsp::pyMod` |

The modules mix both roundings (f0.py: `np.floor(x + 0.5)` for frame centres; marks.py: `round()` for the anchor
score window, see section 7), so port each call site with the one it uses.

### Summation order

| Python | C++ | |
|---|---|---|
| `np.sum(x)`, `np.mean(x)` (contiguous 1-D), `np.sum(a, axis=-1)` per row | `dsp::npSum`, `npMean` | bit for bit: pairwise sums of 8192-element blocks |
| `np.nanmean` | `dsp::npNanMean` | bit for bit |
| `a.sum()`, `a.mean()`, `np.median` inside `@njit`; Python `sum()`; `np.cumsum` | `dsp::sequentialSum` / `sequentialMean` / a running sum | bit for bit |
| `np.sum(a, axis=0)` over the rows of a C-contiguous 2-D array with more than one column | `dsp::sequentialSum (…, stride = columns)` | bit for bit (a single column is summed like a 1-D array) |
| `np.dot`, `@`, `np.convolve` | plain loops | **not** bit for bit: numpy calls OpenBLAS (FMA, several accumulators); agreement to a few ulp of the terms' magnitude |

### Elementary functions

`nazori_core` links the static UCRT of the Windows SDK 10.0.19041; numpy, numba and Python call the OS's
`ucrtbase.dll` (10.0.26100 here). Measured on 30 000 arguments (`check_infra.py`, section libm):

| function | C++ vs numpy | note |
|---|---|---|
| `exp`, `log`, `log2`, `log10`, `sin`, `cos`, `sqrt`, `atan2` | bit for bit | numba identical too |
| `atan` | 1 value of 30 008 differs by 1 ulp | |
| `pow` | 0.14 % (base 2) / 0.19 % (base 10) differ by 1 ulp | so `centsToHz` is within 2 ulp |
| numba `2.0 ** x` | — | LLVM compiles it to `exp2`; port it with `std::pow (2.0, x)` (<= 1 ulp from numba's), not `std::exp2` (the static runtime's exp2 is older: 28 % differ, up to 2 ulp) |
| `scipy.special.i0` | <= 3 ulp from `dsp::besselI0` | the same Cephes series bit for bit (`i0e` identical); the scipy wheel (MinGW-w64 build) has its own `exp`. `np.i0` is bit for bit |

## 3. The building blocks

### Resample (`core/dsp/Resample.h`)

`dsp::resample (x, n, srIn, srOut)` is `common.resample`; `PolyphaseResampler (up, down)` is
`scipy.signal.resample_poly (x, up, down)` (default window `('kaiser', 5.0)`, padtype `constant`): the filter is
`firwin (2·half_len + 1, 1 / max (up, down), window=('kaiser', 5.0))·up` with half_len = 10·max (up, down), padded
as scipy pads it (n_pre_pad, n_post_pad: the latter depends on the input length, so the flipped polyphase table is
built per call), output length ceil (n·up / down), delay n_pre_remove, and every output summed in upfirdn's order.
Four outputs whose taps lie inside the input are computed interleaved (separate accumulators, same order each).

Measured: bit-identical to scipy's `resample_poly` evaluated with the runtime's exp (22 signals of every rate pair
44.1 / 48 / 88.2 / 96 / 22.05 / 16 kHz to and from 16 kHz, 28 short inputs of 0 to 100 samples, the designed filters);
against the real scipy at most 9e-16 × max |x| (the window taps differ by <= 3 ulp through scipy.special.i0's exp,
see above). 60 s at 44.1 / 48 kHz to 16 kHz: 14.0 / 13.7 ms against scipy's 19.9 / 21.1 ms.

### FFT (`core/dsp/Fft.h`)

`RealFft plan (n)` once; `plan.forward (x, spectrum, workspace)` = `np.fft.rfft (x)` for n real values (n/2 + 1
complex out, unscaled); `plan.inverse (X, x, workspace)` = `np.fft.irfft (X, n)` (scaled by 1/n, imaginary parts of
X[0] and X[n/2] ignored as numpy does). `rfft (x, len)` / `irfft (X, len)` add numpy's zero-padding / truncation to n.
Any n: Stockham passes of radix 4, 2, 3 and direct DFTs for prime factors up to 64 (pocketfft's data layout),
Bluestein for larger prime factors; real transforms of even n run as a complex transform of n/2 plus a split. Plans
are immutable; each thread passes its own `Workspace` (`plan.makeWorkspace()`) or `scratchSize()` values.

Used by the Python modules: only `np.fft.rfft (frames, n=512, axis=1)` in features.py (400-sample frames, zero
padded). Measured: max |difference| / max |X| = 6e-16 over 30 sizes from 1 to 8192 (incl. primes 67, 97, 127, 4099),
irfft 5e-16, complex 7e-16; four threads with separate workspaces give the single-thread result bit for bit;
6000 frames (60 s of features) 7.5 ms against numpy's 15.4 ms. Not bit for bit with pocketfft (another summation
order): treat FFT outputs as continuous values with a relative tolerance of 1e-13.

### Numeric, Common

See the headers: each function says what it mirrors and whether it is bit for bit. Everything marked so is checked
by `check_infra.py` (section 6).

### Array dumps (`core/io/ArrayDump.h`, `tools/parity/arraydump.py`)

```
magic "NZDUMP\0\1" | uint32 count | count x (uint16 nameLen, name, uint8 dtype, uint8 ndim, int64 shape[ndim],
                                             uint64 nbytes, data in C order)          little-endian throughout
dtype: 1 float64, 2 int64, 3 uint8, 4 float32, 5 int32, 6 int8, 7 bool, 8 UTF-8 string
```

C++: `io::ArrayDump d; d.add ("y", vec); d.addF64 ("env", data, { n, 12 }); d.addBool (...); d.addScalar (...);
d.save (path, err)`; `ArrayDump::load (path, d, err)`, `d.getF64 ("x", v, &shape)` (any numeric dtype converted),
`d.getI64`, `d.scalarF64`, `d.scalarI64`, `d.getString`. Python: `arraydump.save (path, {"x": arr, "sr": 48000})`,
`arraydump.load (path)` (dict of arrays, 0-d for scalars, str for strings; Python int → int64, float → float64,
bool → bool). Both sides refuse truncated files, wrong magic or version, size / shape mismatches, duplicate names and
trailing bytes.

## 4. NazoriDump and the parity scripts

```
NazoriDump                                   lists the commands
NazoriDump <command> in.nzd out.nzd [--option value ...]
exit code 0 ok, 1 usage, 2 not implemented, 3 error (message on stderr)
```

- **Inputs** come from the Python side as a dump: the audio as float64 `x` ((n,) or (channels, n)) and `sr` (int64),
  plus whatever upstream result the module needs **from the oracle** (e.g. marks get the Python F0 track), so every
  module is tested alone before the end-to-end run. Do not pass audio as WAV between the two sides.
- **Outputs**: every array the matching Python function returns, under the Python names (`f0_cents`, `voicing_prob`,
  …), debug arrays included where they explain a disagreement, plus `ms` (float64 scalar: time of the computation
  only, file I/O excluded) for the speed comparison.
- Commands are registered in their module's file:

```cpp
// tools/dump_f0.cpp
#include "DumpTool.h"
#include "../core/f0/F0Tracker.h"          // the module's own header
using namespace nazori;
using namespace nazori::dumptool;

NAZORI_DUMP_COMMAND (dumpF0, "f0", "<in.nzd> <out.nzd>: f0.track_debug (x, sr)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2) return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in)) return kError;
    std::vector<double> x; std::vector<int64_t> shape;
    in.getF64 ("x", x, &shape);
    Stopwatch sw;
    // ... run the port ...
    out.addScalar ("ms", sw.ms());
    out.add ("f0_cents", f0Cents);
    return saveOutput (a.positional[1], out) ? kOk : kError;
}
```

  `tools/dump_f0.cpp` (commands `f0`, `marks`) and `tools/dump_align.cpp` (`features`, `align`) belong to their
  modules (`docs/port_f0.md`, `docs/port_align.md`); their headers hold the input / output contract. Each module
  agent owns its file; a new module adds `tools/dump_<module>.cpp` (a command not written yet prints "not
  implemented" and returns 2). `tools/dump_infra.cpp` holds the infrastructure's own commands (`resample`, `fft`,
  `numeric`, `dumpio`); `tools/NazoriDump.cpp` itself holds `fpinfo` (the build check of section 2.1).
- **Another build**: the environment variable `NAZORI_DUMP=<path to NazoriDump>` makes every parity script run that
  executable instead of `build/Release/NazoriDump.exe` (e.g. a macOS build, or a build with other compiler flags).

- **Parity script** `tools/parity/check_<module>.py`:

```python
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from common import ParityTable, import_oracle, run_dump, timed

nz = import_oracle()                        # first: sets the numba cache dir and no-bytecode before numba loads
from nazori import f0 as F0
t = ParityTable("f0: core/f0 vs f0.track_debug")
for name, x, sr in parity_set():            # synthetic (T0) and real material, every source rate
    (trk, dbg), py_ms = timed(F0.track_debug, x, sr, repeat=1)
    out = run_dump("f0", {"x": x, "sr": sr})
    t.float(f"{name}: f0_cents", trk.f0_cents, out["f0_cents"], atol=0.01)             # cents; NaN must match
    ok, idx = t.discrete(f"{name}: voiced", trk.voiced(), out["voicing_prob"] >= 0.5)  # >= 99.9 %
    explain(idx, dbg, out)                  # every disagreement: show the Python value next to its threshold
    t.add(f"{name}: speed", f"C++ {out['ms']:.0f} ms, Python {py_ms:.0f} ms", "C++ <= Python", out["ms"] <= py_ms)
sys.exit(t.finish())
```

  `ParityTable` rows: `float` (tolerance atol + rtol × scale, NaN / inf at the same places, also counts bit-identical
  values), `exact`, `ulps` (within n units in the last place), `discrete` (share of equal items, returns the indices
  of the disagreements), `add` (any row). `finish()` prints the table and returns the exit code.

- **Never write under `proto/`.** `import_oracle()` turns off `.pyc` writing and sends numba's cache to
  `build/parity_cache/numba`; call it before anything imports numba. Bugs found in the Python are reported (with the
  evidence), and the port reproduces the Python as it is.

### Adding a module, step by step

1. Read the Python module and its report; list its constants, its frame / index conventions, every rounding, every
   reduction (which summation order), every `np.*` call (map it with section 2 and `Numeric.h`), every place where a
   threshold turns a float into a decision.
2. Write `core/<module>/…{h,cpp}` (namespace `nazori::<module>` or `nazori::dsp`), one C++ function per Python
   function where practical, each citing its Python twin. Build: the glob picks the files up.
3. Fill in its commands in `tools/dump_<module>.cpp`, matching the contract in that file's header.
4. Write `tools/parity/check_<module>.py`: the parity set, the tolerance of every continuous output with its reason,
   >= 99.9 % agreement for every discrete output with each disagreement explained, the speed row.
5. Run it, `check_infra.py` and `tests/check_shell.py`; the shell must still pass.

## 5. Where to look for the Python's numerics

- `common.py`: constants, `hz_to_cents` / `cents_to_hz` (numpy log2 / power), `mono` (mean over channels),
  `resample` (scipy resample_poly), `F0Track.cents_at`, `Alignment.tau_at` / `Plan.*` (np.interp).
- `f0.py`: numba kernels (sequential sums, `np.median` on NaN-free runs, `np.floor(x + 0.5)` centres, `2.0 ** x`),
  `lowpass_fir` (np.i0 Kaiser window, np.sinc: `besselI0`, `npSinc`), `_order_stat` (sorted value at
  floor (q (n - 1))), `common.resample` to 16 kHz.
- `marks.py`: numba; `round()` (ties to even) for the anchor-score centre; `np.floor(m + 0.5)` for the final marks;
  `np.unique` after rounding.
- `features.py`: `common.resample`, scipy `sosfilt` (`HP_SOS`, bit for bit), `np.mean`, `np.fft.rfft` (n = 512),
  BLAS `pw @ fb.T` and `lm @ dct.T` (tolerance), `np.percentile` (bit for bit), `np.digitize`, `np.nanmean`,
  `np.median`, `np.dot` in the slope regression (tolerance), `np.linspace` / `np.log10` / `np.power` in the mel
  filter bank.
- `align.py`: numba DTW kernels, `_iround` (ties up), `np.median`, `np.interp`, `np.convolve (mode="same")`
  (BLAS dot: tolerance), `np.hanning`, `np.cumsum`, `np.minimum.accumulate` / `maximum.accumulate`, `np.unique`,
  `np.searchsorted`.

## 6. Result of check_infra.py (2026-12-20, this machine)

164 rows, 0 failed (about 7 s):

| part | rows | result |
|---|---|---|
| resample | 60 | 22 signals (11 rate pairs × noise / small noise + DC) within 9e-16 × max |x| of the oracle; 22/22 and 28/28 short inputs bit-identical to resample_poly with the runtime's exp; filters within 4 ulp of scipy's, bit-identical with the runtime's exp; output lengths equal; 1.46 × / 1.59 × faster than scipy |
| fft | 9 | rfft / irfft / complex within 7e-16 relative over 30 sizes; features' frames (400 → 512 zero-padded, 600 → 512 truncated) within 3e-16 relative; 4 threads identical; 2.08 × faster than numpy |
| numeric | 58 | bit for bit: median, percentile (8 q incl. 33.3), npSum / npMean (n 1 … 100 001), sequential sums vs numba and axis-0 numpy, argmax / argmin / max / min (NaN rules), nanmean, sort, interp (duplicate knots, NaN, infinite fp, one knot), both roundings, Python `//` `%` on ints and floats, sinc, I0 (vs np.i0), hzToCents, Hann, linspace (incl. features' mel edges), sosfilt (features.HP_SOS), searchsorted / digitize, mono (2 / 3 channels). Within stated ulps: I0 vs scipy (3), centsToHz (2), Kaiser vs scipy (3). Convolve within 4e-16 relative (BLAS) |
| libm | 24 | see the table in section 2 |
| dump | 9 | Python → C++ → Python round trip of every dtype (NaN, ±inf, −0, denormals, 0-d, 2-D, 3-D, empty, Fortran order); C++-written arrays read correctly; 6 kinds of corrupt files refused by both sides; the module commands on an incomplete input exit 3 (f0, marks: input refused) or 2 (features, align) |
| build | 4 | `a*b + c` probe: 1027 of 1027 rounded twice, 0 fused; `(2^53 + 1) - 2^53` = 0; settings "MSVC 1929, x64 (no FMA instructions), /fp:precise (the default), `#pragma fp_contract (off)`"; 0 FMA instructions among 148 751 in nazori_core.lib (dumpbin). The same 164 rows pass on the `/arch:AVX2` scratch build (section 2.1) |

## 7. Findings in the Python (reported, ported as they are)

- **marks.py, `pitch_marks_frac`**: the anchor-score window centre is `int(round(k * hop_smp))` (Python round, ties to
  even), while f0.py places frame centres at `np.floor(k * hop * sr + 0.5)` (ties up, and a different product order).
  They disagree by one sample where k·hop·sr ends in .5 with an even integer part: 12.5 % of frames at 44.1 kHz
  (k ≡ 2 mod 8), 25 % at 88.2 kHz, 6.25 % at 22.05 kHz; never at 16 / 48 / 96 kHz (measured over 10 min of frames). It only moves the RMS window of the anchor-frame score, so the
  chosen anchor frame can change only where two frames' scores are nearly tied. The port uses `roundHalfEven` there.
- **The oracle's Kaiser window depends on the scipy build**: scipy.special.i0's exp is not numpy's (section 2). The
  16 kHz analysis signal therefore differs from the C++ one by up to 9e-16 × max |x| (measured); downstream
  thresholds see that as numerical noise.
- `common.resample`'s docstring says the C++ port uses "an equivalent windowed-sinc"; the port is resample_poly
  itself (the shell's playback `core/Resampler` is the windowed-sinc).
