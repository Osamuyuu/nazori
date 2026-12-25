# Port of the alignment (features.py, align.py, timemap.py)

The C++ port of `proto/nazori/features.py` (alignment features, noise floor, frame classes, pair views),
`proto/nazori/align.py` (`align` with the methods `elastic` and `soens`) and `proto/nazori/timemap.py` (the time map of
`elastic`), and its parity test. What the algorithm does and why is in the docstrings of the Python modules; the
infrastructure (resampler, FFT, numpy semantics, array dumps, NazoriDump) is in `port.md`; the analysis of an event with
the recording beside it and everything else the engine adds is in `engine.md`.

**Version** (2026-12-24, first 12 digits of the SHA-1): align.py `31cd553985eb`, timemap.py `a2e2db8d74c6`, features.py
`1898d3fb4f09`, common.py `1dc07b266326`. The version before is Iteration 2b: align.py `a1ecf7187aad`, features.py
`dd624cad71d9`, common.py `6cb84e9cbab3`, without timemap.py. numpy 1.26.4, scipy 1.17.1, numba 0.63.1.

**Result** (`check_align.py`, section 6): 199 rows, 0 failed. Given the Python's features and pair views, every output of
1,543 alignments (93 million values: paths, evidence, confidence, solver iterations, time map) is the Python's bit for
bit. With the features computed in C++, as in the engine, the time map differs by at most 5e-13 s, and no path in 348
real alignments takes another way.

## 1. What differs from the version before

| Step | Before | Now | C++ |
|---|---|---|---|
| noise floor of a take | 5th percentile of its level, which lies in the quiet singing of a take without pauses | from its pauses, or from an upper bound of the noise where it has none; stored as `Features::floor` | `takeFloor`, `noiseBound`, `floorOf`, `viewFloor` |
| features of a part | - | a take and a part of it from one measurement; level scale, floor, onset scale and classes of the part are its own | `computeFeaturesPart` |
| pitch in the costs | raw, in the fine pass only | smoothed contour; in the coarse pass too where the takes keep a constant interval | `smoothContour`, `nearInterval` |
| fine band | one width for all rows | follows the coarse path row by row (a lower and an upper edge per row) | `dtwBand` |
| path at the ends of the reference | piled rows dropped | every row beyond the pile dropped as well | `pileupUnmatch` |
| confidence of a phrase | product of ramps | sum of evidence: is the path cheaper than the same path moved by 0.2 to 1.5 s, do the onsets agree, the melody (for a line on one sound); long runs and an unlikely displacement count against it | `phraseEvidence`, `rowSums`, `movedRatio`, `melodyFit`, `alike` |
| what the reference does not cover | unknown | `refEvents`: rows without a reference event are set aside, and rows whose place, going by the path beside it, lies in a hole of 0.5 s or more between the events | `uncoveredRows`, `rowsInHoles` |
| an event of a longer recording | - | aligned twice, alone and with the recording beside it; the result with more evidence for the event's own phrases is returned. Inside the event the time map of the second run goes by the event's own frame classes, which the plan and the renderer read as well | `align (..., context, ...)`, `alignTake (..., mapClasses, ...)`, `AlignDebug::context` |
| elastic map | anchors, knots, a greedy fill | one convex fit of the displacement on 5 ms nodes, solved by an interior point method (4 to 41 iterations for the one or two fits of a real take) | `TimeMap.{h,cpp}` |
| octave K | changes at 600 cents | at 900 cents: a reference up to a minor sixth away is a harmony | `align` step 6 |

Gone with it: the anchors (`AlignResult::anchorsT / anchorsRef`, the note and burst anchors, their balance), the knots
and their split records, the elasticity cells, the phrase interval, the unrelated lags. `AlignConfig` has 86 values
(99 before).

## 2. Files

