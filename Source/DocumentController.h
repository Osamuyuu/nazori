// The ARA document controller: owns the per-object state, decides the roles, builds and runs the jobs, publishes the
// render snapshots, and stores / restores everything in ARA archives (DESIGN.md sections 1 and 8,
// research/ara.md section 10).
//
// Threads:
//   message thread  every ARA model callback, scheduleWork(), the timer that talks to the host, the editor
//   workers         read the host audio (one chunk at a time), run nazori::correct(), resample, publish snapshots;
//                   they never touch an ARA object and never wait for the message thread
//   render threads  NazoriPlaybackRenderer; real time: copies only; bounce (Realtime::no): collects the missing work
//                   inside the edit gate (collectBounceWork) and runs it on its own thread outside the gate
//                   (runBounceWork), then copies
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "../core/Archive.h"
#include "../core/Engine.h"
#include "SharedState.h"
#include "ViewState.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace nazori
{

class NazoriDocumentController;

//==============================================================================
class NazoriAudioSource : public juce::ARAAudioSource
{
public:
    NazoriAudioSource (juce::ARADocument* document, ARA::ARAAudioSourceHostRef hostRef);
    std::shared_ptr<SourceShared> shared = std::make_shared<SourceShared>();
    bool progressReported = false;      // message thread: a host analysis progress is open (Started sent)
    uint32_t progressJobsSeen = 0;
    float progressLast = 0.0f;
};

class NazoriAudioModification : public juce::ARAAudioModification
{
public:
    NazoriAudioModification (juce::ARAAudioSource* source, ARA::ARAAudioModificationHostRef hostRef,
                             const NazoriAudioModification* toClone);
    std::atomic<int> role { (int) Role::automatic };       // the stored (explicit) role; automatic = none chosen
    std::atomic<uint64_t> roleEpoch { 0 };                 // when it was chosen (larger = later); 0 = never
    Role getRole() const noexcept { return (Role) role.load(); }
    uint64_t createdInCycle = 0;                           // message thread: the edit cycle that created it
    mutable uint64_t storedParamsHash = 0;                 // message thread: params of the state the host has stored
    // the analyses stored with it (DESIGN.md 8; core/Archive analysis bundle), message thread:
    std::shared_ptr<const std::vector<AnalysisItem>> restoredItems;   // from the last restore: written back unchanged
                                                                       // until its own jobs know their analyses
    mutable uint64_t storedBundleHash = 0;                 // the bundle the host has (restored or stored); 0 = none
    mutable uint64_t notifiedBundleHash = 0;               // the last bundle the host was told about

    // the note editor (DESIGN_edit.md 5.4, 5.5; message thread): the manual edits of every event of this
    // modification, in SOURCE time (shared copies of an event play one modification, so they share them)
    std::shared_ptr<ModificationShared> shared = std::make_shared<ModificationShared>();    // + the take references
    std::shared_ptr<const ModificationEdits> edits = std::make_shared<const ModificationEdits>();   // committed
    std::shared_ptr<const ModificationEdits> preview;      // a drag in progress: committed + the preview (null: none)
    uint32_t previewSerial = 0;                            // the preview's EditCommand::serial
    uint64_t revisionCounter = 0;                          // edits->stored.revision of the newest change
    bool editsNotified = false;                            // the unreadable-edits notice was shown (once)
    // the mix of the track it is on, as the song stores it (a track's mix lives on each of its modifications; the track's,
    // NazoriDocumentController::trackMixes, decides). Message thread
    TrackMix mix;
    bool singsHarmony = false;                             // (with it) that track was found to sing a harmony
    bool mixRestored = false;                              // it came from an archive just now ...
    std::vector<NamedTrackMix> restoredMixes;              // ... with these of each track it was on (a shared copy)
    /** The edits the jobs render: the preview while a drag runs, else the committed ones. */
    const ModificationEdits& effectiveEdits() const noexcept { return preview != nullptr ? *preview : *edits; }
};

class NazoriPlaybackRegion : public juce::ARAPlaybackRegion
{
public:
    NazoriPlaybackRegion (juce::ARAAudioModification* modification, ARA::ARAPlaybackRegionHostRef hostRef);
    std::shared_ptr<RegionShared> shared = std::make_shared<RegionShared>();
    // message thread: where the event was when its work was last decided (song start, duration, source start)
    std::array<double, 3> placed { -1.0, -1.0, -1.0 };
    uint64_t lastTrack = 0;     // message thread: the track it was on then (NazoriDocumentController::TrackRole::id); 0: new
};

//==============================================================================
/** What the editor shows about one track (region sequence). Message thread. */
struct TrackInfo
{
    juce::ARARegionSequence* sequence = nullptr;
    juce::String name;
    juce::Colour colour;
    bool hasColour = false;
    int orderIndex = 0;
    Role resolved = Role::target;       // reference or target (automatic is resolved)
    bool explicitRole = false;          // false: chosen by the default rule
    bool sharedEvents = false;          // an event of this track shares its audio modification with a track whose
                                        // role differs (Ctrl-drag copies in Studio One): one stored role for both
    int numRegions = 0;
    JobState state = JobState::idle;    // the least finished state over the track's target regions; the reference's: a problem
                                        // of reading its audio, or of an event with edits
    float progress = 0.0f;              // mean over the track's target regions, 0..1
    // the engine's take-level results of the track's finished target events (JobResult::state, Plan::matchedShare)
    int doneRegions = 0;                // target events whose correction for the current inputs is finished
    int gatedRegions = 0;               // ... of which the engine left unchanged (state not ok: the original plays)
    TakeState takeState = TakeState::ok;    // the state shown: the first gated one in the order of takeStatePriority
    float matchedShare = std::numeric_limits<float>::quiet_NaN();   // sound-weighted mean share (NaN = not known)
    float coveredShare = std::numeric_limits<float>::quiet_NaN();   // ... of the sound on the reference's extent
    // the most content one finished, corrected event of the track lost beyond its start / end (Plan::headLostSeconds
    // / tailLostSeconds: moved outside the event, not played; the editor asks to extend the event)
    float headLostSeconds = 0.0f, tailLostSeconds = 0.0f;
    // events further from the reference than the correction may move them, and the furthest (CorrectedRender::offBySeconds)
    int offRegions = 0;
    float offBySeconds = 0.0f;
    int uncoveredRegions = 0;           // target events with no reference under them (state: of the others, if any)
    // state longEvent: how many of its events are too long to be corrected, and the longest one that would be
    int longRegions = 0, maxEventMinutes = 0;
    // state memoryLimit: the most memory one of its events asked for and the limit it did not fit into (bytes)
    int64_t memoryNeededBytes = 0, memoryLimitBytes = 0;
    // state refused: why the engine does not take an event's audio (RefusedReason)
    int refusedReason = 0;
    // the note editor (DESIGN_edit.md): notes of the track's events with manual edits (bound note edits of the
    // published renders; ui::TrackView::editedNotes), and whether the track is a target without a reference whose
    // events are corrected by hand only (state noReference: the row says "기준 없음 · 수동 편집만")
    int editedNotes = 0;
    bool manualOnly = false;
    TrackMix mix;                       // the track's own share of the strengths, and what it is taken for (a double, a harmony)
    // what the harmony search found in the finished events: the time sung as a harmony and as a double, the interval most of the
    // harmony is sung in (steps of the scale: 2 = a third above; 0 = none) and its share, and the events of which only the pitch was
    // corrected (the reference sings other words, or nothing, there)
    float harmonySeconds = 0.0f, doubleSeconds = 0.0f;
    int harmonySteps = 0;
    float harmonyShare = 0.0f;
    int pitchOnlyRegions = 0;
    float levelDb = 0.0f;               // the level match's gain of the finished events (sound-weighted mean, dB)
    // Plan::octaveBelowShare / octaveAboveShare of the finished events (weighted by their sound; NaN: not known)
    float octaveBelowShare = std::numeric_limits<float>::quiet_NaN(), octaveAboveShare = std::numeric_limits<float>::quiet_NaN();
};

/** Where the host plays: told by the renderers with every real-time block (audio threads; Studio One goes on calling them
    while it is stopped, with the place of its cursor) and read by the windows for the line over the notes. */
class PlayClock
{
public:
    void tell (double songSeconds, bool isPlaying) noexcept
    {
        seconds.store (songSeconds, std::memory_order_relaxed);
        playing.store (isPlaying, std::memory_order_relaxed);
        toldMs.store (juce::Time::getMillisecondCounterHiRes(), std::memory_order_release);
    }

    /** false: no position was told yet. While the host plays, the position goes on with the time since the last block; a
        host that calls nobody any more is taken as stopped after kSilentMs. */
    bool read (double& songSeconds, bool& isPlaying) const noexcept
    {
        const double told = toldMs.load (std::memory_order_acquire);
        if (told < 0.0)
            return false;
        const double age = juce::Time::getMillisecondCounterHiRes() - told;
        songSeconds = seconds.load (std::memory_order_relaxed);
        isPlaying = playing.load (std::memory_order_relaxed) && age < kSilentMs;
        if (isPlaying && age > 0.0)
            songSeconds += age * 0.001;
        return true;
    }

    static constexpr double kSilentMs = 400.0;

private:
    std::atomic<double> seconds { 0.0 }, toldMs { -1.0 };
    std::atomic<bool> playing { false };
};

/** Lets the editor follow the document without holding a raw pointer that could dangle. */
class DocumentClient
{
public:
    virtual ~DocumentClient() = default;
    virtual void documentChanged() = 0;            // roles, tracks, state or parameters changed
    virtual void documentGoingAway() = 0;
    virtual juce::String uiTest (const juce::StringArray&) { return {}; }      // testCommand's "ui ..."
};

//==============================================================================
class NazoriDocumentController : public juce::ARADocumentControllerSpecialisation,
                                 private juce::Timer
{
public:
    NazoriDocumentController (const ARA::PlugIn::PlugInEntry* entry, const ARA::ARADocumentControllerHostInstance* instance);
    ~NazoriDocumentController() override;

    static NazoriDocumentController* from (ARA::PlugIn::DocumentController* dc) noexcept
    {
        return dc != nullptr ? getSpecialisedDocumentController<NazoriDocumentController> (dc) : nullptr;
    }

    //==========================================================================
    // render threads
    EditGate& getEditGate() noexcept { return editGate; }
    Rcu& getRcu() noexcept { return doc->rcu; }
    /** Compare mode 0 (the original plays in real time: the old A/B). */
    bool isComparing() const noexcept { return compareMode.load (std::memory_order_relaxed) == 0; }
    /** A renderer was prepared at / released from this playback rate (not the audio thread): the rate copies are
        made ahead of time for every rate in use. */
    void addPlaybackRate (double rate);
    void removePlaybackRate (double rate);
    static bool isActive (const juce::ARAPlaybackRegion&) noexcept;
    PlayClock& getPlayClock() noexcept { return playClock; }

    /** Bounce (Realtime::no). collectBounceWork() runs inside the EditGate and only looks at the graph: it lists what
        this region needs at this playback rate and is missing. False: what it wants is not decided yet (the song's keys were
        found just now, or the message thread decides it at this moment): ask again, even if nothing was listed.
        runBounceWork() runs outside the gate and does it on the calling thread (no waiting for workers; an edit can start
        meanwhile). */
    struct BounceWork;
    bool collectBounceWork (NazoriPlaybackRegion&, double playbackRate, std::vector<std::shared_ptr<BounceWork>>&);
    void runBounceWork (BounceWork&) noexcept;
    /** A worker makes this correction just now: other work first, it may be there then. */
    static bool beingMade (const BounceWork&);
    /** Around every render block: tracks bounces (runs of non-real-time blocks) for the "incomplete bounce" warning. */
    void noteRenderBlockStart (bool realtime) noexcept;
    void noteRenderBlockEnd (bool realtime, bool incomplete) noexcept;
    /** Set when the last bounce had to output silence or uncorrected audio somewhere (shown in the editor); cleared
        when the next bounce starts. */
    std::atomic<bool> bounceIncomplete { false };

    //==========================================================================
    // editor (message thread)
    std::vector<TrackInfo> getTracks();
    void setTrackRole (juce::ARARegionSequence*, Role);
    Params getParams() const;
    /** setParams as one step of Nazori's own history (EditorActions::changeParams). */
    void changeParams (const Params&, const juce::String& what, int gesture);
    void setParams (const Params&);
    void setComparing (bool);
    bool hasReference();
    /** The name of the track that was chosen as the reference and has no event left (no track is the reference then, and nothing is
        corrected); nullopt: that is not so. */
    std::optional<juce::String> emptyReference();
    /** The corrected render the editor draws for this track: of 'preferred' when it is an active event of the track
        (the event selected in the host; only compared, never dereferenced, so a deleted one is harmless), else of
        the first of its events with a current render (nullptr if none yet). */
    /** A track's own share of the pitch, timing and level correction (TrackMix: 0 .. 1 of the document's strengths). One undo
        step per change; the steps of one drag (the same gesture, not 0) are one. */
    TrackMix getTrackMix (const juce::ARARegionSequence*) const;
    void setTrackMix (juce::ARARegionSequence*, const TrackMix&, const juce::String& label = {}, int gesture = 0);
    /** The keys of the song (null: not known yet). They are found from the notes of the reference and of the harmony voices once every
        correction is finished; the harmony voices are then corrected in them. */
    std::shared_ptr<const SongKeys> getSongKeys() const { return songKeys; }
    /** Sets them by hand: where each key starts (song time; the first one counts from the song's beginning), its scale (0..11, the
        major key's tonic) and its name. An undo step. */
    void setSongKeys (const std::vector<harmony::KeySpan>&, const juce::String& label = {});
    /** Gives them back to the search. An undo step. */
    void findSongKeys();

    std::shared_ptr<const CorrectedRender> getDisplayRender (juce::ARARegionSequence*,
                                                             const juce::ARAPlaybackRegion* preferred = nullptr);
    void addClient (DocumentClient*);
    void removeClient (DocumentClient*);

    //==========================================================================
    // the note editor (DESIGN_edit.md 5, 8, 9; message thread). An event is named by its playback region pointer as
    // the host's selection gives it: the pointer is only compared with the document's active regions, never
    // dereferenced before it was found there, so a stale one is harmless (the calls do nothing / return nullptr).

    /** The event the note editor shows (nullptr: none, e.g. the editor was closed). Its plan's layers are kept ready
        for edits (Job::keepLayers), a target without a reference under it is analysed alone (Job::noReference,
        manual edits only), and while compare mode 1 is selected its automatic-only render is made. */
    void setEditorEvent (const juce::ARAPlaybackRegion*, const void* owner = nullptr);
    const juce::ARAPlaybackRegion* getEditorEvent() const noexcept { return editorEvent.load(); }
    /** The window whose event it is (several plug-in windows can be open: the one used last decides). */
    const void* getEditorOwner() const noexcept { return editorOwner; }
    /** The window that showed the editor's event was closed. A host with a window per event (Studio One) closes it at a
        click on another event and opens that one's right after: what the editor needs (its event's layers, 자동, the track
        view) stays for kEditorLingerMs, so the next window goes on with it; then it goes as with setEditorEvent
        (nullptr). A drag's preview ends at once. */
    void releaseEditor();
    static constexpr double kEditorLingerMs = 1000.0;
    /** What the windows of this document leave to the next one (for the session, not saved). */
    struct WindowMemory
    {
        bool any = false;                       // a window has closed: 'state' is how it was
        ui::WindowState state;
        int width = 0, height = 0;              // its size
        std::map<const juce::ARARegionSequence*, const juce::ARAPlaybackRegion*> lastEventOfTrack;     // compared only
    };
    WindowMemory& getWindowMemory() noexcept { return windowMemory; }
    void rememberWindow (ui::WindowState);

    /** Asks the host to go on (or start) from this song time; false when it takes no such requests. */
    bool requestPlayPosition (double songSeconds);
    /** Starts or stops the host's playback (the play button; a double click in the time ruler). */
    bool requestPlaying (bool);
    bool canRequestPlayPosition() noexcept;

    /** What the note editor shows of this event (Source/ViewState.h ui::EditView: notes, ghosts, protected areas,
        orphans, curves in output time, states, revision, previewSerial), or nullptr when it is not one of the
        document's active events. The same pointer is returned until something it shows changes (cheap to poll). */
    std::shared_ptr<const ui::EditView> getEditView (const juce::ARAPlaybackRegion*);

    /** A committed edit of this event (DESIGN_edit 5.5: one undo step named cmd.label). Notes are identified by their
        input span (NoteChange::t0 / t1); output times are mapped through the published plan. The edits are stored per
        audio modification in source time, so shared copies of the event get them too. */
    ui::EditAnswer applyEdit (const juce::ARAPlaybackRegion*, const ui::EditCommand&);

    /** While dragging (no undo step): the newest cmd.serial wins, its region is re-rendered at most every 100 ms;
        Kind::none drops the preview. applyEdit with the same serial ends it. */
    void previewEdit (const juce::ARAPlaybackRegion*, const ui::EditCommand&);

    /** Nazori's own edit history (DESIGN_edit 5.5; not the host's): one per document, 500 steps / 64 MB. */
    bool canUndo() const noexcept;
    bool canRedo() const noexcept;
    juce::String getUndoLabel() const;      // the step undo () would revert ("" when none)
    juce::String getRedoLabel() const;
    bool undo();                            // false when nothing was undone
    bool redo();

    /** 0 원본 (the recording, = A/B on), 1 자동 (the automatic layer only: TakeEdits::automaticPart), 2 최종 (all;
        the default). Real time only: a bounce always plays 최종. setComparing (bool) maps to 0 / 2. */
    void setCompareMode (int);
    int getCompareMode() const noexcept { return compareMode.load (std::memory_order_relaxed); }

    /** The active event 'delta' places before (< 0) / after (> 0) 'from' on its track, in song order; nullptr when
        there is none (no wrap). */
    const juce::ARAPlaybackRegion* stepEvent (const juce::ARAPlaybackRegion* from, int delta);

    /** The free room of note 'noteIndex' (EditView::notes order) of this event, computed now from the published plan
        (Engine noteFreeRoom: a few ms on a 5-minute take): fills out.onsetMin / onsetFree / onsetMax, endMin /
        endFree / endMax and the *Why fields, leaving the rest of 'out' alone. For a drag's start when EditView's room
        fields were not filled (long takes: see getEditView). False when unknown. */
    bool getNoteRoom (const juce::ARAPlaybackRegion*, int noteIndex, ui::EditNote& out);

    //==========================================================================
    // the note editor, P2 (DESIGN_edit.md 2.3 F1-F9; message thread). applyEdit / previewEdit also take the P2 kinds:
    // notes with the P2 bits (gain, mute, formant, transitionIn, attack, detail), correctPitch, setScale, timeHandle.

    /** The P2 parts this controller takes (ui::feature bits, for ViewState::features). */
    uint32_t getEditFeatures() const noexcept;

    /** (F6) The attack speeds the composition meets on note 'noteIndex' of this event, into out.attackMin / attackMax
        (the other fields untouched; [1, 1] when the note takes no attack anchor), computed now (Engine attackRange,
        one composition: about the cost of getNoteRoom). EditView fills them itself where that is cheap. False when
        unknown. */
    bool getAttackRange (const juce::ARAPlaybackRegion*, int noteIndex, ui::EditNote& out);

    /** (F5 기준에서 찾기) The key / scale the reference suggests for this event (its ghost notes, Engine suggestKey; a
        target without a reference: its own notes, edit::suggestKey), computed now (a few ms). The best three appear in
        the event's EditView::suggestions (best first) until its analyses change. False: not possible yet (no notes). */
    bool suggestScale (const juce::ARAPlaybackRegion*);

    /** (F5) The key / scale of the event's track (EditView::scale): stored on every audio modification of the track (as
        a role is), the one set last wins, a new event of the track takes it. ui::EditScale () = none. */
    ui::EditScale getTrackScale (const juce::ARAPlaybackRegion*) const;
    /** Sets it for the event's whole track: one undo step (the same as applyEdit with EditCommand::Kind::setScale). */
    bool setTrackScale (const juce::ARAPlaybackRegion*, const ui::EditScale&, const juce::String& label = {});

    /** (F8 the track view) While on, every event of the shown event's track keeps its plan's layers, so it can be edited
        in the merged view (a target without a reference under it gets its manual-only job as the shown event does). */
    void setTrackView (bool);
    bool isTrackViewOn() const noexcept { return trackViewOn; }
    /** (F8) Every active event of this event's track in song order, each as its own ui::EditView: eventId names it,
        songStart / length place it on the song timeline, its notes / ghosts / curves are in its own output time (u =
        song time - songStart). An edit in the merged view addresses its event by EditCommand::eventId (one event's
        command) or NoteChange::eventId (each note its own event), passed to applyEdit / previewEdit with any event of
        that track; 0 means the event the call names. Cached per event like getEditView. */
    std::vector<std::shared_ptr<const ui::EditView>> getTrackEditViews (const juce::ARAPlaybackRegion*);

    // test / diagnostics (message thread)
    int getOutstandingJobs() const noexcept { return runner.outstanding() + lane.outstanding (doc.get()); }
    /** Commands for automated tests (tools/NazoriAraHost through the exported NazoriTest_Command): the same calls the
        editor makes. "role <track> reference|target", "param <id> <value>", "compare 0|1", "curves <track>" (what the
        editor draws, with a hash of the curves), "state" (tracks, takes = the take-level states and shares, memory,
        caches, analyses made from scratch / completed from the archive). */
    juce::String testCommand (const juce::String&);

protected:
    //==========================================================================
    // ARADocumentControllerSpecialisation
    bool doRestoreObjectsFromStream (juce::ARAInputStream&, const juce::ARARestoreObjectsFilter*) override;
    bool doStoreObjectsToStream (juce::ARAOutputStream&, const juce::ARAStoreObjectsFilter*) override;
    juce::ARAPlaybackRenderer* doCreatePlaybackRenderer() override;
    juce::ARAAudioSource* doCreateAudioSource (juce::ARADocument*, ARA::ARAAudioSourceHostRef) override;
    juce::ARAAudioModification* doCreateAudioModification (juce::ARAAudioSource*, ARA::ARAAudioModificationHostRef,
                                                           const juce::ARAAudioModification*) override;
    juce::ARAPlaybackRegion* doCreatePlaybackRegion (juce::ARAAudioModification*, ARA::ARAPlaybackRegionHostRef) override;
    void doGetPlaybackRegionHeadAndTailTime (const ARA::PlugIn::PlaybackRegion*, ARA::ARATimeDuration* head,
                                             ARA::ARATimeDuration* tail) override;

    // model listeners (all objects)
    void willBeginEditing (juce::ARADocument*) override;
    void didEndEditing (juce::ARADocument*) override;
    void didEnableAudioSourceSamplesAccess (juce::ARAAudioSource*, bool enable) override;
    void willEnableAudioSourceSamplesAccess (juce::ARAAudioSource*, bool enable) override;
    void doUpdateAudioSourceContent (juce::ARAAudioSource*, juce::ARAContentUpdateScopes) override;
    void willUpdateAudioSourceProperties (juce::ARAAudioSource*, juce::ARAAudioSource::PropertiesPtr) override;
    void didUpdateAudioSourceProperties (juce::ARAAudioSource*) override;
    void willDestroyAudioSource (juce::ARAAudioSource*) override;
    void willDestroyPlaybackRegion (juce::ARAPlaybackRegion*) override;
    void willDestroyAudioModification (juce::ARAAudioModification*) override;
    void willDestroyRegionSequence (juce::ARARegionSequence*) override;
    void didDeactivateAudioSourceForUndoHistory (juce::ARAAudioSource*, bool deactivate) override;
    void didDeactivateAudioModificationForUndoHistory (juce::ARAAudioModification*, bool deactivate) override;

private:
    struct CorrectSpec;
    struct PassSpec;
    struct CopySpec;
    struct ReadSpec;
    struct RoleTable;

    void timerCallback() override;
    void timerCallbackImpl();
    void scheduleWork();
    void scheduleWorkImpl();
    bool collectBounceWorkImpl (NazoriPlaybackRegion&, double, std::vector<std::shared_ptr<BounceWork>>&);
    void addBounceRead (const std::shared_ptr<SourceShared>&, int64_t a, int64_t b, std::vector<std::shared_ptr<BounceWork>>&);
    static void adoptHold (const CorrectSpec&, RegionShared&, uint64_t was);
    bool listCorrection (NazoriPlaybackRegion&, const RoleTable&, double, std::vector<std::shared_ptr<BounceWork>>&, bool ofAnother = false);
    bool settleEdges (NazoriPlaybackRegion&, const RoleTable&, double, std::vector<std::shared_ptr<BounceWork>>&);
    bool followKeys (NazoriPlaybackRegion&, const RoleTable&);
    bool settleSong (NazoriPlaybackRegion&, const std::shared_ptr<const RoleTable>&, double, std::vector<std::shared_ptr<BounceWork>>&);
    bool storeImpl (juce::ARAOutputStream&, const juce::ARAStoreObjectsFilter*);
    bool restoreImpl (juce::ARAInputStream&, const juce::ARARestoreObjectsFilter*);
    void requestRebuild() noexcept { doc->rebuildRequested.store (true); }
    std::shared_ptr<RoleTable> resolveRoles();
    void applyRoleTable (const RoleTable&);
    void rememberTracks (const RoleTable&);
    void updateSourceWants (std::vector<double>& ratesInUse);
    void ensureReadJob (NazoriAudioSource&);
    void copySourceProperties (NazoriAudioSource&);
    void invalidateSource (NazoriAudioSource&);
    void releaseSource (NazoriAudioSource&);
    enum class Built { ok, waitingAudio, noReference };
    Built buildCorrectSpec (NazoriPlaybackRegion&, const RoleTable&, CorrectSpec&, bool attachCaches);
    /** A target with no reference under it, or an event of the reference track: the take alone (Job::noReference) when
        its edits need rendering or the note editor shows it, else Built::noReference (nothing to do: the original plays). */
    Built buildManualSpec (NazoriPlaybackRegion&, const RoleTable&, CorrectSpec&, bool attachCaches);
    /** The correction as a harmony voice (its mode, the song's keys around it) and the hashes: 'inputs' is everything else. */
    void addHarmony (const NazoriPlaybackRegion&, const RoleTable&, CorrectSpec&, const Hash64& inputs) const;
    /** The note editor shows this event, alone or in the track view. */
    bool shownInEditor (const NazoriPlaybackRegion&) const noexcept;
    bool buildPassSpec (NazoriPlaybackRegion&, double playbackRate, PassSpec&);
    bool buildCopySpec (NazoriPlaybackRegion&, std::shared_ptr<const CorrectedRender>, double playbackRate, CopySpec&);
    static std::shared_ptr<JobTicket> makeCorrectTicket (std::shared_ptr<CorrectSpec>);
    /** An edit of an event whose render 'from' (with its EditBase and layers) is published: renderRegion, the patches
        spliced into a new render sharing the untouched chunks, the rate copies 'fromCopies' patched likewise, published
        unconsolidated (DESIGN_edit.md 9.1 steps 2-6). fullRenderNeeded / a failure: RegionShared::fullNeededHash, the
        full correction follows. Runs on the interactive lane. */
    static std::shared_ptr<JobTicket> makeRegionTicket (std::shared_ptr<CorrectSpec>, std::shared_ptr<const CorrectedRender> from,
                                                        std::vector<std::shared_ptr<const RateCopy>> fromCopies);
    static std::shared_ptr<JobTicket> makePassTicket (std::shared_ptr<PassSpec>);
    static std::shared_ptr<JobTicket> makeCopyTicket (std::shared_ptr<CopySpec>);
    static std::shared_ptr<JobTicket> makeReadTicket (std::shared_ptr<ReadSpec>);
    static void runBounceRead (ReadSpec&);
    void queueModificationNotify (NazoriAudioModification*);
    /** The analyses a modification stores now (its target events' current analyses; the restored ones while some of
        its events are still being worked on; nothing for reference events). Message thread. */
    std::vector<AnalysisItem> archiveItemsFor (const NazoriAudioModification&) const;
    void sendHostProgress();
    std::vector<NazoriPlaybackRegion*> allRegions() const;
    std::shared_ptr<const RoleTable> currentRoles() const;
    bool isEstablished() const;
    uint64_t maxRoleEpoch() const;
    void propagateMixes (RoleTable&);
    uint64_t maxMixEpoch() const;
    /** The song's keys from the notes of the takes that play, the takes themselves, and the tracks that are harmony voices. */
    struct KeysFound
    {
        std::shared_ptr<const SongKeys> keys;
        uint64_t from = 0;
        std::set<const juce::ARARegionSequence*> tracks;
    };
    /** ... by the corrections the events have now (each has to have the one it wants). Nothing when the table holds the same.
        Message thread, or a bounce thread inside the edit gate. */
    static std::optional<KeysFound> lookForKeys (const RoleTable&);
    /** Once nothing is being corrected any more: looks for them. What depends on them is then made again. */
    void settleKeys (const std::shared_ptr<const RoleTable>&, bool busy);
    void takeKeysFound (KeysFound);
    void takeSongKeys (std::shared_ptr<const SongKeys>);
    /** The bounce threads' table with these keys, as long as it is still this one. */
    bool replaceKeys (const std::shared_ptr<const RoleTable>&, const KeysFound&, bool byBounce);
    /** What a bounce found (keysOfBounce) is what the message thread goes by from here on. */
    void takeKeysOfBounce();

    std::shared_ptr<DocShared> doc = std::make_shared<DocShared>();
    EditGate editGate;
    JobRunner runner;
    InteractiveLane lane;                               // the note editor's region jobs (DESIGN_edit 9.1 step 2)
    std::atomic<int> compareMode { 2 };                 // 0 원본, 1 자동, 2 최종 (render threads read it)
    // the event the note editor shows (setEditorEvent; compared only; bounce threads read it building specs)
    std::atomic<const juce::ARAPlaybackRegion*> editorEvent { nullptr };
    const void* editorOwner = nullptr;                  // message thread; compared only
    double editorLeftMs = 0.0;                          // message thread: when its window closed (releaseEditor; 0: open)
    WindowMemory windowMemory;                          // message thread
    PlayClock playClock;
    /** Ends a drag's preview wherever it is (the track view previews other events than the shown one, and an event's
        audio can be shared by events on other tracks): the committed edits play again. True when there was one. */
    bool clearPreviews();
    void dropPreviews();                                // ... and lets the work follow

    std::mutex ratesMutex;
    std::map<double, int> ratesInUse;        // playback rate -> renderers prepared at it

    mutable std::mutex paramsMutex;          // params are read by bounce threads building specs
    Params params;
    bool paramsChosen = false;               // message thread: set by the user or taken from an archive
    bool storedOnce = false;                 // the host has stored this document's state
    bool paramsAdoptedThisCycle = false;     // message thread
    bool restoring = false;                  // message thread: inside doRestoreObjectsFromStream
    uint64_t editCycle = 0;                  // message thread: incremented by willBeginEditing
    uint64_t documentId = 0;                 // stored in every record; adopted when a whole document is restored
    bool documentIdAdopted = false;

    mutable std::mutex rolesMutex;
    std::shared_ptr<const RoleTable> roles;  // the resolved roles (bounce threads read it under rolesMutex)
    /** The song's keys as a bounce found them, which may be before the message thread gets to it (rolesMutex); 'before': those it
        started from. The table in 'roles' has them already. */
    struct KeysOfBounce { std::shared_ptr<const SongKeys> before; KeysFound found; };
    std::optional<KeysOfBounce> keysOfBounce;
    const juce::ARARegionSequence* lastReference = nullptr;   // message thread: breaks ties between claims
    /** The role chosen for each track while the document is open: a track keeps it when its events go (deleted, replaced, moved
        away), which is where the song stores it. The id names the track in NazoriPlaybackRegion::lastTrack. Message thread. */
    struct TrackRole
    {
        uint64_t id = 0;
        Role role = Role::automatic;
        uint64_t epoch = 0;
        bool chosen = false;        // false: a target only because another track was chosen as the reference (nothing is stored)
    };
    std::map<const juce::ARARegionSequence*, TrackRole> trackRoles;
    TrackRole& trackRoleOf (const juce::ARARegionSequence*);
    /** An archive of this song was read into it: the roles its events store decide again, as when it is opened. */
    void forgetTrackRoles();
    /** The chosen reference, taken out of the document with its track or without (a host may keep no track without events):
        a new track of its name takes its role, as long as nothing else was chosen. */
    std::optional<std::pair<std::string, uint64_t>> goneReference;
    /** Every track's mix while the document is open (ARA keeps nothing per track, and names no track the same after a reload:
        its modifications store it). The id names the track in the edit history. Message thread. */
    struct TrackMixEntry { uint64_t id = 0; TrackMix mix; };
    std::map<const juce::ARARegionSequence*, TrackMixEntry> trackMixes;
    /** The song's keys (message thread; the role table brings them to the bounce threads, keysOfBounce back), the takes they were
        found from last, and the tracks that sing a harmony wherever the reference sings with them. */
    std::shared_ptr<const SongKeys> songKeys;
    uint64_t keysFrom = 0;
    std::set<const juce::ARARegionSequence*> harmonyTracks;
    uint64_t lastTrackId = 0;

    std::atomic<double> lastNonRealtimeMs { -1.0e12 };       // bounce tracking (noteRenderBlockStart / End)
    std::atomic<int> nonRealtimeBlocks { 0 };

    std::set<NazoriAudioModification*> modsToNotify;      // message thread
    std::vector<DocumentClient*> clients;                 // message thread

    //==========================================================================
    // the note editor (message thread)
    /** One step of Nazori's own edit history (DESIGN_edit.md 5.5): the edits of each modification it changed,
        before and after (immutable snapshots), named by the modifications' ModificationShared::uid. */
    struct EditStep
    {
        juce::String label;
        struct Change
        {
            uint64_t modification = 0;
            std::shared_ptr<const ModificationEdits> before, after;
        };
        std::vector<Change> changes;
        // or the settings the user changed (changeParams), before and after; undo sets those that differ, no others
        std::shared_ptr<const std::pair<Params, Params>> params;
        // or a track's mix (setTrackMix; TrackMixEntry::id)
        uint64_t mixTrack = 0;
        TrackMix mixBefore, mixAfter;
        // or the song's keys, set by hand or given back to the search
        std::shared_ptr<const SongKeys> keysBefore, keysAfter;
        int gesture = 0;
        size_t bytes = 0;
    };
    std::vector<EditStep> undoSteps, redoSteps;
    size_t historyBytes = 0;
    static constexpr size_t kMaxHistorySteps = 500, kMaxHistoryBytes = size_t (64) << 20;
    int skippedUndoChanges = 0;                           // changes left behind by their step, their event being away (diagnostics)
    static size_t bytesOf (const EditStep&) noexcept;
    /** An event with this modification is in the song now (not deleted, not in the host's undo history). */
    bool isInSong (uint64_t modification) const noexcept;
    /** The step that undo () / redo () would take: the last one that changes something of the song as it is now; null: none.
        The others stay in the list: the host may bring their events back. */
    const EditStep* nextStep (const std::vector<EditStep>&) const noexcept;

    struct ViewCache
    {
        const void* region = nullptr;
        uint64_t key = 0;
        std::shared_ptr<const ui::EditView> view;
    };
    std::map<const void*, ViewCache> viewCaches;          // per event (the track view shows all of a track's at once)
    int64_t viewsBuilt = 0;                               // (diagnostics: the test command trackview-data)

    double editChangeMs = 0.0;              // an edit changed the edits now: scheduleWork stamps the regions it re-renders
    std::atomic<bool> trackViewOn { false };    // (F8) the editor shows the track view (bounce threads read it)
    // (F8) the track of the event the editor shows, set by scheduleWork once validated (compared only)
    std::atomic<const juce::ARARegionSequence*> editorTrackSeq { nullptr };
    std::set<NazoriAudioModification*> modsToNotifyData;      // stored state changed, no audio (scale): nothing affected
    // (F5) the key suggestions of 기준에서 찾기, per event (compared only), with the analyses they were made from
    struct Suggestions
    {
        uint64_t baseHash = 0;
        std::vector<ui::KeySuggestion> list;
    };
    std::map<const void*, Suggestions> suggestions;
    uint64_t suggestionsVersion = 0;
    // (F9) the recording's level of each note (dB re full scale), per take (EditBase::baseHash) and note span
    std::map<uint64_t, std::map<std::pair<double, double>, double>> noteLevels;
    /** (F9) EditNote::levelDb of every note of a render: its level against the event's loudest (<= 0). */
    void fillNoteLevels (const CorrectedRender&, const NoteList&, std::vector<double>& out);

    uint64_t maxScaleEpoch() const;
    /** (F5) A track's scale is the one set last on any of its events: it is written to the others (a new event of the
        track takes it). As roles: modifications shared with another track are not written. */
    void propagateScales (const RoleTable&);
    /** Sets the scale of every modification of the track of 'r' (one undo step). */
    ui::EditAnswer setScaleOfTrack (NazoriPlaybackRegion& r, const ui::EditScale&, const juce::String& label);
    // a drag's preview that came less than kPreviewIntervalMs after the last one: applied by the timer
    bool hasPendingPreview = false;
    const juce::ARAPlaybackRegion* pendingPreviewRegion = nullptr;
    ui::EditCommand pendingPreview;
    double lastPreviewMs = 0.0;

    NazoriPlaybackRegion* findRegion (const juce::ARAPlaybackRegion*) const;
    NazoriAudioModification* findModification (uint64_t uid) const;
    /** The command on the event's edits: committed (an undo step) or as a drag's preview. */
    ui::EditAnswer applyEditImpl (const juce::ARAPlaybackRegion*, const ui::EditCommand&, bool preview);
    /** A modification's edits (committed or preview) changed: its regions' consolidation timers, the host (once per
        committed change), the jobs. */
    void editsChanged (NazoriAudioModification&, bool committed);
    void pushHistory (EditStep&&);
    bool stepHistory (bool undoing);
    /** A track's active events in song order. */
    static std::vector<NazoriPlaybackRegion*> eventsInOrder (const juce::ARARegionSequence*);
    /** 'place': the event's index in that list and the number of them (listed for it when not given). */
    /** The song's keys in the time of this event's view (ui::EditView::songKeys). */
    std::vector<std::pair<double, ui::EditScale>> songKeysOf (NazoriPlaybackRegion&) const;
    std::shared_ptr<const ui::EditView> buildEditView (NazoriPlaybackRegion&, std::optional<std::pair<int, int>> place = {});
    /** testCommand's note-editor commands (empty when 't' is none of them). */
    juce::String testEditCommand (const juce::StringArray& t, const juce::String& command);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NazoriDocumentController)
};

} // namespace nazori
