# Port of the plan (plan.py, common.validate_params)

The C++ port of `nazori/plan.py` (`build_plan` with every `PlanConfig` option, the default configuration first) and of
`common.validate_params` / `common.Params`, and its parity test against the Python oracle. The infrastructure it builds
on (numpy semantics, array dumps, NazoriDump) is described in `port.md`; the rules are in the plan.py docstring and
`../../DESIGN.md` section 5.

Version ported: the merged quality version of 2026-12-24, frozen in `ref_r2` (plan.py
`3fadf3d9e2e5`, common.py `1dc07b266326`; the first 12 digits of the SHA-1). The parity inputs come from the same copy
(f0.py `3ef7a2b36c31`, align.py `009a531661ad`, timemap.py `a2e2db8d74c6`, render.py `8a893e85721a`, the latter only for
`octave_spans`). numpy 1.26.4, numba 0.63.1, CPython 3.11.9.

What differs from the version before (plan.py `53133d428b9d`):

| rule | Python -> C++ (`detail::` unless named otherwise) |
|---|---|
| the slow part of r - c is the level of the note: a mean without the outliers over a window that follows the vibrato (before: a 450 ms Hann average; `lp_kind` "hann" and "box" stay as plain averages) | `pitch_level`, `_level_run`, `_vibrato_windows` -> `pitchLevel`; `slow_difference` -> `slowDifference` |
| which points count: isolated fragments of a track are no notes; the rest of a mostly rejected voiced run goes, too | `drop_isolated` -> `dropIsolated`, `drop_rejected_rests` -> `dropRejectedRests` |
| an interval is an octave from 900 c on (`k_border_c`); K needs 300 trusted points (20 before), otherwise all compared points count; the transposition comes on top of the corrected take, or belongs to the reference where it is the key between the takes | `octave_offset` -> `octaveOffset`; `buildPlan`, `PlanDebug::transposeOnTopCents` |
| the shift is held where the target sounds and nothing can be compared; another note on purpose gets none | `hold_voiced` -> `holdVoiced`, `other_notes` -> `otherNotes` |
| the shift is two finished layers at unit strength; the editor composes with the same function | `compose_shift` -> `planner::composeShift` (inline, Planner.h); `PlanResult::shiftSlow / shiftFast` |
| take gate at a share of 0.15 (0.50 before); the influence of a weak phrase's neighbours ends after 1.5 s (`neighbour_fade_s`) | `timing_weights`, `weighted_displacement` -> `timingWeights`, `weightedDisplacement` |
| the reference's events are an argument of the Python now (`ref_events`; before, the spans were the C++'s own) | `PlanOptions::refExtent` |
| sound stays inside the take at the edges named | `hold_edges`, `hold_sound`, `silent_steps` -> `PlanOptions::holdHead / holdTail`, `holdSound`, `silentSteps`, `EdgeReport::heldS` |
| the editor's layers hold the edges, too, at every timing strength, and take slow / fast from the plan; `S` and the note step are gone | `edit._unit_g_full` -> `fullDisplacement` (one function for the plan and the layers) |

Gone with the old rules: `_slew_limit`, `_run_range`, `local_note_step`, the second and the post window of the low-pass,
the running-median smoother, the steadiness bound and the rate limit (7 config fields; with the 3 new ones 36 are left).

## 1. Files

| File | What it holds |
|---|---|
| `core/plan/Planner.h` | the API: `PlanConfig` (plan.PlanConfig, same defaults, `fields ()` / `set ("python_name", v)` / `valid ()`), `Params` (common.Params), `validateParams`, `composeShift`, the input views `TakeInput` / `F0Input` / `AlignmentInput` / `OctaveSpan`, `PlanResult` (common.Plan) with `PlanDebug` (Plan.debug plus the Python's local masks), `PlanOptions`, `buildPlan` |
| `core/plan/Planner.cpp` | build_plan step by step (gate, timing, pitch, rigid flags, layers), validate_params with the Python's issue strings, `pythonFloatRepr` (Python's `repr (float)`) |
| `core/plan/PlannerParts.{h,cpp}` | one function per plan.py helper (namespace `nazori::planner::detail`, not API); the header names each one's Python twin |
| `tools/dump_plan.cpp` | NazoriDump commands `plan` and `plan_kernel` (section 2) |
| `tools/parity/check_plan.py` | the parity test (section 3) |