| File | What it holds |
|---|---|
| `core/analysis/Features.{h,cpp}` | `computeFeatures`, `computeFeaturesPart`, `coarsen`, `takeFloor`, `noiseBound`, `pairFloor`, `pairView` and their parts |
| `core/align/Align.h` | the API: `AlignConfig` (`set ("python_name", v)`, `fields ()`, `valid ()`), `Take`, `Context`, `EventSpans`, `Method`, `AlignResult` with `AlignDebug`, `align (...)` |
| `core/align/Align.cpp` | align.py's `align`, `_align_take` step by step, `_cut`, `_support`, the path rules, the evidence, the displacement test |
| `core/align/AlignKernels.cpp` | the numba kernels of align.py |
| `core/align/AlignMap.cpp` | `_phrase_displacement` and `_map_soens` |
| `core/align/TimeMap.{h,cpp}` | timemap.py: `solveChain`, `smoothRuns`, `fitMap` |
| `core/align/AlignInternal.h` | declarations shared by these files (namespace `nazori::aligner::detail`, not API) |
| `tools/dump_align.cpp` | the NazoriDump commands `features`, `pair_view`, `align`, `align_dtw`, `align_kernels`, `solve_chain`, `fit_map`, `sample_f0` (contract in its head) |
| `tools/parity/check_align.py` | the parity test |

Every C++ function names the Python function it mirrors. The functions stand in the Python's order and carry its names.

## 3. Rules of the port

- Every float -> index rounding of align.py and timemap.py is half up (`detail::iround` = `floor (x + 0.5)`); the
  `round ()` calls of features.py are `dsp::iroundHalfEven`. `_row_sums` truncates one index and takes the upper middle
  value as its median, as the Python does.
- numba loops, `np.cumsum` and reductions over axis 0 are sequential sums; `np.sum` and `np.mean` of one dimension are
  numpy's pairwise sums (`dsp::npSum`, `npMean`).
- `solveChain` keeps the statements in the Python's order: its iteration count depends on the last bits.
- No exception but `std::bad_alloc` leaves the module, no global state, no threads. `cancel` is polled between the
  steps, every 256 rows of the DTWs, every 16 lags of the lag scan, every phrase of the evidence and every iteration of
  the solver; `computeFeatures` polls it every 2048 frames.
- `refEvents` null is the Python's None (the reference is one event); an empty list covers nothing. The engine passes
  null for an empty `ReferenceExtent` (`engine.md` 3.2).
- Arguments for which the Python raises or returns a NaN map are refused (false and a message): features that are
  missing or of different sizes, different hops, an elastic hop that is not an even number of 1 ms steps, a non-finite
  offset, slope limit or event time, slope limits that do not lie on either side of 1, a config outside
  `AlignConfig::valid ()`, a duration beyond 1e7 s, a context that does not hold the target. An offset beyond 1e9 s
  gives the prior map, as in the Python; the bound keeps the band's integers defined.

## 4. Findings in the Python

Ported as they are, except the first.

1. **align.py raises when no pitch difference lies within +-36 semitones.** `_pitch_offset` looks for the mode on a
   +-36 st grid; with every difference outside it the median of an empty selection is NaN and
   `math.floor (P / 1200 ...)` raises. The C++ counts it as no estimate: `K = 0`, "no pitch difference within the +-36 st
   search range" (Align.cpp step 6, marked DEVIATION). The parity test compares every other output with the Python under
   that rule. Seen at a transposition of -40 st.
2. `timemap.SOLVER_MAX_ITER` (60) is called "never reached". On random chains whose limits nearly coincide (closer than
   about 1e-3) it is reached in 2.8 % of the cases, in both languages with the same result; with wider limits at most
   42 iterations were seen. The parameters of the plug-in do not reach such limits.
3. Beside a click or a short tone on digital silence the frames hold nothing but the resampler's rounding noise, and the
   features there move with the last bit of its window: up to 3.8e-9 in the envelope and 6.1e-10 in the energy between
   scipy's and numpy's Bessel function. The test compares those takes with the Python on `np.i0` (1.7e-16).
4. Where both takes are silent, several ways through the DTW cost the same, and the last bit decides. The time map does
   not depend on which one is taken (section 6, fuzz).

## 5. NazoriDump

The commands, their inputs and outputs are listed in the head of `tools/dump_align.cpp`. Outputs carry the Python's
names; `align` also writes the arrays the Python keeps in `_Match` (matched, defined, uncovered, at_edge, column, path,
kappa), the pair views as the costs read them and the effective config (`cfg_<python name>`). It reads the Python's pair
views where they are given (`ViewOverride`; the engine never passes one).

## 6. Parity test

