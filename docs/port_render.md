# Port of the renderer (`core/render`, render.py)

The C++ port of `nazori/render.py`: `render.render` with every `RenderOptions` field and default, `render.octave_spans`
as a function of its own (the pipeline runs it once per take and caches it), and region rendering for the note editor,
which exists in C++ only (section 11). It builds on the infrastructure of `docs/port.md` (numpy helpers, array dumps,
NazoriDump, the floating-point model) and on the pitch marks of `docs/port_f0.md`.

Version ported: render.py `9fba9c6d9d61` of 2026-12-24 (with marks.py `8b25a915f682`): voiced spans in two bands with
corrected harmonics, marks that run on past the tracked end of a voice, slowed noise in long pieces, fades where sound is
cut, a pulse in front of the first mark. The version before was `e7b5eacf7668` (`oracle_2c`); section 10 lists what
changed. What the rules are for and what they measure on voices is in the notes of the Python (`m_render/NOTES.txt` of the
quality round 2026-12-23). numpy 1.26.4, scipy 1.17.1, numba 0.63.1, CPython 3.11.9, Windows 11 x64.

All results are of 2026-12-24 and of one build (VS 2019 x64 Release), unless a line says otherwise.

## 1. Result

| | |
|---|---|
| `check_render.py`, every part (`--combine`) | **839 rows, 0 failed** |
| render calls compared | 2,176, and 60 refused inputs: every render call of the Python's test_render, test_render_p2, test_render_quality and test_render_lead, of all 26 render_eval.py experiments, of pipeline.correct on the 26 T0 cases and 12 T1 items; other sample rates, edge inputs, take references, formant curves; and 164 inputs that reach every branch of the new rules |
| audio with the oracle's arithmetic (`--os-pow`, below) | **2,176 / 2,176 calls bit-identical** |
| audio with this build's `pow` and `atan2` (what the plug-in runs) | 1,819 / 2,176 bit-identical; the others within max \|d\| / peak 1.08e-11, SNR >= 241.4 dB (section 5) |
| discrete decisions (with either) | **100 % equal**: path per span and interval, mark-check verdicts, spans, marks inserted / dropped / added past the ends, holes closed, first marks with a pulse in front, bursts and their islands, grain selections, periods taken for the cells, harmonics per model, searchable and moved WSOLA frames, edge fades, output windows |
| continuous outputs (`--os-pow`) | bit-identical: marks, synthesis marks, effective map, every grain's place, widths, gain and ratios, every span's model of its harmonics (gate, level, phase steps, amplitudes: 491 million values), WSOLA positions and the similarity at every join, mark-tolerant frames, the shift held over added marks, all times of `RenderInfo` |
| `octave_spans` | 147 calls, 163 / 163 runs equal |
| voices of the bench (150 takes, 4 plans each: corrected, moved up, with a formant curve, stretched) | 600 / 600 calls bit-identical in every array, half of them on 1 thread, half on 14 |
| one result, however it is made | windows 776 / 776 equal to the slice of the full render; thread counts 40 / 40; two equal channels = mono 165 / 165; another size of the voiced layer's blocks (1,009 instead of 16,384) 300 / 300 inputs |
| region rendering (section 11) | `check_region.py`: **100 rows, 0 failed**; 933 patched edits: outside the region 0 samples changed, inside <= 1.2e-11 of the peak |
| allocation failures (section 2) | 47,447 runs, each ends in a clean `outOfMemory` or in the reference's samples |
| memory, mono take | **38.7 bytes per take sample** at the peak (stereo 70.2); the estimate before the call is 1.00 to 1.31 times the measured peak |
| speed, 5-minute take (310 s, 44.1 kHz, mono) | C++ 1 thread **3.05 s**, 14 threads 0.76 s; Python + numba 6.4 s; the version before 1.66 s / 0.69 s |

## 2. Files and API

| File | What it is |
|---|---|
| `core/render/Render.h` | the API: `RenderOptions` (every field of the dataclass, `set` / `fields` by Python name, `check`), `RenderInput` (audio, rate, marks, F0 track, voicing frames, classes, plan, window, context, take references, the take's axes), `RenderInfo` (render.RenderInfo), `RenderDebug` (parity only), `render`, `octaveSpans`, `outputWindow`, `checkPlan`, and the memory estimates `TakeShape`, `shapeOf`, `estimateRenderBytes`, `estimateOctaveSpansBytes` |
| `core/render/Render.cpp` | render.render step by step, octave_spans, output_window, check_plan, `_psola_span`, `_phase_locks`, `_hold_curve`, `_sounds_on`, `_disp_at`, `_phase_in`, the RenderOptions table, the estimates |
| `core/render/RenderVoiced.cpp` | a voiced span: `_render_span` in blocks, `_overlap_gains`, `_split_taps`, `_low_band`, `_ola_cells`, `_fresh_periods` |
| `core/render/RenderHarmonics.cpp` | its harmonics: `_harm_model`, `_harm_line`, `_harm_analyse`, `_harm_delay`, `_harm_arcs`, `_harm_wanted`, `_harm_add` |
| `core/render/RenderExtend.cpp` | marks past a span's end: `extend_spans`, `_continue_marks`, `_similarity`, `_repeat_lag`, `_is_attack`, `_is_new_burst` |
| `core/render/RenderKernels.cpp` | the other numba kernels: `_bessel_i0`, `_fd_taps`, `sinc_table`, `_read_shifted`, `_ola` / `_ola_formant` / `_ola_lin` / `_ola_rate`, `_join_power`, `_splice_positions`, `_select_grains`, `_window_power`, `_steady_reach`, `_best_continuation`, `_wsola_positions`, `_thomas`, `_ncc_lags`, `_ncc_peak`, `_mark_periodicity`, `_refine_span`, `_pulse_before` |
| `core/render/RenderMarks.cpp` | `_local_median_gap`, `split_spans`, `repair_mark_gaps`, the voiced_frac closure, `_flag_runs`, `_half_runs`, `check_span_marks`, and the mark preparation render() and octave_spans() share |
| `core/render/RenderMap.cpp` | `TimeMap` (+ `from_plan`), `lf_part`, `detect_bursts`, `side_fraction`, `rigidise`, input preparation (`_as_audio`, the context checks, non-finite samples to 0), the band split |
| `core/render/RenderInternal.h` | declarations shared by those files (`nazori::render::detail`, not API) |
| `core/render/RenderRegion.h`, `RenderRegion.cpp` | region rendering: reach, changed ranges, region choice, sub-take cut, splice (section 11) |
| `tools/dump_render.cpp` | NazoriDump commands `render`, `octave_spans` (section 4) and `render_region` (section 11) |
| `tools/parity/check_render.py`, `check_region.py` | the parity scripts (sections 5 and 11.8) |
| `tools/oom/oomtest.cpp` (target `NazoriOomTest`), `drive.py`, `memcheck.py` | the allocation-failure sweep and the peak-memory check (below); not part of the plug-in |

```cpp
render::RenderInput in;
in.x = { channels, numChannels, numSamples };      // float64; or x.channelsF = float32 channels (the engine's Take)
in.sampleRate = sr;
in.marks = marks; in.numMarks = k; in.fractionalMarks = false;   // int64 marks as doubles (refined), or fractional
in.f0 = { hopS, f0Cents, voicingProb, numFrames };                // size 0 = no track (Python None); f0.given = true
                                                                  // keeps an EMPTY track a track (Python: not None)
in.classes = classes; in.numClasses = nc;                         // optional, features.classes (null = None)
in.plan = { stepS, outTime, shiftCents, numPoints, edgeFadeS, formantCents };   // common.Plan (formantCents: 12)
in.outStart = 0; in.outLen = -1;                                  // the window; -1 = the take's length
in.contextPre = { ... }; in.contextPost = { ... };                // source audio beyond the take (0 samples = none)
std::vector<std::vector<double>> y;                               // numChannels x window length
render::RenderInfo info;
std::string why;
auto st = render::render (in, y, &info, render::RenderOptions(), run, &why);   // run: analysis::RunOptions
std::vector<render::OctaveSpan> spans;
st = render::octaveSpans (in, spans);                             // reads x, sr, marks, f0, voicing frames, context
int64_t need = render::estimateRenderBytes (render::shapeOf (in), render::RenderOptions(), run.numThreads);
int64_t needOct = render::estimateOctaveSpansBytes (render::shapeOf (in), render::RenderOptions(), run.numThreads);
```

- **Statuses**: `ok`, `invalidArgument` (with the reason: everything `render.py` raises for, and the C++'s own checks
  below), `outOfMemory`, `cancelled`. On anything but `ok` the output is empty and the `RenderInfo` reset. The entry
  points are `noexcept`; nothing in `core/render` throws (helpers may throw `std::bad_alloc` only, caught at the
  entry points), uses `.at()`, global or static mutable state, or JUCE.
- **Checked before any work** (Python's ValueErrors, same conditions): layout (at least one channel; more channels
  than samples refused, as `_as_audio` refuses `(n, channels)`), `sr` finite and > 0, `check_plan` (1-D, equal
  lengths >= 1, `step_s` finite > 0, finite values, no step down by more than 1 us), `out_len` >= 0, a context with
  another channel count, a formant curve that is not finite or beyond +-2400 cents. Stricter than the Python,
  deliberately: `RenderOptions::check` (finite values; positive hops, longest period, `harm_fmax_hz`, `harm_gate`,
  `harm_ref_s`, `harm_power_reach`: the Python divides by them or reads past an array; `hf_pos` in 0 .. 1; no negative
  duration and none above 1e6 s; the integer fields in range), a null channel pointer, an output window beyond 2^40
  samples or a start beyond 2^50, and (`checkArrays`, also in `octaveSpans`) a negative count or a null pointer with a
  positive count for the marks, the F0 track's arrays, the voicing frames and the classes.
- **Refused during the work, where the Python raises something else than ValueError** (a refusal on both sides is
  agreement in the parity script):
  - a plan shift so large that a processed voiced span's pitch ratio `2^(cents / 1200)` is infinite (from about
    1.23e6 cents) or its synthesis-mark count is not finite or beyond 2^40: `invalidArgument` (the Python:
    `OverflowError`, `ValueError` or `MemoryError`);
  - the same on the mark-tolerant path: an infinite read rate is `invalidArgument` (numba's `ZeroDivisionError` in
    `_ola_rate`). Rates so large that a length or a position leaves int64 take the value numba's conversion gives the
    oracle there (`numbaInt`: INT64_MIN, so such a frame places nothing);
  - `classes` given but empty (a non-null pointer with `numClasses` 0): `invalidArgument` where the burst detector
    would index it (`IndexError`; takes of fewer than 64 samples or 16 frames never get that far, as in the Python).
    Pass null when there are no class frames;
  - a voiced span whose output range is not finite: `invalidArgument` (`OverflowError` at `int (math.ceil (inf))`).
  None of these can come from the planner (shifts within 700 cents plus detail, default options).