Namespace `nazori::planner` (the Engine API already has a function `nazori::plan` and a struct `nazori::Plan`).
Every C++ function names its Python twin; every line where the operation order or a rounding matters says which
numpy / numba / Python operation it reproduces. Rules followed (port.md section 2): float64 throughout; the Python's
expression order kept (`tau - offset - t` is `(tau - offset) - t`, `b * (3 s s - 2 s^3) + h * (s^3 - s s)` as
written); float -> index roundings are `floor (x + 0.5)` (plan._iround) and `int (math.ceil (x - 1e-9))` where the
Python has them; Python's `//` / `%` on ints are `dsp::floorDiv` / `floorMod`; `np.median` is `dsp::npMedian` (numpy's
partition + mean, bit for bit), `np.interp` is `dsp::npInterp`, `np.argmin` takes the first minimum, `np.clip` /
`np.minimum` / `np.maximum` / `np.sign` / `np.nan_to_num` keep numpy's NaN and signed-zero rules, Python's `min (a, b)`
/ `max (a, b)` return the first argument unless the second compares smaller / larger, Python's `sum ()` (the take
share) is the sequential sum of CPython 3.11, `np.cumsum` a running sum, Python's `sorted (key=...)` a
`std::stable_sort` with the same key. `pitchLevel` computes the vibrato correlations eight lags at a time (two per SSE2
register, `core/dsp/Simd2.h`), each lag as its own chain of additions in the Python's order. No exception other than
`std::bad_alloc` leaves the module; no global or static mutable state, no threads; the result depends on the inputs only
(`PlanOptions::debugArrays` and `layers` change only what is kept beside it).

### API in short

```cpp
using namespace nazori::planner;
TakeInput ref, tgt;                       // views: F0 track (hopS, f0Cents, size), durationS / numSamples / sampleRate,
tgt.classes = ...; tgt.numFrames = ...;   // the target's frame classes (features.classes) and featureHopS (0.01)
tgt.energy = ...;                         // features.energy, for PlanOptions::layers only
AlignmentInput al;                        // stepS, tau / size, confidence / confidenceSize, octaveOffsetCents,
                                          // hasRigidCells + rigidCells / numRigidCells (debug['rigid_cells'])
std::vector<OctaveSpan> refOct, tgtOct;   // render.octave_spans () of each take: t0, t1, periodS, foldCents
Params p;                                 // common.Params; validated inside (validateParams), issues in debug
PlanResult res;
std::string err;
PlanOptions opt;
opt.debugArrays = false;                  // the engine: keep only the scalars of the debug
opt.refExtent = { { t0, t1 }, ... };      // ref_events: the reference's events (target time); empty = one take
opt.holdHead = opt.holdTail = true;       // hold_edges: the edges where the sound stays inside the take
opt.layers = true;                        // edit.automatic_layers of this plan (PlanResult::layers)
bool ok = buildPlan (ref, tgt, al, p, offsetS, PlanConfig(), &refOct, &tgtOct, res, &err, opt, &cancelFlag);
// res.outTime, res.shiftCents, res.shiftSlow / shiftFast (double), res.rigid, res.edgeFadeS (0.008), res.stepS;
// res.debug.state / matchedShare / coveredShare / nSoundFrames / head / tail (gapS, lostS, heldS ...) / K / kSource ...
```

`buildPlan` needs of the reference only its F0 track and duration, of the target its F0 track and frame classes (the
plan reads nothing else of an Analysis: no marks, no other features; the layers also take the energy). `PlanDebug`
carries every value of the Python's `debug` dict under a C++ name (the Python name in the comment), plus, with
`debugArrays`, the per-grid-point arrays and the locals the parity test compares (`g_full`, `both`, `trusted`, the
applied folds, `oct_err`, `gross`, the gross gate's running median, `valid` after each of its rules, `far`, `other`,
`on`).