```
python tools/parity/check_align.py                      # every part, about 6 minutes; the first run also makes F0 tracks
python tools/parity/check_align.py --only kernels,fuzz --fuzz-seed 2
```

Every alignment is compared twice. *Isolated*: the Python's features and pair views go into the C++ `align`; every output
has to be the same number. *Chain*: the C++ features go into it, as in the engine; they differ from the Python's in the
last digits, so the outputs agree to tolerances. A discrete difference has to be explained: the Python run on the C++
features reproduces the chain bit for bit, and both paths, costed under both feature sets, lie within 1e-9 of the
optimum.

| Part | Inputs | Rows | Result |
|---|---|---|---|
| features | 53 takes: synthetic voices at 8 to 192 kHz, stereo, cut tightly, soft, with DC, rumble, NaN, inf; empty, tiny, silent, noisy; a click on digital silence; parts of takes; 176 pair views | 20 | classes, voicing and semitones identical; the rest within the tolerances below |
| kernels | 300 random problems for each of 17 outputs of single functions | 1 | 2,221,071 values identical |
| synthetic | the inputs of tests/test_align.py; holes in the reference's events with sound of the target in them; analyses made by hand for what no render gives (a phrase of breath alone or of one frame, frames beyond the take's end, NaN, costs that overflow); offsets up to 1e18 s, invalid arguments | 51 | 295 alignments isolated identical (13,233,187 values); 2 of 258 chain paths differ, both exact ties, the map within 5e-15 s |
| real | T0 cases, vocadito, ARCTIC, CSD, sung and spoken bench pairs, events cut out of them with the recording beside them | 38 | 348 alignments isolated identical (23,167,043 values); chain without a discrete difference |
| fuzz, seeds 1 to 3 | random retimed pairs with blanks, crops, offsets, noise, reference events, neighbours, config variants, slope limits | 76 | 900 alignments isolated identical (56,167,313 values); 2 of 900 chain paths differ, both ties in silence, the map equal |
| controls | one thing altered at a time: 82 fields of `AlignConfig`, 27 constants of features.py, 11 of the kernels and the solver, 2 rules left out; and nothing altered | 8 | every alteration noticed, none without |
| runtime | a 5-minute pair | 5 | section 7 |

Tolerances of the features and of the chain. Everything not listed is compared bit for bit.

| Value | Tolerance | Largest difference | Reason |
|---|---|---|---|
| envelope (relative), noise bound | 1e-12 | 8.3e-13 | FFT, mel product (BLAS in numpy), scipy's Bessel function in the resampler |
| onset strength | 1e-9 | 1.1e-10 | the same, through the log in quiet frames |
| energy, floor, view floor | 1e-10 | 3.9e-11 | the same |
| slope | 1e-12 | 7.1e-15 | `np.dot` (BLAS) |
| pair view's envelope: given the features / chain | 1e-12 / 1e-8 | 3.2e-14 / 1.1e-10 | cosine product (BLAS) |
| tau, path, reference time per frame (s) | 1e-8 | 4.4e-13, 3.6e-12, 3.6e-12 | the features' differences through the costs |
| confidence, sharpness, lag scan | 1e-8 | 1.3e-12, 5.2e-12, 2.7e-13 | the same |
| path costs, evidence and its terms, support | 1e-7 | 1.5e-10, 1.1e-10, 4.0e-10 | the same |

The parts run every line of align.py, timemap.py and features.py (Python code, not the compiled kernels) but two:
`_cell_to_frame`, which only a test of the Python calls, and the first return of `take_floor`, for a take without a
frame, which no analysis gives.

## 7. Speed and memory

One thread, a pair of 310 s at 44.1 kHz, the best of three runs, on a machine under load:

| | C++ | Python + numba |
|---|---|---|
| features of the reference / the target | 205 / 209 ms | 968 / 987 ms |
| align, elastic | 455 ms | 1089 ms |
| align, soens | 361 ms | 986 ms |
| align, elastic, as an event with its neighbourhood (two alignments) | 896 ms | 2190 ms |
| 348 real alignments | 3727 ms | 11657 ms |

The version before needed 349 ms for the same pair where this one needs 458 ms (both in the engine, taken in turn); the
evidence and the fit account for the difference. Peak of the tool's process 85 MB (elastic) and 125 MB (with the
neighbourhood), 23 and 34 MB of it the features it read.
