# The real engine (`core/engine`)

The engine behind `core/Engine.h`: the C++ ports of the Python reference, chained as `analysis.py` and `pipeline.py`
chain them. Between the plan and the render sits the seam for the note editor (`applyEdits`): it composes the user's
edits (`core/edit`), and `renderRegion` renders only the part of a take that an edit changed. The stub engine
(`core/EngineStub.cpp`) stays for the shell tests.

**Version** (2026-12-24, first 12 digits of the SHA-1): pipeline.py `a3e368913743`, analysis.py `f8f9aea15f9e`. The
other modules' versions are in `port_align.md` (common, features, align, timemap), `port_f0.md` (f0, marks),
`port_plan.md`, `port_render.md` and `edit.md`. The version before: pipeline.py `208ab4432882`, analysis.py
`390066f47122`. `engineVersion ()` is "real-0.9".

**Result** (`check_engine.py`, section 8): no failed row in any part, the merged engine against this version
(2026-12-24). On the engine's analyses of 32 takes and 23 events every decision of the alignment is the Python's. 96
corrections end to end have the Python's state, shares and numbers; every sample of 93 of them lies within 1e-9 of the
peak before the float32 conversion, and the 3 others differ at near-ties of the renderer: 9 ms of the 5-minute take by
at most 2.4e-4 of the peak, two takes in noise by at most 3.9e-8. Analysing and aligning 5 minutes takes 19.4 s with one
thread, the Python with numba and all cores 37.6 s.

## What differs from the version before

| | before | now |
|---|---|---|
| analysis of an event | the event alone | with 0.75 s of its recording on either side (`AnalyseOptions::context`, `Job::analyseContext`; `analysis.analyse_event`). The `Analysis` is the event's part and carries that of the whole stretch for `align ()` |
| where an event's take starts | on any sample | on a step of the analysis raster (`analysisRaster ()`), so that moving an event's edge leaves the correction alone (section 3.2) |
| content hash | of the take | also of the audio read beside it and the take's place in it: `contentHash (take, context)` |
| reference events (`ReferenceExtent`) | read by `plan ()` | also by `align ()`, and part of the alignment's key in the `EngineCache` |
| alignment of an event | once | alone and with the recording beside it; the one with more evidence for the event is returned |
| an edge of the event | sound could be moved out of it | `Job::holdHead / holdTail`: the sound starts or ends exactly there (`Plan::headHeldSeconds / tailHeldSeconds`) |
| take-level gate | 0.5 | 0.15; none since 1.1.0 (section 17) |
| archive of an analysis | format 1, analysis code 2 | format 2 (the take's place in the stretch), analysis code 3. An older blob is refused and the take analysed again |
| notes | belong to the boundary edits | belong to the boundary edits and the spans of the note edits: `segmentNotes (.., TakeEdits, ..)` |
| room of a note | | `RoomKind::held`: a protected area or a note with its own timing strength would give way |
| frozen references | bursts, level, widest frame | also the voiced intervals (`RenderRefs::voiced`, format 2) |
| `Alignment` | with its anchors | without (the aligner has none any more) |
| `correct ()` | copied the `Job` outside its guard: a failed allocation there ended the process | every allocation is inside it |
| a failed allocation while a restored analysis is completed | the take was analysed again without a word | `outOfMemory` |

## TODO: the points that other documents cite by number

1. **The reference extent**: done, section 3.2.
3. **Non-finite samples come out as 0**: done, section 3.1.
4. **Head and tail.** Sound does not leave an event at a held edge (section 3.2). At the other edges another corrected
   event of the track goes on with the same recording, and what is moved over the edge plays there, as far as the two
   maps agree (item 10). The shell reports head / tail = maxShift, its corrected render covers the event only. The lost
   seconds of the plan (`headLostSeconds / tailLostSeconds`) are shown on the row ("앞 0.12초 잘림", from 5 ms).
9. **Rate conversion at the event edges.** When the song plays at another rate than the source, the shell converts the
   corrected render (`convert ()` in DocumentController.cpp). The filter (64 zero crossings of the lower rate, about
   1.5 ms) reaches over the event's edges; the shell feeds it `CorrectedRender::edgePre / edgePost` (1,029 samples per
   side): the source beyond the event read through the plan's displacement at that edge. That is exact for the identity
   and a constant shift, and an approximation over those 1.5 ms where the render shifts the pitch or stretches at the
   very edge. If it is audible, let the render make the margin itself.
10. **Split events.** Every event is planned on its own. Where the two plans' displacements at a seam differ by d, up to
   |d| of audio plays twice or not at all there. The context in the analysis makes the two maps agree better than
   before; it does not tie them together. An answer would be one plan for events that continue each other.
11. **'target mid mix is silent'.** pipeline.correct (and `refineTakeState`, which mirrors it) reports it for any take of
   two or more channels with one non-zero sample and no sound frame: channels in opposite phase, but also stereo room
   tone or noise. The editor therefore says only "소리가 없음 (스테레오)" and the hint names both causes.

## 1. Files

| File | What it is |
|---|---|
| `core/Engine.h` | the API (section 2) |
| `core/engine/AnalysisData.h` | what an `Analysis` holds (`common.Analysis`, the fractional marks, the content hash, the analysis of the whole stretch); `kAnalysisVersion` |
| `core/engine/EngineReal.cpp` | `analyse`, `align`, `plan` (`planner::buildPlan`), `render` (the port, or a bit-exact copy for an identity plan), `makeCurves`, `correct`, `contentHash`, `realEngine ()` |
| `core/engine/EngineSupport.{h,cpp}` | `checkTake`, `analysisRaster`, the stretch that is analysed (`stretchOf`, `cutFromWide`), the content hash, the mid mix, `runWatched` (progress and cancellation around a module call), the flush-to-zero scope |
| `core/engine/AnalysisArchive.cpp` | `Analysis` accessors, `serialise` / `deserialise` (section 6) |
| `core/engine/EngineCache.cpp` | `EngineCache` (section 5) |
| `core/engine/RenderBridge.{h,cpp}` | the render port (`namespace nazori::render`) behind plain types: `Engine.h` declares a *function* `nazori::render`, and C++ does not let a namespace and a function of one name meet in one scope |
| `core/engine/EngineEdits.cpp` | `applyEdits` (the seam), `segmentNotes`, `describeNotes`, `noteFreeRoom`, `attackRange`, `correctPitch`, `addTimeHandle`, `suggestKey`, `EditWorkspace` (sections 15, 16) |
| `core/engine/EngineRegion.cpp` | `renderRegion` (section 15.5) |
| `core/engine/EngineInternal.h` | the helpers the engine files share (not part of the API) |
| `core/EngineStub.cpp` | the stub, `namespace nazori::stub` and `stubEngine ()` |
| `core/Archive.{h,cpp}`, `core/EngineCommon.cpp` | what the plug-in stores per audio modification; the types' methods, `RenderRefs`' archive form |
| `core/dsp/Simd2.h` | the SSE2 double-pair operations of F0's lag sums and partials and of the plan's vibrato sums: intrinsics on x86, a scalar stand-in elsewhere (section 9) |
| `tools/NazoriCli.cpp` | the Engine API on WAV files (section 7) |
| `tools/oom/oomengine.cpp` | NazoriOomEngine: allocations that fail and cancels at every point (section 11) |
| `tools/parity/check_engine.py` | parity of the engine against the Python through the Engine API, and the plug-in in NazoriAraHost (section 8) |

## 2. API (`core/Engine.h`)

The header documents every type and function; this is the map. All entry points are `noexcept` and return a `Status`
(ok, cancelled, invalidArgument, outOfMemory, internalError, memoryLimit, notSupported); on any other than ok the output
is empty.