## 2. NazoriDump commands

```
plan <in.nzd> <out.nzd> [--cancel-after-ms T]   plan.build_plan on the Python's analyses, alignment, spans, params
   in:  ref_f0_cents, ref_f0_hop_s, ref_duration_s, ref_n_samples, ref_sr;  tgt_f0_cents, tgt_f0_hop_s, tgt_classes
        (int8), tgt_feat_hop_s, tgt_energy (for the layers);  al_step_s, al_tau, al_confidence, al_octave_offset_cents,
        al_rigid_cells (bool, optional = absent from debug);  offset_s;  p_<Params field> (p_flexibility a string,
        p_transpose_is_int);  cfg_<PlanConfig field> overrides (optional);  ref_oct_* / tgt_oct_* (t0, t1, period_s,
        fold_cents; absent = None);  ref_events_t0 / ref_events_t1 (absent or empty = None);  hold_head, hold_tail;
        layers;  debug_arrays (default 1);  repeat (best-of timing)
   out: out_time, shift_cents, shift_slow, shift_fast, rigid, step_s, edge_fade_s, is_identity; the debug scalars under
        their Python names (state, K_source, rigid_source, param_issues as strings); n_ref_extent_spans; ph_*
        (debug['phrases']); edges_present, edge_head_* / edge_tail_*; the debug arrays and locals (section 1);
        params_used_*; cfg_* (the effective config); lay_* (the layers under the names of edit.AutomaticLayers); ms
   exit 3 with the message where build_plan refuses its input (section 4), or "plan: cancelled, latency L ms"
plan_kernel <in.nzd> <out.nzd>   one helper on given arrays: kernel = its Python name (28 of them: the dispatch in
                                 dump_plan.cpp lists each one's inputs and outputs)
```

## 3. Parity test

```
cmake --build build --config Release --parallel 8 --target NazoriDump
python tools/parity/check_plan.py                    # everything; about 5 min with 2 workers, the first run (it
                                                     # analyses the 174 pairs) more than 10 min longer
python tools/parity/check_plan.py --only t0,kernels  # parts: kernels, t0, t1, unrelated, extremes, configs, fuzz (with
       --jobs 2 --fuzz 400 --shard 1/3               # the refusals and limits), events, edges, speed; --shard k/n:
                                                     # every n-th pair of the parts with audio
NAZORI_ORACLE=ref_r2 python tools/parity/check_plan.py       # the frozen oracle
```

The oracle is `../proto` unless the environment variable `NAZORI_ORACLE` names another copy (`tools/parity/common.py`;
it switches every parity script). The results below are against `ref_r2`. The script runs a private copy of NazoriDump,
writes only under `build/parity_cache/plan` and imports the oracle without writing under it.

**Identical inputs.** For every pair the oracle's analyses (`analysis.analyse` of both takes), its octave spans
(`render.octave_spans` of each take) and its alignments (`align.align` for every (flexibility, protect) of the validated
params, as `pipeline.correct` calls it) are computed once and cached as pickles
(`build/parity_cache/plan/inputs/<oracle key>`). Each plan is then built by `plan.build_plan` in the test process and by
`NazoriDump plan` from the same arrays, so this tests the plan alone. The Python's local masks are read without editing
plan.py by wrapping its helpers in the test process.

### Parity set (2,828 plans compared, 53 refusals)

