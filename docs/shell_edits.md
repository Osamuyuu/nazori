# The note editor in the shell (`Source/`, phases E2-B and E4)

What the plug-in shell does for the note editor of `DESIGN_edit.md`: it keeps the edits, maps the editor's commands
onto them, keeps the undo history, renders the edited regions, consolidates them, plays them (three compare modes,
a swap crossfade), and stores everything in the ARA archive. The engine side (`applyEdits`, `renderRegion`,
`describeNotes`, `noteFreeRoom`, `RenderRefs`) is in `core/Engine.h` and `docs/edit.md`. The view is in
`Source/NoteEditorView.*` and `Source/EditorView.*`. Measured results are in section 7. The P2 features
(DESIGN_edit 2.3 F1-F9: gain / mute, formant, transition speed, 음정 맞춤, key / scale, time handles and attack,
per-note 디테일, the track view, blob heights) are in section 9.

Files: `Source/SharedState.{h,cpp}`, `Source/PlaybackRenderer.{h,cpp}` and `Source/DocumentController.{h,cpp}`
(the editor API is in that header), `core/Archive.{h,cpp}`, `tools/NazoriAraHost.cpp` and `tests/check_shell.py`
(H24-H32; P2: H33-H36).

## 1. The controller API (message thread)

The editor names an event by its `juce::ARAPlaybackRegion*`. The controller only compares the pointer with the
document's active regions, so a stale pointer is harmless.

| call | what it does |
|---|---|
| `setEditorEvent (region, owner)` | the event the editor shows (nullptr: none / closed) and the window that shows it (several can be open: the one used last decides). Its jobs keep the plan's layers (`Job::keepLayers`). A target without a reference gets a manual-only job, an event of the reference track a job for its notes only (section 3). The 자동 render of its track is made in compare mode 1 and dropped on nullptr. A preview left by a drag in the event shown before is dropped |
| `getEditView (region)` | the complete `ui::EditView`, cached until something it shows changes (cheap to poll) |
| `applyEdit (region, cmd)` | a committed `ui::EditCommand`: one undo step named `cmd.label`. Answers `applied`, `unchanged` (everything was as asked already), `refused` (not possible now: the event was trimmed and its new notes are not there yet, unknown note, read-only edits), `notStorable` (`edit::checkEdits` or the blob's encoder refuses the result: it is not made, because a song that cannot store it would lose every edit of the recording) or `tooNear` (a split less than 32.5 ms of the recording from an end of its note: the notes found next would take the note's end for it); the drag's preview is dropped unless it was applied |
| `previewEdit (region, cmd)` | a drag's preview (no undo step). The newest serial wins and `Kind::none` drops it. At most one re-render per 100 ms; a later call waits for the timer |
| `canUndo / canRedo`, `getUndoLabel / getRedoLabel`, `undo / redo` | Nazori's own history (5.5): one per document, 500 steps / 64 MB |
| `setCompareMode (0 / 1 / 2)`, `getCompareMode` | 원본 / 자동 / 최종 (real time only). `setComparing (bool)` = 0 / 2 |
| `stepEvent (region, ±1)` | the previous / next active event of the track in song order (nullptr: none) |
| `getNoteRoom (region, note, EditNote&)` | one note's free room, computed now (`noteFreeRoom`), through `ui::setNoteRoom` |
| `TrackInfo::editedNotes / manualOnly` | the row's "편집 N" / "기준 없음 · 수동 편집만" |

`EditView` contents:
- notes: from `JobResult::notes` / `RegionResult::notes` and `describeNotes`, i.e. u spans, auto spans, centres,
  pinned bits, the drift / vibrato start %, and the pinned values from the edits;
- ghosts and protected areas (t and u);
- orphans (`EditReport::orphans`);
- curves resampled to output time: original / corrected at t + applied, the reference at t + displacement, and the
  timing band displacement − applied;
- the flags (`noReference`, `shared`, `applyFailed`, `editsUnreadable`, `automaticPending`, lost seconds).

The free room of every note is filled only when notes × grid points ≤ 400,000 (two or three compositions per note).
Otherwise the editor asks `getNoteRoom` for the notes it moves.

`revision` follows the editor's protocol. It is the committed revision once the published composition shows the
committed edits; that includes a commit equal to the drag's last preview, which is not rendered again.
`previewSerial` is the serial of the preview the composition shows.

While the newest committed edits are still being rendered the view shows the notes from before them: `pending` is set and
every note says how far those edits put it (`aheadCents`, `aheadOnset`, `aheadEnd`). A key or a drag goes on from there,
so ten arrow keys in 0.3 s are ten steps, also after an undo or an edit in another window.

- What an edit did not get (the window says each once, with the edit that caused it: `NoteEditorView::checkAsked`):
  - `EditNote::placeMissed / lengthMissed`: a place or length set by hand that came out more than 10 ms off (the notes
    beside it left less room). Not compared at an end that the event's border has cut.
  - `EditNote::centreMissed` (cents, 0 = none; from `EditReport::limits`, `centre`, above 5 c) and `strengthMissed`
    (`timingStrength`, above 10 ms): the pitch or the own timing strength that the notes beside it did not leave.
  - `EditView::areaMissed` (`protectedArea`): a protected area whose timing a neighbour's move has changed.
- `EditNote::transitionWorks`: off at a legato join whose step does not stand out of the two notes' own movement: no
  speed would change anything there. It is the engine's `NoteState::transitionAvailable` (`edit::speedApplies`).
