# How the shell works

Everything of the plug-in that is not the engine: the ARA document, the jobs, the renderer, persistence. (`DESIGN.md` in comments is the design
document the plug-in was written from; it is not part of this repository.)

| Part | Files | What it does |
|---|---|---|
| Engine API | `core/Engine.h`, `core/EngineCommon.cpp` | `Take`, `Params` (DESIGN 7), opaque serialisable `Analysis`, `Alignment`, `Plan` (with the take-level state, shares and edge reports), `Curves`, `Progress` (reports + cancellation), `AnalyseOptions` (threads, reuse of an archived analysis), `AlignOptions`, `RenderContext` (the audio before / after the take), `TakeState` + `refineTakeState`, `EngineCache`; `analyse` / `align` / `plan` / `render` / `makeCurves` / `correct`; both engines as `EngineImpl` tables; status codes, nothing throws |
| Real engine | `core/engine/*` | `analyse` (mid mix, F0, pitch marks, features: the ports in `core/analysis`; NaN / inf samples read as 0 as in the Python), `align` (`core/align`), the octave spans of both takes and `render` (`core/render` through `RenderBridge`), `plan` (`core/plan`), `applyEdits` (the note editor's edits, `EngineEdits.cpp`), `makeCurves`, `correct` with an `EngineCache` (analyses, alignments, octave spans: a parameter change re-runs plan + render only) and a `MemoryBudget` (asked before the octave checks and the render; `Status::memoryLimit`), compact analysis archive (`Analysis::serialise`), input validation, progress / cancellation, flush-to-zero; `docs/engine.md` |
| Stub engine | `core/EngineStub.cpp` | identity everything, bit-exact render, honours progress and cancellation; test hooks `NAZORI_STUB_DELAY_MS` (slow), `NAZORI_STUB_NO_IDENTITY` (corrected path, same sound), `NAZORI_STUB_GAIN` (audible correction: output × g, g = 1 − (1 − G) × timingAmount), `NAZORI_STUB_FAIL` (engine error), `NAZORI_STUB_COUNT` (prints analyse / correct call counts), `NAZORI_STUB_STATE` / `NAZORI_STUB_SHARE` (a take-level state and share; gated = identity), `NAZORI_STUB_SHIFT_MS` (the take moved by D ms, the edge read from the render context). The plug-in uses it only in a build with `NAZORI_TEST_HOOKS` when one of these variables (or `NAZORI_ENGINE=stub`) is set |
| Archive | `core/Archive.*` | versioned little-endian per-modification record (role, parameters by ID, reference source ID, analysis bundle, optional role epoch and document ID), FNV checksum, strict bounds checks: corrupt / truncated / newer data → defaults; the analysis bundle (`writeAnalysisBundle` / `readAnalysisBundle`: kind, take hash, `Analysis::serialise ()` per item) |
| Resampler | `core/Resampler.*` | Kaiser-windowed sinc, 64 zero crossings at the lower rate, ≈ −139 dB residual on band-limited test signals (measured); exact copy when rates match |
| Port infrastructure | `core/dsp/*`, `core/io/*`, `tools/NazoriDump.cpp`, `tools/dump_*.cpp`, `tools/parity/*` | for the C++ port of the Python engine: numpy / scipy semantics (`Numeric`, `Common`), scipy's `resample_poly` (`Resample`), FFT, array dumps, the parity tool and scripts; see `docs/port.md` |
| Document controller | `Source/DocumentController.*` | roles, jobs, snapshots, host notifications, persistence |
| Renderer | `Source/PlaybackRenderer.*` | real-time safe copy from snapshots / source cache; bounce path |
| Shared state | `Source/SharedState.*` | `Rcu` (epoch reclamation), `Published<T>`, `EditGate`, `JobTicket` (with its outcome), one shared `ThreadPool`, `AnalysisCache`, per-source / per-region state and snapshot slots |
| Editor | `Source/EditorView.*`, `ViewState.h`, `PluginEditor.*`, theme, look-and-feel | view built on a plain `ViewState` + `EditorActions`; ARA adapter polls the document controller. Two views of the same controls, Simple (간단히) and Full (전체): `ThemeManager::getView`, key `view` in the settings file (`simple` / `full`; nothing saved: Simple), changes every open window and nothing of the document. `MainView::hiddenSettings()` lists what only the full view shows, is not at its default and has an effect now (the number on the switch while Simple is shown) |

- **Readers** are created only in `didEnableAudioSourceSamplesAccess (true)` and used one chunk at a time under a
  per-source mutex by workers (and by a bounce thread when it must); `willEnableAudioSourceSamplesAccess (false)`
  waits for the running chunk and drops the reader. Only the parts of each source its events use are cached (one
  immutable block per range: the event ± 0.8 s; ranges inside another one share its block), as float, all channels, at
  the source's own rate. When the sum of the parts is more than 30 minutes and more than an eighth of the machine's
  memory, nothing of the recording is read (state "오디오가 너무 길어 읽지 못함", its events are silent). Reads and rate conversions have two threads of their own ("Nazori reader"), so an event
  never waits for the analyses of others before it sounds. A read that fails
  (the host's reader, or the allocation: `std::bad_alloc` is caught) is tried at most three times for the same
  content and range, then the event shows "오디오를 읽지 못함"; a new range, new content or new sample access tries
  again. Sources and modifications moved into the host's undo history drop their jobs, audio and renders.
- **Jobs**: after each edit cycle (and on role / parameter changes) one job per target playback region. The target
  take is the event's modification range (pipeline.correct's `tgt_audio`), its start rounded down to the raster the
  analysis starts on (`analysisRaster`, 10 ms at the usual rates; the few milliseconds before the event never play), so
  trimming an event does not change what its frames see. 0.75 s of the source audio on each side
  (`kAnalysisContextSeconds`, as far as the source goes, whatever the parameters are) go with it (`Job::context`,
  pipeline.correct's `tgt_context_pre / post`): they are analysed with the take (`Job::analyseContext`), and the renderer
  reads them where content moved inwards at an edge, so the edge carries the real audio, not digital zero. An edge holds
  its sound inside the event (`Job::holdHead / holdTail`), unless another corrected event of the track goes on with the
  same recording at the same place of the song right there: then what moves over the edge plays in that event. The
  reference regions overlapping the take +- 0.75 s are rendered onto that song-time window at the target's rate (exact
  copies at equal rates, windowed sinc otherwise), the take starting 0.75 s into it; their ranges are the gate's
  extent. Every input is hashed by content (source identity and content
  generation, placement, parameters), never by the playback rate. A job with a new hash cancels the old one. Analyses
  are cached per document by the hash of the take they were made from (`AnalysisCache`, at most 256 MB, dropped with
  their source): each take is analysed by one job at a time (a second job waits for the first instead of analysing it
  again), the reference window once for every target placed like this one, and a parameter change (maxShift
  included) re-runs only plan + render. A new analysis is used in its archived (quantised) form from the start, so a
  reopened song aligns exactly as before (`docs/engine.md` 12); an analysis restored from the song's archive for the
  same audio (content hash) is completed instead of analysed again.
  A job that analyses first takes its share of a process-wide memory budget (`MemoryGate`, 2 GB), so the pool's
  workers do not all hold the analysis of a long window at once; the engine asks the same gate again before its octave
  checks and its render, with the render port's own estimates (`docs/engine.md` 14.2). A request above the gate's
  call limit (half of the physical memory) is refused before it starts: the track shows "오류 — 메모리 부족
  (이벤트를 나누세요)" and plays the original. The whole correction of ONE event may take a third of the physical memory
  (`MemoryGate::eventLimit`, at least 2 GB; measured need: 11 + 44 x target channels + 12 x reference channels bytes per
  sample, 168 MB per minute of mono at 44.1 kHz): a longer event (with 32 GB: above 63 minutes of mono at 44.1 kHz, 31
  minutes of stereo at 48 kHz) plays its original, and the track says so with the length that is corrected. A job that
  fails is remembered by its hash and not
  run again for the same inputs (no retry loop; the next change of inputs retries), except when it ran out of
  memory: that is tried again after 1, 2, 4 and 8 s and given up on after the fifth attempt. Jobs run on one
  process-wide `juce::ThreadPool` (created on the first job, normal priority, 2–4 threads), catch everything
  (→ 오류), run with `ScopedNoDenormals`, and never touch ARA objects or the message thread. A document controller
  that goes away drops its queued jobs (they never run, so it does not wait behind other documents' work in the
  shared pool) and waits at most 3 s for the running ones.
- **Snapshots**: a finished job publishes an immutable `CorrectedRender` (audio at the source rate) and, for every
  playback rate a renderer is prepared at, a rate-converted copy; the original audio gets rate-converted copies too.
  Copies live in three slots per region and kind (one per rate in use, e.g. the song rate and an export rate), so a
  bounce at another rate does not throw away the song-rate result. Publication is an atomic pointer swap under the
  region's job mutex, together with the check that the hash is still the wanted one (a late job never replaces a
  newer render); replaced snapshots are released by an epoch-based reclaimer on a worker, never on the audio thread.
  An identity plan stores no audio and plays the original (so 0 % or the stub is bit-exact at any rate).
