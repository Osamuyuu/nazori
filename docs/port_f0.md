# Port of the F0 tracker and the pitch marks (`core/analysis/F0`, `core/analysis/Marks`)

This is the C++ port of `proto/nazori/f0.py` (`track`, `track_debug`) and `proto/nazori/marks.py` (`pitch_marks`,
`pitch_marks_frac`, `voiced_spans`). It builds on the infrastructure in `docs/port.md` (resampler, numpy helpers,
array dumps, NazoriDump). The oracle was read, never written.

**Version of the tracker** (2026-12-24): `f0.py` with the SHA-1 `3ef7a2b36c31`, `common.py` `1dc07b266326` (first 12
digits). The version before is Iteration 2b (`f0.py` `fd3fbb3cae6d`).

**Version of the marks** (2026-12-24): `marks.py` with the SHA-1 `8b25a915f682`. The version before is Iteration 2b
(`be6b994f47c5`).

What differs from the version before, in the tracker:

| Rule | Python | C++ |
|---|---|---|
| **Level reference.** The level gates counted from the loudest frame, so one bump or clap far above the voice closed them on the whole take. The reference now lies at most `ref_over_db` (20 dB) above the higher one of two levels: the one the take reaches for `ref_held_s` (0.5 s) in total, and the one its pitched frames (a candidate of strength `ref_pitch_r` 0.60 or more, from `ref_pitch_hz` 75 Hz on) reach for `ref_pitch_s` (0.1 s) in total. Frames whose level fell by more than `ref_fall_db` (3 dB) within `ref_fall_s` (0.05 s) count for neither | `_level_reference` | `f0detail::levelReference` |
| **Voice above the range.** The short lag is asked from r = 0.60 on (`above_min`, was 0.80) and within 0.40 of the best in-range strength (`above_margin`, was 0.10). A frame then counts as above the range only if the partials that only the in-range pitch has are weaker than `above_part_db` (-24 dB) against the others, breath noise taken off | `_lower_partials_db` | `lowerPartialsDb`, `partialEnergies` |
| **Tracked holes.** An unvoiced hole of up to `hold_max_s` (0.2 s) between two voiced runs is voiced where the refined pitch goes on: steps of at most `hold_step_cents` (40), sides at most `hold_side_cents` (250) apart, the long-window periodicity at least `hold_pl` (0.40) on average and `hold_pl_min` (0.20) in every frame, the level gates open and no voice above the range | `_hold_tracked` | `f0detail::holdTracked` |

`F0Config` has 91 fields (78 before), `F0Debug` the new values `rmsRef`, `nHold` and `partsDb`.

What differs from the version before, in the marks: how they get over a **jump of the track inside a span** (two adjacent
frames more than `JUMP_CENTS` = 400 cents apart: octave flips, spikes of a few frames). Before, they went through periods
between the two sides that exist nowhere.