| part | what | plans |
|---|---|---|
| t0 | the 26 T0 cases of the T0 suite (long_5min included), each at default tolerances, tolerances 0, unison-only, 50 % strength, detail 1, timing only, pitch only, flexibility narrow and wide (each aligned with its own slope limits), strength 0; transpose_300 with transpose +3 as in run_t0 | 260 |
| t1 | the 54 T1 items (vocadito 1-40, CSD kr / en 001-005 a, ARCTIC slt / clb / bdl / rms) x the two distortion engines of run_t1 (Rubber Band R2 via pedalboard, varispeed): default tolerances, tolerances 0, strength 0 | 324 |
| unrelated | vocadito i -> i + 1 (20 pairs), ARCTIC sentence k -> k + 1 of slt / clb / bdl / rms (20 pairs); default tolerances and tolerances 0 | 80 |
| extremes | parameters at and beyond their ranges (NaN and inf included), transpositions that are and are not the key between the takes, on T0 unison_44k, octave_pair, harmony and T1 vocadito_21 Rubber Band | 78 |
| configs | 24 PlanConfig variants on 9 pairs (6 T0, 3 T1) at tolerances 0, three of them also at the default tolerances: every option that is off or different by default, the borders of the octave and of the trusted points, short and long fades and gaps, no snapping | 243 |
| fuzz | 400 random synthetic inputs, all with the layers: from 1 grid point on, random classes / F0 tracks with octave jumps and isolated fragments / confidence per phrase (NaN and inf included) / rigid cells or none / tau with flat steps, offsets up to 1e9 s and NaN, reference events, held edges, octave spans, invalid params, config overrides; 4 of them raise in the Python | 396 |
| refusals | every place where build_plan or edit.automatic_layers raises and the neighbouring inputs they accept, each also with held edges and with the layers (section 4) | 61 + 49 |
| limits | takes of one steady note exactly on the limits, 0.01 c or one frame beside them: gate share, octave border, the 150 c of the transposition rule | 288 |
| events | `PlanOptions::refExtent` = `ref_events` on 6 pairs: one event equal to the reference take's interval at 6 offsets; 17 sets of events per pair (the whole line, parts, nothing covered, bounds exactly on frame times, half lines, unusable spans, 5,000 events, random sets) | 138 |
| edges | takes of 4 pairs cut inside sound at 5 places, placed off their time or made longer, every combination of held edges at timing strength 1, 0.5 and 0, each with its layers | 960 |
| kernels | 26 helpers on random arrays, `validate_params` (200 random parameter sets, issue text included), Python's float repr (2,021 values) | - |

The coverage rows of the log count what the oracle did, so that every rule is known to have acted. In plans (the kernel
trials aside): K from trusted points 2,263, from all compared points 55, from the aligner 236; an octave in K 266, the
transposition as the key 72, on top 484; folds in the target 115 and the reference 114; octave-error guard 784, gross
gate 331, isolated fragments 128, short runs 617, rejected rests 78, inconsistent fragments 29; other notes 200; a shift
held where nothing is compared 2,522; onset hold 2,510; limiter 650; edges pinned 1,518, held at the start 159, at the
end 160, at both 15, layers that hold an edge at timing strength 0 125; weight flattened 62, slope clamp 312, monotone
repair 36; states ok 2,538, reference does not match 125, does not cover 59, target silent 106. A line trace of the
Python shows every line of `build_plan` and its helpers reached, but for the error of an unknown `lp_kind` (an enum
here), one guard in `_edge_kappa` that its only caller excludes, and `soft_deadzone`, which only a test of the oracle
uses (not ported).

### Results (2026-12-24: 1,259 rows, 0 failed)

**Discrete decisions: 592 million compared items (grid points, phrases, counters, states, texts), no difference.**
State, phrases, K and K_source, rigid flags, every debug counter, every mask of section 1, `shift != 0`, param_issues,
params_used, is_identity. Identity plans are bit-exact on both sides (out_time = k * 0.001, shift 0).

**Bit for bit**: weight_timing, d_wanted, d_weighted, d_rigid, c_tgt, r_ref, weight_pitch, ds and shift_fast (but with
lp_kind "hann"), the take share and covered share, every phrase value, the gross gate's running median, the layers'
fast, lo, hi, wp, c, r and energy, every kernel except the three below.

**Continuous outputs** (max |C++ - Python| over the part):