| what | the Python | |
|---|---|---|
| `analyse (take, out, progress, AnalyseOptions)` | `analysis.analyse`, `analyse_event` | options: `numThreads` (1; the result never depends on it), `reuse` (an analysis restored from an archive), `context` (the recording beside the take, section 3.2) |
| `align (reference, target, offset, out, progress, AlignOptions, ReferenceExtent)` | `align.align` | options: method (elastic, soens), flexibility, protect |
| `plan (reference, target, alignment, params, out, progress, ReferenceExtent, holdHead, holdTail)` | `plan.build_plan` | without the octave spans, which need the audio |
| `applyEdits`, `renderRegion`, the note functions | `edit.py` | sections 15, 16 |
| `render (take, analysis, plan, out, keepStart, keepEnd, progress, context)` | `render.render` | |
| `makeCurves` | `plan._cents_at` | what the editor draws |
| `correct (Job, JobResult, progress)` | `pipeline.correct` and the edits | section 3 |
| `refineTakeState` | `pipeline.correct`'s refinement of the state | section 13 |
| `contentHash (take, context)` | - | the hash `analyse ()` gives that take with that context |
| `analysisRaster (rate)`, `kAnalysisContextSeconds` | `analysis.raster`, `CONTEXT_S` | section 3.2 |
| `Analysis::serialise / deserialise` | - | section 6 |
| `EngineCache`, `MemoryBudget` | - | sections 5, 14.2 |
| `EngineImpl`, `realEngine ()`, `stubEngine ()` | - | the two implementations as tables |

What `Alignment` and `Plan` carry beside the arrays is what the next stage or the editor reads: the phrases, the reason
of a prior map, the warnings and the noise figures; K (`Plan::referenceOffsetCents`), the state with its shares, the
seconds lost, missing and held at the edges, and with edits the automatic layers, the gain and the formant curve.
`Plan::shiftCents` is `double`: a float would move a shift by up to 6.1e-5 c.

Limits (`checkTake`): 1 to 64 channels, 1,000 to 1,536,000 Hz, at most 3 hours.

## 3. What each stage does

**analyse** mirrors `analysis.analyse` and, with a context, `analysis.analyse_event`:

1. `checkTake`, `RenderContext::check`.
2. The stretch (`engine::stretchOf`): the take, the last whole raster steps of `context->pre` and the start of
   `context->post`, at most 0.75 s of each. Nothing beside the take = the take alone.
3. The content hash of the stretch, in pieces of 2^20 samples with a poll between them. When `reuse` is an analysis with
   this hash, its F0 track and marks are taken and steps 5 and 6 are skipped.