- **An empty F0 track** (`f0.size` 0) is "no track" (Python `None`) unless `TrackView::given` is set: then it is the
  Python's empty `F0Track`, whose `hop_s` explicit voicing frames are still read with, and for which
  `octave_spans` runs. A non-null `voicingFrames` with a count of 0 is the Python's empty array: no voicing is used.
- **Out of memory.** Every allocation in the module may fail: the call then returns `outOfMemory` with an empty output,
  also when the allocation failed in a worker thread (`parallelFor` reports a worker's `std::bad_alloc` as `false`, like
  a cancellation; every call site reads that result and tells the two apart by the cancel flag). `tools/oom/drive.py`
  keeps this checked: `NazoriOomTest` replaces the global `operator new`, fails the k-th allocation of a call (once, or
  it and every later one), and the driver sweeps k over a 12 s take with voiced notes, bursts, noise and half-period
  marks. Its nine sweeps (render with 1 and 4 threads, once and from k on, with a formant curve, stereo with context;
  octaveSpans; a patch of the note editor: `regionFor`, `cutSubTake`, render, splice, 1 and 4 threads): 2,706 runs. The
  same over the inputs of `check_render.py`'s part `branches`: 44,741 runs, among them every single allocation of the
  inputs with a pulse in front of the first mark. Every run ended in a clean `outOfMemory`, or in `ok` with exactly the
  reference's samples (allocations the call can do without: a worker thread that could not be started, a sort's
  temporary buffer); a patch that failed had not touched the published samples.
- **Threads** (`analysis::RunOptions`, as F0 / marks): up to `numThreads` threads, but one more thread only per 2^18
  samples of input + output, so a call on a few seconds of audio runs on the calling thread. Threads work on disjoint
  outputs: the voiced layer and the other OLAs in output chunks (each chunk receives its grains in grain order), the
  models of the harmonics in blocks of marks, the mark check, refinement and extension per span, the WSOLA chain per
  segment (it restarts at every frame that is not searched, whose position is fixed), the band split per channel. Started
  threads take over the caller's floating-point mode. Any number of threads gives the same samples.