| Rule | Python | C++ |
|---|---|---|
| **Bridging.** A stretch between two jumps (or a jump and the span's end), at most `jump_seg_s` (60 ms) long, takes its neighbours' pitch wherever the waveform repeats at that period with a correlation of 0.5 or more and at most `jump_margin` (0.15) less well than at its own; a spike of up to `jump_spike` (3) frames between neighbours on one level already with `min_corr`. The shortest stretch first, each tried once | `_continuous_contour`, `_contour_corr`, `_ncc_lag` | `continuousContour`, `contourCorr`, `nccLag` |
| **Reading the period.** Next to a jump that stays, the nearer frame's period, nothing between the two | `_period_at` | `periodAt` |
| **The step over it** (two periods more than a factor `JUMP_RATIO` = 1.26 apart) goes to the lag near the shorter or near the longer period, whichever the waveform repeats at better (the longer one only if it is better by 0.05) | `_step_jump` | `stepJump` |
| **The phase pull** pauses for that mark and the next, whose phase is the new reference | `_span_marks` | `spanMarks` |

`MarkConfig` has the three new fields `jumpSpike`, `jumpSegS`, `jumpMargin`; `MarksDebug` counts the bridged stretches
(`bridged`; `span_bridged` of `NazoriDump marks`).

**Result, tracker** (`tools/parity/check_f0.py --no-marks`, 2026-12-24, this machine): **175 rows, 0 failed.** On 524
takes (1,266 s of audio, 506,952 frames) voicing and the Viterbi path (the chosen candidate and octave) agree on every
frame, and every voiced span is equal. f0_cents is bit-identical on 330,539 of 330,551 jointly voiced frames; the other
12 lie at rounding ties of the oracle and differ by at most 2.2e-6 cents (section 5.3). Where the new rules acted
(25,519 frames asked for their partials, 23 takes with a lower reference, 250 frames held) the values are the oracle's
bit for bit. On a 5-minute 48 kHz take the C++ needs 9.2 s on one thread (the Python 16.1 s) and 1.4 s on 14 threads
(section 6); the new rules cost nothing measurable there. Invalid arguments are refused with a reason instead of
crashing (section 1), a cancel flag stops a call within tens of milliseconds, and worker threads run in the caller's
flush-to-zero mode (section 6).

**Result, marks** (`tools/parity/check_f0.py` with the marks' rows, every group, 2026-12-24): **0 rows failed.** On the
same 524 takes the marks on the Python's track have equal counts, anchors and int64 positions in all 1,689 spans and are
within 2.9e-11 samples; with the OS runtime's `exp2` all 235,727 are bit-identical (section 5.5). On 930 tracks broken on
purpose (1,270 stretches bridged, 2,030 jumps left) all 226,527 marks are bit-identical (section 9.2).

## 1. Files and API

| File | What it is |
|---|---|
| `core/analysis/F0.h`, `F0.cpp` | `F0Config` (every field and default of `f0.F0Config`), `F0Track`, `trackF0` = `f0.track_debug`, `F0Debug` (the intermediate arrays), and in `f0detail` the kernels that marks.py imports from f0.py (`monoChecked`, `normalisePeak`, `lowpassFir`, `firSame`, `refine`), the two rules that the parity test also runs alone (`levelReference`, `holdTracked`), plus `parallelFor` and `PaddedSignal` |
| `core/analysis/Marks.h`, `Marks.cpp` | `MarkConfig`, `voicedSpans`, `pitchMarksFrac` = `marks.pitch_marks_frac`, `pitchMarks` = `marks.pitch_marks`, `roundMarks`, `MarksDebug` (per-span anchors and counts) |
| `tools/dump_f0.cpp` | NazoriDump commands `f0`, `f0_rules` and `marks` (contract in the file header) |
| `tools/parity/check_f0.py` | the parity script (section 4) |

```cpp
analysis::RunOptions run;                  // numThreads = 1 (default: the caller only), cancel = optional flag
analysis::F0Track trk;
auto st = analysis::trackF0 (channels, numChannels, numSamples, sr, trk, {}, 50.0, 1100.0, nullptr, run);
std::vector<double> marks;
st = analysis::pitchMarksFrac (channels, numChannels, numSamples, sr, trk, marks, {}, run);  // or pitchMarks (int64)
```

- **Input.** `channels` holds `numChannels` pointers to float64 samples. One channel is Python's `(n,)` and several
  are `(channels, n)`; the mid is analysed. The layout `f0.mono_checked` rejects (more than 16 channels and more
  channels than samples) returns `AnalysisStatus::badLayout`. `sr` is rounded with Python's `round()`.
- **Statuses.** `ok`, `badLayout`, `outOfMemory`, `invalidArgument`, `cancelled` (`toString` gives a text). On any
  status but `ok` the output (track or marks) is empty.
- **Argument checks.** Before any work the entry points call `checkTrackArgs` / `checkMarksArgs`, which return the
  reason a call would be refused (or null), so the caller can log it. Refused with `invalidArgument`:

  | Argument | Accepted | What the Python does outside it |
  |---|---|---|
  | `numSamples`, `numChannels` | ≥ 0; no null channel pointer while `numSamples` > 0 | (no such input in Python) |
  | `sr` | finite, `round (sr)` in [1, 2^31 − 1] | `round` 0 (sr 0, 0.4, 0.5): ZeroDivisionError; negative: ValueError; NaN: ValueError; inf: OverflowError |
  | `fmin`, `fmax` (track only) | finite, 1 Hz ≤ `fmin` ≤ `fmax` | `fmin` 0: ZeroDivisionError; negative or NaN: ValueError; `fmin` > `fmax`: numba SystemError; `fmax` 0: ZeroDivisionError; `fmax` inf: **returns** an all-unvoiced track |
  | track arrays (marks) | `f0Cents`, `voicingProb`, `periodicity` of one length | ValueError (broadcast) or IndexError |
  | `hopS` (marks) | finite, > 0, `hopS · round (sr)` finite | 0: ZeroDivisionError; negative, NaN: ValueError; inf: OverflowError |
  | track vs audio (marks) | no voiced frame past the audio's last frame centre, `k ≤ floor (n / sr / hopS + 1e-9)` (`f0._n_frames` with the track's hop) | reads outside its arrays: **undefined** (section 7, item 6) |

  The C++ is stricter than the Python in four places, all deliberate: (1) it refuses a bad `sr`, `hopS` or array
  length whatever the audio and the track, while the Python fails only once it uses the value
  (`pitch_marks_frac` returns no marks, without an error, for empty audio or a track without voiced frames);
  (2) `fmax` = inf, for which the Python returns a degenerate all-unvoiced track (its `f_ref = sqrt (fmin · fmax)` is
  inf); (3) `fmin` in (0, 1) Hz, which the Python accepts but needs about (16000 / fmin)² operations per frame for
  (hours per take; the bound also keeps every lag and window that the C++ converts to int64 defined); (4) `sr` above
  2^31 − 1 Hz, which the Python accepts (a bound is needed: past 2^63 the conversion of `round (sr)` to int64 is
  undefined, and the windows derived from `sr` grow with it; 2^31 − 1 is far above any audio rate). Still accepted,
  as by the Python: a track whose *unvoiced* frames run past the audio (the Python ignores them; same marks), and any
  track on empty audio (no marks). The parity script checks every row of the table (section 4).
- **The configs are not checked.** `F0Config` / `MarkConfig` are program constants, like the Python's frozen
  `DEFAULT_CONFIG`, and the engine passes the defaults. A config with non-finite or absurd values (for example
  `extend_s` = 1e300, whose frame count overflows int64) is a programming error with undefined behaviour, as an
  out-of-range index would be.
- **No exceptions escape.** The three entry points are `noexcept`: they catch `std::bad_alloc` and return
  `outOfMemory`. The helpers in `f0detail` and `voicedSpans` / `roundMarks` may throw `std::bad_alloc` only, as
  documented in the headers. Nothing in these files uses `throw`, global or static mutable state, or JUCE.
- **Threads, cancellation, floating-point mode** (`RunOptions`, section 6). `numThreads` 1 (the default) runs on
  the calling thread only and starts no thread; 0 means all hardware threads (the tools). The result never depends
  on it: the started threads take over the caller's floating-point mode, flush-to-zero included. `cancel` is polled
  throughout.

## 2. How the port mirrors the Python

Each C++ function names its Python twin in a comment (`// mirrors f0._refine`). The rules of `docs/port.md` section 2
apply. These are the points specific to this module.

- **Operation order.** Every numba kernel keeps the Python's expression order, for example `-alpha * d * d` is
  `((-alpha) * d) * d`, and the operands' integer-to-float conversions sit in the same places. `nazori_core` has no FMA
  and no reassociation, so the kernels are bit for bit numba's. The low-passed signal, for one, is identical in all
  57,600 samples.
- **Rounding, per call site.**

  | Python | C++ |
  |---|---|
  | `int(np.floor(x))`, `int(np.ceil(x))` | `ifloor` / `iceil` (floor or ceil, then truncation) |
  | `int(np.floor(x + 0.5))` (frame centres, `round(Lc)` in `_refine`, window lengths) | `ifloor (x + 0.5)` |
  | `round()` (`W1`, `hopA`, frame counts of `*_s / hop`, `sr`, marks' anchor-score centre) | `dsp::iroundHalfEven` |
  | `int(x)` (`W_max`, `3 * int(max_T)`, marks' `pad`) | truncation |
  | `a // 2` | `dsp::floorDiv` |
  | `T // 2` on a numpy float (anchor score) | `dsp::pyFloorDiv` |

- **Sums.**
  - numba loops are sequential, as in the Python.
  - `h / h.sum()` (FIR normalisation) and `seg.mean()` / `np.mean (...)` (anchor score) use numpy's pairwise
    `dsp::npSum` / `npMean`.
  - `np.median`, both numpy's and numba's selection, is `dsp::npMedian`. `_order_stat` sorts with `dsp::npSort`.
  - `np.mean` of a boolean array is count / n.
  - `np.sort (a)[size - n]` (`_level_reference`) is the n-th largest value; `std::nth_element` gives the same number.
- **Elementary functions.**
  - Python-level `2.0 ** (c / 1200)` and `10.0 ** (-50 / 20)` use `std::pow`. All 126 derived constants of nine
    rate and range settings are bit-identical.
  - numba's `2.0 ** x` in `marks._period_at` also uses `std::pow`. numba lowers it to the OS runtime's `exp2`: all
    20,000 of 20,000 probed values equal ucrtbase's `exp2`, against 99.955 % equal to `pow`. That causes the only
    mark differences (section 5.5).
  - `np.ldexp (x, -e)` is a multiplication by the normal number `2^-e`, which rounds identically. A library call per
    sample was the slowest part of the preparation step.
  - numba's `np.cos` and `np.log10` (`_lower_partials_db`) are this build's `std::cos` and `std::log10`: the result is
    bit-identical on all 25,519 frames of the parity set that ask for it.
- **`_subharm`, `_harm`.** At both stage-1 call sites `rp = rr` is the minimum over the candidate's multiples
  (`_r_multiples`), then `- _subharm (..., rp)`, then `- _harm (..., rp)`. `log2 (2)` is 1 and `log2 (3)` the constant
  `0x3FF95C01A39FBD68` = 1.584962500721156 (numpy's `np.log2 (3.0)`, checked).
- **`_hold_tracked`** reads the voicing before the rule and writes a copy: a hole that was filled does not make one run
  of its two sides for the next hole. A NaN pitch fails the step test on both sides.
- **Padding.** numba does not bound-check, and the Python relies on its pads. `PaddedSignal` keeps the Python's
  indexing (index i of `data()` is index i of the Python's padded array) with extra zero slack on both sides: 16
  samples at 16 kHz, 64 at the source rate, and 2 `max_T` + 64 in marks. Marks' running-phase arrays are continued
  for 3 `max_T` + 64 samples past both ends, and `_fund_phase` clamps its loop to them. None of this changes a value
  the Python computes inside its arrays. It only makes the reads the numba code could make outside them, which are
  garbage there, safe here (section 7).
- **Speed without changing any sum.**
  - The stage-1 NCCF and the `_lag_sums` of `_refine` handle 8 lags per pass in SSE2 registers, two lags per
    register. Each lane runs the scalar operation sequence, so every sum is still the Python's.
  - For two consecutive lags, either the window start `a` is shared (A is broadcast and the B pair is contiguous) or
    `b = a + L` is shared (the A pair is contiguous in reversed lag order).
  - `_lower_partials_db` runs one Goertzel recursion per energy (at most 49 over 12 periods). Eight of them run side by
    side in SSE2 registers, each in the Python's order. The frames that ask are split over the threads.
  - `_fir_same` computes 256 outputs per block, tap by tap, so each output still adds its taps in order. Edge
    outputs skip the terms outside x exactly as the Python does.

## 3. NazoriDump

```
NazoriDump f0       in.nzd out.nzd [--threads N] [--signals] [--ftz] [--cancel-after-ms T]
NazoriDump f0_rules in.nzd out.nzd
NazoriDump marks    in.nzd out.nzd [--threads N] [--os-exp2] [--ftz] [--cancel-after-ms T]
```

`--threads` defaults to 0 (all hardware threads) in the tool. `--ftz` sets flush-to-zero and denormals-are-zero on
the calling thread first, as `juce::ScopedNoDenormals` does in the plug-in's jobs. `--cancel-after-ms T` sets
`RunOptions::cancel` from another thread T ms after the call starts; a cancelled call prints `cancelled, latency L ms`
(flag set to return, freeing the take's buffers included). Exit codes: 0 ok, 1 usage, 3 error; an invalid argument
prints `invalid argument: <reason>` (the text of `checkTrackArgs` / `checkMarksArgs`). The `marks` command passes a
track with arrays of different lengths on to the library, which refuses it.

`f0` takes `x` and `sr`, and optionally `fmin`, `fmax`, `cfg_<field>` and `neighbour_frames` (config overrides), `y16`
(a stage-1 signal to use instead of resampling) and `probe_frames`. It writes:

- the track and every `track_debug` array under its Python name;
- the extras `cand_d`, `frame_rms`, `uv_d`, `score` (the voicing score `min (p1e f1, p2e f2)`), `cents_raw`,
  `chain_fT` / `chain_fP` / `chain_bT` / `chain_bP`, `chain_p`, `parts_db` (the value of `_lower_partials_db` where the
  rule asked for it, else NaN);
- the derived constants `c_*`, the effective config `cfg_*` and the stage times `ms_*`;
- with `--signals` also `y16` and `xl`, and with `probe_frames` the stage-1 NCCF rows `probe_r`.

`f0_rules` runs `levelReference` and `holdTracked` alone on many takes in one call: frame levels, pitched frames,
voicing, cents, periodicity and open frames of all takes in a row with their bounds, and the rules' numbers per take. It
writes the reference, the voicing after the rule and the number of frames held.

`marks` takes `x`, `sr` and normally the Python's track (`f0_cents`, `voicing_prob`, `periodicity`, `hop_s`), so the
module is tested alone. Without a track it first computes the C++ track (end to end). It writes:

- `marks_frac` and `marks`;
- per span `span_k0`, `span_k1`, `anchor_k`, `anchor_m` and `span_count`;
- `mk_*`, `ms`.

`--os-exp2` uses ucrtbase.dll's `exp2` for `2 ^ x` in `_period_at` through the parity-only hook
`MarksDebug::exp2Override`. The plug-in never sets it.

## 4. The parity script

```
python tools/parity/check_f0.py                             # everything; log in build/check_f0.log
python tools/parity/check_f0.py --no-marks --threads 2      # the tracker alone, two worker threads
python tools/parity/check_f0.py --quick                     # synthetic subset + edge inputs
python tools/parity/check_f0.py --only rules,arctic --no-speed --shard 1/2      # every 2nd item of two groups
```

**Parity set**, 524 items and 1,266 s of audio. All signals come from the oracle's own generators in
`proto/tests/test_f0.py`, called and not edited, or from the data files.

| Group | Items | Content |
|---|---|---|
| synthetic | 166 | `synthetic_set(full)` (steady 70 to 1000 Hz at 44.1 / 48 / 96 kHz × 3 vowels, vibrato, glides, note jumps, speech-like), `hard_set` (abrupt, breathy at HNR 20 / 10 / 5, step jumps, fixed-shape, additive), `unvoiced_set` (whisper, noise, silence, DC) |
| review | 22 | the review generators: hum and buzz (also alone), reverb RT60 0.4 / 1.2 s, creak and period alternation, weak fundamental (H1 −30 dB), 120 Hz high-pass, above-range voices (1175 / 1400 Hz), the seven `FAST_GLIDES`, 1600 / 1900 Hz with fmax 2000 |
| config | 104 | four signals (speech, breathy, hum, fast glide) × every switch of the review fixes (`above_range`, `chirp`, `gap_track_s`, `bridge_max_s`, `decay_rate_db_s`, `sym_mode` 0 / 2, `long_use_chirp`, `smooth_use_chirp`, `smooth_max_s`, `floor_band_db`), `neighbour_frames=(4,)`, `n_peaks` / `n_octave_parents`, `multi_check_s=0`, `golden_iters` / `sinc_half_width`, `subharm_resid` / `harm_resid` 0 (each, both) and a set of other `harm_*` values, fmin 80 / fmax 800, and six `MarkConfig` variants |
| rules | 167 | the three new rules. Level reference: bumps of 55, 60 and 90 Hz, a knock and a clap, 12 to 60 dB above the voice, one short line in silence, and takes on both sides of the frame where the rule starts to act (80 to 120 ms of voice, takes of 495 to 795 ms). Partials: notes of 523 to 740 Hz with a dominant 2nd harmonic, /a/, /i/ and /u/ at 1080 to 2000 Hz, HNR 10 to 30 dB, with and without vibrato. Holes: breath of 80, 190 and 260 ms and level dips of 20 to 50 dB in a note. 31 of the items use other values of the rules' constants |
| edge | 30 | silence, DC, −100 dBFS noise, voice + DC, clipped voice, −40 dB voice, empty input, 1 sample, 100 samples, NaN / ±inf, int16 values, voice at 8 / 16 / 22.05 / 44.1 / 48 / 96 / 192 kHz, the 22.05 / 44.1 kHz voice with `sr` given as 22049.5 / 44100.4 (Python's `round`: half to even, down), stereo with different channels, 3 channels, 17 × 100 (accepted), `(n, 2)` and 17 × 10 (rejected by both), input scale × 2^-40 / 1e-150 / 1e150 / 0.37, a voice followed by itself at 1e-158 and 1e-160 (subnormal frame sums) |
| vocadito | 10 | `vocadito_1` to `vocadito_10` (44.1 kHz, 222 s) |
| arctic | 8 | CMU ARCTIC bdl and slt, a0001 to a0004 (16 kHz: the resampler's identity path) |
| csd | 4 | CSD kr001a to kr004a, 30 s from 10 s, stereo 44.1 kHz |
| harm | 13, and 930 tracks for the marks alone | T0 `octave_pair/tgt`, `vocadito_21` and its two listening T1 spans (one also with the 2a rules), `dominant_harmonic_voice` (2nd / 3rd harmonic dominant), `track_on_harmonic` (the track moved to the 2nd / 3rd / 4th harmonic, for the marks' period check; both sides get that track). `jump_tracks`: six voices whose track is broken on purpose (section 9.2) |

**Per item:** `f0.track_debug` and `marks.pitch_marks_frac` against NazoriDump. Marks run once on the Python track
(the module alone) and once end to end on the C++ track. The script also checks:

- every `F0Config` / `MarkConfig` default;
- `_lower_partials_db` at every frame that asked for it, on the oracle's own 16 kHz signal;
- `_level_reference` and `_hold_tracked` alone on 6,000 random takes made of few values, so that every comparison meets
  exact ties and every count its limit;
- the derived constants (`W1`, `tlo`, `tdet`, `thi`, paddings, FIR length, the pow-based ratios, `alpha`, `sil`,
  `max_T`) at nine rate and range settings;
- the low-passed signal, and the 16 kHz signal against the oracle's;
- the speed on the 5-minute take;
- that 1, 3 and all threads give identical results;
- the cancel flag on the 5-minute take (section 6);
- with the edge group, 32 invalid arguments (every row of the table in section 1: sr 0 / 0.4 / 0.5 / −48000 / NaN /
  inf / 3e9 for both calls, eight fmin / fmax pairs, short `periodicity` / `voicing_prob`, `hop_s` 0 / −0.0025 / NaN
  / inf / 1e300, and the track of a 2 s take on 1.0 s, 0.2 s and 1,000 samples of its audio). Each must be refused
  with its reason; the oracle's outcome is logged next to it. The oracle is run in a separate process with a
  timeout where it can read outside its arrays. Two inputs that fit (unvoiced frames past the end, empty audio) must
  give the oracle's marks;
- flush-to-zero: with `--ftz`, 1, 2, 7 and all threads must give bit-identical tracks and marks on the subnormal
  take, and FTZ must change some values there (569 `frame_rms` / `level_db` values: 1e-161 against 0), or the test
  would prove nothing.

**Tolerances and their reasons.** Every continuous comparison also reports how many values are bit-identical.

| Output | Tolerance | Why |
|---|---|---|
| voicing per frame, Viterbi path cell, `use_long`, above-range, voiced spans | ≥ 99.9 % equal | discrete decisions (docs/port.md) |
| marks per span, anchor frame and position, int64 marks (Python track) | 100 % | the same track goes into both sides |
| f0_cents on jointly voiced frames where the decisions agree | ≤ 1e-3 cents (measured 2.2e-6), and every nonzero difference at a rounding tie of a hypothesis | a last-bit change of a hypothesis can flip a window length or placement at an exact rounding tie (section 5.3); the refined period then moves within the same correlation peak, measured ≤ 5.7e-7 samples (the golden-section bracket is 2 · 0.618^32 = 4e-7 samples, ≤ 1e-4 cents for any period ≥ 7 samples) |
| voicing_prob / periodicity on frames where the decisions agree | ≤ 1e-6 (measured 1.2e-14 / 0) | last bits through the logistic |
| `_lower_partials_db` on the oracle's 16 kHz signal, level reference and held holes alone | bit-identical | no function that differs is used |
| stage-1 candidate values (same list) | ≤ 1e-12 × (1 + κ) (measured 3e-13) | κ = mean square / variance of the 16 kHz frame: the Python's raw-sum Pearson formula `vA = sAA - sA*sA/W` amplifies its input's last bits by about κ (section 5.4) |
| stage-1 candidate lists (an intermediate, not a decision) | every flip classified as a tie of the oracle's own values | section 5.2 |
| fractional marks (Python track) | ≤ 1e-6 samples (measured 2.9e-11; 4.7e-10 on the 5-minute take), and bit-identical with numba's `exp2` | section 5.5 |

**Results per group, tracker.** Voicing, Viterbi path, `use_long`, above-range frames and voiced spans agree on 100 %
in every group; the periodicity is bit-identical.

| Group | Items, audio | Frames | Stage-1 lists that differ | f0_cents, jointly voiced | Partials asked: above / kept | Reference lowered / frames held |
|---|---|---|---|---|---|---|
| synthetic | 166, 252 s | 101,146 | 401 | 76,580 of 76,590 identical, max 2.2e-6 c | 8 / 884 | 0 / 6 |
| review | 22, 40 s | 15,862 | 143 | all 9,641 identical | 815 / 0 | 0 / 0 |
| config | 104, 218 s | 87,464 | 666 | all 52,026 identical | 0 / 1 | 0 / 0 |
| rules | 167, 269 s | 107,719 | 0 | all 62,432 identical | 17,247 / 6,162 | 23 / 191 |
| edge | 30, 22 s | 8,829 | 49 | 4,445 of 4,447 identical, max 2.0e-6 c | 0 / 0 | 0 / 12 |
| vocadito | 10, 222 s | 88,668 | 0 | all 60,740 identical | 108 / 235 | 0 / 16 |
| arctic | 8, 25 s | 10,156 | 0 | all 5,403 identical | 2 / 3 | 0 / 0 |
| csd | 4, 120 s | 48,004 | 0 | all 29,170 identical | 45 / 9 | 0 / 0 |
| harm | 13, 98 s | 39,104 | 0 | all 30,102 identical | 0 / 0 | 0 / 25 |

The rules alone: 6,000 of 6,000 references identical (287 lowered), 6,000 of 6,000 voicings identical (1,061 with a hole
held).

**The test notices a wrong rule** (one constant or one comparison changed in a build of its own, everything else equal):
`ref_over_db`, `ref_fall_db`, `ref_held_s`, `above_part_db`, `hold_step_cents` and the factor 3.0 of the breath noise
(changed to 2.99) each fail 2 to 8 rows of the group `rules`. `hold_pl_min` shows only in the row of the defaults there;
its limit is covered by the rules alone, where each of 10 changed comparisons and counts fails exactly the row of its
rule. The unchanged build passes.

**Results per group, tracker.** Voicing, Viterbi path, `use_long`, above-range frames and voiced spans agree on 100 %
in every group; the periodicity is bit-identical.

| Group | Items, audio | Frames | Stage-1 lists that differ | f0_cents, jointly voiced | Partials asked: above / kept | Reference lowered / frames held |
|---|---|---|---|---|---|---|
| synthetic | 166, 252 s | 101,146 | 401 | 76,580 of 76,590 identical, max 2.2e-6 c | 8 / 884 | 0 / 6 |
| review | 22, 40 s | 15,862 | 143 | all 9,641 identical | 815 / 0 | 0 / 0 |
| config | 104, 218 s | 87,464 | 666 | all 52,026 identical | 0 / 1 | 0 / 0 |
| rules | 167, 269 s | 107,719 | 0 | all 62,432 identical | 17,247 / 6,162 | 23 / 191 |
| edge | 30, 22 s | 8,829 | 49 | 4,445 of 4,447 identical, max 2.0e-6 c | 0 / 0 | 0 / 12 |
| vocadito | 10, 222 s | 88,668 | 0 | all 60,740 identical | 108 / 235 | 0 / 16 |
| arctic | 8, 25 s | 10,156 | 0 | all 5,403 identical | 2 / 3 | 0 / 0 |
| csd | 4, 120 s | 48,004 | 0 | all 29,170 identical | 45 / 9 | 0 / 0 |
| harm | 13, 98 s | 39,104 | 0 | all 30,102 identical | 0 / 0 | 0 / 25 |

The rules alone: 6,000 of 6,000 references identical (287 lowered), 6,000 of 6,000 voicings identical (1,061 with a hole
held).

**The test notices a wrong rule** (one constant or one comparison changed in a build of its own, everything else equal):
`ref_over_db`, `ref_fall_db`, `ref_held_s`, `above_part_db`, `hold_step_cents` and the factor 3.0 of the breath noise
(changed to 2.99) each fail 2 to 8 rows of the group `rules`. `hold_pl_min` shows only in the row of the defaults there;
its limit is covered by the rules alone, where each of 10 changed comparisons and counts fails exactly the row of its
rule. The unchanged build passes.

## 5. Every difference and its cause

### 5.1 The 16 kHz signal (the only input that is not bit for bit the oracle's)

`common.resample` is scipy's `resample_poly`, whose Kaiser window uses `scipy.special.i0`. The scipy wheel's `exp`
differs from the MSVC runtime's in the last bit (`docs/port.md` section 7), so the 16 kHz signal differs by up to
3.3e-16 × max|y| here (2,061 of 19,200 samples on the probe voice).

The script proves for every item that this is the whole cause. It swaps the 16 kHz signal in both directions:

- the C++ run on the oracle's signal (input `y16`) must be bit-identical to the oracle in every compared array;
- the oracle run on the C++'s signal (`common.resample` swapped in memory for the duration of one call; nothing is
  written) must be bit-identical to the C++.

Both held for every item that was not already bit-identical. The 8 ARCTIC items are 16 kHz files, so they need no
resampling and are bit-identical throughout.

### 5.2 Stage-1 candidate-list flips (1,259 of 506,952 frames, never chosen)

The last-bit noise of 5.1 flips stage-1 tests whose inputs are exact ties in the oracle's own data. Each flip is
classified from the oracle's NCCF row (the `probe_r` of the C++ run on the oracle's signal, whose stage-1 outputs are
bit-identical to the oracle's), with the Python's margin to the test that flipped: at most 1.1e-15 for all of them.

| Kind | Frames | What happens |
|---|---|---|
| argmax | 560 | equal maxima in the ±3 % window of an octave alternative; a perfectly periodic signal's NCCF is symmetric about T/2, so the window around T/2 has equal values at both edges |
| subharm resid | 498 | the residual condition of `_subharm`, `1 - best` against `resid * (1 - rp)` |
| subharm | 140 | `_subharm`'s `best > 0.0` on an NCCF value that is 0 up to rounding |
| harm resid | 45 | the same condition in `_harm` |
| edge | 16 | a window edge `ceil (target · 1.03)` exactly on an integer (target = 16000 / 80 · 0.5 = 100: 103.0) |
| peak, dedupe, range, harm gain, harm min, harm edge, unclassified | 0 | |

These candidates are weak alternatives with near-zero or negative strength. The Viterbi path never takes them: path
cells agree on all 506,952 frames. The flips occur only on synthetic signals (exact periodicity makes the ties). On
the 147,000 frames of vocadito, ARCTIC and CSD there are none.

### 5.3 Rounding ties in the oracle (the only f0 differences, at most 2.2e-6 cents)

Twelve jointly voiced frames of the whole set have an f0 that is not bit-identical: 10 of 76,590 synthetic frames and
2 edge frames. In each of them, the path value from 5.1 differs in its last bit, and that flips a rounding whose
argument the oracle computes as an exact half-integer. The script checks this for every such frame (the row "f0_cents,
jointly voiced": "nonzero N, at a rounding tie N").

- **Window length (10 frames).** On a 100 Hz voice at 44.1 kHz, `max (1.5 · sr / f, ...)` is 1.5 · 441 = 661.5, so
  `floor (661.5 + 0.5)` decides between 662 and 661. The refined period moves by up to 5.7e-7 samples (2.2e-6 cents).
- **Window start (2 frames: the same frame of the 200 Hz voice at 44.1 kHz, with `sr` given as 44100 and as
  44100.4).** On a 200 Hz voice at 44.1 kHz, the path value is 200.0 in Python and
  200.00000000000003 in C++. So `Lc = sr / f` is 220.5 against 220.49999999999997, and `int(np.floor(Lc + 0.5))` in
  `_refine` gives 221 against 220. The correlation window starts one sample apart, and the period moves by 2.5e-7
  samples (2.0e-6 cents).

On the real recordings, all 95,313 jointly voiced frames are bit-identical.

### 5.4 Conditioning of the raw-sum Pearson formula (DC offsets)

With a DC offset, a quiet frame's variance is the small difference of two large sums. On "voice + DC 0.3", a frame
51 dB below the loudest has κ ≈ 2e5, and the stage-1 values differ by up to 3.2e-9 (normalised by κ: 1.3e-13).
Nothing downstream changes: path, voicing and f0 are equal.

### 5.5 Marks: numba's `2.0 ** x`

`_period_at` computes `440 · 2 ^ ((c − 6900) / 1200)` for every sample of the running phase. numba's value is the OS
`exp2`, while the C++ uses this build's `pow`, and the two differ by 1 ulp for about 0.05 % of arguments. The phase
sums carry that into the phase-lock targets. As a result, some marks differ in their last bits:

| Where | Marks that differ | Largest difference (samples) |
|---|---|---|
| synthetic | 16 of 81,079 | 1.5e-11 |
| config | 21 of 21,483 | 1.1e-11 |
| review, edge | 1 of 7,057, 2 of 2,894 | 3.6e-12 |
| rules | 19 of 45,485 | 2.9e-11 |
| harm | 6 of 12,375 | 2.9e-11 |
| vocadito, ARCTIC, CSD | none of 65,354 | |
| the 5-minute take | | 4.7e-10 |

With `--os-exp2`, which passes ucrtbase's `exp2`, the marks of every such item, and all 48,223 marks of the 5-minute
take, are bit-identical.

## 6. Speed and threads

5-minute 48 kHz take (vocadito resampled and concatenated, as `test_f0.eval_speed` builds it), 69.8 % voiced, 48,223
marks, on a Core Ultra 5 245KF with 14 threads. Other programs were running, so single times vary by some percent.

| Tracker, ms | 1 thread | 2 threads | 14 threads | peak memory of the tool |
|---|---|---|---|---|
| C++ | 9,240 | 4,868 | 1,381 | 728 MB |
| C++, version before | 9,445 | 4,944 | 1,480 | 727 MB |
| Python (numba) | 16,091 | not measured | not measured | |

C++ stage times in ms (the three new rules are part of "voicing"):

| | prepare | resample | stage 1 | Viterbi | FIR | stage 2 | gap chains | chirp | voicing |
|---|---|---|---|---|---|---|---|---|---|
| 1 thread | 125 | 72 | 2,099 | 72 | 213 | 5,812 | 497 | 261 | 67 |
| 14 threads | 190 | 80 | 233 | 74 | 50 | 604 | 49 | 22 | 60 |

The partials cost most where a voice stays above the range: on 5 minutes of a 1200 Hz voice 119,700 frames ask for them,
"voicing" takes 548 / 284 / 106 ms on 1 / 2 / 14 threads and the whole track 8,823 / 4,738 / 1,433 ms.

| Marks, ms (best / median of 5) | 1 thread | 14 threads |
|---|---|---|
| C++ | 2,470 / 2,476 | 457 / 491 |
| C++, version before | 2,415 / 2,458 | 438 / 462 |
| Python (numba), best of 3 | 4,335 | |

15 stretches of that take's track are bridged; the work grows with the number of jumps, not with the take.

- **What runs in parallel.** Stage 1, stage 2, the chirp pass, the partials and the FIR are split by frame or by output.
  Marks are split by voiced span: each span is computed alone in the Python's order, then all marks are sorted.
- **Gap chains.** In the Python they are sequential. The C++ splits each direction where its state is fully
  determined: after two consecutive trusted frames the state is (T of the last, T of the one before, 0), whatever
  came earlier. Segments started from that state give the Python's result exactly.
- **Thread count does not matter.** 1, 3 and 14 threads give bit-identical tracks, gap chains and marks (checked on
  60 s).
- **How many threads.** `RunOptions::numThreads` defaults to 1: the call runs on the calling thread and starts none,
  so a job on the plug-in's shared pool of 2 to 4 threads (DESIGN.md section 8) does not oversubscribe it. The engine
  decides how many threads a job may use and passes that number; the tools pass 0 (all hardware threads). Each
  parallel stage starts its threads when it begins and joins them when it ends (about seven stages per track, tens of
  microseconds each to start).
- **Floating-point mode.** The plug-in runs each job under `juce::ScopedNoDenormals` (flush-to-zero and
  denormals-are-zero), but a new `std::thread` starts with the default mode. A job with several
  threads would compute the caller's chunks with FTZ and the others without, and since chunks are claimed
  dynamically, scheduling would decide which frames get which mode. `parallelFor` therefore copies the caller's MXCSR
  control bits (rounding, exception masks, FTZ, DAZ) into every thread it starts. The parity check shows it on a
  take with subnormal frame sums: FTZ itself changes 569 `frame_rms` / `level_db` values (1e-161 against 0); with
  `--ftz`, 1, 2, 7 and all threads are bit-identical. With the copy disabled (a temporary build), 2, 4, 8 and 14
  threads differed from 1 thread in exactly those arrays. Marks did not change with FTZ on that take. On AArch64
  `captureFpControl` / `applyFpControl` copy FPCR instead (FZ, rounding), and the SSE2 lag sums and the partials use
  `core/dsp/Simd2.h`, a scalar stand-in with the same names and the same lane-wise arithmetic (no contraction:
  `FloatingPoint.h`, and `-ffp-contract=off` for GCC / Clang in CMakeLists.txt); neither has been built or run on
  an arm64 machine yet (docs/engine.md 10).
- **Cancellation.** `RunOptions::cancel` is polled before every chunk of a parallel stage (a chunk is 0.05 to 0.7 ms
  of work), every 1,024 frames of the Viterbi pass, every 256 positions of a gap-chain segment, every 16 marks, and
  between the whole-take steps. A cancelled call returns `cancelled` with an empty result. Measured with
  `--cancel-after-ms` (12 points per run):

  | 5-minute take | run | latency, median | latency, max |
  |---|---|---|---|
  | track, 1 thread | 9.1 s | 13 ms | 43 ms |
  | track, 14 threads | 1.5 s | 14 ms | 56 ms |
  | track, the 1200 Hz voice, during "voicing" | 1.4 to 8.8 s | 14 ms | 48 ms |
  | marks, 1 thread | 2.5 s | 13 ms | 47 ms |
  | marks, 14 threads | 0.46 s | 20 ms | 49 ms |

  The latency includes freeing the take's buffers (several arrays of 115 MB). The worst cases fall in the whole-take
  steps that are not split: the preparation (mono mix with the non-finite check, then the peak normalisation, with a
  poll between them: 125 to 190 ms together) and the 16 kHz resampling (`dsp::resample`, 72 to 80 ms), per 5 minutes
  of audio. They scale with the take, so a 30-minute take can take about 0.4 s to respond while in one of them.
  Splitting the mono mix and the resampler is up to the infrastructure (`dsp::monoMix`, `dsp::resample`; the
  resampler's polyphase filter would need overlapping blocks to stay bit-identical).

## 7. Findings in the Python (reported; ported as they are)

1. **The track depends on rounding ties of its own hypotheses** (5.3). Two roundings in `_stage2` / `_refine` are
   exact ties for common combinations of F0 and rate:
   - the window length `floor (1.5 · sr / f + 0.5)` whenever 1.5 · sr / f is a half-integer (100 Hz at 44.1 kHz);
   - the window start `floor (sr / f + 0.5)` whenever the period is a half-integer (200 Hz at 44.1 kHz).

   The last bit of the path value then decides the window. The effect is tiny (≤ 2.2e-6 cents), but it makes the
   oracle itself sensitive to its input's last bit.
2. **Octave alternatives are not required to be maxima** (5.2). `_stage1` takes the window's first maximum
   `r[j] > r[jb]` even when that is a window edge on a monotone slope or one of two equal edges. Such candidates enter
   the list with negative strength (for example −0.31, −0.92). They are never chosen, but they make the candidate
   list sensitive to ties. Requiring an interior maximum, or r > 0, would remove that; this is a design choice for
   the Python's owner.
3. **The raw-sum Pearson formula is ill-conditioned with DC offsets** (5.4). The oracle's own stage-1 values in
   DC-dominated quiet frames are accurate to only about κ · 1e-16. A shifted or two-pass variance would fix this.
   No decision changed on the parity set.
4. **Possible out-of-bounds reads in marks.py (not observed).**
   - `_span_marks` calls `_phase_target` before checking `nxt > s1`. Up to six Newton steps of ±T/2 can take `t`
     about 1.24 T + 3 T past `s1`, and `_fund_phase` then reads `phi[n − base]` for `n ≤ t + T`.
   - The phase arrays end `3 · max_T + 8` samples past `s1`, and the padded signal `4 · max_T + 64` samples past it.
     For a period near `max_T` the worst case reaches about 2.2 T past the phase arrays.
   - numba does not bound-check, so such a read would return garbage. The C++ continues the phase arrays (section 2)
     and clamps.
   - On the parity set the C++ marks equal the Python's (bit for bit with `--os-exp2`), so the guard never changed
     a result there.
5. Already reported by the infrastructure agent and ported as it is: the anchor-score centre `int(round(k *
   hop_smp))` rounds ties to even, while f0.py's frame centres round them up (`docs/port.md` section 7).
6. **A track whose voiced frames run past the audio makes `marks.pitch_marks_frac` read outside its arrays
   (observed).** The score loop slices `xp[c - T//2 : c + T//2 + 1]`; past the padded signal the slice is empty, its
   mean is NaN, and `np.argmax` returns the first NaN, so the anchor frame lies past the audio. `_neg_extremum` then
   reads `xp[lo:hi]` outside the array (numba does not bound-check). Recomputed with numpy for the track of a 2 s
   take (parity log, section "invalid arguments"): on 1.0 s of its audio the anchor is frame 442 (1.105 s) and the
   read is `xp[57794:58015]` of 57,728; on 0.2 s, frame 122 and `xp[19394:19615]` of 19,328. What follows depends on
   the memory there. On 0.2 s of audio the same call returned 32 marks in a separate process, and in the review's
   run, but in another run of the review's script (in one process) it had not returned after 150 s and was killed.
   An earlier run of that script, with buffered output so the call is not known, ran for 10 minutes and grew to
   1 GB before it was stopped. A likely mechanism, not traced: a NaN mark position fails both `nxt > s1` and
   `nxt <= m`, so the loop never ends and the mark buffer keeps growing. On 1,000 samples the call raises
   ValueError (a negative mark-buffer size). The C++ refuses such a track (section 1). The oracle could check the
   same condition, or clip the spans to the audio; that is for its owner to decide.
7. **The oracle does not check its scalar arguments.** It raises for most bad values only by accident (a
   ZeroDivisionError, a numpy or numba error deep inside), returns without an error where there is nothing to do,
   and returns a degenerate all-unvoiced track for `fmax` = inf. `hop_s` = 1e300 raises a numba TypingError. Every
   case and the oracle's outcome is in the parity log; the table in section 1 summarises them.
8. **Limits of `_level_reference`.** (a) A bump that rings slowly is not taken for a falling level: at a decay constant
   of 0.3 s the level falls by 29 dB/s, less than 3 dB in 50 ms. Measured on one synthetic take (90 Hz bump, 60 dB above
   the voice; Python and C++ agree): the reference stays at the bump, and 613 of about 1,000 voiced frames remain. (b) A
   take shorter than `ref_fall_s` but not shorter than `ref_held_s` raises a ValueError (broadcast) in the Python; this
   needs a config with `ref_fall_s` > `ref_held_s`, never the defaults. The C++ computes it.

## 8. Notes

- Statuses map to `nazori::Status` as follows: `invalidArgument` and `badLayout` to `invalidArgument`, `cancelled` to
  `cancelled`, `outOfMemory` to `outOfMemory`. Check `checkMarksArgs` before reusing an archived track: a track that no
  longer fits its source is refused, and the take must be analysed again.
- The plug-in runs jobs with flush-to-zero, so values below 2.2e-308 can differ there from the parity tools, which
  run without it (`docs/port.md` section 2). With `--ftz` the tools reproduce the plug-in's mode.
- `F0Debug` costs memory only when passed (about 30 arrays of nF values; `keepSignals` adds the two signals).

## 9. The marks' period check, the analysis fold and the jumps of the track

### 9.1 The rules

| oracle_2b | C++ |
|---|---|
| `MarkConfig.period_check` (True), `pc_ks` (3, 4), `pc_r_min` 0.85, `pc_r1_max` 0.98, `pc_ratio` 0.25, `pc_min_run` 10, `pc_min_run_s` 0.020, `pc_ext_min_share` 0.5, `pc_plateau_cents` 100: per span, runs of marks that follow 1/k of the waveform's period re-marked on the F0 plateau lowered by `1200 log2 k` cents, kept only if the new marks number 1/k of the old (+-25 %) and no run is flagged any more | `MarkConfig::periodCheck`, `pcKs`, `pcRMin`, `pcR1Max`, `pcRatio`, `pcMinRun`, `pcMinRunS`, `pcExtMinShare`, `pcPlateauCents`; `markSpan` (= `_mark_span`), `nccPeak` (= `_ncc_peak`), `periodFlags`, `flagRuns`, `periodRuns`, `periodFixSpan` in `Marks.cpp`; the check runs on a span with at least `pcMinRun + 4` marks, as the Python's |
| `info['period_fixes']` = [(t0_s, t1_s, k)] | `MarksInfo::periodFixes` (`PeriodFix { t0, t1, k }`), the optional last argument of `pitchMarksFrac` / `pitchMarks`; fixes in span order, as the Python's loop appends them (spans run in parallel, each span's fixes are kept with it) |
| `fold_period_fixes (track, fixes)`: frames `round (t0 / hop) .. round (t1 / hop)` (half up), voiced ones lowered by `1200 log2 k` | `foldPeriodFixes (F0Track&, fixes)` (`centsOfMultiple`: k = 2, 4 exact, k = 3 the constant above times 1200) |
| `analysis.analyse`: F0, marks with `info`, the fold, then the features from the folded track (item 9) | `core/engine/EngineReal.cpp` `analyseImpl` (the early batch), same order; `NazoriDump analysis` (`tools/dump_analysis.cpp`) runs that composition for the parity check |

`NazoriDump marks` reads `mk_pc_ks` (int64) and writes `pc_checked`, `pc_runs`, `pc_stretches`, `pc_kept` (the
`MarksDebug` counters) and `period_fixes` ((n, 3): t0, t1, k). `NazoriDump analysis <in.nzd> <out.nzd> [--threads N]
[--os-exp2]` takes `x`, `sr` and optionally the track to use instead of `f0.track` (`f0_cents`, `voicing_prob`,
`periodicity`, `hop_s`) and writes the folded track, `period_fixes`, the marks and the features.

### 9.2 Parity

- **Period fixes** compared on every item (row "period fixes"): the lists (t0, t1, k) must be identical.
- **The analysis fold** (`check_fold`, item 9; the oracle's `test_pipeline.py::test_analysis_folds_mark_period_fixes`):
  the short synthetic pair's target with its own track and with that track moved to the 3rd / 4th harmonic, through
  `analysis.analyse` (with `f0.track` replaced, as the test does) and `NazoriDump analysis --os-exp2`. Result: fixes
  identical (0 / 9 / 8), folded F0, marks and classes identical, 97.0 / 97.1 % of the voiced frames back on the true
  track (the test asks > 90 %), features within 3.1e-15 (envelope), 6.5e-14 (onset), 2.5e-14 (energy).
- **Jumps of the track** (`check_jumps`, the marks alone on 930 tracks). Voices of 110 to 620 Hz, one of which does jump
  (160 / 320 / 214 Hz), with stretches of their track moved by an octave, a fifth or a twelfth: 1 to 60 frames in the
  middle (24 are `jump_seg_s`), at both ends of the span and next to each other, one side for good, random mixtures (also
  with other values of the three limits and without the phase pull); steps of 400 cents, one rounding above and next to
  `JUMP_RATIO`; spans of one to three frames; silence under the track; a voice whose every other pulse fades, with
  stretches an octave down all along it, so that the correlations pass the limits. Marks and anchors are bit-identical on
  all of them. Limits a little off (`jump_spike` 2 / 4, `jump_seg_s` 57.4 / 62.6 ms, `jump_margin` 0.13 / 0.17) change the
  marks of 24 / 22, 32 / 16 and 2 / 6 tracks.
- **Marks per group** (2026-12-24, marks on the Python track; every group is identical with the OS `exp2`):

  | Group | Marks | Period fixes |
  |---|---|---|
  | synthetic (166 items) | 81,063 of 81,079 identical, max 1.5e-11 smp | 0 = 0 |
  | review (22) | 7,056 of 7,057, max 3.6e-12 smp | 0 = 0 |
  | config (104) | 21,462 of 21,483, max 1.1e-11 smp | 0 = 0 |
  | rules (167) | 45,466 of 45,485, max 2.9e-11 smp | 0 = 0 |
  | edge (30) | 2,892 of 2,894, max 3.6e-12 smp | 0 = 0 |
  | vocadito (10), ARCTIC (8), CSD (4) | all identical | 0 = 0 |
  | harm (13) | 12,369 of 12,375, max 2.9e-11 smp | Python 6 = C++ 6 |

The engine's own times (analysis and alignment of the 5-minute T0 take, one thread) are in `docs/port_align.md` 6.
