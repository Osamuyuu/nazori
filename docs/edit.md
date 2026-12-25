# The note editor core (core/edit) and the planner's automatic layers

The C++ port of `nazori/edit.py`: note segmentation, ghost notes, the edit data model with its canonical encoding, hash,
JSON form and archive blob, binding with orphans, the strength fields and held spans, the timing composition with free
room and attack range, the pitch composition, the gain and formant curves, the final edges, `apply_edits`, the editor's
commands, scales and key suggestion, and the reference-free plan. The rules are in the module docstring of edit.py and
in `../../DESIGN_edit.md` sections 5-8; the infrastructure (numpy semantics, array dumps, NazoriDump) is in `port.md`.

Version ported: the merged and reviewed quality version of 2026-12-24, frozen in
`ref_r4` (edit.py `01517656ed49`, plan.py `3fadf3d9e2e5`; the first 12 digits of the
SHA-1). numpy 1.26.4, CPython 3.11.9.

What differs from the version before (edit.py `122851c1f38d`, oracle_2c):

| rule | Python -> C++ (`detail::` or file-local unless named in section 1) |
|---|---|
| edits are kept in source time: an input time that is on the pitch track's grid but for rounding is put on it when it is shifted (every second frame lies half way between two points of the time map, where the last bit would choose the point) | `_on_f0_grid`, `TakeEdits.shifted` -> `onF0Grid`, `TakeEdits::shifted` |
| an edited note stays whole, also one that ends with the event's last frame, up to a hop after the last point of the map: the spans of the note edits go into the segmentation; the user's splits and merges act on the finished notes and change nothing else; a run with more than 128 positions looks back over 64 | `kept_spans`, `_whole_spans`, `_keep_spans`, `_merge_at`, `_split_at` -> `keptSpans`, `wholeSpans`, `keepSpans`, `mergeAt`, `splitAt` |
| a protected area and a note with its own timing strength keep their place exactly (held spans); they give way only to a pin that needs it | `held_spans`, `automatic_map (.., held)`, `_room_between`, `_cut_to_held`, `_held_anchors`, `_not_held` -> `heldSpans`, `automaticMap (.., held)`, `roomBetween`, `cutToHeld`, `PinComposer::heldAnchors`, `notHeld` |
| pins: a moved note is placed as a whole, the pin nearest to its automatic place first (in whole microseconds, so that equal moves are equal; then the earlier one); two notes that touch share one separation; a stretched part keeps its proportions; the far side of a released neighbour stays where the map without a release has it; what the event's border leaves of a note plays as that part of the whole note did | `_compose_pins`, `_end_pins`, `_stretch` -> `PinComposer`, `endPins`, `stretch` |
| the attack speed is a second stage inside its note (before: an anchor of the map) | `_attack_of`, `_play_attacks` -> `attackOf`, `playAttacks` |
| free room and attack range are read off the composition (before: a search by trial compositions), with the room of one end alone | `note_free_room`, `attack_range` -> `noteFreeRoom`, `attackRange` |
| the automatic shift is the planner's own function, point by point | `plan.compose_shift` -> `planner::composeShift` |
| one level per note: a strength that changes inside a note set by hand does not move its level; the levels are solved so that the published centre is the pin; a transition keeps its own progress where the step stands out from the vibrato; voice beside a note goes along with it | `_Decomposer`, `_transition`, `_reach_pins`, `_voice_beside_notes` -> `Decomposer`, `PitchComposer`, `voiceBesideNotes` |
| whether a transition speed changes anything | `speed_applies` -> `speedApplies` |
| split and merge keep what plays (pins, handles; with a centre or a drift amount the pitch centre, fitted to 1e-6 c); one command for several notes, on the plan that the user sees | `_settle_neighbours`, `_fit_attack`, `_fit_centres`, `edit_notes_command` -> `settleNeighbours`, `fitAttack`, `fitCentres`, `editNotesCommand` |
| what could not be met is reported with its amount | `EditReport.limits` -> `EditReport::limits` (`EditLimit`) |