- **Cancellation**: `RunOptions::cancel` is polled between all stages, before every parallel chunk and every 2^20
  samples of the long sequential loops (LF band, burst detector). On the 5-minute take, the flag set at 45 moments of the
  call: latency (flag set to return, freeing included) median 23 ms, at most 95 ms, on 1 and on 14 threads. `cancelled` is
  returned only when the flag is set (a worker's failed allocation is `outOfMemory`).
- **Memory.** At its peak `render` holds, per sample of a mono take rendered into a window of its own length, the
  two bands of the take (8 + 8 bytes), the output (8) and the N layer's weights on the extended window (8 as
  float64 + 4 as 32-bit prefix counts of the samples that are not clean): 36 bytes, plus what scales with the marks,
  the WSOLA frames (one per 10 ms with its taps, 16 `fd_half` + 240 bytes) and the plan (~80 bytes per grid point). Each
  further channel adds 24 bytes per sample (its bands and its output) and 8 once for the mono mix. The voiced layer runs
  before the weights exist: it holds the models of the harmonics (per mark and harmonic 24 bytes and 16 per channel; the
  number of harmonics is the mark's own: about 11 bytes per voiced sample of a mono take, 16 of a stereo one) and one block per thread
  (its source and low band, its output, two cells). The take is not copied: the band split and the identity zones read
  the caller's samples, which must stay valid and unchanged during the call. The N and LF layers have no arrays of the
  window's length: each 8,192-sample output chunk is accumulated in a scratch block and mixed into `y` when complete
  (`OlaMix`). `octaveSpans` peaks in the band split: 24 bytes per sample of a mono take.

  `NazoriOomTest` counts the bytes every allocation of a call asked for and reports the largest total live at one moment
  (working buffers and output, without the caller's arrays):

  | take | peak | bytes per sample | estimate / peak |
  |---|---|---|---|
  | 5.2 minutes mono, 44.1 kHz (13,680,145 samples), the pipeline's plan, 1 thread | 529.4 MB | 38.7 | 1.044 |
  | the same, stereo | 960.1 MB | 70.2 | 1.039 |

  **`estimateRenderBytes (shape, options, numThreads)` / `estimateOctaveSpansBytes`** give the peak before the call, from
  the sizes alone (`TakeShape`: samples, channels, rate, window, context, marks, plan points, F0 frames; `shapeOf
  (RenderInput)` fills it and adds what the plan and the marks say: the synthesis marks to expect, the output span, the
  samples and marks inside the runs of marks, whether the plan is the identity). They follow the stages of the code and
  return the largest. Checked with `tools/oom/memcheck.py` (both functions and region patches; takes of 1 s to 5.2
  minutes, 8 to 192 kHz, 1 to 6 channels, context, windows inside, around and outside the take, formant curves, options
  without parts of the voiced layer, `fd_half` 64, a 2 ms WSOLA hop) and with takes made to be bad for it (one voiced
  span from end to end at the lowest and the highest pitch, 1 to 14 threads, 16 / 44.1 / 48 kHz): **never below the
  measured peak**, 1.013 to 1.305 times it for takes of 10 s and more, 1.003 to 1.210 for the bad ones, 1.02 to 1.25 for
  the bench takes. A call that needs more than the estimate still ends in `outOfMemory`.

  38.7 bytes per sample is 6 GB per hour of mono 44.1 kHz audio. Rendering a long take window by window would need the
  band split as a stream with its state (three running sums per channel) and a first pass that makes the take-wide
  decisions (marks, spans, bursts, WSOLA positions, the models of the harmonics); it is not built.

## 3. How the port mirrors the Python

Each C++ function names its Python twin. The rules of `docs/port.md` section 2 hold throughout: float64, the Python's
operation order, no contraction (FloatingPoint.h via Common.h), every rounding as its line: `rhu` = `floor (v + 0.5)`
where render.py rounds, truncation where it calls `.astype (np.int64)` or `int ()`, `int (math.floor / ceil (...))` as
floor / ceil.

- **Sums.** numba loops are sequential as written, and so are the C++ sums. The loops over marks, harmonics and samples of
  the voiced layer are nested in another order than the Python's where that lets two harmonics or two samples share an
  SSE2 pair (`dsp/Simd2.h`); every single sum still receives its terms in the Python's order. `np.cumsum` keeps numpy's
  first element (`c[1] = v[0]`, not `0 + v[0]`, which differs for -0.0). `np.sum (seg * seg)` (the parity energy of the
  half-period repair, the lost energy) is `dsp::npSum` of the squares; `np.median` is `dsp::npMedian`; `np.mean` of a
  bool slice is count / n; `x_hi.mean (axis=0)` adds the rows in order (`dsp::monoMix`'s convention).
- **numpy functions.** `np.interp` is `dsp::npInterp` (with the slope-1 extrapolation of `TimeMap._eval`);
  `np.searchsorted` / `bisect` are `dsp::searchSorted*` / `upper_bound` / `lower_bound`; `np.unique` is sort + unique;
  `np.argsort (kind="stable")` is a stable sort of the indices; `np.argmax` takes the first maximum (a NaN wins); `sin`,
  `cos`, `sqrt`, `exp`, `log`, `log10` are the runtime's (bit-identical to numpy's and numba's, `docs/port.md` 2).
- **pow and atan2.** `2 ** (cents / 1200)` (pitch ratios, formant ratios, read rates), `10 ** (dB / 10)` (the levels of the
  rules) and `atan2` (the phase step from harmonic to harmonic) are the OS runtime's in the Python (ucrtbase.dll; the
  parity script checks that on 62,000 arguments). This build links the static runtime's, which differ by 1 ulp in about
  0.15 % (`pow`) and 0.005 % (`atan2`) of the arguments. `RenderDebug::powFn` / `atan2Fn` let the parity tool pass
  ucrtbase's (`--os-pow`); the plug-in uses `std::pow` and `std::atan2` (section 5 for what that changes).
- **The voiced layer in blocks** (`renderSpans`). The Python renders span after span, each in blocks of `SPAN_BLOCK`
  samples. The C++ first makes the models of the harmonics of every span that reaches into the window (in parallel, in
  blocks of 64 marks; the chains over the marks, `_harm_delay` and the arc's side, per span), then the output in blocks of
  `kSpanBlock` = 16,384 samples counted from the window's start, in parallel; a block receives its spans in their order.
  Inside a block the order is the Python's: grains by j, the cell or join, the harmonics (summed over k first), start
  fade, end fade. Every position is absolute and becomes an index by subtracting whole numbers only, so neither the
  window nor the block size nor the threads change a sample (measured, section 1).
- **Harmonics per mark.** The Python stores `marks x KM` arrays (KM = the most harmonics of any mark of the span) with
  zeros beyond a mark's own K; the C++ stores K values per mark (`Harmonics::off`) and reads 0 beyond them.
- **Marks past a span's end** (`extendSpans`): the marks of all spans are continued in parallel (each depends on the sound
  and on where the next span starts, not on what was added there), then the holes are closed in span order. The bursts are
  found before (they come from the spans without the added marks) and the shift curve is held over the added marks
  (`holdCurve`), on the plan's grid.
- **A pulse in front of the first mark** (`pulseBefore`, `FirstMark`, `rigidise`'s `firsts`): the decision reads only the
  take's own samples, 1.9 periods before the mark and 0.6 behind it. The rigid stretch and its ramp are an island with
  only a left side; the N layer gets a frame centre at both ends of every stretch that changes the map
  (`RenderDebug::leadOut`). `lead_periods` = 0 gives every sample of the version without the rule (300 inputs).
- **The OLA kernels** (`_ola`, `_ola_lin`, `_ola_rate`) run through one driver (`olaRun`): the grains' output ranges are
  clamped to the window as the kernels clamp them, each 8,192-sample chunk of the window gets the list of grains that
  reach it in grain order, and each sample adds the grains' contributions in that order into the same accumulator, so the
  result equals the sequential kernel bit for bit whatever the thread count. `_join_power` divides the N layer of a chunk
  before it is mixed. Skipped samples (`w == 0`) receive nothing, as in the Python (so no `-0.0 + 0.0` sign changes).
- **Search loops.** `lagSums` makes the correlations of `_similarity`, `_repeat_lag` and `_splice_positions` two lags at a
  time; the candidates of `_wsola_positions` run in pairs as well. Each sum keeps the order of its samples.
- **The marks.** int64 marks (the pipeline's `Analysis.marks`) and fractional marks are both supported
  (`fractionalMarks`), with the Python's preparation: finite values, `np.unique`, inside [0, n), `floor` +
  `np.unique` for int64 marks, gap repair (inserted marks rounded half up for int64 input), spans, the voicing
  filter, refinement (int64 marks, or float marks with `refine_float_marks`). `octave_spans` and `render` share the
  preparation code, as the integration requires (identical span verdicts).
- **Order of the layers.** V receives the voiced spans, then the rate-1 frames of the mark-tolerant path, then (through
  `_ola_rate`) its other frames; `y = V + w_N * N`, then `+ LF`, then the identity copies (later merged ranges win where
  they overlap, as `copy_off`'s last assignment does), then the fades at the take's edges.
- **The identity path** copies the input as given (a non-finite sample stays non-finite, as in the Python; section 7
  item 1) and fills the window from the context.
- **Where the code is not shaped like the Python** (same values): there is no `xc` array (the take's samples are read
  from the caller, non-finite ones as 0); the N and LF layers have no arrays of their own; `Dq_e`, `hp` and
  `cumsum (w_N > 0)` are computed where they are read; the cut of the unmarked runs around bursts is one pass per run from
  a bisection instead of every burst over every piece of every run (`Render.cpp` states the argument next to the loop);
  the sinc table of the tolerant path is built per call (the Python caches it in a module-level dict).
- **Conversions of doubles to integers** that can leave int64 for absurd inputs are made as the oracle makes them: Python
  ints are unbounded (a span scaled beyond int64 saturates far outside the window), numba's `int ()` of an out-of-range
  double is INT64_MIN on x86-64 (`numbaInt`: such a grain or frame places nothing, as in the oracle's kernels).

## 4. NazoriDump

```
NazoriDump render       <in.nzd> <out.nzd> [--threads N] [--os-pow] [--debug] [--ftz] [--cancel-after-ms T]
NazoriDump octave_spans <in.nzd> <out.nzd> [--threads N]
```

Input (the contract is in `tools/dump_render.cpp`'s header): `x` ((n,) or (channels, n); float32 goes to the
library's float path), `sr`, `marks` + `marks_fractional`, the track (`hop_s`, `f0_cents`, `voicing_prob`; absent =
None), `voicing_frames`, `classes`, the plan (`step_s`, `out_time`, `shift_cents`, `edge_fade_s`, `formant_cents`),
`out_start`, `out_len` (-1 = None), `context_pre` / `context_post`, the take references (section 11.2), `opt_<python
name>` overrides. An array that is present but empty stays "given", as in the Python. Output: `y`, `est_bytes` (the memory
estimate of the call), every RenderInfo field under its Python name (lists as parallel arrays), `paths` (the path of every
span and tolerant interval), `ow_start` / `ow_len` (`render.output_window` of the plan), `cfg_*` (the effective options),
`ms`, `threads_used`; with `--debug` the intermediates (`dbg_*`: N-layer frame centres, positions, joins; per voiced span
its grains, cells, fades and the model of its harmonics; the first marks with a pulse in front and their rigid stretches;
the tolerant path's frames, `w_N`, the identity mask) and the stage times `ms_<stage>`. `octave_spans` writes `os_t0`,
`os_t1`, `os_half`, `os_fold_cents`, `os_period_s`, `os_status`, `os_reason`. Exit codes 0 / 1 usage / 3 error (refused
input with the reason, cancelled with the latency).

## 5. The parity script

```
python tools/parity/check_render.py                              # all parts (about 25 min)
python tools/parity/check_render.py --quick                      # a few minutes
python tools/parity/check_render.py --only t0 --t0-cases unison_44k,spoken --save t0x
python tools/parity/check_render.py --only harness --experiments vocadito,arctic --save h3
python tools/parity/check_render.py --combine                    # one table of every --save'd part
python tools/parity/check_render.py --coverage                   # lines of render.py that 'branches' does not reach
```

The oracle is `../proto` unless the environment variable `NAZORI_ORACLE` names another copy (a directory with
`nazori/`, `harness/`, `tests/`; `tools/parity/common.py`, which every parity script takes it from). `NAZORI_BUILD` names
the build folder.

**Identical inputs.** The script wraps `render.render` and `render.octave_spans` in its own process (nothing is written
in the oracle's folder) and runs the parity set through the oracle's own code. Every call the oracle makes is dumped with
its exact arguments and run by NazoriDump twice: with `--os-pow` and with the build's own functions. So the port is tested
alone, on the analysis and plan the Python itself used. The oracle's intermediates are taken by wrapping its kernels the
same way. An input for which the Python raises must be refused by the C++ (exit 3), and an input the Python renders must
be rendered: a refusal on both sides is agreement, one on one side only a failed row.

| part | render calls | content |
|---|---|---|
| defaults | - | the 82 RenderOptions values against the dataclass; numpy's / CPython's / numba's `pow` and `atan2` against ucrtbase's |
| tests | 611 (+ 19 refused, 5 octave_spans) | every call of every test function of the Python's `test_render.py`, `test_render_p2.py`, `test_render_quality.py`, `test_render_lead.py` |
| harness | 821 | all 26 experiments of `harness/render_eval.py` (constant and varying shifts, stretches 0.5 - 2.0, breath, stereo, vocadito, ARCTIC with EGG marks, VOT, windows, spans, marks check, unmarked voice, edges) |
| rates | 115 | the harness generators at 16, 22.05, 48, 88.2, 96 kHz: shifts, stretches, a warp with a pitch curve, a stereo pair, windows and context, fractional marks, option sets |
| edge | 40 (+ 17 refused, 10 octave_spans) | empty / 1 / 50-sample takes, silence, non-finite samples, marks with NaN / duplicates / out of range, no marks, no track, an empty track, classes, 1-point plans, far windows, 3 channels, +-2400 c, stretch 0.25 / 4, float32 and int16 input, absurd grain widths; refused: rates, windows, contexts, plans and shifts the Python raises for |
| branches | 164 | `branch_inputs`: calls made to reach every branch of the voiced layer, the added marks, the phase locks, the slowed noise, the fades at bursts and at the take's edges and the pulse in front of a first mark (found and not found around each limit, with bursts inside and outside the 1.5 periods, near the take's start with and without context, stereo, a window from inside the rigid stretch). The last ten reach older code that no other part did (voice without marks that the plan leaves alone, marks missing in a high voice, a plan that stands still, bursts inside a voice, verdicts of the mark check). `--coverage` renders them with a copy of render.py that notes every statement and condition (the kernels as Python). Together with the same notes over the other parts, 43 statements or outcomes are reached by no compared call: guards against rounding and division by zero, safety nets, and the ValueErrors for array types and shapes that the C++ cannot be given |
| controls | - | one option of the C++ changed by about 1 %, for each of the 35 options of these rules, on the input that needs it: the output changes every time |
| invariance | 5 (+ 10 octave_spans) | the C++ alone: windows, 1 to 14 threads, two equal channels, on the inputs of `branches` and T0 takes |
| refs | 81 (+ 21 refused) | the take references (section 11.2) |
| formant | 127 (+ 3 refused) | the formant shift (section 12) |
| t0 | 162 (+ 56 octave_spans) | `pipeline.correct` on all 26 T0 cases with six settings (the 5-minute case with two) |
| t1 | 48 (+ 48 octave_spans) | `pipeline.correct` on T1 items (vocadito, CSD, ARCTIC) with Rubber Band and varispeed distortion |
| speed | 2 (+ 2) | the 5-minute take, best of two runs each |

**Rows and tolerances.** Audio: with `--os-pow` bit-identical (every bit, the sign of zero and NaN payloads
included); with the build's functions max \|d\| / peak <= 1e-9 (reported with the minimum SNR).
Every discrete output >= 99.9 % per part with every disagreement listed (none occurred);
every continuous diagnostic bit-identical with `--os-pow`. Both runs are counted separately.

**The build's pow and atan2.** With ucrtbase's functions the output is bit-identical, so the 1-ulp differences of these two
are the only cause of the rest: they move synthesis marks and read rates by relative 1e-16 and the phases of the harmonics
as little. The harmonics of every shifted span go through `pow`, so more calls differ in some last bit than before (357 of
2,176; it was 19 of 1,366), by at most 1.08e-11 of the peak (T0 sloppy_timing; the lowest SNR, 241.4 dB, is a call with a
formant curve). No discrete decision
changed in any call.

**Would a wrong constant be noticed?** Beside the part `controls`, every number written as a literal in the files of the
renderer was changed by 1 % and the inputs of `branches` rendered (195 rebuilds).
The numbers that are rules were noticed at 1 % or at 10 %, except nine (five in the search of `extend_spans`, the peak's
parabola, the length of an island's ramp, the base of the edge test's level, the class frame's 10 ms) that these inputs do
not decide; they and the guards (limits against rounding, division by zero and overflow) were compared with the Python's
lines by reading.

## 6. Speed

5-minute take (T0 long_5min, 310 s at 44.1 kHz, 13.7 M samples, the pipeline's plan), best / median of 7 runs,
alternating with the version before (`build_final2`), ms:

| | this version | before |
|---|---|---|
| mono, 1 thread | 3,045 / 3,065 | 1,659 / 1,670 |
| mono, 14 threads | 759 / 788 | 685 / 706 |
| stereo, 1 thread | 4,249 / 4,284 | 2,220 / 2,273 |
| stereo, 14 threads | 962 / 994 | 806 / 849 |

Python + numba (single-threaded kernels): 6.4 s for the mono take. `octave_spans`: 0.37 s (1 thread), 0.25 s (14), Python
1.08 s. Stage times of a 1-thread run with `--debug`, ms:

| | band split | marks, mark check | bursts | extension, islands | span tables | voiced layer | N map | WSOLA | N + LF OLA (with the mix) | copies, edges |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 thread | 230 | 143 | 65 | 60 | 49 | 2,118 | 82 | 118 | 337 | 15 |
| 14 threads | 233 | 21 | 66 | 24 | 49 | 362 | 84 | 16 | 84 | 15 |
| before, 1 thread | 228 | 142 | 79 (bursts and islands) | | 43 | 616 (level match and OLA) | 81 | 201 | 297 | 15 |

The voiced layer is what grew: two bands instead of one, and the harmonics analysed at every mark and synthesised twice. A
patch of the note editor: section 11.8.

## 7. Findings in the Python (reported; ported as they are)

1. **Non-finite samples: the identity path keeps them, the processing path writes 0.** `render()` copies the input
   as given when `plan.is_identity()` (and counts nothing), but zeroes non-finite samples on every other path
   (`n_nonfinite_input`). The port mirrors both; the engine's own identity copy writes 0.
2. **The mark check runs twice per render with octave folding**: once in `octave_spans` (cached per take) and again
   inside every `render()` call, on the same prepared marks.
3. **`octave_spans` does not check its context**: a context with another channel count fails inside numpy
   (concatenate), while `render()` raises a clear ValueError. The C++ refuses it with the reason in both.
4. **`render.py` keeps a module-level cache** (`_SINC_TABLES`), global mutable state that `core/` does not allow; the
   port rebuilds the table per call (under 1 ms).
5. **The cut of unmarked voiced runs around bursts is quadratic** in the Python (every burst over every piece of
   every run); the port makes the same pieces in one pass (16 minutes of 45 ms voiced / burst / noise units: 0.18 s
   instead of 5.3 s).
6. **Inputs the Python does not check end in exceptions of other types** than its ValueErrors, deep in the work: a shift
   whose ratio overflows, an empty `classes` array, options that are 0 where it divides (`harm_gate`,
   `harm_power_reach`), `harm_ref_s` = 0 (reads past its arrays), absurd grain widths (it asks numpy for terabytes; the C++
   needs no such buffer and renders them). A sample rate below 100 Hz never leaves `_steady_reach` (its window is 0 long).
7. **Read rates far above 1 on the mark-tolerant path** make `_ola_rate` read `half * rate` taps per output sample
   (a shift of +24,000 cents on a take without marks: 32 million taps per sample). Neither side refuses that, and
   neither polls for cancellation inside one frame. It cannot come from the planner.
8. **Options that would make the result depend on the blocks**: `fd_half_low` > `fd_half`, and an `hf_fade_rel` so large
   that a cell is read beyond what was filled (the Python then reads what an earlier cell left in the buffer, the C++ 0).
   Not with the defaults.
9. **`_ola_rate` adds the context's length to a fractional position**, so the resampled frames of the mark-tolerant path
   and the grains with a formant shift differ in their last bits between inputs with another context (a region's sub-take
   and the whole take: section 11.5).
10. **`_pulse_before` reads the high band** (the take without its part below 25 Hz). That filter smears a step in the
    level of the lowest frequencies over 60 ms, and what it leaves in front of a voice can resemble itself one period
    later: on the bench 54 of 630 first marks have a pulse in front by this rule and none in the sound above 60 Hz. The
    effect is a map of speed 1 over at most 1.5 periods and a hop in front of that mark.
11. **`harness/render_eval.py`, `exp_marks_refine`** compares the refined marks with the marks it gave and stops with a
    ValueError since the renderer adds marks; the parity script runs that experiment with `extend_marks` off.

Remaining differences between the port and the oracle: the build's `pow` and `atan2` (section 5; none with `--os-pow`);
inputs only the C++ refuses (section 2); the status of a refusal; items 6 and 8 for absurd options. No input is known that
the Python renders with sensible options and the C++ renders differently with `--os-pow`.

## 8. What a caller has to know

- Pass the take as `AudioView::channelsF` (the engine's float samples; converted exactly, as the Python's float64
  conversion), the analysis' **int64 marks** with `fractionalMarks = false` (pipeline.correct passes
  `Analysis.marks`, which render refines), the F0 track, `features.classes`, the plan's `outTime`, `shiftCents`,
  `formantCents`, `step` and `edgeFadeSeconds`, and the take's surroundings as `contextPre / contextPost`: whether a sound
  pushed over the take's own edge is faded depends on what the recording does there (`_sounds_on`: 8 ms on both sides).
  The take's samples are read during the whole call: they must stay valid and unchanged until `render` returns. Pass
  `classes = nullptr` if an analysis ever has no class frames, and leave `f0.given` false unless an empty track must
  count as a track.
- **Memory.** Before `render`, and before `octaveSpans` of each take, compare `estimateRenderBytes (shapeOf (in), options,
  run.numThreads)` / `estimateOctaveSpansBytes (...)` of the very call with what the engine allows (its limit,
  `MemoryGate`): about 39 bytes per sample of a mono take for `render` (70 for stereo), 24 (32) for `octaveSpans`, not
  counting the take itself. A job that can be sized before its plan exists can fill a `TakeShape` by hand (-1 for what is
  unknown). `outOfMemory` can still come back from either call: the output is then empty and nothing is half done.
- **Time.** About 9.8 ms per second of a mono take on one thread, 13.7 ms of a stereo one; 2.4 and 3.1 ms on 14 threads
  (section 6).
- `octaveSpans` takes the same take, marks, track and context (the target's context, as pipeline.py passes it; none
  for the reference); `OctaveSpan` carries what `plan.fold_octave_spans` reads (`t0`, `t1`, `foldCents`, `periodS`). Its
  result depends on the take and on `RenderOptions` only; the engine keeps it per analysis and always uses the default
  options, so they need not be part of its key (pipeline.py has them in its key).
- Keep `TakeRefs::of (info)` of the full render with the published render: the regions of later edits need it (11.2), and
  so do the later full renders of the edited take (11.6).
- Map `RenderStatus` to `nazori::Status` like the analysis statuses; pass the job's `RunOptions` (threads, cancel).
- The output window is the take's own (outStart 0, outLen -1) unless head / tail are rendered (`outputWindow`).
- Run the call under the job's flush-to-zero scope as the other modules (values below 2.2e-308 can differ from the
  parity tools, which run without it; `--ftz` reproduces the plug-in's mode).

## 9. Checks run at the end

`NAZORI_ORACLE` = the reference named above, one build (`cmake --build build --config Release --target NazoriDump
NazoriOomTest NazoriCli`, 0 warnings, the renderer's files at /W4):

| check | result |
|---|---|
| `check_render.py`, the parts below, `--combine` | 839 rows, 0 failed |
| `check_region.py`, every part | 100 rows, 0 failed |
| `check_f0.py`, the mark rows | `docs/port_f0.md` |
| `check_infra.py` | 164 rows, 0 failed (no FMA instruction in nazori_core.lib) |
| `tools/oom/drive.py all`, `memcheck.py` | all sweeps clean, all rows passed (section 2) |
| AddressSanitizer build: branches, controls, edge, tests, refs, formant, invariance; region parts lead, context, formant, edge | no report, 0 failed |
| the 150 takes of `bench/sung2` and `bench/speech`, four plans each | 600 / 600 bit-identical in every array |
| the same takes, 1,844 edits with and without formant and gain (1,265 patched), six joined to a long take (118 patched), cut out of the recordings with 0.75 s of context (2,502 edits, 1,420 patched, 567 of them hold the take's start, 740 its end) | outside the regions 0 samples changed; inside <= 1.7e-11 of the peak |
| the same through the whole engine (`NazoriCli edit`, 22 pairs, 308 edit sets) | plan and render = the module's; 203 region sets bit-identical inside and outside |
| the engine merged with the other areas of this version (24 pairs, 359 edit sets) | plan and render = the module's; 209 region sets: outside 0 samples, inside <= 2.3e-12 |

Not done: `tests/check_shell.py` (the plug-in was not built in this step); nobody has listened to the output of this port
(its samples are the Python's).

```
python tools/parity/check_render.py --only defaults,t0 --save t0
python tools/parity/check_render.py --only tests --save tests
python tools/parity/check_render.py --only edge,rates --save edge_rates
python tools/parity/check_render.py --only branches --save branches
python tools/parity/check_render.py --only controls --save controls
python tools/parity/check_render.py --only invariance --save invariance
python tools/parity/check_render.py --only refs,formant --save refs_formant
python tools/parity/check_render.py --only t1 --save t1
python tools/parity/check_render.py --only harness --experiments <half> --save harness_a     # and the other half: harness_b
python tools/parity/check_render.py --only speed --save speed
python tools/parity/check_render.py --combine
python tools/oom/drive.py all             # the allocation-failure sweeps; drive.py render 0 1 1 = every index
python tools/oom/memcheck.py              # the memory estimates against the measured peaks
```

## 10. What this version changed

Against `e7b5eacf7668` (constants with their Python names; the rules are in render.py):

| render.py | what it does | C++ |
|---|---|---|
| `_render_span`, `_overlap_gains`, `_split_taps`, `_low_band`, `_ola_cells`, `_fresh_periods` (`hf_*`) | a voiced span is the low band of (sound - harmonics) in two-period grains + its high band in cells of one period + the harmonics as wanted; a period that would come twice in a row is replaced by a similar one near it. Replaces the single overlap-add with `_level_gains` (gone, with `level_match_fd_half`, `level_match_grains`, `level_match_max_db`) | `RenderVoiced.cpp` |
| `_harm_*` (`harm_*`) | the harmonics as measured at every source mark, and the same at the synthesis marks with levels read off the source's envelope | `RenderHarmonics.cpp` |
| `extend_spans`, `_hold_curve` (`extend_marks`, `ext_*`) | marks run on for up to 150 ms while the waveform repeats; holes up to 2.6 periods are closed; the shift is held there | `RenderExtend.cpp`, `holdCurve` |
| `_phase_locks` (`lock_*`) | the synthesis phase returns to the pulses after a lasting change of the period | `phaseLocks` |
| `_wsola_positions`, `_steady_reach`, `_best_continuation`, `_join_power` (`noise_*`) | slowed noise is copied in pieces of tens of ms; the power of a join follows the similarity of its two frames | `RenderKernels.cpp` |
| `rigidise` (`firsts`, `lead_*`), `_pulse_before` | an island right behind a span is kept at slope 1; a pulse in front of a span's first mark keeps its distance to that mark | `RenderMap.cpp`, `pulseBefore` |
| start and end fades of a span (`start_xf_s`) | a span that starts right behind a burst or ends right before one fades within 1 ms or half a period | `Render.cpp`, `renderSpans` |
| `head_cut`, `tail_cut`, `_sounds_on` (`edge_on_db`) | sound pushed over the take's own first or last sample fades out, unless the recording goes on sounding there | `soundsOn`, `EdgeFadeInfo::cut` |
| LF band | reads the frames' nominal positions instead of the searched ones | `Render.cpp` |

`RenderInfo` has `nMarksExtended`, `nSpansJoined`, `shiftUsed` and `EdgeFadeInfo::cut` more. For the region code see 11.2
to 11.4 (new: the published voiced intervals, whole units at the sub-take's end, the take's edges); its reach is 511 ms
instead of 500. The memory estimate counts the models of the harmonics instead of the level match.

## 11. Region rendering (DESIGN_edit 9)

An edit of a take's plan (DESIGN_edit 7: the editor composes a new final plan) is rendered as sub-takes of a few
seconds around the change and spliced into the published render, instead of rendering the whole take again.
`core/render/RenderRegion.{h,cpp}` holds the helpers (plain arrays; render types only), `tools/dump_render.cpp` the
NazoriDump command `render_region`, `tools/parity/check_region.py` the check. C++ only: the oracle has no region
rendering, it only makes the inputs of the check.

### 11.1 API

```cpp
render::TakeRefs refs = render::TakeRefs::of (publishedInfo);   // kept with the published full render (11.2)
render::RegionTake take;                                        // the take as its full render reads it
take.take = &fullInput;            // x, sr, marks, F0 track, classes, contexts, published window (plan not read)
take.energy = features.energy;  take.numEnergy = n10ms;  take.refs = &refs;
render::RegionChoice rc;
render::regionFor (oldPlan, newPlan, take, rc);                 // regions, or rc.fullRenderNeeded (+ rc.reason)
for (const render::Region& r : rc.regions)
{
    render::SubTake sub;
    render::cutSubTake (take, newPlan, r, sub);                 // sub.in: the sub-take's RenderInput (no audio copy)
    render::render (sub.in, patch, &info, options, run);        // patch: output samples [r.outStart, r.outEnd)
    for (int c = 0; c < channels; ++c)                          // 10 ms raised-cosine crossfades at both ends
        render::splice (published[c], publishedStart, publishedLen, patch[c].data(), r);
}
```

| function | what |
|---|---|
| `reachSeconds (options)` | input-side reach of a change at one grid point: 511 ms with the default options (11.3) |
| `islandReachSeconds`, `leadReachSeconds` | how far a burst island changes the map on one side of its burst (175 ms), and the rigid stretch in front of a first mark (203 ms) |
| `outputReachSeconds (options)` | output-side reach: 62 ms (frame half-width 1.5 x 10 ms + a grain 22 ms + absorb 25 ms) |
| `bandSupportSamples (options, sr)` | the LF band's filter support, 3 h samples (60 ms at 25 Hz) |
| `changedRanges (old, new, out, mergeGapS)` | grid ranges where the plans differ: outTime and shiftCents bit for bit, gainDb and formantCents by value, a curve present in one plan only compared with zeros; merged when less than 300 ms apart; false for plans of another size, step or edge fade |
| `regionFor (old, new, take, out, options, regionOptions)` | the regions (cut points, windows, crossfades, sub-takes), or fullRenderNeeded with its reason |
| `cutSubTake (take, newPlan, region, out)` | the RenderInput of a region's sub-take: pointers into the take's audio, F0 frames and classes, owned marks / rebased plan / bursts |
| `takeBurstLevelDb (take, level)` | the take's burst level without a full render (band split + burst energies) |
| `splice (published, ..., patch, ...)` | the patch crossfaded into float32 or float64 published audio |

`RegionOptions` holds the values DESIGN_edit calls "calibrate": maxRegionSeconds 10, mergeGapSeconds 0.3,
cutMaxEnergy 0.25, cutIdenticalSeconds 0.030, minMarginSeconds 0.25, fadeSeconds 0.010, maxGridSeconds 0.1, plus
maxAlignSeconds 1, alignBursts (off), breakBeforeStart, breakAfterEnd, wholeUnits, requireRefs (on).

### 11.2 What a sub-take needs from the take's full render

A full render makes choices from the whole take. A sub-take sees only its part of it, so it takes them from the take's
published full render (`TakeRefs::of (RenderInfo)`). None of them depends on the plan, except the widest frame half (11.6).

| `RenderInput` field (render.py) | default | the full render reports | why |
|---|---|---|---|
| `burstLevelRefDb` (`burst_level_ref_db`) | NaN: the take's own max (e_db) | `burstLevelDb` | the burst threshold is max (e_db) - 40 dB over the take |
| `widestFrameHalfRef` (`widest_frame_half_ref`) | 0: the render's own | `widestFrameHalf` | `Hm` is a maximum over every N-layer frame of the take; island edges make it up to 1.5 hops. It sets which frames around voiced spans and islands are not searched and how far identity copies keep from zone edges |
| `bursts` | null: detect them | `bursts` | detected again on a sub-take, frame energies and class lookups are rounded on the sub-take's own positions (exact ties at 32 / 48 / 96 / 192 kHz) |

Refused (invalidArgument): an infinite level, `widestFrameHalfRef` outside [0, 2^30], `bursts` null with `numBursts` > 0
or `numBursts` < 0. An identity-copy render ran no detector and has no references; `regionFor` then asks for a full
render (requireRefs), which gives them.

**`TakeRefs::voiced`** (`RenderInfo::voicedIv`) is read by `regionFor`, not by the renderer: where the published render's
voiced spans lie with the marks it added past their ends and across holes. The marks of the analysis end earlier, so without
these intervals a cut point can fall into the quiet tail of a note that the renderer treats as voiced (constructed case:
0.47 of the peak wrong; the part `controls`).

**`takeAxes { outTime, gridStart, sampleStart, outShift, takeSamples, headCut, tailCut }`** (default null: this input is a
take of its own) is not a choice but the place of the sub-take in its take. With it the renderer computes every position
after the band split (refined marks, added marks, time map, islands, synthesis marks and grains, WSOLA frames, identity
zones, edge fades) on the take's own axes, by the same operations on the same numbers as in the take's full render, and
subtracts `sampleStart` only where it reads the sub-take's samples (a whole number no larger than the position: exact). So
a rounding, a tie or a comparison of two positions falls as it does there. (The editor moves notes by whole milliseconds,
so positions of exactly a whole or half number of samples are common; on the sub-take's own axis they came out an ulp
beside that and rounded the other way: frames placed a sample elsewhere, up to 0.078 of the peak.) The fades at the take's
own first and last sample are the take's as well: a sub-take has such an edge only where it starts at sample 0 or ends at
`takeSamples`, and only if the published window has the fade (`headCut`, `tailCut`). The positions and times of
`RenderInfo` / `RenderDebug` are then the take's. Refused (invalidArgument): a take `outTime` that is no valid plan, negative or absurd shifts.

### 11.3 The region choice (`regionFor`)

1. **Changed ranges**: grid points where any compared array differs, merged when less than 300 ms apart.
2. **Affected extent**: each range (one grid step wider: the map interpolates) grows by every voiced unit it touches: the
   published render's voiced intervals, runs of pitch marks (cut at gaps over 3 max periods, which `repair_mark_gaps` can
   bridge) and of voiced F0 frames, padded by a maximum period. A change inside a voiced span changes the render up to the
   span's end (the synthesis marks' phase accumulates from its first mark; the harmonics' phase and the cells' periods run
   on as chains) and back to its middle (its end offset displaces the N / LF frames). No constant reach covers that.
3. **Reach**: the extent widens by `reachSeconds` in input time and by `outputReachSeconds` in output time (in a
   silence compressed to slope 0.02, 500 ms of input are 10 ms of output). `reachSeconds` = one plan step (1 ms) +
   a burst island's two sides, each up to max (island_pre_s, island_post_s) + 8 island_ramp_s (350 ms; the stretch in front
   of a first mark has one side, 203 ms) + a grain 2 max_period_s (44 ms) + the WSOLA frame and its search 1.5
   wsola_hop_s + max (wsola_tol_s, noise_jump_s + noise_jump_search_s) (31 ms) + absorb_s (25 ms) + the LF band's filter
   3 / (2 lf_split_hz) (60 ms) = 511 ms.
4. **Cut points**: the nearest 10 ms class frame on each side that is silence or breath, has normalised energy below
   0.25, lies outside every voiced unit and has both plans identical within +-15 ms; none before: the take's start
   (no crossfade there), none after: its end.
5. **WSOLA chain break after the change** (B): a WSOLA chain of the N layer restarts only at a frame it does not
   search (near a voiced span or island, rigid, digital silence); in a stretched gap each frame continues the
   previous frame's position, so a changed frame moves every later frame of the gap. B therefore lies after the first
   break that follows the affected extent: a voiced unit (B after its end) or a stretch where the plan is rigid for two
   hops of output (`rigidBreaks`), away from absorb ramps and from what bends the map there: a burst island, and the ramp
   in front of a first mark (the plan's rigid piece ends `leadReachSeconds` before the voiced interval behind it).
6. Overlapping regions merge. fullRenderNeeded: a region over maxRegionSeconds (10 s), a region that is the whole
   take, no references (11.2), no sub-take grid at the rate (11.4), a plan step that does not divide 10 ms, plans
   that cannot be compared, no classes / energy. regionFor takes 2.2 ms per edit of the 5-minute take and
   0.14 ms (median) on the 21 s takes.

### 11.4 The sub-take

- **Margins**: [A - M, B + M], M = max (reachSeconds, 250 ms, the band filter) = 511 ms.
- **The chain break before A**: the sub-take's first WSOLA frame starts a chain the full render may be in the middle
  of; if the gap holding A continues it, the patch near A differs. So the sub-take starts M before the last voiced unit (or
  rigid stretch) that ends before A, whose spans it then holds whole; with no break before A, at the take's start.
- **Whole units behind B**: a voiced unit that starts less than M behind B is held to its end. What the renderer decides
  about a span (its marks, the holes it closes, the sound at its end), it decides about the whole of it.
- **Grid**: the sub-take starts where every array is cut at a whole index: a multiple of 10 ms that is whole in
  samples, plan steps and F0 frames (10 ms at 44.1 / 48 / 88.2 / 96 / 176.4 / 192 / 32 / 16 kHz; 20 ms at 22.05 kHz;
  else the smallest up to 100 ms, none: full render; 47.952 kHz needs 250 ms), and aligned to the WSOLA hop so the
  N-layer frames land where the full render's do (otherwise the output shift is the largest multiple of the hop, and a
  region at the take's tail starts the sub-take at 0, so the tail fade's test matches). Aligning also to the burst
  detector's 1 ms frames matters only for sub-takes that detect their own bursts (off).
- **Plan**: grid points kS .. covering the sub-take and its context after it, twice. The time map and every position
  are made from the take's own `out_time` (`takeAxes`, 11.2). The rebased copy with the time OFFSET carried over
  (`out_time[j] = j step + (out_time[kS + j] - (kS + j) step)`) is read by the plan check and the identity test only.
- **Contexts**: the take's own at its edges (so `_sounds_on` decides about the fade there as the full render does);
  elsewhere the take's samples beyond the sub-take, at least the band filter's support, and long enough that the
  renderer's edge fade (`Plan.edge_fade_s`, applied where the source runs out) cannot start inside the sub-take where the
  full render has none.
- **References**: the full render's bursts inside the sub-take, its burst level and widest frame half (11.2).
- **Window**: output samples [rhu (u (A) sr), rhu (u (B) sr)) of the published window (the take's start / end at
  atHead / atTail), minus the output shift.

### 11.5 What differs from the full render (measured)

`check_region.py`: 1,045 edits on 25 T0 takes, the 5-minute take, takes with a -55 dB noise floor, 22.05 / 32 /
47.952 kHz resamples, edge cases, formant edits, 180 single-point changes, bench takes, takes cut out of recordings with
0.75 s of context, and synthetic voices with a pulse in front of the first mark whose region edges lie inside the rigid
stretch; 933 of them rendered as regions (the other 112 must render in full: a region that is the whole take, a published
render that is the identity copy, no grid). Beyond the script, the 150 bench takes: section 9.

- **Outside the windows** splice (old full render, patches) is bit-identical to the new plan's full render in every
  one of them, the new plan rendered with the old render's references (11.6).
- **Inside the windows** only rounding: the band split's running sums start at the sub-take's own origin, so the split
  bands, and with them the refined marks, differ in their last bits. Max \|d\| / peak 1.2e-11, 1.7e-11 on the bench.
- **The same decisions**: the first marks with a pulse in front are the full render's, bit for bit (539 of them); a
  sub-take finds others only within 1.9 periods of its own start, in front of the chain break, where nothing of the patch
  lies. The fades at the take's edges are the full render's in every patch that holds an edge (567 starts and 740 ends).

A tie decided by the rounding that is left (positions that depend on refined marks; two search lags of equal correlation;
the power at a take's edge exactly at its limit) could still turn out differently. Refined marks are functions of the audio
and fall on no grid, so an exact tie there would be a coincidence; none occurred.

### 11.6 Finding: the full renderer's own take-wide coupling

Hm (11.2) is a maximum over the whole take, so an edit anywhere can change the full render everywhere: in 49 of the 933
edits the new plan's own Hm differed from the old render's (e.g. 354 -> 388 samples), and the new full render then differed
from the patchwork OUTSIDE the edited region, by up to 0.38 of the peak (a WSOLA chain in an unvoiced part elsewhere in the
take). This is render.py's behaviour (the port mirrors it), not the region choice's. With the old Hm passed
(`widestFrameHalfRef`) the new full render is bit-identical outside the region.

The engine therefore freezes the references: every render of a take that has edits, patches and full renders alike, gets
those of the take's last full render that something other than an edit asked for (`Job::refs`, `RegionJob::refs`;
`docs/engine.md` 15.4). An edit then changes nothing outside its region, whichever way it is rendered. Without them
(`NazoriCli --no-frozen-refs`) the engine renders as render.py does.

### 11.7 The threshold

Inside a window max \|d\| / peak must be at most 2^-24 (5.96e-8, -144 dB): the resolution, at the peak, of the float32
samples the plug-in publishes. The measured differences are rounding of the double computation (<= 1.7e-11), so
anything above the threshold is a frame, grain or island decided differently, which is a bug. The checks of the engine and
the shell (`check_engine.py`, `check_shell.py`) compare float32 against float32 and keep 1e-4 as their limit.

### 11.8 Speed, memory, `check_region.py`

Speed (5-minute take, 1 thread, best of 7): sub-take of 3.3 s 22.6 ms, 4.9 s 32.4 ms, 5.4 s 46.7 ms, 8.7 s 70.3 ms
(6.6 - 8.7 ms per second of sub-take; the version before 4.5 - 5.2). On the bench takes the median sub-take is 7.6 s long
(6.6 s before the whole units and the voiced intervals) and takes 75 ms (39 ms before). Memory: 40 - 44 bytes per sub-take
sample.

What each rule is for (`ablation`, 54 edits on five noisy takes at 44.1 / 48 / 96 kHz):

| turned off | outside not identical | inside above rounding (max \|d\| / peak) |
|---|---|---|
| nothing (the defaults) | 0 / 54 | 0 (7.3e-12) |
| B after a WSOLA chain break | 7 / 54 | 7 (0.028) |
| the sub-take holds the chain break before A | 0 / 54 | 1 (0.042) |
| the take's widest frame half | 0 / 54 | 29 (0.32) |
| the published render's voiced intervals | 4 / 54 | 0 (7.3e-12) |
| the burst list, with the take's level and the burst frame grid | 4 / 54 | 0 (1.1e-11) |
| the burst list and the burst frame grid | 4 / 54 | 8 (0.42) |

Whole units behind B, the published voiced intervals and the take's context at its edges have constructed cases in the
part `controls`: without them 0.0025, 0.47 and 0.60 of the peak wrong inside. The rule of `rigidBreaks` for a first mark
has one in `lead` (without it 84 samples outside the region changed, by up to 1.9e-3).

```
python tools/parity/check_region.py                 # every part (about 25 min; --save NAME keeps the rows)
python tools/parity/check_region.py --quick
python tools/parity/check_region.py --only t0,noise,rates,edge,long,speed,reach,ablation,level,formant,bench,context,lead,controls
```

Parts: `t0` (25 T0 takes, up to 14 edits each: pitch edits of one note, time edits ramped over the neighbouring gaps, three
notes, the first and last note, two notes far apart, a stretch inside a gap, notes moved by whole milliseconds), `noise`
(six takes with a -55 dB noise floor, so the N layer's chains run through the silences), `rates` (22.05 / 32 kHz
resamples; 47.952 kHz: no grid), `edge` (identical plans, plans of another size, no energy, a take changed everywhere, the
first / last 0.25 s, stereo), `long` (the 5-minute take), `speed`, `reach` (180 single-point changes: how far a change
reaches), `ablation`, `level` (a take whose second half is 30 dB down), `formant` (section 12), `bench` (takes of
`bench/sung2` and `bench/speech`), `context` (takes cut out of recordings with 0.75 s of context and sound pushed over
both edges), `lead` (a pulse in front of the first mark), `controls` (the rules above switched off).

### 11.9 In the engine

`core/engine/EngineRegion.cpp` calls these helpers through `RenderBridge` (plain types: it sees `Engine.h`, which declares
a function `nazori::render`). `RenderRefs` in `Engine.h` is `TakeRefs` with plain members; it is stored with the published
render and in the archive (form `NZRR`, format 2 since the voiced intervals are in it: a stored form 1 is not read, the
next full render makes new references). A region job builds the take's `RenderInput` with `RenderBridge::inputOf`, asks
`regionFor`, compares `estimateRenderBytes (shapeOf (sub.in))` with the `MemoryGate`, renders each sub-take with the job's
thread count and cancel flag, applies the gain curve, and hands the shell `RegionPatch`es, which it crossfades like
`render::splice`. The full render that follows later gets the same references (11.6), so it agrees with the patched one to
the rounding of 11.5.

### 11.10 Checks

Section 9. (The checks of the build before this version, `build_final2` of 2026-12-23, are in that build's copy of this
document.)

## 12. The formant shift

DESIGN_edit 2.3 F2, 7.6, 7.7. `proto/reports/render.md` "P2" has the semantics and the method.

### 12.1 API

- **`PlanView::formantCents`** (`const double*`, default nullptr): plan.size values on the plan grid, in cents.
  - nullptr or all zeros (-0 included): none, so the render is bit for bit the one without it.
  - A non-finite value, or |value| > `kFormantMaxCents` (2400): `invalidArgument`, as render.py's ValueError.
  - An identity plan with any non-zero value is rendered, not copied (`Plan::isIdentity ()` must be false for it).
- **`RenderInfo::nFormantGrains`**: the resampled grains of the voiced layer.
- **`TakeShape::formantCurve`**: set by `shapeOf`. A plan with a formant curve is no identity copy for the estimate.

### 12.2 How the port mirrors render.py

| render.py | C++ |
|---|---|
| `formant_curve (plan)`: shape, finiteness, +-2400, all zero = None | the checks before the identity test in `renderImpl`; `formantOn` |
| `_formant_cents_at` (np.interp on plan.in_time), held over added marks | `PlanShift::initCurve` (the shift curve's grid, shared rather than copied), `holdCurve` |
| `needs_processing (lo, hi, formant=True)` for voiced spans, False on the mark-tolerant path | `needsProcessing (lo, hi, withFormant)` |
| per grain rho = 2^(phi / 1200) at its source mark; output half-widths L / rho, R / rho | `VoicedSpan::rho`, `outL`, `outR` |
| no split into bands: all of (sound - harmonics) in resampled grains (`_ola_formant`), the harmonics' levels from the envelope moved by rho | `olaFormantGrain`, `rr (j)` = ratio / rho in `harmWanted` |

### 12.3 Parity

`check_render.py --only refs` (the take references of 11.2: harness phrases and T0 takes with their own references, levels
above and below, other `Hm`, other burst lists, windows; refused ones) and `--only formant` (vowels at +-200 .. +-2400 c;
phrases at 32 / 44.1 / 48 / 96 kHz, mono and stereo, with voiced, sine, step and all-zero curves; option variants; window
and context; no marks; references; T0 takes; refused: NaN, 2400.5 c, another length): 81 / 81 and 127 / 127 calls
bit-identical with the oracle's `pow` and `atan2`, 24 / 24 refusals. The 150 bench takes with a curve: section 1. Region
edits with a curve: 96 / 96 (part `formant` of `check_region.py`).

### 12.4 Memory

The formant path allocates per span rho per grain, and per block the resampled grains' taps; the sinc table (64 KB at
fd_half 32) is in the fixed part of the estimate. The peak of a take with a curve is the N layer's, as without one.

### 12.5 Speed

The 5-minute take with every voiced frame shifted, best of 3, ms:

| | 1 thread | 14 threads | before, 1 / 14 threads | Python + numba |
|---|---|---|---|---|
| without a curve | 3,045 | 759 | 1,659 / 685 | 6,450 |
| -700 c | 5,408 | 1,048 | 4,601 / 1,014 | 10,040 |
| +700 c | 4,724 | 984 | 3,391 / 883 | 9,080 |

A resampled grain evaluates a 64-tap windowed sinc per output sample; a plain grain applies the fractional-delay taps it
computed once.