| output | t0, t1, unrelated | extremes | configs | fuzz | events | edges | tolerance |
|---|---|---|---|---|---|---|---|
| out_time (s) | 8.9e-16 | 1.8e-15 | 3.6e-15 | 7.6e-15 | 3.6e-15 | 1.8e-15 | 1e-12 |
| g_limited (s) | 2.8e-17 | 2.8e-17 | 2.8e-17 | 5.6e-17 | 2.8e-17 | 2.8e-17 | 1e-12 |
| g_full, layers' g_full (s) | 8.9e-16 | 4.4e-16 | 2.8e-17 | 7.6e-15 | 3.6e-15 | 1.8e-15 | 1e-12 |
| shift_cents, shift_slow, layers' slow | 3.6e-15 | 1.4e-14 | 7.1e-15 (*) | 1.4e-14 | 1.8e-15 | 3.6e-15 | 1e-12 |
| edge kappa / disp_after_ms / held_s | 0 | 0 | 0 | 1.5e-14 / 7.6e-12 / 3.5e-17 | 0 | 0 | 1e-9 / 1e-9 / 1e-12 |

(*) With lp_kind "hann" 4.3e-11 c, shift_fast 2.5e-11, ds 2.7e-11 (rows of their own, tolerance 1e-8). The other values
of the edge report: silence_s bit for bit, disp_before_ms <= 2.8e-14, gap_s <= 6.9e-18, lost_s <= 7.6e-15.

Where they come from (each measured on its own in the kernels part):