4. The mid of the channels: every Python module takes `common.mono` of the array (numpy's `mean (axis=0)`); the engine
   makes that mid once (`dsp::monoMixRange`, checked bit for bit by `check_infra.py`) and passes it as one channel.
5. `f0.track` (`analysis::trackF0`), 50 to 1100 Hz.
6. `marks.pitch_marks` (`analysis::pitchMarksFrac`): kept fractional and rounded (`roundMarks`); the period fixes go
   back into the track.
7. `features.compute` (`analysis::computeFeatures`), or `compute_part` for a take in a stretch
   (`computeFeaturesPart`: the stretch's band powers, the take's own level scale, noise floor and classes).
8. The take's own part of the track and the marks (`engine::cutFromWide`, `analysis._analyse_part`).

**align** calls `aligner::align` with the parameters' slope limits, the default `AlignConfig`, the reference events
(null when the extent is empty) and the stretch as context, and copies the result (`port_align.md`).

**plan** = `plan.build_plan` (`planner::buildPlan`, `port_plan.md`) with the parameters as given (`build_plan` validates
them as `common.validate_params` does), the default `PlanConfig`, the extent's spans, the held edges and, in
`correct ()`, the octave spans of both takes. K, the state, the shares, the sound seconds and the edge reports come from
its debug values.

**octave spans** (in `correct ()`, before the plan): `render.octave_spans` of the reference and, with its context, of the
target, as `pipeline._octave_spans` calls it; cached (section 5). Each call asks `Job::memory` first.

**render** = `render.render` (`port_render.md`) for a plan that is not the identity: the take's own window, `context` as
`context_pre / context_post`, the float64 output written as float (to nearest, as numpy's `astype (float32)`). An
identity plan is copied bit for bit. Samples outside the keep range are muted before the render.

**makeCurves**, on a grid of `Job::curveStep` over the target (10 ms in the plug-in): `target = cents_at (tgt.f0, t)`,
`reference = cents_at (ref.f0, tau (t)) + K`, `corrected = target + shift (t)`, `displacement = tau (t) - t - offset`,
`confidence` (linear), `applied = outTime (t) - t` (exactly 0 for the identity). NaN = unvoiced. An empty plan draws the
reference with the aligner's octave offset.

**correct** = check the arguments -> content hashes, polled -> analyse (both, unless given in the `Job` or cached) ->
align (unless cached) -> octave spans (unless cached) -> plan -> `applyEdits (Job::edits)` -> `refineTakeState` -> render
(skipped for an identity plan when `Job::renderIdentity` is false, as in the plug-in) -> makeCurves. Each part is timed
in `JobResult::ms`.

### 3.1 Input validation

Every entry point checks its arguments before it computes and returns `invalidArgument` instead of undefined behaviour:
`checkTake`, negative thread counts, analyses that are empty, stub-made or incomplete, a context of another rate or
channel count, a non-finite offset, unknown method or flexibility values, an extent with a non-finite bound, t0 > t1 or
more than 65,536 spans, alignments or plans of another take or with non-finite or inconsistent arrays, null outputs, a
curve step that is not finite and positive or gives more than 2e7 points, a given analysis that does not match its take,
corrupt archives. `NazoriCli invalid` runs 216 such cases.

- **Non-finite samples follow the Python**: a NaN or infinite sample is read as 0 by the analysis, the feature frames
  that touch it become silence (`AnalysisData::featureInfo` counts both), and `render ()` writes 0 for it.
  `checkTake (take, true)` reports such a sample for a caller that wants to refuse it. In the plug-in an identity plan
  plays the host's original audio, non-finite samples included (section 10).
- **Layout.** The Python rejects a `(channels, n)` array with more than 16 rows and more rows than columns; the engine's
  takes are channel-major by type, so it only limits the channel count.

### 3.2 An event of a recording

What the caller has to give so that an event is corrected as a part of its recording (`pipeline.correct`'s
`tgt_context_pre / post`, `analyse_context`, `ref_events`, `hold_edges`):

- **`Job::context` with `Job::analyseContext`** (or `AnalyseOptions::context` in a call of its own): the source audio
  right before and after the take. 0.75 s of it on either side is analysed with the take, so a note that the event's
  edge cuts, a breath before it or the noise of the room are judged as in the recording. The F0 track, the marks and the
  band powers of the event are the numbers of the whole stretch; the level scale, the noise floor and the classes are the
  event's own, and the time map goes by those classes inside the event also when the match is that of the stretch. A
  context without samples gives the analysis of the take alone, with its hash. The render reads the context where content
  moved inwards at an edge.
- **The raster.** A take should start on a multiple of `analysisRaster (rate)` samples of its recording (441 at 44.1 kHz,
  480 at 48 kHz: the smallest whole number of 10 ms frames that is a whole number of samples). Every frame of the
  analysis then sits at the same place of the recording wherever the event's edge is. On 51 events of 4 s the start moved
  by one whole step (the most that 1 ms can do) and the end by 1 ms change the timing correction by more than 10 ms in
  0.51 % and the pitch correction by more than 5 c in 0.19 % of the 138 s sung (the version before: 6.13 % and 4.25 %).
- **`Job::referenceExtent`**: where reference events play, in target time. The plug-in's reference take is a window of
  song time that is silent between them. Target sound that no reference event covers is taken out of the match and is not
  counted against it; so is sound whose place, by the match beside it, lies in a stretch of 0.5 s and more that none
  covers. Empty = the reference take is one event of its own length (the Python's None; an empty *list* there
  covers nothing, which the engine cannot be asked for).
- **`Job::holdHead / holdTail`**: for every edge beyond which no other corrected event goes on with the same recording.
  Where the time map would move sound past that edge, it starts (ends) exactly there and catches up inside the take.
- **The same analysis in every use**: an event analysed for the note editor without a reference (`Job::noReference`) has
  the analysis it gets with one. `check_engine` part context compares the archives of 21 corrections of one event: with
  another reference, none, other events, parameters, threads and held edges.

## 4. Threads, flush-to-zero, progress, cancellation

- **Threads.** The engine starts at most one thread per call to keep `Progress` alive (below); the modules start
  `numThreads - 1` more inside F0, marks, the octave checks and the render. The result never depends on the number.
- **Flush-to-zero.** Every entry point that computes runs inside `engine::ScopedFlushDenormals` (MXCSR FTZ | DAZ on x86,
  FPCR.FZ on AArch64, restored after), like the plug-in's jobs under `juce::ScopedNoDenormals`; every thread the engine
  or a module starts takes over the caller's floating-point state.
- **Progress and cancellation** (`engine::runWatched`). Both `Progress` functions are called from the thread that runs the
  engine call. Each long module call runs on a thread of its own while the calling thread waits in 10 ms steps, polls
  `isCancelled ()`, sets the flag the module polls and reports an estimate of the step's share that never goes backwards
  (F0 0.01-0.80, marks 0.80-0.95, features 0.95-1.0 of the analysis). Without a `Progress` the module runs on the calling
  thread. The whole-take passes on the calling thread (content hash, mid mix) poll every 2^20 samples.
- **Measured** (`check_engine` parts cancel, cancel_align; the output is empty after every cancellation):

  | what | latency median | max |
  |---|---|---|
  | `analyse`, 5 minutes, 1 / 2 threads | 22 / 26 ms | 62 / 41 ms |
  | `analyse`, 5 minutes with a context, 1 thread | 20 ms | 44 ms |
  | `align`, 5 minutes | 11 ms | 56 ms |
  | `align`, 5 minutes with a context and reference events | 12 ms | 58 ms |
  | `correct`, 5 minutes with a context, 8 points | 19 ms | 59 ms |

  The slowest answers are inside F0's whole-take steps (the preparation and the resampling, `port_f0.md`), which grow
  with the take. The largest gap between two `isCancelled ()` calls on the calling thread was 23 ms in a correction of 5
  minutes with a context (1,583 polls).

## 5. Caching, memory and the shell

- **Content hash** (`engine::hashStretch`): an XXH64-style 64-bit hash of the rate, channel count, length, every sample's
  bits and `kAnalysisVersion`; with a context also of the samples read beside the take and of the take's place among
  them. `Analysis::contentHash ()` is the value `contentHash (take, context)` gives before the analysis is made.
- **EngineCache** (owned by the caller; the engine has no global state): analyses by content hash; alignments by both
  hashes, the offset, the `AlignOptions` and the reference events; octave spans by analysis and context. Least recently
  used entries go first; bounded by count and by bytes (default 512 MB, the newest entry always kept); thread-safe. A
  change of any parameter but flexibility / protect re-runs only plan + render + curves. Analyses restored from an
  archive are not cached, and alignments made from them are stored under keys of their own, so what `correct ()` returns
  never depends on what passed through the cache before.
- **In the plug-in**:
  - **The takes.** The target take is the event from the raster step it starts in (`takeSamplesOf`); what lies before the
    event never plays. The context is 0.75 s of the source on either side, inside the source. The reference take is the
    reference audio rendered onto the take +- 0.75 s of song time, `offsetSeconds` 0.75 s. None of it depends on a
    parameter, so a change of maxShift re-runs only plan + render.
  - **AnalysisCache** (the shell's analyses, by its own keys, with its claim / wait logic): 256 MB and 1,024 entries at
    most; an entry goes when a source it was made from changes, is deactivated or goes away. The document's
    `EngineCache engineCache { 0, 16, 128 MB }` keeps alignments and octave spans only.
  - **MemoryGate**: a process-wide budget of 2 GB. A job that has an analysis to make first takes its estimate (48 bytes
    per sample of the take with its context + 4 per reference channel), waiting, cancellably, while others hold it. It
    gives that back before `correct ()` runs, which asks again (`EngineBudget`, `Job::memory`) before each octave check
    and before the render: a job holds at most one request at a time, so two jobs cannot wait for each other. A bounce
    thread counts but never waits. One request may take half of the physical memory, one event's whole correction a
    third of it (at least 2 GB; section 13).
  - **Out of memory** is not a property of the inputs: a job whose engine call returns `outOfMemory` is tried again after
    1, 2, 4 and 8 s and stamped as failed only after the fifth attempt.
  - **No identity copy**: `Job::renderIdentity` is false, so an identity plan renders nothing and plays the original.
  - **Engine selection** (`Source/SharedState.cpp`, `activeEngine ()`): the real engine; in a build with
    `NAZORI_TEST_HOOKS` the stub when `NAZORI_ENGINE=stub` or a stub hook (`NAZORI_STUB_*`) is set
    (`NAZORI_ENGINE=real` overrides them). Decided once per process. More test hooks (same builds):
    `NAZORI_TEST_MEMORY_BUDGET_MB`, `NAZORI_TEST_MEMORY_LIMIT_MB`, `NAZORI_TEST_EVENT_LIMIT_MB`,
    `NAZORI_TEST_DUMP_JOBS=DIR` (every published job's inputs), `NAZORI_TEST_CORRECT_BADALLOC=N`.
- **Peak memory of `correct ()`** (`NazoriCli correct`, private bytes above the loaded WAVs, a 5-minute pair at 44.1 kHz,
  1 thread): 595 MB for an identity plan, 608 MB for a full correction (44 bytes per target sample); 3 requests
  to the budget, the largest 580 MB.

### 5.1 The editor

The curves travel with the render snapshot (`CorrectedRender::curves`, computed by `correct ()` on the worker);
`PluginEditor` shows those of the selected target track:

- the reference (mapped through tau, + K), the original pitch and the corrected pitch; the corrected curve is drawn only
  where it differs from the original (pitch or position), at `t + applied`. Where a pitch track is an octave off and the
  plan took it so (`Plan::targetFolds`, `referenceFolds`, from the octave spans), it is drawn in the octave the plan, the
  notes and the sound are in; a point the plan did not compare goes with the ones beside it in the same span, a span
  without any compared point is drawn as the notes have it;
- the strip shows the alignment's displacement as min / max per pixel column, on a background shaded by the alignment's
  confidence (16 shades), and the plan's applied displacement as a second, thinner line when it is not 0.

`NazoriUiShot` checks the view on curves of the real engine; the test command `curves TRACK` (`NazoriTest_Command`)
reports what the editor would draw for a track.

## 6. The analysis archive (DESIGN.md section 8)

`Analysis::serialise ()` stores what is expensive to compute, the F0 track and the pitch marks, of the whole stretch that
was analysed; the features are recomputed from the audio, which is always at hand when an analysis is used. Restoring:
`deserialise` gives an incomplete analysis; `analyse (take, out, progress, { reuse = &restored, context })` checks the
hash and computes only the features (at most 13 % of the time of a full analysis on the parity set). Invalid data or
another analysis code: `deserialise` returns invalidArgument; another take or another context: `reuse` is ignored. In
both cases the take is analysed again.

Format (little-endian):

```
header  "NZAN" | u32 format version 2 | u32 analysis code version (engine::kAnalysisVersion = 3)
        | u64 payload bytes | u64 checksum (XXH64-style hash of the payload, seed "NZANALYS")
payload f64 sample rate | i64 samples of the stretch | i64 samples before the take (whole raster steps)
        | i64 samples of the take | u32 channels | u64 content hash | f64 F0 hop (0.0025)
        | u64 F0 frames of the stretch (= f0._n_frames (n, round (sr)), checked)
        | u8 periodicity mode (1: stored on the frames with a finite F0 only, 0: on every frame)
        | voicing: byte runs (varint count, count x (u8 q, varint length)), q = round (p x 255), q >= 128 iff p >= 0.5
        | finite-F0 pattern: varint run count, varint lengths alternating non-finite / finite (the first may be 0)
        | F0: per finite frame a zigzag varint of the change of round (cents x 10)
        | periodicity: byte runs of q = round (p x 255), q >= 1 where p > 0
        | marks: varint count; per fractional mark m: zigzag varint of the change of the distance between consecutive
          integer marks I = floor (m + 0.5), then i8 q = round ((m - I) x 256) clamped to [-128, 127]
stub    "NZAS" | u32 1 | f64 rate | u64 samples           (what the stub's analyses serialise to)
```

The voiced / unvoiced decision of every frame and the integer pitch marks are exact; F0 is stored to 0.1 cent, voicing
and periodicity to 8 bits, the fractional marks to 1/256 sample. Serialising a restored analysis gives the same bytes.
Recomputed from the restored track, the features' envelope, onset, energy, floor, voiced and classes are bit for bit the
original ones; semitones differ by at most 0.0005 st and the slope by at most 5.3e-4 st per frame. An alignment of a
restored analysis can differ from one of a fresh analysis through those two only, but by milliseconds where two ways cost
nearly the same. Therefore the plug-in uses the archived form of every analysis from the start (section 12): after a
reload the alignment, the plan and the audio are those of the session before, bit for bit (`check_engine` part restore:
24 takes, 23 of them corrected).

**Parsing** is strictly bounds-checked and runs in two passes: the first walks the whole payload and checks every count,
run, value range, the order of the marks and the take's place in the stretch without allocating anything per frame; only
the second allocates and decodes. `NazoriCli invalid`: every truncation and every single-bit flip of two blobs (with and
without a context) is refused, 6,000 structural mutations with a recomputed checksum never crash and the accepted ones
are usable, and a crafted blob that claims 2^40 marks is refused with nothing allocated. A blob of the version before (a
stored one, format 1) is refused and the take analysed again (`check_engine` part analyse).

Sizes: 550 to 1,340 bytes per second of audio on 32 takes; 253 KiB for 5 minutes of singing. An event carries the 1.5 s
beside it: 5.6 KB for 5 s.

## 7. NazoriCli

```
NazoriCli ref.wav tgt.wav out.wav [options]           correct () (the form tests/check_shell.py uses)
NazoriCli analyse in.wav out.nzd [--archive] [--reuse FILE] ...       analyse (); --reuse: an archive to complete
NazoriCli align ref.wav tgt.wav out.nzd [--offset S] [--method elastic|soens] [--analyses] ...
NazoriCli curves ref.wav tgt.wav out.nzd|out.csv [options] [--step S]
NazoriCli cache ref.wav tgt.wav                       correct () with one EngineCache: what a change reuses
NazoriCli restore ref.wav tgt.wav                     what reopening a song costs, and whether it gives the same audio
NazoriCli cancel ref.wav [tgt.wav] --at-ms T1,T2,... [--stage analyse|align|correct]
NazoriCli gaps ref.wav tgt.wav                        the largest gaps between Progress polls in correct ()
NazoriCli invalid                                     invalid arguments and corrupt archives (216 checks)
NazoriCli states [DIR]                                refineTakeState and the state strings (22 checks)
NazoriCli overlap                                     two edited events of the reference over each other (section 17)
NazoriCli ceiling                                     the level match on the rendered sound (section 17)
NazoriCli folds                                       the curves where a pitch track is an octave off (section 5.1)
NazoriCli edit ref.wav tgt.wav edits.json out.wav     an edit as the plug-in makes it (section 15.7)
NazoriCli notes ref.wav tgt.wav                       the note editor's questions (sections 15.7, 16.3)
```

Options of every command that corrects or analyses: the parameters, `--threads`, `--engine real|stub`, and

```
--context-pre F --context-post F    Job::context, the source audio beside the target (WAV)
--analyse-context                   Job::analyseContext (AnalyseOptions::context)
--extent T0:T1[,T0:T1...]           Job::referenceExtent; --ref-events is another name
--hold-head  --hold-tail            Job::holdHead / holdTail; --hold-edges = both
--archived                          both analyses in their archived form, as the plug-in uses them
--memory-limit-mb M                 Job::memory: refuses a request above M MB
--edits F --refs F --refs-out F --keep-layers --no-reference     the note editor's fields
--level P  --ref-moves F            Params::levelAmount; Job::referenceMoves (section 17)
```

With `--archived` and the inputs of a plug-in job (written by the test hook `NAZORI_TEST_DUMP_JOBS=DIR`: the takes, the
context, the extent, `analyse_context`, `hold`) it computes exactly what the plug-in computed. `correct` prints the
state, the shares, the edges with the seconds held, the octave spans, the time of each part, the memory requests, the
hash of the target's analysis and the process's private memory. The dumps use `core/io/ArrayDump` with the Python's
names; prefixes `ar_` (restored), `re_` (completed), `wide_` (the whole stretch), `ref_` / `tgt_`.

## 8. check_engine.py

```
set NAZORI_ORACLE=...\ref_r6      set NAZORI_BUILD=...\build
python tools/parity/check_engine.py                             # every part; hours: run parts of it
python tools/parity/check_engine.py --only context,restore      # some parts (the list is in the script's head)
python tools/parity/check_engine.py --quick --only edits
```

Parity set: vocadito 1-5 with their cut-and-slide copies, CMU ARCTIC slt / clb a0001-a0004, CSD en001 and kr001 in both
keys (30 s, stereo), T0 unison_44k / spoken / octave_pair / mismatch_unrelated / target_nonfinite: 16 pairs, 32 takes;
23 events cut out of such recordings (22.05 to 96 kHz, stereo, first and last event, off the raster, 0.3 s long, next to
nothing beside them); the T0 suite; T1 recordings; noisy, unrelated and anti-phase takes.

| part | what it compares | rows | result |
|---|---|---|---|
| analyse | 32 takes with `analysis.analyse`; their archives; a stored archive of format 1 | 34 | F0 track, periodicity, integer marks, voiced and classes identical (243,797 F0 frames, 101,554 marks); envelope within 1.3e-14, onset 1.4e-11, energy 6.5e-13, slope 3.6e-15 |
| align | 32 alignments (both methods), the curves, K in 8 cases, what a change reuses | 17 | on the engine's analyses every number is the Python's; end to end tau within 5.0e-14 s, confidence 4.6e-14 |
| context | 23 events with the audio beside them, 46 alignments, some with reference events; their archives; one event in 21 corrections | 53 | the analyses as above; on them every decision is the Python's and tau within 3.6e-15 s (the pair view's cosine product, BLAS in numpy), end to end 2.1e-14 s. 20 of the maps are the stretch's match; in 10 of these the event's classes differ from the stretch's. The 21 corrections: one analysis |
| moves | an event's edges moved by a millisecond (section 3.2) | 1 | 0.51 % and 0.19 % |
| restore, invalid | 24 takes saved and opened again; invalid arguments, damaged archives | 2 | the same alignment, plan and audio, bit for bit; 216 checks |
| oom | section 11 | 37 | |
| pipeline, pipeline_t1 | `correct ()` with `pipeline.correct`: 38 runs of the T0 suite, 24 on T1 recordings | 7, 21 | state, K, octave spans and the numbers of `pipeline.summary` equal; audio within 5.7e-8 of the peak, float32 rounding included. 42.8 s with 4 threads, the Python 256 s |
| pipeline_states, _events, _long | 10 noisy, unrelated and anti-phase takes; the 23 events with reference events and held edges; the 5-minute pair | 7, 7, 7 | the same; 3 render near-ties, each explained |
| speed, speed_event | 5 minutes: both analyses and the alignment, alone and as an event | 2, 2 | 1 thread 19.4 and 19.5 s, 2 threads 11.2 and 11.0 s; Python (numba, all cores) 37.6 and 40.1 s |
| memory, cancel, cancel_align | sections 4 and 5 | 3, 3, 2 | |
| edits, p2 | the note editor's jobs with its modules (`edit.md`): 140 and 99 edit sets, takes without a reference, the 5-minute take | 18 + 4, 16 + 5 | plan, render and report bit for bit; 0 samples differ outside the patches, at most 4.9e-9 inside |
| e2e, e2e_p2 | edits with `pipeline.correct` + `edit.py`: 35 and 80 renders | 4, 7 | out_time within 4.6e-14 s, audio within 4.6e-8 of the peak |
| plugin, plugin window, .. | the plug-in in NazoriAraHost: its output is NazoriCli's on the dumped inputs of its jobs; what a change computes again; memory limit, failed allocations, non-finite samples, the gate, timings | 29 | section 14.4 |

Tolerances: the modules' own (`port_align.md` 6, `port_f0.md`, `port_plan.md`, `port_render.md`). End to end the output is
not bit-identical in most runs: the features differ from the Python's in the last digits (FFT, BLAS), the plan by its
functions that are not reproducible bit for bit, the render by the build's `pow` (static UCRT; the Python uses
ucrtbase's). Every sample stays within 1e-9 of the peak before the float32 conversion, except where those last digits
move a whole-sample decision of the render, in 3 of the 96 runs: 9 ms of the 5-minute take (at most 2.4e-4 of the peak)
and two takes in noise (at most 3.9e-8). There the Python's render of the engine's plan gives the engine's output.

A *render near-tie*: a value that the renderer rounds or compares lies on the boundary; a plan that differs in its last
digits (2e-13 to 4e-12 s in these runs) then falls on the other side. Such a run passes only when the Python's own render
of the engine's plan gives the engine's audio.

## 9. What the modules give the engine

- `aligner::align`, `analysis::computeFeatures / computeFeaturesPart`, F0, marks, the plan, the renderer and the
  composition take an optional `const std::atomic<bool>* cancel`; a cancelled call returns false with its output empty.
- `analysis::RunOptions::numThreads` for F0, marks, the octave checks and the render; every thread copies the caller's
  floating-point state.
- `render::estimateRenderBytes`, `estimateOctaveSpansBytes`: what a call holds at its peak (section 14.2).
- `core/dsp/Simd2.h`: intrinsics on x86, a scalar stand-in with the same lane-wise arithmetic elsewhere. `CMakeLists.txt`
  adds `-ffp-contract=off` for GCC / Clang drivers (GCC has no contract pragma). The AArch64 branches are not built or
  run here (section 10).
- Names: `namespace nazori::aligner` and the bridge to `namespace nazori::render`, because `Engine.h` declares functions
  `nazori::align` and `nazori::render`.

## 10. Open issues

- **Memory of very long takes**: the limits refuse what does not fit, so a long take is then not corrected at all. A
  render needs about 39 bytes per sample of a mono take (70 of a stereo one), the analysis 40 to 48; windowed rendering (`port_render.md`) and
  pieces for F0 and marks would bound both.
- **The plan's own memory is not asked for**: about 170 bytes per 1 ms grid point at its peak, its inputs included
  (`port_plan.md`): 54 MB for 5 minutes, 1.9 GB for 3 hours. It runs between the octave checks and the render, each of
  which asks.
- **The octave spans are computed even when the plan will be gated** (as `pipeline.correct` does).
- **The level match at a cut beside a peak**: where a take is cut in two, each event finds the limit on the rendered sound
  (section 17) on its own render. A peak right beside the cut holds the gain back on its own side only, so the gain can
  step there by what the peak was over -1 dBFS.
- **The restored-analysis lookup hashes the take once more** (`RestoredAnalyses::find`, one pass over its samples that
  does not poll for cancellation, only in a document restored from an archive with analyses).
- **Non-finite samples in the plug-in's identity output**: for an identity plan the plug-in plays the host's original
  audio, so a NaN in the source still reaches the output there.
- **Where an event starts still matters a little**: an edge that moves across a raster step moves the first frame of the
  take by 10 ms (the shares in section 3.2).
- The AArch64 branches (flush-to-zero scope, FPCR copy, `Simd2.h`'s stand-in) are not built or run here (no macOS
  machine / arm64 toolchain).
- With one thread the analysis costs about 32 ms per second of 44.1 kHz audio and the render about 11. A job could use
  more threads when the pool is idle (`Job::numThreads`), which the shell does not do.

## 11. Failed allocations and cancels at every point

`tools/oom/oomengine.cpp` (target NazoriOomEngine, `check_engine` part oom) replaces the allocator and runs `analyse`
(alone, with a context, completing an archive), `serialise`, `deserialise`, `align` (both methods), `plan`, `render`,
`makeCurves` and `correct` (with and without known analyses) on a short take, over and over: allocation k fails alone, or
it and every one after it, or poll k of the `Progress` asks to cancel, for up to 150 k spread over all of them. Each run
has to end with `outOfMemory` or `cancelled` and an empty output, or with ok and the same output as the undisturbed run
(where the failed allocation has a stand-in). 4,652 runs: none ended otherwise.

## 12. The shell: the takes, the context, the analyses in the archive

**The job** (`Source/DocumentController.cpp`, `buildCorrectSpec`, `makeCorrectTicket`): the takes of section 5;
`Job::analyseContext` always; `Job::referenceExtent` = the ranges of the reference events in the window, sorted, those
that touch or overlap merged; `Job::holdHead / holdTail` = no other event of the track goes on with the same recording
there and is corrected too (`goesOnBeyond`; one whose last correction was gated or failed plays its original and does not
count). Every analysis is made with `analyse ()` and then used in its archived form (serialise, deserialise, complete: 3
to 13 % of the analysis time), so the alignment after a reload is the one made now.

**Analyses in the ARA archive** (DESIGN.md 8). Per audio modification the record's blob is an analysis bundle
(`core/Archive.h`: "NZAB" version 3, items `{ kind, take hash, Analysis::serialise () }`): for each of its target events
the analysis of the event's take (with its context) and of the reference window it was aligned to, without duplicates;
reference events store none. A bundle of another version holds analyses that this engine does not make: it is refused as a
whole, the record's roles and settings stay, and the takes are analysed again. An event whose job is not done yet writes
back the bundle the song had, unchanged. Restoring (partial restores included, no notification) indexes every item by its
take hash (`RestoredAnalyses`); a job looks its take up by hashing the audio it read (`contentHash (take, context)`) and
passes a match to `analyse ()` as `reuse`; audio that changed hashes differently and is analysed again. When a finished
job changes what a modification stores, the host is told once with "nothing affected" (`notifyContentChanged`); restoring
and making the same analyses again tells it nothing. The items are sorted by (kind, take hash), so the bundle does not
depend on the order of the events.

The alignment is not stored: aligning restored analyses takes half a second for 5 minutes and gives the same result every
time.

**Defaults.** `Params::timingTolMs` 15 ms, `pitchTolCents` 10 c, as DESIGN.md 7 and `common.Params`.

## 13. Events that are not corrected

An event that is not corrected plays its original; the row, the status line and the hint say why.

| state | when | text on the row |
|---|---|---|
| `referenceMismatch` | matched share < `PlanConfig::gateShare`: never since 1.1.0 (0; before 0.15) | 기준과 맞지 않아 원본 그대로 재생 |
| `referenceNotCovering` | no target sound lies under a reference event | 기준이 덮지 않아 원본 그대로 재생 |
| `referenceSilent`, `referenceTooNoisy` | the reference has no sound in reach, or next to none under the event's sound (section 17); a mismatch (never since 1.1.0) with more than 25 % of the target's sound below the pair's noise floor | 기준 트랙에 소리가 없어 원본 그대로 재생; 기준 트랙 잡음이 커서 원본 그대로 재생 |
| `targetTooShort` | a mismatch (never since 1.1.0) of a take shorter than 0.5 s | 이벤트가 너무 짧음 · 원본 그대로 재생 |
| `targetSilent`, `midMixSilent` | no sound; no sound in the mid of two or more channels | 소리가 없음; 소리가 없음 (스테레오) |
| `Status::memoryLimit` | a step asks for more than half of the physical memory (section 14.2) | 오류 — 메모리 부족 (이벤트를 나누세요) |
| `JobState::longEvent` | the whole correction of the event would take more than a third of it | 오류 — 이벤트가 너무 김 · 원본 그대로 재생 |
| `JobState::refused` | `checkTake` refuses the event or the reference window (channels, rate, length) | 오류 — 처리할 수 없는 오디오 · 원본 그대로 재생 |

The states are the plan's, refined by `refineTakeState` (`NazoriCli states`). `getTracks ()` reports per target track the
finished events, the gated ones, the state shown first (`takeStatePriority`: mismatch, too noisy, too short, not
covering, reference silent, mid mix silent, target silent) and the share weighted by the events' sound seconds ("일치도
NN%"). `memoryLimit`, `longEvent` and `refused` depend on the event alone: the same inputs are not tried again, a change
of the event tries again. The test command `state` reports `takes=Name:state:share:gated/done:covered:headLost:tailLost`
and `memory=Track:needed/limit`.

## 14. Between the plan and the published audio

### 14.1 The seam for manual edits (`applyEdits`)

```
analyse -> align -> octave spans -> plan (automatic) -> applyEdits (Job::edits) -> refineTakeState -> render -> makeCurves
```

- **In**: the automatic plan with its layers, both analyses, the alignment, the edits: the per-take state of the note
  editor, plain data in target seconds and cents, independent of the parameters.
- **Out**: the same `Plan`, changed in place: `outTime`, `shiftCents`, the gain and formant curves and the four edge
  fields. The grid, `rigid`, the layers, the state, the shares and K stay. The result passes the render's check (finite,
  `outTime` strictly increasing). Empty edits = the plan bit for bit.
- **When the edits change**, the composition, the render and the curves run again; not the analyses, the alignment or the
  octave spans, and with `renderRegion` neither the plan nor the whole render. The shell folds `TakeEdits::hash ()` into
  the correction's hash.

### 14.2 The memory guard

- **Engine** (`Job::memory`, `MemoryBudget`): before each octave check and before the render `correct ()` computes what
  the very call will hold at its peak (`render::estimateOctaveSpansBytes`, `estimateRenderBytes`) and adds what it
  allocates for it itself (the marks as doubles; the float output; the muted copy of a keep range). `acquire (stage,
  bytes)` false -> the step is not started, `Status::memoryLimit`, `JobResult::memoryNeededBytes / memoryStage`. The hold
  is given back when the call returns.
- **Shell** (`EngineBudget` on `MemoryGate::acquireWithinLimit`): a request above `callLimit ()` (half of the physical
  memory, at least 1 GB) is refused at once; one within it waits while others hold the 2 GB budget. The job's own
  analysis hold uses the same limit.

### 14.3 What a change computes again

| change | analyses | alignment | octave spans | plan, render, curves |
|---|---|---|---|---|
| a parameter other than flexibility / protect | - | - | - | yes |
| flexibility, protect | - | yes | - | yes |
| a reference event over the window, other reference audio | the window | yes | the window's | yes |
| an edge of the event | the take and the window; neither when only the start moves within its raster step | as the analyses | as the analyses | yes |
| an edit of a note | - | - | - | the composition and the regions it changes |

(`check_engine` parts plugin, plugin window and plugin recompute: the counters and times of the test command `state`.)

### 14.4 Timings in the plug-in (NazoriAraHost, one thread per job)

| | 21 s take (T0 unison_44k) | 5-minute take (T0 long_5min, 310 s) |
|---|---|---|
| knob change -> corrected audio published | 204-214 ms (plan 7-8 ms, render 190-199 ms) | 3.29-3.31 s (plan 110-113 ms, render 3.11-3.13 s) |
| first correction after the document is built | - | 23.1 s |
| song reopened (analyses completed from the archive) | - | 5.05 s (0 analyses from scratch, 2 from the archive; align 0.44 s, octave checks 0.75 s, plan 0.11 s, render 3.13 s) |

In real time the previous correction keeps playing until the new one is published. The numbers depend on the machine's
load: another program used the processor during these runs.

## 15. The note editor in the engine

The note editor's core (`core/edit`, `edit.md`) and region rendering (`core/render/RenderRegion`, `port_render.md` 11)
behind the Engine API (DESIGN_edit.md 7.8, 7.9, 9). A job without edits renders the same bits with or without all of it.

### 15.1 API

| | what |
|---|---|
| `Note, NoteList, GhostNote, NoteProp, NoteEdit, BoundaryEdit, ProtectedArea, EditReport, AutomaticLayers, TakeEdits` | the data model of `core/edit/EditTypes.h` (plain data, no JUCE) |
| `Plan::layers`, `gainLin`, `formantCents` | the automatic layers (made with edits or `keepLayers`); the notes' gain and formant curves (empty = none). `isIdentity ()` is false where one of them does something |
| `Job::edits`, `keepLayers`, `noReference`, `refs`, `workspace` | the fields of the note editor; 15.2 to 15.4 |
| `JobResult::notes`, `referenceNotes`, `editReport`, `refs`, `refsFrozen` | the target's notes, the ghosts, the composition's report, the take's references |
| `applyEdits (..)`, in two forms | the seam, without and with its report, notes and workspace |
| `segmentNotes (analysis, octaveSpans, edits, notes)` | the notes of one take for these edits |
| `describeNotes`, `noteFreeRoom`, `attackRange` | what the editor shows and the clamps of a drag (15.6, 16.1) |
| `RegionJob`, `RegionPatch`, `RegionResult`, `renderRegion`, `splicePatch` | region rendering (15.5) |
| `EditWorkspace` | the composition's scratch memory, kept by the caller, one call at a time |

### 15.2 `correct ()` with edits

- **Layers**: `PlanOptions::layers` = `keepLayers` or edits. The plan itself is the same bit for bit.
- **Notes and ghosts** are made when the plan keeps its layers: `segmentNotes` with the target's octave spans and the
  edits, `ghostNotes` with the reference's. The notes belong to the boundary edits and the spans of the note edits (an
  edited note stays whole).
- **The composition** (`engine::compose`): `edit::applyEdits` on the layers, the notes and the edits, with the automatic
  plan's arrays as a view; `Job::workspace` is prepared for the take (`edit::prepareWorkspace`), so the region jobs that
  get it next compose warm. Edits that `edit::checkEdits` refuses: `invalidArgument` before any work.
- **Gain and mute** are applied to the float64 output of the render (`edit::applyGain`), before the float conversion.

### 15.3 `Job::noReference`

The target alone: no reference analysis, alignment or reference octave spans. The target's analysis is the one it has with
a reference. The plan is `edit::referenceFreePlan`'s identity (state `referenceNotCovering`, K 0, zero layers), the
alignment the identity on the target's grid ("no reference"), and the edits apply as usual. Without edits the take plays
its original.

### 15.4 The take's frozen references (DESIGN_edit 9.1 step 7)

The full renderer makes take-wide choices (its burst list, the burst detector's level, the N layer's widest frame half),
so an edit could change the render far from the edit (`port_render.md` 11.6). Therefore the engine takes and returns
them, with the voiced intervals outside which `renderRegion` cuts:

- `JobResult::refs`: `Job::refs` when they fit this target (`RenderRefs::fits` its content hash; `refsFrozen`), else those
  of the render this call made. An identity copy makes none.
- The shell keeps the references of the last full render that a non-edit input made, passes them to every later render of
  the take that has edits, and stores them with the edits (`serialise`: "NZRR" format 2; format 1 is refused, and the
  take's next full render makes new ones).
- The end-to-end rows without them (`--no-frozen-refs`) compare with `render.render`'s own choices.

### 15.5 Region rendering (`renderRegion`, `EngineRegion.cpp`)

1. Notes: `RegionJob::notes`, only when they were made for the same boundary edits and the same spans of the note edits;
   else segmented here.
2. The new final plan: `RegionJob::previous` composed with the new edits from its layers alone. Empty edits give the
   automatic plan, bit for bit what `plan ()` made. No layers: `fullRenderNeeded`.
   The level match in it is held back as in the published plan (`Plan::levelLimits`, section 17), so that the two gain
   curves are equal, bit for bit, wherever nothing changed.
3. Regions: `render::regionFor` on the published and the new plan (cut points in quiet frames where both agree).
   `fullRenderNeeded` where the references are missing, a region is longer than `maxRegionSeconds` or covers the take.
4. Per region: `RegionJob::memory` asked, the sub-take cut and rendered with the frozen references, the level match's limits
   of the frames that lie whole in it found again on this render, the gain curve applied at the patch's offset, written as
   float. A limit that would change within 110 ms of an end of the region (the audio beside it stays): `fullRenderNeeded`.
5. A change of the gain alone where the renderer copies the input for both plans (a gated take, knobs at 0, no
   reference): the patches are the take times the new gain; no render and no references.
6. The curves of the new plan.

`splicePatch` writes a patch over published audio with raised-cosine crossfades. The patchwork is the render that
`correct ()` makes with the same edits and references: bit for bit outside the patches, within float32 rounding inside.

**`correct ()` by patches (`Job::published`).** A target whose reference was edited gets a new automatic plan, so
`renderRegion` (which composes on the published one) does not serve it. `correct ()` then makes the plan as always and,
given the final plan of the render that plays, only the sound that differs: steps 3 to 5 above (`makePatches`, shared by
both). It renders the whole take where the references do not fit, either plan is the identity, a stretch is longer than
`maxRegionSeconds` or the patches would cover more than `kMaxPatchedShare` (0.6) of the take. `JobResult::patched` tells
which; everything else in the result is that of the full render.

### 15.6 What the editor asks

`describeNotes`, `noteFreeRoom` and `attackRange` read what they answer off the composition that makes the curves.

- `describeNotes`: per note the output times of its ends in the final and in the automatic plan, both centres (of the final
  curve without what the note's own drift and vibrato amounts add, so a pin shows as it was set), the bound edit and its
  pins, and the drift and vibrato percent at which a first edit starts (`edit::startPercents`).
- `noteFreeRoom`: how far a note can go as a whole, with its neighbours fixed and released, and how far one end can go
  with the other fixed; `RoomKind` says what ends it: nothing but the event's edge, the neighbour that gave all it can, a
  pinned neighbour, the note's own stretch, something held. Three compositions of the timing and no search: 1.5 ms per
  call on a 21 s take, 10 to 18 ms on the 5-minute take.

### 15.7 NazoriCli

```
NazoriCli edit ref.wav tgt.wav edits.json out.wav [options] [--region-out F] [--published-out F] [--dump F.nzd]
                  [--report F.json] [--refs F] [--refs-out F] [--no-frozen-refs] [--repeat N] [--no-reference]
        what the plug-in does with an edit: correct () without edits (the published render, keepLayers), correct () with
        the edits and those references frozen (out.wav), and with --region-out renderRegion (one thread, --repeat N
        times) with its patches spliced into the published render. The published notes are given to renderRegion only
        when the edits have the same spans. --dump: the engine's own inputs and results for the module path.
NazoriCli notes ref.wav tgt.wav [options] [--edits F] [--rooms all|I,J] [--brute] [--dump F]
        describeNotes of every note, noteFreeRoom of the chosen ones; --brute: every limit against composed probes
        (edit::editNotesCommand) until the anchor clamps or something held gives way (binary search to 0.05 ms).
```

### 15.8 Checks

Parts edits, p2 (the engine against the modules on the engine's own inputs, the region path against the whole render),
e2e and e2e_p2 (against the Python end to end); results in section 8. Every limit of `noteFreeRoom` lies within 0.04 ms
of what the probes find, beside a protected area within 0.985 ms (what is held is reported from 1 ms on).

The latency of an edit on the 5-minute take, from the call to the patch (1 thread, best of 9, the workspace prepared): 31
to 37 ms, with the further tools 29 to 44 ms; the composition takes at most 4.2 ms of it. The budget from the mouse to
the sound is 150 ms.

### 15.9 Open issues

- **The first edit of a take whose published render is an identity copy** (gated, knobs 0, no reference) renders in full:
  there are no references. Edits of the gain alone are patched (15.5).
- `noteFreeRoom` does not apply the editor's own rule of +-1 s (DESIGN_edit 10.1).
- `segmentNotes` is not cancelled (`edit.md` 8).

## 16. The note editor's further tools (P2)

Transition speed, attack speed, time handles, the formant shift, gain and mute, the pitch macro, scales and keys
(DESIGN_edit 2.3). `core/edit` composes them, `core/render` renders the formant curve.

### 16.1 API

| | what |
|---|---|
| `core/edit/Compose.h`, `Scales.h` (included by Engine.h) | the commands that need no engine data are plain functions which the shell calls itself: `editNotesCommand` (one user action on one or several notes), `editNoteCommand`, `transitionCommand`, `resetNote`, `splitCommand`, `mergeCommand`, `scaleMask`, `scaleSnap`, `snapCentre`, `findScale`, `keyName` |
| `NoteState::transitionAvailable`, `transitionIn`, `attackSpeed`, `formantCents`, `gainDb`, `muted`, `macroPitch` | the properties as the composition takes them; `transitionAvailable`: a transition speed into the note changes something (`edit::speedApplies`) |
| `correctPitch (plan, notes, edits, macro, selection, ghosts, out)` | 음정 맞춤: pins of centre, drift and transition towards the semitones, a scale or the ghosts |
| `attackRange (plan, notes, edits, note, out)` | the slowest and the fastest attack speed the note can play |
| `addTimeHandle (plan, notes, edits, note, tIn, uOut, out)` | a time handle inside the note; its ends are pinned where they play |
| `suggestKey (reference, referenceOctaveSpans, ghosts, out)` | the key of the reference: the best three with their scores, all 24 ranked |

The stub answers `notSupported`.

### 16.2 The formant curve

`engine::compose` copies `EditResult::formantCents` into the plan (empty when no note has a formant edit);
`RenderPlanView::formantCents` carries it to the full render and to the region path, which compares a curve present in
one plan only with zeros. `render ()` accepts a curve of the grid's size within +-2400 c.

### 16.3 NazoriCli

```
NazoriCli notes ref.wav tgt.wav [options] [--edits F] [--dump F] [--key] [--attack all|I,J]
                  [--macro SPEC [--macro-out F]] [--handle I,T,U [--handle-out F]]
        --key: suggestKey; --attack: attackRange of those notes; --macro: correctPitch (SPEC: centre=, drift=,
        target=semitone|scale|ghost, mask= (12 bits, decimal), tuning=, transition=, include_edited=0|1,
        select=all|I:J:K); --handle: addTimeHandle on note I at take time T, output time U (nan: where T plays). The new
        edits as JSON to --macro-out / --handle-out.
```

## 17. What 1.1.0 added

These parts have no twin in the Python reference (its planner and aligner have the same new defaults), but for the phrases the
alignment is not sure of, which both have.

- **Every phrase is corrected.** `PlanConfig::confLo / confHi` -1 / 0 and `AlignConfig::rigidConf` -1: the alignment's confidence no
  longer takes anything away, and there is no take-level gate (`gateShare` 0). `Plan::matchedShare`, shown as 일치도, is a hint:
  the share of the sound whose phrases the alignment is sure of (the weight of 1.0.0, 0 at 0.4, 1 at 0.7).
- **A phrase the alignment is not sure of stays near the phrases beside it** (`AlignConfig::strayConf`, `strayS`, `strayMaxS`,
  `strayGain`; align.py `stray_*`). A harmony has intervals of its own, and on one vowel nothing but the pitch tells its notes
  apart: its path went wherever its melody happened to fit the reference's. So for a phrase of confidence 0.4 or less, what
  lies further than 0.15 s from the line between the trusted phrases on both sides (the prior without any) is no evidence for
  the map, or further than 0.3 s where the reference is clearly more like it at its own place (the mean cost without the pitch
  a quarter smaller than on the line); a phrase that lies there for the greater part moves with its neighbours. Measured on
  216 such phrases of real takes of one line (an aligner of its own as the judge): 44 went to a wrong place away from their
  neighbours without the rule, 17 with it; of 180 harmony phrases sung in time (thirds, fourths, fifths, sixths above and
  below) 14 and 0.
- **Places without reference sound** (`followedConfidence`, EngineReal.cpp). A phrase of the target under which the reference
  has less than a quarter of its sound (as aligned) stays as it was recorded, one with more than half of it is corrected in
  full; between the two its timing and level follow in part, its pitch entirely or not at all (half of a correction would end
  between two notes). One that the alignment is sure of is corrected in any case. What the reference has 24 to 30 dB below its
  own singing counts as none: a voice from the singer's headphones, the room (where nothing in the take is sure, measured
  against the louder of the two takes). What is decided for a phrase holds for half of the gap to its neighbours too. A take
  with less than 5 % and nothing sure plays its recording (`referenceSilent`).
- **Octaves stretch by stretch** (`octaveStretches`, PlannerParts.cpp; `PlanOptions::octavePerStretch`). The octave of the take
  is the median distance, as before. Where the take leaves it, a path over the compared points (five states, -2 to +2
  octaves; a change costs 600 cents over 0.15 s, a third of that in a pause) finds the stretches in another octave; one needs
  0.2 s of compared sound per octave. The reference is compared an octave lower or higher there (`Plan::octaveShifts`,
  `octaveBelowShare`, `octaveAboveShare`).
- **The level match** (`LevelMatch.h`, `Params::levelAmount`). Both takes' K-weighted power per 10 ms frame, the channels added up. The
  gain is the ratio of the two over about a second of aligned sound, held together by the take's median where there is little of
  it, smoothed, straight on across pauses, back to the median between two values further apart than 0.8 s; at most 24 dB, at
  most about 12 dB away from the median. A frame counts by how loud it is in both takes (`heardWeight`: in full down to 24 dB
  below the take's `soundLevel`, not at all from 30 dB on: bleed is not raised to a voice) and by how far its phrase is
  followed. An event that goes on in another one (a take cut in two) reads the first frames beyond the cut as well, so the gain is
  the same on both sides. A gain above 1 never lifts a sample peak of the recording above -1 dBFS (a ceiling of its own: the
  notes beside a loud one keep their gain). It is part of the plan (`AutomaticLayers::level`, `Plan::gainLin`) and multiplied
  with the notes' own gains.
- **... and the rendered sound** (`findLevelLimits`, `limitLevel`, `Plan::levelLimits`). The renderer's peaks are not the
  recording's: moved grains add up differently. On 23 sung pairs whose target peaks at 0.3 of full scale against a reference
  at 0.98 the level match alone reached 0.7 dB above -1 dBFS without a transposition, 2.5 dB at -2 and 3.0 dB at -5 semitones.
  So the ceiling holds once more on the renderer's output, all channels together: per 10 ms frame of the output the gain is
  held back to what the frame allows, eased in from 110 ms before it and out until 110 ms after it, and never below 1 (the take
  without the level match) where the match raises. Frames that stay below the ceiling keep their gain bit for bit.
  The notes' own gains (made by hand) come on top and are not held back. The limits are kept with the plan, and an edit's
  patches find them again only where they render (15.5). They are peaks of the samples at the recording's own rate: a song at
  another rate, or the true peak between the samples, can be a little higher.
- **The reference's own edits** (`ReferenceMoves`, `makeReferenceMoves`, `Job::referenceMoves`). The reference's recording is
  analysed and aligned as it is; what its edits did (displacement, cents, gain per grid point of the reference) is read at
  each place of the target through the alignment and added to the target's correction: the places move by as much, the
  pitch the target is compared with moves too, and so does the level. Where two events of the reference overlap, the later one
  alone counts, its level too (1 where it has no gain of its own). The analyses and the alignment are not made again. A
  reference note that is muted is not followed: the level beside it goes on. The sound is made by patches (15.5); each
  target's job, 0.1 to 0.3 s in a song of one to three minutes, is nearly all its plan. A target that shares its
  modification, and so its edits, with the reference's event does not follow the gains (`EditedReference::gain`): it plays the
  same ones itself. `Curves::followed` is the part of the displacement that comes from these edits, which no largest shift
  limits.

## 18. What 1.3.0 added

A target may be a harmony of the reference (`docs/harmony.md`). In the engine:

- `Job::harmony` (`HarmonyJob`): the track's mode (off, automatic, on), the song's keys in the target's take time, and what the rest of the track says
  about lines without a reference under them. With `Mode::off`, the default, nothing of it runs and every result is what it was.
- The search runs inside the plan (`PlanOptions::harmony`), once the timing is known: it needs to know which of the reference's notes each note was
  sung with. What it gives back (`HarmonyFollow`) replaces the reference's pitch, point by point, before the pitch differences are formed; everything
  after that is the plan as ever.
- `Plan::harmony` keeps what was found, for the curves, the ghosts of the note editor and the stored song; `Plan::pitchOnly` marks a take that was
  corrected although no reference reaches or matches it.
- `keyNotes` gives the notes of an analysis to `harmony::findKeys`. The engine never looks for the keys of a whole song itself: it sees two takes. Without
  `HarmonyJob::keys` it finds them from those two.
- `NazoriCli --harmony off|auto|on`, `--keys "seconds:scale[m],..."`, `--prior X`; the lines `KEYS`, `HARMONY` and `HNOTE` of its report.