- **Renderer**: never blocks, allocates or reads the host. Per region: the correction for the current inputs
  (including head/tail; its copy at the playback rate when rates differ); in real time, while a new correction is
  made, the previous one if it was made for the same placement of the event (only parameters or the reference
  changed); else the original from the source cache (bit-exact; the rate-converted copy when rates differ, and until
  that is made a conversion in the block with a short kernel, `Resampler::processLight`); else silence (real time).
  Whenever an event goes on with other audio than in the block before (원본 / 자동 / 최종, a new render, the first
  correction), real time crossfades over 5 ms. In `Realtime::no` the renderer first lists what the block needs and is missing, inside the
  edit gate, then does it on its own thread outside the gate (reads, the correction, rate copies; it claims a job
  that is still queued, or computes its own, and never waits for a worker), then copies inside the gate. A host edit
  that begins meanwhile waits only for a block copy. While the host edits the graph (`willBeginEditing` …
  `didEndEditing`) renderers never touch it: a real-time block waits for the end of a short edit (at most 0.5 ms and
  a quarter of the block, 1 ms per edit cycle for all blocks together) and is silent during a longer one. A bounce that had to use uncorrected audio or
  silence anywhere shows a warning in the editor until the next complete bounce.
- **Roles**: stored on every audio modification (ARA persists nothing per track) with an epoch that grows with every
  choice. A song is opened from them: the latest choice on a track's events decides, then the votes of events not shared
  with another track; ties go to "target". Among tracks that claim the reference the latest choice wins, then the previous
  reference, then unshared votes, then the top-most track. With no choice anywhere the top-most track is the
  reference. A click on a track whose only event is shared with another still makes it the reference. After resolving, the
  unshared events of a track with a chosen role store that role (the host is told).
  - While the song is open the track itself keeps its role (`trackRoles`, message thread), whatever happens to its events:
    deleted, replaced, all moved away, brought back by the host's undo. What is put on it takes its role: moved, copied,
    new, or pasted from another song. While the chosen reference track is empty there is no reference and nothing is corrected; the status
    line names the empty track (`emptyReference`).
  - The reference goes along only when nothing is left of what the track had: all of its events on another track that has none
    of its own (`NazoriPlaybackRegion::lastTrack`: the track an event was on at the last resolution). Then an event put on
    the track it left is a target. Dragged onto a target's track with events of its own, the reference is given up: the
    chosen track is empty then.
  - A host may drop a track without events: a new track of the gone reference's name takes its role, unless another reference
    was chosen meanwhile (`goneReference`).
  - Where the track overrules what its events store (a shared copy of an event chosen later as a target, say), its own events
    store its role with that age, so the song opens as it was.
  - An archive of this song restored into events that were there before decides by the roles it brings, as at opening
    (`forgetTrackRoles`).
  - Not kept: a song stored while the chosen reference track is empty does not remember it; a reference track of nothing but
    shared copies is found again by the top-most rule.