- **np.tanh** in the max-shift limiter (`soft_limit`): numpy 1.26 evaluates float64 tanh with its own vectorised code,
  not the C runtime's; 3.9 % of the kernel test's values differ by one ulp, |d| <= 2.2e-16 x maxShift. In a plan it
  moves g_limited by <= 5.6e-17 s where |d| > 0.6 maxShift; the edge pin (kappa) and the slope clamp's forward /
  backward averaging carry that to out_time as a few ulp of its values (one ulp of a 20 s time is 3.6e-15 s). numpy
  picks that code by the CPU's features at run time, so the oracle's own out_time is not bit-reproducible across CPUs
  either (as align's BLAS, port_align.md 4).
- **np.power (s, 3)** in the dead-zone knee: numpy calls the OS's pow (ucrtbase), the C++ the static UCRT's
  (port.md 2): 1 of 150,000 values in the kernel test, |d| <= 2.2e-16 x tolerance.
- **np.convolve**, only with lp_kind "hann": numpy computes each output with OpenBLAS `ddot` (FMA, several
  accumulators); the C++ sums each output in index order (kernel: 2e-11 on values of 6,000 c).

**The test notices a changed rule**: with one constant of plan.py changed in a copy of the oracle, rows fail for each of
the 13 tried (LEVEL_HALF 20 -> 20.5, LEVEL_TOL_DEV 2.4 -> 2.41, VIB_FIRST_PEAK, LEVEL_VIB_HALF_MAX, ISOLATED_MAX_S,
ISOLATED_NEAR_S, KEY_MAX_C, HOLD_MIN_S, HOLD_RELEASE_C_PER_MS, OTHER_NOTE_S, neighbour_fade_s, hold_slope, gate_share);
with the copy unchanged none does.

**Events** (`refExtent`): one event equal to the reference take's interval, and an empty list, give the output without
events bit for bit; the covered frames equal a count made in the script from the frame classes alone; the same union
written differently (shuffled, split into touching and overlapping pieces, with duplicates and unusable spans) gives
bit-identical output. **Layers**: every field against `edit.automatic_layers`; g_full at timing strength 0 and 0.5 is
the one at strength 1 bit for bit (240 / 240); the plan is the same with and without them (99 / 99).

**PlanConfig / Params**: all 36 PlanConfig fields equal to the dataclass defaults, no C++-only field; Params defaults
equal.

### Speed and memory (this machine, shared; one thread; best of 3; Python + numba after warm-up)

| take | C++ | C++ with layers | the version before (C++) | Python |
|---|---|---|---|---|
| T0 long_5min (310 s), defaults / tolerances 0 | 124 / 117 ms | 124 / 118 ms | 130 / 123 ms | 921 / 929 ms |
| T1 vocadito_21 Rubber Band (22 s) | 9.1 / 9.4 ms | 9.8 / 9.7 ms | 10.5 / 10.5 ms | 77 / 74 ms |
| T0 unison_44k (21 s) | 7.7 / 7.2 ms | 7.8 / 7.7 ms | 8.4 / 8.0 ms | 61 / 58 ms |
| peak memory of the whole tool, long_5min, no debug arrays | 54 MB | 77 MB | 55 MB | - |

A cancel (flag set at 16 points of the 5-minute take, with layers) returns after 14 ms in the median, 38 ms at most.

## 4. Findings and deviations

1. **Where the Python raises, the C++ returns false** (exit 3 in the tool), checked case by case:
   - an alignment step more than 1e-15 from MAP_STEP_S or NaN; tau empty or not finite; a confidence of another length;
   - an octave span whose period makes `math.log2 (1 / (P * 440))` see 0 (period inf or above about 4e305 s; ValueError)
     while the folds run;
   - the edge pin of a one-point alignment that wants a ramp of one step (IndexError; reachable only with a 1 ms feature
     hop and zero edge guard, never from analyse ()); with the layers also at timing strength 0;
   - an F0 hop so short that one second holds infinitely many frames (`drop_isolated`: OverflowError);
   - a median interval between the takes that is not finite, with octave_auto on (`math.floor`: OverflowError);
   - a target F0 hop of 2^63 grid steps or more (about 9.2e15 s) when the octave-error guard or the gross gate has flags
     to grow. Below that the growth is numpy's int64 arithmetic, the wrap of `k + gw + 1` included (`growMask`);
   - with `PlanOptions::layers` a target without frames (edit.automatic_layers raises).
   Accepted by both, unlike before: takes with an empty F0 track, and `min_k_frames` 0, which counts as 1. The out_time
   assertion cannot fail for finite inputs (monotone_repair always leaves slopes >= 0.02 - 1e-8).
2. **Inputs only the C++ refuses** (the Python returns NaN or meaningless plans, or raises on some of them; none can
   come from the engine's own analyses and alignment): a `PlanConfig` outside `valid ()` (a non-finite value; a duration
   outside [0, 1e6] s; neighbour_fade_s 0, by which the Python divides where a weak run holds a phrase; conf_lo >=
   conf_hi; limiter_knee outside [0, 1); min_k_frames outside [0, 1e9]; non-positive slopes); a target feature hop that
   is not finite or rounds to 0 grid steps; an F0 hop that is not finite and positive.
3. **Non-finite offsets are accepted as in the Python**: the reference's song-time extent is then (NaN, NaN) or
   infinite on one side only, no sound lies on it, the take is gated ('reference does not cover the target', identity
   plan) and debug d_wanted holds the NaN / inf displacement (fuzz cases with offset NaN and 1e9 s).
4. **Python's `sum ()`** (the take share, timing_weights) is sequential in CPython 3.11 (the oracle) but uses
   Neumaier's compensated summation from CPython 3.12. Ported as 3.11; if the oracle moves to 3.12+, matched_share can
   change in its last bits (and so, at a share of exactly 0.15 within an ulp, the gate).
5. **n_window's step**: `lp_per_run` and the gross gate size their windows with `n_window`'s default step `MAP_STEP_S`,
   every other window uses the alignment's step (`pitch_level` counts points: LEVEL_STEP). They can differ only for a
   step within 1e-15 of 1 ms (the accepted range); ported as written.
6. **The fold choice per grid point** compares |r - c| of the four combinations after subtracting 1e-9 x (number of
   folds), so a tie within 1e-9 c goes to the more folds, and `np.argmin`'s first index breaks exact ties; mirrored
   (`dsp::npArgmin` on the four scores).
7. `_edge_kappa`'s first parameter (`disp`) is never used by build_plan (always called with None); the C++ takes the
   edge displacement directly.
8. **An empty list of events** means "nothing is covered" in the Python (`ref_events=[]`), "no events given" (None) in
   the C++ (`refExtent` empty). A list whose spans hold no time covers nothing in both.

## 5. Notes for the engine

- **The reference's events** (`core/Engine.h` `ReferenceExtent`): copy `ReferenceExtent::spans` into
  `PlanOptions::refExtent` (`planner::ExtentSpan { t0, t1 }`, seconds of target time). Not empty: a sound frame is
  covered iff its time `k * feature hop` lies in one of the spans, both ends included; the reference take's duration and
  the offset are not consulted then. Only `timing_weights`' count reads them: `PlanPhrase::coveredFrames`,
  `nCoveredFrames`, `coveredShare`, the weighted share and so the state. The spans may come in any order, overlap or
  touch (sorted and merged; `PlanDebug::nRefExtentSpans` disjoint ones); a span with a NaN bound or `t0 > t1` holds no
  time. `buildPlan` refuses nothing here: the engine validates the extent before (`ReferenceExtent::check`).
- **Held edges**: `PlanOptions::holdHead / holdTail` for every edge beyond which no other event goes on with the same
  recording. They change out_time (never the shift), so they belong to the key of a rendered result but not to that of
  the alignment. `EdgeReport::heldS` says how much an edge holds back. The layers hold the same edges at full strength
  whatever the timing strength is: the editor's map and the plan's agree.
- **Layers** (`PlanOptions::layers`): `PlanResult::layers`, made from the plan's own intermediates; about 70 bytes per
  grid point more.
- Memory with `PlanOptions::debugArrays = false`: about 170 bytes per grid point at the peak, inputs included (54 MB for
  310 s, measured), 250 with the layers. Scaled up (not measured) that is 1.9 GB and 2.7 GB for the engine's 3-hour
  maximum.
- Inputs from the engine's types: `TakeInput` from `AnalysisData` (the F0 track's hop / f0_cents, `duration_s = n / sr`
  as analysis.py sets it, the features' classes and hop); `AlignmentInput` from `Alignment` (`tau`, `confidence`,
  `octaveOffsetCents`, `rigidCells` with `hasRigidCells`; a prior map has none, and the plan then takes the target's
  consonant / breath frames, as `_grid_rigid`); the octave spans from the render port's `octave_spans` of each take
  (the target's with the context audio, as pipeline.py), cached per take.
- **Params**: convert the Engine's `Params` to `planner::Params` (flexibility as "narrow" / "normal" / "wide", octave
  keep -> octaveAuto false, unison-only -> matchUnisonOnly, transpose as given) and let `buildPlan` validate. The
  Engine's `Params::clamped ()` differs from `common.validate_params` for infinite values: it maps +-inf to the
  default, the Python to the nearest range end (maxShift inf -> 500 ms in the Python, 250 ms in `clamped ()`; detail inf
  -> 1 vs 0). Plans and alignments must use the Python rule (`planner::validateParams`); `AlignOptions::fromParams` uses
  `clamped ()` only for the flexibility, where both rules agree.
- **K**: take it from `PlanDebug::K` (it is `plan.build_plan`'s, from the unfolded tracks; the transposition is in it
  whether it is the key or comes on top).
- `Plan::state` = `debug.state`; `matchedShare` / `coveredShare` = `debug.matchedShare` / `coveredShare`;
  `soundSeconds` = `debug.nSoundFrames x` the target's feature hop; `edgeFadeSeconds` = `res.edgeFadeS` (0.008, also
  for identity plans, as the Python); head / tail gap, lost and held seconds = `debug.head.gapS` ... (`edgesPresent`
  false: all 0).
- The plan computes float64 (the Python's) and the renderer should be given the float64 curve for parity (a float32
  round trip moves a shift by up to 3.1e-5 c below 700 c, 6.1e-5 c below 2,000 c; measured).