- A note that the event's border has cut (`cutByBorder`) shows what is left of it, its time handles only when they lie
  inside that.

## 2. The edits

- **Per audio modification, in source time.** `ModificationEdits` = `edit::StoredEdits` (the TakeEdits fields in
  source seconds, revision, segmentation algorithm, rate), plus a blob kept verbatim when it could not be used.
  - It lives on `NazoriAudioModification`. Shared copies of an event play one modification, so they share the edits.
    A cloned modification ("Separate Shared Copies") starts with a copy.
  - The effective edits (the drag's preview while one runs, else the committed ones) are mirrored in
    `ModificationShared::effective ()` (locked), because bounce threads build job specs too.
- **Per event (take = the source range from the raster step the event starts in to its end, `takeSamplesOf`).** Every
  item overlapping the EVENT is shifted by −(start of the take) (`TakeEdits::shifted`, output times included) and made
  canonical (`takeEditsOf`). An edit keeps the span of the whole note it was made for, however the event is trimmed or
  split: the engine lets what is left play as that part of the note did (DESIGN_edit 5.2, 7.4).
  - A command is applied to the take's edits and merged back (`mergeTake`). Items the command leaves as they were
    become their original source items again (no round trip through take time), so an untouched edit never changes
    its hash.
- **The correction's hash** = the non-edit inputs (`baseHash`, exactly the hash of before the editor), mixed with
  `TakeEdits::hash ()` when the take has edits. An unedited event's jobs are unchanged.
- **Commands** (`commandOnTake`):
  - notes, through the oracle's own commands, so P1 and P2 bits bind and combine as `edit.py` does (`noteChangesOnTake`):
    first `edit::resetNote` for every change's `reset` bits (a timing reset also drops the time handles, the macro's flag
    goes with the last pitch pin), then ONE `edit::editNotesCommand` with the `set` bits of all of them on the plan the
    owner sees (a note whose end moves takes the pinned onset of the note that touches it along, handles move with their
    note, a pitch pin set by hand clears the macro's flag; the result does not depend on the order of the notes), then
    `edit::transitionCommand (i - 1, κ)` for `transitionIn` (section 9); an edit left empty is removed. An existing edit
    keeps the span it was bound with;
  - `edit::splitCommand` / `mergeCommand`, both with the plan and the layers of what the user sees, so what plays stays
    where it is;
  - separation: a makeSoft / makeHard boundary edit, replacing one within 20 ms;
  - protect / resizeArea / unprotect: output times mapped through the published final plan (`inputTimeAt`);
  - resetBoundaries / resetEvent / resetTrack: resetTrack edits every event of the track, one undo step over every
    modification it changed;
  - clearOrphans.
  - The notes and the plan are those of the event's published render, and only while that render is of the event's present
    take: right after a trim there is nothing to edit until the new render is there (`editStateOf`), because the same take
    time would be another note.
- **Undo / redo**: `EditStep { label, [(modification uid, before, after)] }` with immutable snapshots.
  - A new edit clears redo. Undo / redo set the snapshot again with a new revision (the audio follows the content
    hash, so the exact previous audio comes back).
  - A step is taken only for events that are in the song (`isInSong`). One whose events are all deleted, or in the host's undo
    history, is passed over: undo takes the next older step that changes something, and `canUndo` / `getUndoLabel` tell of that
    one (`nextStep`). It stays in the list and is next again once the host has brought its event back.
  - Of a step over several events the part of an event that is away stays in the list as a step of its own (`history` counts
    these: `skipped`).
  - The key / scale of an event is not part of an undone note edit (9.3).
- **Host notification**: a committed change, undo or redo tells the host once (`notifyContentChanged`, samples
  affected). A drag's previews tell it nothing.

## 3. Jobs

- **Full correction** (`makeCorrectTicket`, the pool):
  - The Job gets `edits`, `keepLayers` (the event the editor shows), `noReference` (manual-only), `refs` (section 4)
    and the event's `EditWorkspace` (`RegionShared::workspace`, try-locked; never held while publishing).
  - The published `CorrectedRender` carries the chunked audio, `consolidated = true`, `baseHash / editsHash / revision
    / previewSerial`, the `RenderEditState` (the final plan with its layers, notes, ghosts, report, take edits) and
    the `EditBase` (the take's samples and context, both analyses, the alignment, the target octave spans, the take's
    references).
  - Consolidations, enrich jobs and 자동 renders are "quiet": they do not show 분석 / 렌더링 for a region whose audio
    already plays.
- **Region job** (`makeRegionTicket`, the interactive lane: one thread per process; a newer job of a region cancels
  its older one):
  - It runs when the published render has an `EditBase` and layers for the same `baseHash` and placement, with valid
    references, and is not the identity.
  - `renderRegion` composes on the published plan's layers. The patches are spliced (`splicePatch`) into copies of the
    32,768-sample chunks they touch; every other chunk is shared with the published render.
  - The edges beyond the event follow the new plan, the curves and edit state are the new ones, `consolidated = false`.
  - It publishes only if its hash is still wanted and the published render is still the one it patched.
  - `fullRenderNeeded` or a failure sets `fullNeededHash`, and the full correction takes over. A failure also sets
    `applyFailed` (the view's 편집 반영 실패), while the old audio keeps playing.
  - The memory of each sub-take render counts in the `MemoryGate` and never waits.
- **Rate copies**: a corrected render is converted to a playback rate in blocks of 4,096 outputs on a grid fixed by
  the copy. Each block is gathered from the render, starting at a whole sample derived from the block alone, so a
  block comes out the same bit for bit whether the whole copy is converted or only the blocks a patch reaches. A
  region job patches the copies of the render it patched: only the blocks within the filter's reach of a changed
  sample are converted again, and the other chunks are shared.
- **Following an edited reference** (`CorrectSpec::from`, in `makeCorrectTicket`): the published render of a target and
  the wanted one have the same `followKey` (every input but the reference's edits and the take's own), so the job is given
  the published plan (`Job::published`) and the engine may answer with patches. They are spliced into the published audio
  and its rate copies as a region job's are, `consolidated = false`; `RegionShared::followPatches` counts them. The host
  is not told and no references are stored. The consolidation below follows 1.5 s after the reference's last edit.
- **Consolidation**: 1.5 s after an event's last edit, while no drag runs, `scheduleWork` runs the full correction of
  the same edits with the same frozen references on the pool. It is published as consolidated if its hash is still
  wanted.
- Consolidations and enrich jobs wait until all of their audio is there (`Built::ok`): the current render can be right while
  a reference that was in the host's undo history is being read again.
- **Bounce** (`collectBounceWork`): a bounce takes only a consolidated render of the wanted hash. Otherwise the bounce
  thread makes the full correction itself (or claims the queued consolidation), so a bounce equals what a reload
  plays.
- **Enrich**: the event the editor shows has a current render without layers, made before it was selected. That
  render is made once more with `keepLayers`, flagged once per hash, so the edits can be region-rendered.
- **자동**:
  - In compare mode 1 the events of the editor's track get a render of `TakeEdits::automaticPart ()`, i.e. the
    strengths, protected areas and boundaries without the pins (DESIGN_edit 4.2, 8.6). Its rate copies are kept in
    `RegionShared::automaticCopies`.
  - Without pins it is the final render itself (`wantedAutomatic` 0). With pins only, it is the unedited correction.
  - It stays cached while the editor shows the track, and is dropped when the editor closes or shows another track.
- **Manual-only targets** (DESIGN_edit 3.5):
  - A target with no reference event under it gets a `Job::noReference` job only when the editor shows it or its
    take has edits. Otherwise nothing is analysed, as before.
  - Its hash holds the event's place in the song, as a corrected target's does: a moved event is rendered again.
  - Its state stays `noReference` (`TrackInfo::manualOnly`).
  - Its first edit renders in full (an identity render has no references), its later edits as regions.

- **Reference events** (`CorrectSpec::ofReference`): an event of the reference track is analysed alone (as `noReference`) while
  the editor shows it or when it has edits. Its edits play, are stored with the song and bounced, like a target's; the
  strengths per note do nothing there.
  - The targets follow its committed edits, not a drag's previews: `buildCorrectSpec` lists the edited events in the
    window (`CorrectSpec::EditedRef`, part of the correction's hash), the job makes the plan of each from its take and its
    edits once for all targets (`EditedPlans`; no render of it is needed) and hands the engine what the plans moved
    (`makeReferenceMoves`, `Job::referenceMoves`; `docs/engine.md` 17). So a bounce that comes first computes the same.
  - 자동 keeps the reference's edits: they are part of what the targets follow.

## 4. Frozen take references (DESIGN_edit 9.1 step 7)

- **What is kept.** A modification keeps the references its takes were rendered with, one entry per set of non-edit
  inputs (`ModificationShared::refs`, by the key below; until 2026-12-25 one entry per target take, see "Why several").
- **What the archive holds.** The entries of the corrections that play, one per event (events of the same take under the
  same inputs share one).
  - `scheduleWork` collects their keys and calls `keepRefs` once every event of the modification has the correction it
    keeps: published for the inputs wanted now, and what the events beside it get is known (`CorrectSpec::edgesOpen`).
  - Until then the archive holds what it held before; an entry made in the meantime is known to the session only, unless
    the archive has none for its take. So a song that was just opened stores what it was opened with while it still works.
- **Earlier entries** stay for the session (not in the archive): four for each one in use and 64 more; none that was made
  or found since the last `keepRefs`.
- **The key** (`takeRefsKey`) uses only values that are the same after a reload: the target and reference analyses'
  content hashes, the content hashes of the two context sides, the parameters, the offset, the engine version,
  `noReference`, which edges hold their sound (`Job::holdHead / holdTail`) and the reference events' ranges (the gate's
  extent, so a reference event that is trimmed makes new ones).
- **Use.** A full job looks the references up by that key.
  - If they are there, it passes them as `Job::refs` (frozen).
  - If not, its render makes its own, which become the take's references when that render is published. This happens
    after a non-edit input changed to a value it did not have before in this session, or for the take's first render.
- **Why several.** With one entry per target take, inputs that hold for a moment only replaced the references for good,
  and the next render of the edited take made others: the correction of an event cut out beside one that turned out to be
  played as recorded (its held edges are part of the key; after a reload the neighbour's outcome is not known at first), a
  knob tried and put back, one passage used in several places of the song. An opened song then sounded different from
  before it was saved (up to 0.014 of full scale in 3,839 samples in H59) and was marked as changed.
- **Who uses them.** Region jobs use the references of the `EditBase`, i.e. those of the render they patch. A target
  that follows an edited reference keeps those it had before the edit: the reference's edits are not part of the key. They
  are stored with the song although the take has no edits of its own (`ModificationShared::followsEdits`), since the opened
  song could not make them again.
- **Not stored.** 자동 renders never store references, so the 자동 and the final render cannot decide them in a
  race.
- **Result.** Patches, consolidations and a reloaded song all render with the references of the last full render
  that a non-edit input made.

## 5. Archive (`core/Archive`)

- **The record gains two optional fields after `documentId`:**
  - `u32 editsSize + bytes`: the committed edits as an `edit::encodeBlob` "NZED" blob, or a blob kept verbatim;
  - `u32 refsSize + bytes`: a take references bundle,
    `"NZTR" | u32 1 | u32 n | n x { u64 key | u32 size | RenderRefs::serialise () }`, written only for
    modifications with edits and for those that follow an edited reference.
- **Compatibility.**
  - Archives of earlier builds end before these fields and load with no edits.
  - Earlier builds read our records and skip the fields (they drop the edits if they store the song: T8).
  - `kArchiveVersion` stays 1.
- **Restore** (`decodeBlob`):
  - ok: the edits;
  - newerFormat: the blob kept verbatim and written back unchanged, the modification read only (`EditMode::readOnly`;
    edits refused);
  - corrupt: ignored, the blob kept and written back until the user edits that event (the first edit replaces it),
    `EditView::editsUnreadable`.
  - The take references bundle is restored into `ModificationShared`.
- **Change notices.** The "stored analyses changed" check (`storedBundleHash`) includes the references when there are
  any. An unedited song's notifications are exactly as before.

## 6. Playback (`PlaybackRenderer`)

- **Chunked reads.** `CorrectedRender::audio` and `RateCopy::audio` are `ChunkedAudio` (immutable chunks of 32,768
  samples per channel). `put` copies run by run, with no allocation on the audio thread.
- **Compare (real time only).**
  - 0 plays the original.
  - 1 plays the 자동 render once it is ready, and the final one until then.
  - 2 plays the final render.
  - A bounce always plays the final render and takes only consolidated renders.
  - When the note editor goes away (`setEditorEvent (nullptr)`: its × or its window's destructor), mode 1 becomes 2,
    since its render is dropped and no window shows the switch any more. Mode 0 stays (the A/B toggle, as before), and
    so does mode 2 (H37).
- **Switch crossfade.**
  - What a region can play is a `Voice`: the original, a render, or a render's rate copy. When the voice of a block is
    another one than in the block before, the renderer crossfades to it over 5 ms: out = (1 − w) old + w new, with
    w = 0.5 − 0.5 cos (π (i + 0.5) / L) and L = round (0.005 R), in double. This covers a replaced render, 원본 / 자동 /
    최종, and the first correction (or a finished rate copy) taking over from the original.
  - `RegionShared::publishCorrected` keeps the replaced snapshot and its rate copies as `fadeFrom` for 250 ms (the timer
    drops it), so the old voice still exists.
  - Up to 32 regions per renderer are tracked, only those the block reaches (least recently used); after a jump of the
    song position nothing fades; a bounce keeps no such state.

## 7. Tests and measurements

New directives:
- `NazoriAraHost`: `edits ID FILE`, `edits-json ID FILE`, `refs ID FILE`, `do store LABEL [FILE]` (prints
  `edits=` / `refs=`), `do wait-edit / wait-consolidated LABEL TRACK N [TIMEOUT]`,
  `do render-swap NAME ID TRACK N AT CMD...`.
- Test commands: `select`, `edit`, `edit-preview`, `undo`, `redo`, `history`, `compare-mode`, `step`, `edit-state`,
  `notes`, `editview`.
- `NAZORI_TEST_DUMP_JOBS` also writes `<job>_edits.json` (take time), `<job>_refs.nzrr` and the flags `keep_layers`,
  `no_reference`, `edits_hash`, `refs_hash`. `check_shell.py`'s `cli_for_job` passes them to NazoriCli (`--edits`,
  `--refs`, `--keep-layers`, `--no-reference`).

Results (2026-12-23, `build_e2b`, real engine `real-0.6-edits`; the 6 s H22 sung pair unless noted):

| test | result |
|---|---|
| H24 edits = NazoriCli | after the consolidation, real time, bounce and 64-bit pass equal NazoriCli `--edits --refs` on the dumped job bit for bit, for one edit and for six kinds of edits (pitch, time, strengths, protected area, vibrato, drift). A bounce right after an edit gives the consolidated result bit for bit. The region patch (one window of 1.74 s) is the old render bit for bit outside its window; inside it differs from the full render in 12 samples, at most 5.3e-9 of the peak. The patchwork of six patches is within 1.1e-8 of the peak. Edit to published patch: 17-31 ms |
| H25 undo / redo | undo restores the previous audio bit for bit (after consolidation), redo restores the edited audio. Previews report their serials, a commit equal to the last preview renders nothing new and bumps the revision at once, a dropped drag plays the committed edits |
| H26 archive | a reload plays what was heard before saving (bounce and real time bit for bit), with the same references, and stores the identical archive without notifying the host. A previous build's song loads. Unreadable edits are ignored and written back until the first edit. A newer Nazori's edits are read only and kept verbatim |
| H27 shared copy | both events of one modification render the same edits (= NazoriCli for each) |
| H28 compare | 원본 = the recording bit for bit; 자동 with pins only = the unedited correction bit for bit; with a per-note strength = NazoriCli on the 자동 job; 최종 = edited; a bounce in mode 0 / 1 = 최종; closing the editor drops the 자동 render |
| H29 manual-only | analysed only when shown (0 analyses before, 1 after), no ghosts; the edits play and equal NazoriCli `--no-reference` bit for bit |
| H30 5-minute take | 7 pitch edits on a 300 s pair, edit to published region patch (patches of about 1.74 s; the budget of DESIGN_edit 10.2 is 150 ms):<br>• alone: 26.8 / 27.0 / 27.4 / 27.4 / 27.6 / 28.3 / 28.5 ms (best 26.8, median 27.4) at CPU load 38 % mean / 74 % max (`typeperf`);<br>• in the final full run: best 26.9, median 28.1, max 30.0 ms at 46 % / 65 % |
| H31 swap crossfade | the old snapshot bit for bit before the swap, the new one after 240 samples (48 kHz), the 5 ms raised cosine in between equal to the formula (0 difference) |
| H32 44.1 kHz song over 48 kHz sources | the patched rate copy equals the old copy outside the patch's reach and is within 4.2e-8 of the peak of the consolidated render's copy (15 samples differ). A bounce right after the edit equals the consolidated copy bit for bit |
| H59 references kept (2026-12-25) | a song with edited events beside one that is played as recorded, with separate copies of one recording, with one passage used seven times, saved and opened again: bit for bit the same sound from the first bounce on, the identical archive while it still works and after, no change told to the host; the same after a knob was tried and put back; the references equal those of the same events without edits. 44.1 kHz recordings in a 48 kHz song that play as recorded: bit for bit the same too (the conversion counts its positions from a sample that depends on what the event plays, `conversionOrigin`, not from the first one that was read) |
| H67 edited reference (1.1.0) | a note of the reference 200 cents up, one 60 ms later, one 9 dB softer: the reference plays them and both targets are corrected to them by themselves, equal to NazoriCli with the reference's moves bit for bit; the notes beside them stay; a song opened again is the same, and undoing everything gives the first sound bit for bit |
| H68 levels, octaves (1.1.0) | a double 0 to 6 dB softer than the reference comes within 1.5 dB of it note by note; a take an octave below, and one with only its second half below, are in tune in their own octaves; a take that sings other notes is corrected too |
| H70 tracks of nothing but shared copies (1.1.0) | two tracks whose only event is the same modification keep a mix each, also after the song was opened again, whichever event comes first; a copy of the reference's own event plays the gain of an edited note once |
| H71 a reference moved as a whole (1.1.0) | every note of the reference 0.3 s later by hand with a largest shift of 100 ms: the target follows, and nothing says that it is too far off |
| H72 a phrase that is not followed (1.1.0) | the reference sings one note under a phrase of five: the phrase stays as it was sung, from its first note on; the note over the reference's says 기준 소리 적음, with its distance, and takes the reference's pitch with [기준에 맞추기] |
| H74 strays (1.1.1) | 42 ms of 185 Hz in the gaps between the notes: the analysis hears a pitch there, the note view draws none of it (`ui::hideStrays`: shorter than about 50 ms, alone, more than seven semitones from both neighbours, without a note of its own) |
| H75 edits without a reference, moved (1.2.0) | an edited event of the reference and one of a target with nothing under it, moved by +2 and -2.5 s: bounce, playback and an export at another rate as before the move, bit for bit. 1.1.1 played wrong audio or silence in all of them when the recording's rate was not the song's, and in the export when it was |
| H77 the key of a track (1.2.0) | a note's change undone and redone after its event was moved onto a track with a key, an event whose own track's key was set later moved there, one pasted from another song: the track keeps its key on all its events |
| H78 the reference read again (1.2.0) | the reference's event back from the host's undo history, its audio not read yet, while the note editor opens a target: the target's correction afterwards bit for bit as before (1.1.1 made it against silence and kept it) |
| H79 the track view of 300 events (1.2.0) | looked at again while nothing changes, no event's view is made again |
| H80 undo with deleted events (1.2.0) | the event edited last deleted (for good, or into the host's undo history): the next older edit is undone at once and named by `getUndoLabel`; the event back, its own edit is next again; a step over two events with one of them away is undone in two parts |
| H81 the Simple view (1.2.0) | the plug-in's own window in a host: opens in Simple with nothing saved; the switch changes both open windows, is in the settings file, is no step of the history, tells the host of no change, and what plays is the same bit for bit; two settings of the full view are counted, not while they have no effect |
| H82 the host decides the panel's size (1.2.0) | a host that keeps its panel whatever the plug-in asks for: 1902x402, 1040x640, 1040x330 and 700x300 at 75 to 200 %, the window is as large as the panel, the settings button and the hint bar are in it; in a larger panel the chosen scale counts again |
| H83 the chosen reference track without an event (1.2.0) | the status line names it, until there is an event on it again; without a choice it is never said |
| H84 to H88 harmony voices and the song's keys (1.3.0) | `docs/harmony.md` 7 |
| H73 음정 맞춤 on the reference (1.1.0) | every note of a reference 28 cents sharp put on its semitone at once: the target follows within 5 cents; undone, both as before bit for bit |
| H69 following by patches (1.1.0) | after each edit of the reference two targets (48 and 44.1 kHz in a 48 kHz song) play patches: bit for bit as before outside them, equal to the full correction that follows, also patch on patch, after an undo and in a song that was stored and opened; a bounce is the full correction. On 15 pairs of joined singing (46 to 70 s) with 166 random edits of the reference, 156 went by patches, at most 2.8e-8 of the peak from the full correction |

## 8. Open issues

- Layers and the `EditBase` are kept for every event with edits and for the shown one (about 70 + 16 bytes per grid
  point, plus the workspace's ~100 bytes per point for the shown event). There is no LRU over them yet
  (DESIGN_edit 10.2: 256 MB). The track view (section 9) adds every event of the editor's track, and a render keeps
  its layers after the track view is closed, until the event is rendered again.
- An event that never gets the correction it keeps (its audio is missing, its correction fails, its track is the
  reference) keeps every reference entry its modification had in the archive (`keepRefs` waits for it).
- The free room is not filled for long takes (the editor asks `getNoteRoom` at a drag's start).
- The 자동 render is made for the editor's track only, not for every edited event.
- Per-edge free room (E2-A's `NoteRoom::onsetEarliest` ...) reaches the view through `ui::setNoteRoom` (E2-C's).
- (P2) 기준에서 찾기 without a reference uses the take's recorded note centres (duration weights), not what plays after
  manual pitch edits.
- (P2) A scale set on a track while one of its modifications is shared with another track is not written to that
  shared modification (as roles): such a copy keeps its own scale.

## 9. P2 (phase E4, DESIGN_edit 2.3 F1-F9)

### 9.1 API (additive)

| call | what it does |
|---|---|
| `getEditFeatures ()` | the `ui::feature` bits the controller takes: `feature::all` with the real engine, 0 with the stub |
| `getAttackRange (region, note, EditNote&)` | F6: the attack speeds the note can reach, computed now (`attackRange`, a few ms on a 5-minute take) |
| `suggestScale (region)` | F5 기준에서 찾기, synchronous; the answer appears in the event's `EditView::suggestions` |
| `getTrackScale (region)`, `setTrackScale (region, scale, label)` | F5: the key / scale of the event's track (one undo step) |
| `setTrackView (bool)`, `isTrackViewOn ()` | F8: the editor shows the track view |
| `getTrackEditViews (region)` | F8: the `EditView` of every active event of the region's track, in song order |
| `applyEdit` kinds `correctPitch`, `setScale`, `timeHandle`; `EditCommand::eventId`, `NoteChange::eventId` | below |

### 9.2 Commands

- **Note properties** (gain, mute, formant, 디테일, attack and the transition speed; `Kind::notes`): through
  `edit::resetNote` / `editNoteCommand` / `transitionCommand`, as in section 2.
  - `transitionIn` is the transition INTO the note from its legato predecessor. The shell calls
    `transitionCommand (i - 1, κ)`, which stores κ on note i; nothing happens across a hard separation. A slow speed does
    not reach past the middle of either note: `ui::range::reachedTransition` is what it comes to about (50 % -> 0.59,
    25 % -> 0.41, medians of 94 legato steps of public recordings).
  - Mute is a flag (set: `set` bit, cleared: `reset` bit).
- **음정 맞춤** (`Kind::correctPitch`, F4): the engine's `correctPitch` with `edit::PitchMacro` from `cmd.macro`.
  - The selection is the notes of `cmd.changes` when `macro.selectionOnly`, else every note.
  - The ghosts are the published render's.
  - The scale target and the tuning come from the track's scale (`hasMask` unless none / chromatic).
  - Only an engine without the macro (`notSupported`) falls back to the pins the editor computed (`cmd.changes`),
    flagged `macroPitch`. The test command `edit-state` counts both ways (`macro_engine`, `macro_editor`).
- **Time handles** (`Kind::timeHandle`, F6): the note's handles become the change's list. The old handles are removed
  (the note's other pins stay), then each new one goes through the engine's `addTimeHandle`, which pins the note's
  ends where they play. An empty list removes the handles. Of a note that the event's border has cut the list only holds
  the handles inside what is left; those beyond the border stay.
- **Key / scale** (`Kind::setScale`, F5): no take edit; `setTrackScale` below.
- **Track view addressing** (F8): `NoteChange::eventId` (or `EditCommand::eventId` for a whole-event command) names an
  event of the shown event's track. The id is `EditView::eventId`, a hash of the region; 0 means the shown event.
  - The command is split per event, each event's part applied to its own take (its own published notes and plan).
  - It is still one undo step. An unknown id (the event is gone) refuses the command.
- **Blob format.** Core writes format 2 when an edit uses a property P1 does not compose (transitionIn, attack,
  formant, macroPitch). Gain and mute alone stay format 1, so a P1 build still reads them. A P1 build keeps a format-2
  blob verbatim and read only (section 5).

### 9.3 Key / scale state

- **Where.** On every modification of the track (`ModificationEdits::scale`, a `NoteGridScale` = `ui::EditScale`'s
  fields + an epoch). It is part of the immutable edits snapshot, so undo / redo restore it.
- **The track's scale is the one set last** (the largest epoch on any of its events, as roles).
  - Of the events that were on the track before, that is: one that has just come (moved, or pasted from another song) decides
    only where none of those has a scale.
  - `scheduleWork` writes it to the track's other modifications (`propagateScales`), so an event moved or added onto
    the track takes it.
  - A modification shared with another track neither decides nor takes it.
- **Setting it.** `setTrackScale` writes every modification of the track with a new epoch, in one undo step.
  - An undo / redo of that step gives the restored scale a new epoch, so it wins over the copies the other events took
    meanwhile. It leaves an event alone that has another scale by now (it is on another track).
  - An undo / redo of any other step leaves the scale as it is.
  - No audio changes and no edit hash changes.
  - The host is told with `notifyContentChanged (nothingIsAffected)` (`modsToNotifyData`), so the song is saved.
- **Archive.** A new optional record field after the references: `u32 scaleSize + bytes`, the blob
  `"NZSC" | u32 1 | u8 type | u8 key | u16 customDegrees | f64 tuningCents | u64 epoch` (28 bytes).
  - It is empty when never set, so unscaled songs store what they did before.
  - Older archives end before the field: no scale. Older builds skip it.

### 9.4 The track view

- `setTrackView (true)` makes `scheduleWork` treat every event of the editor event's track like the shown event.
  - Their jobs keep their layers: an enrich job for a current render without them.
  - Their targets without a reference get manual-only jobs.
- `getTrackEditViews` builds each event's own `EditView` (per-event cache, for as many events as the track has; an entry goes
  with its event). The editor merges them on the song timeline (`EditView::songStart`; `eventSpans` is the editor's own).

### 9.5 EditView P2 fields

- **From `describeNotes` (NoteState):** `gainDb`, `muted`, `formantCents`, `transitionIn`, `attack` (α), and `pinned`,
  which includes `macroPitch`.
- **From the bound edit:** `detail` when pinned, else the knob's (`layers->params.detail`); `timeHandles`.
- **`levelDb` (F9):** the recording's mean square over the note's voiced span (every channel), in dB against the
  event's loudest note (≤ 0, at least −100). It is computed from the take's samples in the `EditBase` and cached per
  take (`baseHash`) and note span, so a view rebuild only measures new spans.
- **`attackMin` / `attackMax`:**
  - NaN: not computed.
  - [α_min, α_max]: the reachable speeds.
  - [1, 1]: the note takes no attack anchor (its attack cannot change).
  - +inf / −inf (an empty range): computed, but no speed is placed as asked (E4-A: alphaMin / alphaMax NaN). The
    editor should show "범위 없음".
  - Filled in the view under the free room's budget (notes × grid points ≤ 400,000); otherwise on request.
- **`scale`:** the track's.
- **`suggestions`:** the last 기준에서 찾기 answer for these analyses (`baseHash`), the best three.
  - With a reference: the engine's `suggestKey` on the reference's analysis, its octave spans
    (`EditBase::referenceOctaveSpans`) and the ghosts.
  - Without one: `edit::suggestKey` on the take's own notes (recorded centres, duration weights).
  - `suggesting` stays false, because the call is synchronous.

### 9.6 자동 with P2 edits

`TakeEdits::automaticPart ()` (core, the oracle's `automatic_part`) keeps the strengths, i.e. timing / pitch strength
and the per-note 디테일. It drops every pin: gain, mute, formant, transition, attack, time handles and the macro's
pitch pins. So 자동 plays the per-note 디테일 but no gain or formant. No shell change was needed (H33).

### 9.7 Test commands and host output (P2)

- `edit TRACK N [@M] <what>`, where `@M` sends the command for the track's event M through the shown event N
  (`eventId`). The forms:
  - `gain NOTE DB`, `mute NOTE 0|1`, `formant NOTE CENTS`, `transition NOTE|-1 KAPPA` (−1: the first note after a soft
    separation), `attack NOTE ALPHA`, `detail NOTE D`, `resetbits NOTE BITS`;
  - `timehandle NOTE [FRAC DSEC]...`;
  - `macro semitone|scale|ghost CENTRE% DRIFT% [include] [all | NOTE...]`;
  - `scale TYPE KEY [TUNING]`;
  - `json` (also `correctPitch`, `setScale`, `timeHandle`, the P2 change fields, `macro`, `scale`).
- Queries:
  - `notes-p2 TRACK N`, `attack-range TRACK N NOTE`, `suggest-scale TRACK N`;
  - `scale TRACK N`, `scale-set TRACK N TYPE KEY [TUNING] [CUSTOM]`;
  - `trackview on|off`, `trackview-data TRACK N`.
  - `editview` and `edit-state` print the P2 fields (`features`, `scale`, `suggestions`, `muted`, `handles`,
    `attack_known`, `lowest_level`, `event_id`; `edits_format`, `macro_engine`, `macro_editor`).
- `ui ...` / `ui1 ...`: the first / second open window itself, used as a person uses it (fields, keys, drags, buttons,
  `view simple|full`; the list is above `NazoriAudioProcessorEditor::uiTest`). A fault between the window, its 15 Hz state and the controller shows
  in neither the controller's commands nor NazoriUiShot's fake model; `check_shell.py` H46-H48 use it.
- `NazoriAraHost` STORE adds `p2=ID:format:p1reader:scaletype:key:tuning:epoch` per record: the edits blob's format,
  what a P1 reader (format 1, P1 bits) makes of it, and the scale field. `do editor-cycle LABEL` opens the plug-in's
  editor window for a moment and destroys it (its poll and destructor run; prints `EDITOR LABEL size=WxH`).
- `check_shell.py --only NAME,...` runs chosen check functions (the full run is split this way to keep each command
  short).

### 9.8 Results

2026-12-23, `build_e4s`, real engine `real-0.6-edits` with E4-A's core/edit P2 port; one run each.

| test | result |
|---|---|
| H33 P2 kinds = NazoriCli | after each kind's consolidation, real time and a bounce equal NazoriCli on the dumped job bit for bit, for gain −9 dB, mute, formant +400 c, attack α 2, per-note 디테일 1, a time handle, and the engine's 음정 맞춤 (`macro_engine` 1). Frames changed by each kind on the 6 s pair: gain 52,042, mute 51,838, formant 47,377, attack 48,276, 디테일 54,482, handle 47,859, macro 108,893. Every edit was published first as a region patch, 21.5-44.5 ms after the edit. The formant patch (one window of 1.74 s) is the previous render bit for bit outside its window and within 3.6e-8 of the peak of the consolidated render inside (23 samples differ). 자동 with these edits = NazoriCli on the 자동 job (the 디테일 only), and differs from 최종. Gain / mute alone: a format-1 blob; from the formant on: format 2. Attack range of note 3: 0.5-1.89 |
| H34 undo / archive | undo of the scale step leaves the audio bit for bit; undo of the formant edit gives the gain edit's audio bit for bit, and redo gives the formant edit's again. The scale is one undo step and tells the host "nothing affected". Archive: a P1 reader reads the gain-only blob and keeps the format-2 blob as newer. A reload restores the P2 edits and the scale (A natural minor +12.5 c), plays what was heard before saving bit for bit, stores the identical archive and tells the host nothing |
| H35 key / track view | 기준에서 찾기 gives three keys, best first (E minor 0.506, G major 0.486, A minor 0.486 on the random-note test melody). Before the track view only the shown event keeps layers; with it both events show their notes. An edit addressed through the shown event to the other event changes only that event, = NazoriCli bit for bit. A scale set on one event reaches the track's other modification and an event moved onto the track |
| H36 legato / levels | a legato take has soft separations before notes 1, 3, 5, 8 and 10. κ 0.25 and κ 4 are stored on note 1 and, consolidated, equal NazoriCli bit for bit (κ 0.25 changes 70,260 frames, κ 4 another 56,255). The κ region patch equals the consolidated render bit for bit. F9 levels: 0 / −6 / −12 dB notes measured at 0.0 / −6.0 / −12.0 dB (10 notes) |
| H37 editor closes in 자동 | compare mode 1, then `setEditorEvent (nullptr)`: the mode reads 2, the 자동 render is dropped, real time and a bounce equal 최종 (NazoriCli with the edit) bit for bit, where 자동 had played something else. Mode 0 stays 0 (the recording bit for bit), mode 2 stays 2. The plug-in's own editor window (1040 x 640) opened and destroyed while 자동 played: mode 2 afterwards, real time = 최종 bit for bit |
| H30 (unchanged) | 5-minute take, edit to published region patch: best 26.6 ms, median 28.4 ms, at CPU load 51 % mean / 76 % max (P2 group run); in the final full run best 25.9 ms, median 26.7 ms, at 37 % / 61 % |

The final full `check_shell.py` run on `build_e4s`: 499 checks, 0 failed (the 425 of phase E2, H33-H36 65, H37 9).

## 10. The note editor's window (1.2.0)

`Source/NoteEditorView.*`. `NazoriUiShot out_prefix changes`, `input` and `letters` check what is written here.

- **Letters**, in em px at a UI scale of 100 % (`shell.md`, "The window"). Simple: tools 18 bold, the chosen note with its cents and the value beside
  a drag 20 bold, messages 15. Full: tools, names, values and messages 14. Both: the numbers at the scales and the small remarks 13. In Simple 음정 맞춤 and
  스케일 have names of 18 and values of 20, in their tall form (over the note view) and in the low one (three rows, over the toolbar and the view, where the view is too
  low), which just fits the smallest window. With another system's wider letters the low form takes the largest letters that fit, never less than 14.
- **A short row** of tools: first every button gives up to 8 px of its width away, then the five kinds of snap close up, then they become a menu, then 음정 맞춤,
  트랙 보기 and 스케일 go into 더 보기. The zoom buttons and the one that shows the whole event (a picture beside the magnifiers: the word 전체 names the view in the
  header right above) are left out where there is no room (Ctrl + wheel and H do the same). The inspector is there from a window of 900 x 440 on. Simple has the chosen note's name and cents on its row from the smallest window on, Full only where there is no inspector (a window lower than 440 px) and
  the row has room (from 1120 px of width on).
- **Marks**: the ruler's ticks, the zero line of 박자, events' edges, a drag's limits, protected areas, time handles, formants, legato joints and the breath before a
  note stand out 3 : 1 or more in both themes. A track's colour that is too close to the panel's is mixed towards the text's (`withContrast`): notes of a
  white track in Sakura and of a black one in Dark are seen. The ruler's times have as many decimals as their step needs.
- **Notes that change under the user's hands** (an undo, another window, an analysis that is done, in the track view any event's): every index the window holds
  goes to its note's place in the new list, found by event and recorded onset (`followNotes`, `notesNow`). A drag goes on when all of its notes are there and
  ends without an edit when one is gone; undo and redo end it first. What is typed or chosen in a menu is for the notes or the event it was opened on; when those
  are gone nothing changes, and the hint bar says so.
- **While a button is held on a note** the view stays: the wheel, H and Z rest (past an edge the view scrolls by itself). What the release applies is what was shown.
- **The mouse**: only the left button changes anything. Shift, Ctrl and Cmd are fine movement: a quarter on the inspector's values, a tenth on the two amounts of
  음정 맞춤. The wheel moves the view in pitch, sideways or with Shift in time; Ctrl zooms the time, Alt the pitch.
- **Typed numbers** are read by `typedNumber` (`shell.md`), as everywhere in the window: "1,200" is 1200 cents, in 볼륨 "1,5" is 1.5 dB. Without a number nothing
  changes, and the hint bar says so.