- **A track's mix** (`TrackMix`, core/Archive.h): the shares of the three strengths a track takes, from the bars on its row.
  Like the role it is stored on every modification of the track (blob "NZMX", with an epoch: the latest choice wins, an event
  moved onto the track takes the track's), and `buildCorrectSpec` multiplies it into the event's parameters
  (`TrackMix::applyTo`). A change is a step of the edit history; one drag of a bar is one step. A modification that is on several
  tracks (a shared copy) stores the mix of each of them by the track's name and place; a track of nothing but such copies takes
  its own back from there.
- **Doubles, harmonies and the song's keys** (`docs/harmony.md` 5): `TrackMix::harmony` is the button 자동 / 더블 / 화음 of the row, stored in a blob of
  its own ("NZHM") with the song's keys. A record without it is from before 1.3 and its track a double. The keys belong to the document
  (`SongKeys`, `settleKeys`, `setSongKeys`); a job carries those of its own stretch of the song. They are part of a take's hash only where its
  correction can depend on them (`CorrectSpec::withKeys`, `plainHash`): a song of doubles does not see them. A bounce that starts before they are known finds them
  itself (`lookForKeys`, `settleSong`); what an event wants is then decided anew, and `collectBounceWork` returns false until it is.
- **Host communication**: a 30 Hz message-thread timer sends `notifyContentChanged` for regions with new renders
  (samples affected; also when head/tail change), for modifications whose stored state the plug-in changed (role
  edits, inherited roles, parameters, pasted states that now differ), and the merged analysis progress of each source
  (`notifyAnalysisProgressStarted/Updated/Completed`, balanced, ascending).
- **Persistence**: `doStoreObjectsToStream` writes one record per modification the filter names, with the analyses
  of its target events (the event's take and the reference window it was aligned to; about 1.7 KB per second of
  target, 507 KiB for a 5-minute take; none for reference events without edits; while an event is still being worked on, the
  analyses the song had); `doRestoreObjectsFromStream` maps archived IDs through the filter, sends no notifications,
  makes the analyses available by the content hash of their takes (a job validates them against the audio it read:
  changed audio is analysed again), and refuses corrupt or newer data (everything keeps its defaults). New analyses
  in the stored state are announced to the host once ("nothing affected"). The alignment is not stored: re-aligning
  is cheap (0.5 s for a 5-minute pair, 0.9 s for a 5-minute event with its recording beside it) and gives the same
  result (`docs/engine.md`). Parameters are document-wide
  in v1 and stored in every record. A restore
  into a document whose modifications were all created in this edit cycle, or in which nothing was chosen and from which
  nothing was stored yet (loading a song, also when the host restores in a later edit cycle), takes the archive's
  parameters and document ID; a restore into an existing document (paste, import) keeps the document's parameters
  and tells the host about the pasted records that now differ. Roles from another document are not taken over: a pasted
  event has the role, the key and the mix of the track it is put on.
- **Test entry point**: the plug-in exports `NazoriTest_Command (documentControllerRef, command, reply, size)`, which
  does nothing unless the environment variable `NAZORI_TEST_HOOKS` is set. It runs the editor's own calls
  (`setTrackRole`, `setParams`, `setComparing`) and reports the document's state, so `NazoriAraHost` can test those
  paths without a mouse; `ui ...` uses the open window's own fields, keys, drags and buttons
  (`NazoriAudioProcessorEditor::uiTest`). With `NAZORI_TEST_HOOKS` and `NAZORI_TEST_READ_BADALLOC` set, every audio read's allocation
  fails (out-of-memory test). `NAZORI_TEST_SETTINGS` names the settings file (theme, view), so that a test never reads or writes the
  user's. All are compiled out with `-DNAZORI_TEST_HOOKS=OFF` (default ON, as the tests need
  them); use that for a release build.