Gone with the old rules: the layer `S`, `kappaFitMax`, the forced gaps and candidates of the segmentation, the attack
anchors, the engine's search for the room of one end, and the functions left without a caller (`composeTiming`,
`composePitch`, `hannPerRunFast2`).

## 1. Files

| file | what |
|---|---|
| `core/edit/EditTypes.h` | the data model: `Note`, `NoteList`, `GhostNote`, `NoteProp`, `NoteEdit`, `BoundaryEdit`, `ProtectedArea`, `TakeEdits`, `EditLimit`, `EditReport`, `AutomaticLayers` |
| `core/edit/EditCodec.{h,cpp}` | XXH64; the TakeEdits operations; `checkEdits`; JSON (`toJson`: json.dumps (indent=1) character for character, `fromJson`); the archive blob "NZED" (`encodeBlob`, `decodeBlob`, `blobFormat`, `blobChecksum`) |
| `core/edit/Notes.{h,cpp}` | `SegConfig`, `SegInput`, `keptSpans`, `segmentNotes`, `ghostNotes`, `gridSize`, `spanGrid`, `centreWeights`, `spanCentre`, `foldedCentsAt`, `hannPerRunFast`, `frameOfGridPoint` |
| `core/edit/Compose.h` | the API of the composition and the commands (section 7) |
| `core/edit/Compose.cpp` | `bindEdits`, `asSung`, `strengthFields`, `heldSpans`, `automaticMap`, `automaticShift`, `gainCurve`, `gainDb`, `applyGain`, `formantCurve`, `planIsIdentity`, `finalEdges`, `applyEdits`, `prepareWorkspace`, `referenceFreePlan` |
| `core/edit/ComposeTiming.cpp` | the pins (`PinComposer`), the attack speeds, `noteFreeRoom`, `attackRange` |
| `core/edit/ComposePitch.cpp` | the decomposition of the notes, transitions, levels, `speedApplies`, `startPercents` |
| `core/edit/Commands.cpp` | `noteAt`, `splitCommand`, `mergeCommand`, `resetNote`, `editNotesCommand`, `editNoteCommand`, `transitionCommand`, `timeHandleCommand`, `ghostAt`, `correctPitchCommand` |
| `core/edit/Scales.{h,cpp}` | the scale table, `scaleMask`, `scaleSnap`, `snapCentre`, the key profiles, `estimateTuning`, `pitchClassProfile`, `suggestKey`, `segmentContour`, `noteStability`, `ghostKey` |
| `core/edit/ComposeInternal.h` | internal (`nazori::edit::detail`): what the .cpp files and `core/engine/EngineEdits.cpp` share |
| `core/engine/EngineEdits.cpp` | the engine's side: the seam `applyEdits`, `segmentNotes`, `describeNotes`, `noteFreeRoom`, `attackRange`, `correctPitch`, `addTimeHandle`, `suggestKey` |
| `tools/dump_edit.cpp` | NazoriDump commands `edit_segment`, `edit_ghosts`, `edit_layers`, `edit_compose`, `edit_engine`, `edit_profile`, `edit_command`, `edit_noref`, `edit_keys`, `edit_codec` (contract in the file's head) |
| `tools/parity/check_edit.py` | the parity and speed test (sections 4, 5) |

Rules of the port (`port.md` 2): float64, the Python's operation order, no FMA, numpy semantics; no exception but
`std::bad_alloc` leaves the module (the parsers catch it); no global or static mutable state, no threads. A
`ComposeWorkspace` belongs to one thread; `AutomaticLayers` and notes are read only.

## 2. Python -> C++

Every function names its Python twin in the comment above it; the names are the Python's in camelCase. What agrees how:

| part | agreement |
|---|---|
| encoding, hash, JSON text, blob; kept spans, runs, candidates, contour, every note field but the centre; binding, fields, held spans, u^A, shift^A; the map with its anchors, releases, clamped pins, attacks and limits; free room, attack range; edges; zones; scales and keys | bit for bit |
| centres, `shift_cents`, what a limit misses in cents | 1e-8 c (np.convolve, section 3 item 1) |
| gain | 2 ulp (`10 ** x`: the static UCRT's pow against the OS's); formant, gain in dB: rounding |
| `start_percents`, `note_stability` | 1e-7 %, 1e-9 (both on the smoother) |
| commands | the same JSON text, or the same entries with centres within 1e-8 c and percents within 1e-9 of the value |

Reductions follow port.md: `np.median` = `npMedian` (copy) / `npMedianInPlace`, `np.sum` / `np.mean` = `npSum` /
`npMean` (pairwise, over the selected elements where the Python sums a boolean selection), `np.cumsum` a running sum,
Python's `sum ()` sequential from 0, `np.interp` = `npInterp`, `floor (x + 0.5)` for every index rounding; Python's
`min` / `max` of two floats as `pyMin` / `pyMax` (the first argument unless the second compares smaller / larger),
numpy's `minimum` / `maximum` / `clip` NaN-propagating; stable sorts where Python sorts.

Where the C++ answers and the Python does not, or otherwise:

- `applyEdits` refuses an edit set with a value that is not finite (`checkEdits`); the Python ignores or composes it.
- A take without a feature frame, or of a single grid point: the Python's composition or room raises IndexError /
  KeyError; the C++ returns (no body of the note, no room).
- `editNotesCommand` leaves a note index outside the list out; a negative one is the n-th from the end in the Python.
- `speedApplies` asks whether a difference of two moves is exactly 0, as the Python does. Where that difference is only
  rounding (1e-12 c) the two can say yes and no: 2 of 5,560 answers over many sets. The curve does not change by
  either answer (section 8 item 1).

## 3. Where the C++ computes differently (same values)

1. **The per-note Hann smoother** (`plan.hann_per_run` inside `span_centre` and `_decompose`): numpy convolves with
   OpenBLAS `ddot` (O(L n) per note, n = 451), not reproducible bit for bit anyway (port_plan.md 3). `hannPerRunFast`
   makes the same window sums in O(L): x' = x - x[a] (the run's first value), prefix sums of x', x' cos (phi m),
   x' sin (phi m) with Kahan compensation (phi = 2 pi / (n + 1)), the weight w (j) = 0.5 - 0.5 cos (phi (j + 1)) by the
   cosine addition theorem, the truncated weight sums from prefix sums of w, y = x[a] + num' / den.
2. **The published centre** of a note is a linear functional of the curve: one weight per grid point, made once per
   note (`RecordedNote::weight`), used for the centres of the automatic, the final and every trial curve.
3. **Only what is needed**: a note is decomposed when an edit or a transition asks for it, a level or a shape is made
   over its own grid points only. The commands that fit a centre (`fitCentres`) keep the decompositions of the notes
   concerned over their turns and make the curve only where it is compared.
4. **The workspace** (`ComposeWorkspace`): keeps the scratch arrays between calls; a strength field that is the knob
   everywhere is that value, not an array (`FieldRef`); gaps are filled and slopes clamped in place; with an
   `AutomaticPlanView`, u^A / shift^A are the automatic plan's own arrays where the fields are the knobs.
5. **The decomposition cache** (`ComposeWorkspace::decomp`): the recording's half of a note (voiced points, centre
   weights, slow part) by the grid points of the note and of the note as sung. An entry is used only when its
   fingerprint (XXH64 of the spans, the constants, the recording's cents and the energy there) matches. An entry in use
   is never replaced, a new one goes in when it is complete, and the cache is emptied when it holds more than one take.
   `prepareWorkspace` fills it for every note. 17 bytes per grid point.
6. **The timing composition's arrays** are made where they are read: the weights and the wanted slopes per segment, the
   running sums of the bounds only when something reads them and only from the first step on whose bounds changed (the
   sums are np.cumsum's, element by element).
7. **NaN tests**: `x != x` and `x - x == 0` instead of `std::isnan` / `std::isfinite`, which MSVC compiles to calls
   under /fp:precise. Exact under /fp:precise (the project's setting; /fp:fast would break them).
8. `TimingInfo::phaseMs` / `PitchInfo::phaseMs` are wall clocks for `edit_profile`; nothing reads them.

With and without a workspace, a plan view or a filled cache the results are the same bit for bit (every edit set of
check_edit.py is composed cold, twice with moved values and on the layers of another recording).

## 4. Parity (`tools/parity/check_edit.py`)

```
set NAZORI_ORACLE=...\ref_r4                (the folder with nazori/, harness/, tests/)
set NAZORI_EDIT_VECTORS=...\ref_r1_vectors  (harness/edit_eval.py vectors, vectors-p2, vectors-user)
set NAZORI_BUILD=...\plugin\build           set PYTHONDONTWRITEBYTECODE=1
python tools/parity/check_edit.py --old-dump <NazoriDump of the build before>        # everything, about 13 minutes
python tools/parity/check_edit.py --only compose --sets 50
```

Inputs: the analyses, octave spans and alignments of the T0 pairs (check_plan.py's cache), 25 s of CSD kr003 a -> b, the
same with quiet ends and the same trimmed through a note at both borders. The composition is compared on the same
layers and notes (the Python's); `sessions`, `events` and `uservectors` run whole sequences of commands, the C++ on its
own results. Result of 2026-12-24 (final build): **1,038 rows, 0 failed but for one speed row that is at its limit**
(section 5: over it in one of three runs); on the merged source (all ports together) 374 / 0 with part `layers`; on an
AddressSanitizer build 416 / 0 without a report.

| part | what | result |
|---|---|---|
| codec | 100 edit sets: bytes, hash, JSON, blob both ways; 292 truncations, 2,336 bit flips, 3,000 structural mutations | identical; every damaged blob refused or read, no crash |
| seg | 27 takes x 2 sides, with random splits, merges and kept spans, 208 sets of the user's part (14,038 notes) | every field bit for bit; centres 2.7e-12 c |
| segfuzz | 300 made-up analyses, long runs without a pause among them, with edits (778 cases, 26,905 notes) | bit for bit; centres 3.6e-12 c |
| compose | 550 random edit sets over 11 takes: every array, anchor, counter and report of the composition; free room, attack range, `speedApplies`, start percents | bit for bit; shift 7.1e-12 c, percents 9.1e-9 |
| made | 38 constructed melodies for what songs do not reach (slow glides, steps beyond the zone, notes of 1-3 grid points, a map that needs the repair, an attack of breath) with splits, merges and the macro | bit for bit; shift 2.2e-11 c |
| reftests | the reference's own tests (tests/test_edit.py, 82) run in Python, every kind of call that they make of the ported functions repeated in C++ (1,278 of 22,789 calls) | the tests pass; all calls hold |
| vectors, uservectors | the 91 stored edit sets; 16 stored sequences with 164 commands (kept spans, notes, edits after each) | bit for bit; shift 6.8e-12 c |
| sessions, commands | 9 random sequences with 147 commands of 17 kinds; every command on 30 sets, on notes that the border has cut, too | all hold; the JSON text is identical in 60 of 147, the rest differ in last digits |
| events | 18 events cut anywhere inside a note, their edits kept in source time between 90 commands; the same edits read back from another place in the source; 120 phrases with short edited notes close together; the tests of what may happen there (714 of their 2,743 calls; once all of them) | bit for bit; 137 pins met, 2 not and reported; read back they play the same (6e-14 s, 0 c) |
| noref, keys, ghosts | the reference-free plan and compositions on it; scale table, 876 + 4,000 snaps, 312 key suggestions | bit for bit; stability 1.4e-14 |
| engine | 88 sets through `applyEdits`, `describeNotes`, `noteFreeRoom`, `attackRange`, `correctPitch`, `addTimeHandle` against the Python's composition | published times, rooms and flags bit for bit; centres 2.7e-12 c |
| pins | 440 sets: harness `check_composition_p2` (monotone, inside the bounds, nothing changed outside, everything missed is reported) and every pin | onsets 799, ends 602, handles 148 met (worst 3.6e-15 s), centres 606 met (worst 3.6e-12 c); 276 not met, all of them reported |
| degenerate | 200 cases: no notes, one grid point, silence, NaN, extreme values, broken layers | equal, or the C++ returns where the Python raises (6) |
| oldedits | 30 blobs written by the build before | read, bound and written back byte for byte; 137 pins, 11 not met and reported |
| controls | 16 constants of the composition and 2 of the segmentation changed one by one; by hand, the rules for events and short notes taken out of the C++ one by one (9 builds) | every change noticed, but one that cannot act: a chain of one edge (`keepSpans`) does not come about |

The planner's side (part `layers`, 56 plans; section 6): out_time identical, g_full 2.8e-17 s, slow 1.8e-15 c, the rest
bit for bit. End to end (`check_engine.py --only edits,p2,e2e,e2e_p2`): the map, shift and audio of edited takes against
the Python pipeline within 3.9e-14 s, 2.3e-11 c and 3.9e-8 of the peak (float32 rounding included).

## 5. Speed and memory

T0 long_5min (310 s, 310,443 grid points, 427 notes), ms inside the tool, best of 5 rounds in which the two builds take
turns, on a machine busy with other work. "Warm" = workspace and result reused, the values moved on every call (the
drag); "both" = a move of 10 ms and + 50 c with vibrato 50 %. Budgets (DESIGN_edit 10.2): composition 10 ms,
segmentation 5 ms per minute.

| composition | before | this version | Python |
|---|---|---|---|
| both on 1 note, warm | 1.8 | 2.5 | 54 |
| both on 40 notes, warm | 2.8 | 4.0 | 97 |
| both on 427 notes, warm | 8.8 | 11.3 | 474 |
| the same, first call after `prepareWorkspace` (15 ms, in the background job) | 9.4 | 12.1 | |
| the same, without a workspace | 15.0 | 24.2 | |
| timing on 427 / pitch on 427, warm | 3.2 / 5.4 | 4.1 / 6.7 | 68 / 388 |
| speeds, formant and gain on 427, warm | 5.7 | 7.5 | 145 |

| question (mean of 20 notes, Python 12; worst) | edits on | before | this version | Python |
|---|---|---|---|---|
| free room | 1 / 40 / 427 | 17.8 / 22.0 / 29.9 (31.6) | 10.3 / 12.7 / 17.6 (19.0) | 140 / 149 / 192 (216) |
| attack range | 1 / 40 / 427 | 7.3 / 8.7 / 11.6 | 5.3 / 6.0 / 8.2 (8.7) | 32 / 37 / 59 |
| split | 40 / 427 | 0.2 / 2.3 | 0.1 / 1.2 (1.5) | < 0.5 / 65 (166) |
| merge | 40 / 427 | 0.01 / 0.07 | 1.1 (7.3) / 9.4 (9.9) | 14 (108) / 138 (144) |
| time handle | 427 | 0.07 | 0.08 | |
| pitch macro, whole take | 1 / 427 | 21.9 / 20.3 | 10.1 / 9.4 | |
| `describeNotes` (every note's numbers) | 427 | 29.7 | 16.4 | |

The composition with both kinds of edits on every note of the take is the one row at its budget: 9.4 to 11.3 ms from
run to run, so this row of part `speed` can fail on a busy machine. A merge costs more than before because it composes
what plays and pins it there.

Segmentation: 7.8 ms for the take = 1.5 ms per minute (before 8.3, Python 265). A melody without a pause grows with the
run's length, no longer with its square: 1 minute 60 ms (before 623, Python 301), 10 minutes 1.3 s.

Memory on the same take, before -> this version, in MiB: the prepared workspace with its result 24.8 -> 36.7 (124 bytes
per grid point; 24 more with strengths set by hand), kept for the one event that the note editor shows. What a call
takes beyond that at its peak: composition without a workspace 15 -> 30 (Python 44), free room 22 -> 19 (66), attack
range 17 -> 15 (31), merge 0.2 -> 15 (46).

## 6. Planner layers (`PlanOptions::layers`)

`buildPlan (..., options.layers = true)` fills `PlanResult::layers` (`std::shared_ptr<edit::AutomaticLayers>`) as
edit.automatic_layers takes them from build_plan (port_plan.md): `gFull`, `slow` and `fast` at unit strength, slopes,
rigid steps, step classes, the folded curves, the target's energy and classes (`TakeInput::energy`, required with the
option), params, config, gated, state, K, the unit-strength edge report. The plan is the same bit for bit with and
without them. `planner::composeShift (slow, fast, sigmaP, D, snapCents)` makes the shift from the two layers, in the
planner and here.

## 7. How the engine and the editor call it

- **Notes belong to edits**: `segmentNotes (in, octaveSpans, edits.boundaries, keptSpans (edits), ..)`, in the engine
  `segmentNotes (take, octaveSpans, edits, notes)`. Notes made for one edit set may be used for another only when the
  boundary edits and the (t0, t1) of the note edits are the same.
- **Commands take the plan that the user sees** (`finalOutTime`, `finalShift`, the layers), so that nothing that
  plays moves by itself: `splitCommand`, `mergeCommand`, `timeHandleCommand`, `editNotesCommand`. One user action = one
  `editNotesCommand` with the pins of all its notes: a call per note gives other results (the time handles of a note
  move with its ends, and two notes that touch share a separation).
- **An edit belongs to the whole note.** Where the event's border cuts the note, the numbers shown are those of what
  plays, and the commands convert what the user asks for the rest into the numbers of the whole note.
- **What the editor shows** comes from the composition that makes the curves (`describeNotes`): `centre` is the centre
  of the final curve without what the note's own drift and vibrato amounts add, so a pin shows as it was set.
- **The report** (`EditReport`): `clampedAnchors` = take times of pins that do not play where they were set, `limits` =
  what could not be met otherwise, with its amount. The end pin of a note whose touching neighbour has an onset pin is
  in the first list although nothing is wrong: the two are one point in time.
- **Between source time and take time** only `TakeEdits::shifted` converts, for a single boundary or area too (an edit
  set with that one item): a time shifted by hand is not put back on the pitch track's grid.
- One `ComposeWorkspace` and one `EditResult` per worker, kept between calls; `prepareWorkspace` in the job that builds
  the plan.

## 8. Open points

1. **A transition speed that changes nothing can be offered** (the Python, too): `speed_applies` compares the moves of
   the two notes (pin less automatic centre), the curve blends their solved levels. After a split of a note with a
   centre pin the two halves have one level (within 1e-6 c), but their moves differ, by rounding or, where a half
   slides to its other neighbour, by up to 104 c. In 66 of 84 such splits the speed counts as effective, no speed
   changes the curve by more than 3.2e-7 c, and the report does not say so. A remedy compares the solved levels; a
   threshold for the moves would miss 27 of the 66.
2. "Both on every note" has no margin against the 10 ms of the design.
3. The segmentation of one very long run is not cancelled by the engine (`segmentNotes` can poll a flag; the engine
   passes none).
4. **An edit made while the event's border cuts its note** keeps the span that the note had then (the Python, too). When
   the border is pulled out by 100 ms or more afterwards, the sung note is two notes and the correction ends at the old
   border, with a step as large as the edit. A remedy has to store that this end was the border: a new field and blob
   format.