## The window

- **Letters** are measured in em px at a UI scale of 100 % (`frameFont`; a JUCE height is 1.33 times that in this font). Simple: names 18 or more,
  values 20, captions and the hint bar 15. Full: names and values 14, the hint bar 15. Track rows: names 14, the rest 13. Outside the note editor nothing is
  smaller than 13. Boxes and rows are made for the letters: where a text has no room it has a shorter form, it is never squeezed. `NazoriUiShot ... frame` measures all
  of it, and the contrast, and that everything fits with letters 12 % wider.
- **The hint bar** has two lines below a width of 1380 px and one from there on; every hint fits (`MainView::hintFits`).
- **Size and UI scale.** The chosen scale (`chosenScale`, 75 to 200 %) is saved on the computer. The window opens, and asks for a new size when the
  scale is changed, at 1040 x 640 times the scale, no larger than the work area of the screen less 80 px for the host's title bar (`openingSize`).
  Whatever size it gets, it is drawn at the chosen scale or at the largest one with room for the smallest view, 900 x 330 (`fittingScale`); the settings
  menu says so. A host may keep its panel's size when it is asked for another one, and need not say so: 0.5 s after asking, the window takes
  the size of what holds it (`takePanelSize`).
- **The settings file** that exists but cannot be read is read again once a second, up to five times. A change made before that writes every value the window
  shows. "nan" is no scale.
- **Knobs, bars and number boxes** (`mouse::FineSlider`): Ctrl, Cmd or Shift moves finely, small wheel messages add up to a notch, the wheel does nothing
  during a drag, and 0.7 s of rest end a run of the wheel as one step of the history (`kGestureMs`). With 연동 on, the two amounts keep the distance they
  had when the drag or the run began, also when one of them was at an end meanwhile. A right or a middle click changes nothing.
- **Typed numbers** (`typedNumber`, for every box of the window): the first number of the text; full-width digits are digits, every kind of dash is a minus, a comma
  is a decimal comma. A comma or a blank separates thousands only where exactly three digits follow and the value goes to 1000 or further (the note editor's
  cents and ms), or a decimal point comes after them. A text without a number changes nothing.
- **The track list** brings a newly selected track into view, and keeps it there when the size changes. Beside the note editor it is narrow and can be widened
  at every size; without the room for both it lies over the editor's left part until it is folded back. A bar's line stands at its value; where a name or a
  number is written there, only the line's ends show, above and below the letters.
- **Listening** to the original, or to the automatic correction alone, is marked by a red ground with white letters in both themes; a click ends it.
