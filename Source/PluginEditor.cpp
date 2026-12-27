#include "PluginEditor.h"

#include "NoteEditorView.h"

#include <algorithm>
#include <cmath>
#include <iterator>

using namespace nazori;

NazoriAudioProcessorEditor::NazoriAudioProcessorEditor (NazoriAudioProcessor& p)
    : AudioProcessorEditor (p), AudioProcessorEditorARAExtension (&p), proc (p)
{
    setLookAndFeel (&lnf);
    // keys go to the note view only while it has the focus (a click in it, DESIGN_edit 8.5); a click anywhere else in
    // the window does not move the focus to it, and every key it does not use goes on to the host
    setMouseClickGrabsKeyboardFocus (false);
    addMouseListener (this, true);              // a click anywhere in this window makes its event the edited one (poll)
    previewTimer.onTimer = [this] { sendWaitingPreview(); };
    attach();
    // Studio One embeds ARA editors and needs them resizable; every size lays out (resized). The smallest a user may drag a window
    // to: the smallest view at the smallest scale, whichever scale is chosen
    setResizable (true, true);
    setResizeLimits (juce::roundToInt ((float) ui::kMinWidth * 0.75f), juce::roundToInt ((float) ui::kMinHeight * 0.75f), 8192, 8192);
    applyScale (theme->getScale());
    // at the size of this document's last window: a host with a window per event (Studio One) shows the new one before it tells its size
    if (doc != nullptr)
        if (const auto& memory = doc->getWindowMemory(); memory.width > 0 && memory.height > 0)
        {
            const auto size = ui::openingSize (memory.width, memory.height, workArea());
            setSize (size.x, size.y);
        }
    startTimerHz (15);
}

NazoriAudioProcessorEditor::~NazoriAudioProcessorEditor()
{
    stopTimer();
    previewTimer.stopTimer();
    if (editorView != nullptr)
        editorView->removeListener (this);
    if (doc != nullptr)
    {
        if (mainView != nullptr)
        {
            doc->rememberWindow (mainView->getWindowState());
            doc->getWindowMemory().lastEventOfTrack = lastEventOfTrack;
            doc->getWindowMemory().width = getWidth();
            doc->getWindowMemory().height = getHeight();
        }
        // this window showed the editor's event (another open window keeps its own): a window that opens at once goes on with
        // it, else the controller lets it go
        if (doc->getEditorOwner() == this || doc->getEditorOwner() == nullptr)
            doc->releaseEditor();
        doc->removeClient (this);
    }
    mainView.reset();
    notice.reset();
    setLookAndFeel (nullptr);
}

juce::Component* NazoriAudioProcessorEditor::content() noexcept
{
    return mainView != nullptr ? static_cast<juce::Component*> (mainView.get()) : static_cast<juce::Component*> (notice.get());
}

void NazoriAudioProcessorEditor::attach()
{
    if (proc.isBoundToARA() && doc == nullptr)
    {
        doc = NazoriDocumentController::from (proc.getDocumentController());
        if (doc != nullptr)
        {
            doc->addClient (this);
            if ((editorView = proc.getEditorView()) != nullptr)
                editorView->addListener (this);
            chooseOpeningEvent();
        }
    }
    const bool wantMain = doc != nullptr;
    if (wantMain && mainView == nullptr)
    {
        notice.reset();
        mainView.reset (new ui::MainView (static_cast<ui::EditorActions&> (*this)));
        mainView->onScaleChanged = [this] (float s) { applyScale (s); };
        // the note editor closed (×) or opened again: the controller learns it at once (setEditorEvent)
        mainView->onNoteEditorOpenChanged = [this] (bool) { poll(); };
        // as the last window of this document was left
        if (const auto& memory = doc->getWindowMemory(); memory.any)
        {
            lastEventOfTrack = memory.lastEventOfTrack;
            mainView->setWindowState (memory.state);
            trackViewWanted = memory.state.trackView;
        }
        addAndMakeVisible (*mainView);
        poll();
    }
    else if (! wantMain && notice == nullptr && mainView == nullptr)
    {
        notice = std::make_unique<ui::NoticeView>();
        notice->onScaleChanged = [this] (float s) { applyScale (s); };
        addAndMakeVisible (*notice);
    }
}

void NazoriAudioProcessorEditor::chooseOpeningEvent()
{
    auto active = [] (const std::vector<juce::ARAPlaybackRegion*>& regions)
    {
        std::vector<juce::ARAPlaybackRegion*> out;
        for (auto* r : regions)
            if (r != nullptr && r->getRegionSequence() != nullptr && NazoriDocumentController::isActive (*r))
                out.push_back (r);
        return out;
    };
    std::vector<juce::ARAPlaybackRegion*> own, chosen, candidates;
    if (auto* renderer = proc.getPlaybackRenderer())
        own = active (renderer->getPlaybackRegions<juce::ARAPlaybackRegion>());
    if (editorView != nullptr)
        chosen = active (editorView->getViewSelection().getPlaybackRegions<juce::ARAPlaybackRegion>());
    for (auto* r : chosen)
        if (std::find (own.begin(), own.end(), r) != own.end())
            candidates.push_back (r);
    if (candidates.empty())
        candidates = chosen.empty() ? own : chosen;
    if (candidates.empty())
        return;
    // one event: that one, also on the reference track; several: the first (in the selection's order) that is corrected
    auto* event = candidates.front();
    if (candidates.size() > 1)
        for (const auto& t : doc->getTracks())
            if (t.sequence == event->getRegionSequence() && t.resolved == Role::reference)
            {
                const auto other = std::find_if (candidates.begin(), candidates.end(), [&t] (const juce::ARAPlaybackRegion* r)
                                                 { return r->getRegionSequence() != t.sequence; });
                if (other != candidates.end())
                    event = *other;
                break;
            }
    selected = event->getRegionSequence();
    selectedRegion = event;
}

void NazoriAudioProcessorEditor::applyScale (float s)
{
    chosenScale = juce::jlimit (0.75f, 2.0f, s);
    const auto size = ui::openingSize (juce::roundToInt ((float) ui::kDefaultWidth * chosenScale), juce::roundToInt ((float) ui::kDefaultHeight * chosenScale), workArea());
    askedMs = getParentComponent() != nullptr ? juce::Time::getMillisecondCounterHiRes() : 0.0;
    setSize (size.x, size.y);
    resized();                                  // (it may be the size it had)
}

juce::Rectangle<int> NazoriAudioProcessorEditor::workArea() const
{
    const auto& displays = juce::Desktop::getInstance().getDisplays();
    const auto here = getScreenBounds();
    const auto* d = getPeer() != nullptr ? displays.getDisplayForRect (here) : nullptr;
    if (d == nullptr || ! d->logicalBounds.intersects (here.toFloat()))
        d = displays.getDisplayForPoint (juce::Desktop::getMousePosition().toFloat());
    if (d == nullptr)
        d = displays.getPrimaryDisplay();
    return d != nullptr ? d->userBounds.toNearestInt() : juce::Rectangle<int>();
}

void NazoriAudioProcessorEditor::takePanelSize()
{
    // A host that keeps its panel's size (Studio One's) when it is asked for another one tells no size either: the format's wrapper stays
    // as large as the panel, and this editor, larger now, would be cut off at its edges.
    auto* holder = getParentComponent();
    if (holder == nullptr || holder->getWidth() <= 0 || holder->getHeight() <= 0)
        return;
    const auto panel = getLocalArea (holder, holder->getLocalBounds());
    if (std::abs (panel.getWidth() - getWidth()) > 1 || std::abs (panel.getHeight() - getHeight()) > 1)
        setSize (panel.getWidth(), panel.getHeight());
}

void NazoriAudioProcessorEditor::parentHierarchyChanged()
{
    // A host may give the new size before it attaches the view (Studio One does, at the first change of event after its start). The
    // format's wrapper then lays this editor out at that size, but makes its native window at the size from before it, and hears of no
    // other size again: part of the panel stays black. The window takes the size of what it holds as soon as it exists.
    auto* holder = getParentComponent();
    if (holder == nullptr || holder != getTopLevelComponent() || ! holder->isOnDesktop() || dynamic_cast<juce::TopLevelWindow*> (holder) != nullptr)
        return;
    const auto area = holder->getLocalArea (this, getLocalBounds());
    if (area.getPosition().isOrigin() && (area.getWidth() != holder->getWidth() || area.getHeight() != holder->getHeight()))
        holder->setSize (area.getWidth(), area.getHeight());
}

void NazoriAudioProcessorEditor::resized()
{
    if (auto* c = content())
    {
        scale = ui::fittingScale (chosenScale, getWidth(), getHeight());
        c->setTransform (juce::AffineTransform::scale (scale));
        c->setBounds (0, 0, juce::roundToInt ((float) getWidth() / scale), juce::roundToInt ((float) getHeight() / scale));
        if (mainView != nullptr)
            mainView->setShownScale (scale);
        else if (notice != nullptr)
            notice->shownScale = scale;
    }
}

void NazoriAudioProcessorEditor::paint (juce::Graphics& g) { g.fillAll (ui::pal().bg); }

void NazoriAudioProcessorEditor::timerCallback()
{
    if (doc == nullptr)
        attach();
    if (askedMs > 0.0 && juce::Time::getMillisecondCounterHiRes() - askedMs > kHostAnswersMs)
    {
        askedMs = 0.0;
        takePanelSize();
    }
    poll();
}

const juce::ARAPlaybackRegion* NazoriAudioProcessorEditor::eventOfTrack (juce::ARARegionSequence* sequence) const
{
    if (sequence == nullptr)
        return nullptr;
    const auto& regions = sequence->getPlaybackRegions<juce::ARAPlaybackRegion>();
    auto live = [&regions] (const juce::ARAPlaybackRegion* wanted) -> const juce::ARAPlaybackRegion*
    {
        if (wanted != nullptr)
            for (auto* r : regions)
                if (r == wanted && NazoriDocumentController::isActive (*r))
                    return r;
        return nullptr;
    };
    if (auto* r = live (selectedRegion))
        return r;
    const auto last = lastEventOfTrack.find (sequence);
    if (last != lastEventOfTrack.end())
        if (auto* r = live (last->second))
            return r;
    const juce::ARAPlaybackRegion* first = nullptr;
    for (auto* r : regions)
        if (r != nullptr && NazoriDocumentController::isActive (*r)
            && (first == nullptr || r->getStartInPlaybackTime() < first->getStartInPlaybackTime()))
            first = r;
    return first;
}

void NazoriAudioProcessorEditor::poll()
{
    if (mainView == nullptr || doc == nullptr)
        return;
    ui::ViewState s;
    s.params = doc->getParams();
    s.araBound = true;
    const auto tracks = doc->getTracks();
    trackSequences.clear();
    int firstTarget = -1;
    for (const auto& t : tracks)
    {
        ui::TrackView v;
        v.name = t.name;
        v.colour = t.colour;
        v.hasColour = t.hasColour;
        v.role = t.resolved;
        v.automatic = ! t.explicitRole;
        v.numRegions = t.numRegions;
        v.progress = t.progress;
        switch (t.state)
        {
            case JobState::idle:        v.state = ui::TrackState::idle; break;
            case JobState::reading:     v.state = ui::TrackState::reading; break;
            case JobState::analysing:   v.state = ui::TrackState::analysing; break;
            case JobState::aligning:    v.state = ui::TrackState::aligning; break;
            case JobState::rendering:   v.state = ui::TrackState::rendering; break;
            case JobState::done:        v.state = ui::TrackState::done; break;
            case JobState::error:       v.state = ui::TrackState::error; break;
            case JobState::noReference: v.state = ui::TrackState::noReference; break;
            case JobState::waiting:     v.state = ui::TrackState::waiting; break;
            case JobState::readError:   v.state = ui::TrackState::readError; break;
            case JobState::tooLong:     v.state = ui::TrackState::tooLong; break;
            case JobState::longEvent:   v.state = ui::TrackState::longEvent; break;
            case JobState::memoryLimit: v.state = ui::TrackState::memoryLimit; break;
            case JobState::refused:     v.state = ui::TrackState::refused; break;
        }
        v.refusedReason = t.refusedReason;
        v.sharedEvents = t.sharedEvents;
        v.doneRegions = t.doneRegions;
        v.gatedRegions = t.gatedRegions;
        v.takeState = t.takeState;
        v.matchedShare = t.matchedShare;
        v.headLostSeconds = t.headLostSeconds;
        v.tailLostSeconds = t.tailLostSeconds;
        v.offRegions = t.offRegions;
        v.offBySeconds = t.offBySeconds;
        v.reachSeconds = (float) s.params.maxShiftSeconds();
        v.uncoveredRegions = t.uncoveredRegions;
        v.longRegions = t.longRegions;
        v.maxEventMinutes = t.maxEventMinutes;
        v.memoryNeededGB = (float) ((double) t.memoryNeededBytes / (double) (1 << 30));
        v.memoryLimitGB = (float) ((double) t.memoryLimitBytes / (double) (1 << 30));
        v.editedNotes = t.editedNotes;
        v.manualOnly = t.manualOnly;
        v.mix = t.mix;
        v.levelDb = t.levelDb;
        v.octaveBelowShare = t.octaveBelowShare;
        v.octaveAboveShare = t.octaveAboveShare;
        v.harmonySeconds = t.harmonySeconds;
        v.doubleSeconds = t.doubleSeconds;
        v.harmonyShare = t.harmonyShare;
        v.harmonySteps = t.harmonySteps;
        v.pitchOnlyRegions = t.pitchOnlyRegions;
        if (firstTarget < 0 && t.resolved == Role::target)
            firstTarget = (int) s.tracks.size();
        trackSequences.push_back (t.sequence);
        s.tracks.push_back (v);
    }
    s.selectedTrack = -1;
    for (size_t i = 0; i < trackSequences.size(); ++i)
        if (trackSequences[i] == selected)
            s.selectedTrack = (int) i;
    if (s.selectedTrack < 0)
        s.selectedTrack = firstTarget;
    s.hasReference = doc->hasReference();
    if (const auto name = doc->emptyReference())
    {
        s.referenceIsEmpty = true;
        s.emptyReference = *name;
    }
    s.compare = doc->isComparing();
    s.compareMode = juce::jlimit (0, 2, doc->getCompareMode());
    s.bounceIncomplete = doc->bounceIncomplete.load();
    s.engineIsStub = activeEngine().isStub;
    s.features = doc->getEditFeatures();         // the P2 parts the controller takes (DESIGN_edit 2.3)

    // the note editor's event (DESIGN_edit 3.1, 8): the selected track's; the controller keeps it ready for edits
    // while the editor is open (its layers, a manual-only job without a reference, the 자동 render)
    const juce::ARAPlaybackRegion* event = nullptr;
    if (s.selectedTrack >= 0)
        event = eventOfTrack (trackSequences[(size_t) s.selectedTrack]);
    if (event != nullptr)
    {
        selectedRegion = event;
        lastEventOfTrack[trackSequences[(size_t) s.selectedTrack]] = event;
    }
    const auto* shown = mainView->isNoteEditorOpen() ? event : nullptr;
    // several windows can be open: the one with an event that changed it or was clicked last decides, the others wait
    // (each setting its own event at every poll would restart both events' work forever)
    const void* owner = doc->getEditorOwner();
    const bool decides = owner == this || owner == nullptr || (shown != nullptr && (shown != lastShown || clicked));
    clicked = false;
    if (decides && (doc->getEditorEvent() != shown || (shown != nullptr && owner != this)))
        doc->setEditorEvent (shown, this);
    lastShown = shown;
    // (also while the editor is closed: the curve view then offers [음 편집] for it)
    s.edit = event != nullptr ? doc->getEditView (event) : nullptr;
    if (s.edit == nullptr || event != editRegion)
    {
        previews.clear();                       // a preview waiting for another event goes nowhere
        previewTimer.stopTimer();
    }
    editRegion = s.edit != nullptr ? event : nullptr;
    s.canUndo = doc->canUndo();
    s.canRedo = doc->canRedo();
    s.undoLabel = doc->getUndoLabel();
    s.redoLabel = doc->getRedoLabel();
    // the track view (F8): on in the controller while the editor shows an event and asked for it; its events then
    const bool trackView = trackViewWanted && shown != nullptr && (s.features & ui::feature::trackView) != 0;
    if (decides && doc->isTrackViewOn() != trackView)
        doc->setTrackView (trackView);
    if (trackView)
        s.trackEdits = doc->getTrackEditViews (shown);

    if (s.selectedTrack >= 0 && s.tracks[(size_t) s.selectedTrack].role == Role::target)
        if (auto r = doc->getDisplayRender (trackSequences[(size_t) s.selectedTrack], selectedRegion))
            if (! r->curves.empty())
            {
                s.curves = std::shared_ptr<const Curves> (r, &r->curves);
                s.curvesSongStart = r->songStart;
            }
    s.canSeek = doc->canRequestPlayPosition();
    if (const auto keys = doc->getSongKeys())
    {
        s.songKeysByHand = keys->byHand;
        for (const auto& k : keys->map.spans)
            s.songKeys.push_back ({ std::isfinite (k.t0) ? k.t0 : 0.0, k.scale, k.minor, k.margin < harmony::kUnsureKey });
    }
    mainView->setState (s);
}

void NazoriAudioProcessorEditor::setSongKeys (const std::vector<ui::SongKey>& keys, const juce::String& what)
{
    if (doc == nullptr)
        return;
    std::vector<harmony::KeySpan> spans;
    for (const auto& k : keys)
    {
        harmony::KeySpan s;
        s.t0 = k.start;
        s.scale = k.scale;
        s.minor = k.minor;
        spans.push_back (s);
    }
    doc->setSongKeys (spans, what);
    poll();
}

void NazoriAudioProcessorEditor::findSongKeys()
{
    if (doc != nullptr)
        doc->findSongKeys();
    poll();
}

bool NazoriAudioProcessorEditor::playPosition (double& songSeconds, bool& playing)
{
    return doc != nullptr && doc->getPlayClock().read (songSeconds, playing);
}

bool NazoriAudioProcessorEditor::setPlayPosition (double songSeconds)
{
    return doc != nullptr && doc->requestPlayPosition (songSeconds);
}

bool NazoriAudioProcessorEditor::setPlaying (bool b)
{
    return doc != nullptr && doc->requestPlaying (b);
}

void NazoriAudioProcessorEditor::setTrackRole (int i, Role r)
{
    if (doc != nullptr && i >= 0 && i < (int) trackSequences.size())
        doc->setTrackRole (trackSequences[(size_t) i], r);
    poll();
}

void NazoriAudioProcessorEditor::setTrackMix (int i, const TrackMix& mix, const juce::String& what, int gesture)
{
    if (doc != nullptr && i >= 0 && i < (int) trackSequences.size())
        doc->setTrackMix (trackSequences[(size_t) i], mix, what, gesture);
}

void NazoriAudioProcessorEditor::setParams (const Params& p)
{
    if (doc != nullptr)
        doc->setParams (p);
}

void NazoriAudioProcessorEditor::changeParams (const Params& p, const juce::String& what, int gesture)
{
    if (doc != nullptr)
        doc->changeParams (p, what, gesture);
}

void NazoriAudioProcessorEditor::setCompare (bool b)
{
    if (doc != nullptr)
        doc->setComparing (b);
    poll();
}

void NazoriAudioProcessorEditor::selectTrack (int i)
{
    if (i >= 0 && i < (int) trackSequences.size())
        selected = trackSequences[(size_t) i];
    poll();
}

//==============================================================================
// the note editor (DESIGN_edit 5.5, 8, 9)

void NazoriAudioProcessorEditor::applyEdit (const ui::EditCommand& c)
{
    // a commit ends the drag's preview: it carries the serial of the drag's newest preview. If that one is still
    // waiting for its turn here, it goes first, so the preview the controller has is the one the commit ends.
    ui::EditCommand waiting;
    if (previews.take (waiting) && waiting.serial == c.serial && doc != nullptr && editRegion != nullptr)
        doc->previewEdit (editRegion, waiting);
    previews.clear();
    previewTimer.stopTimer();
    const auto answer = doc != nullptr && editRegion != nullptr ? doc->applyEdit (editRegion, c) : ui::EditAnswer::refused;
    if (mainView != nullptr)
        mainView->getNotePanel().canvas.commitAnswered (answer);
    poll();
}

void NazoriAudioProcessorEditor::previewEdit (const ui::EditCommand& c)
{
    if (doc == nullptr || editRegion == nullptr)
        return;
    const double now = juce::Time::getMillisecondCounterHiRes();
    if (previews.offer (c, now))
    {
        previewTimer.stopTimer();
        doc->previewEdit (editRegion, c);
    }
    else
        previewTimer.startTimer (juce::jmax (1, (int) std::ceil (previews.wait (now))));
}

void NazoriAudioProcessorEditor::sendWaitingPreview()
{
    ui::EditCommand c;
    const double now = juce::Time::getMillisecondCounterHiRes();
    if (previews.due (now, c))
    {
        previewTimer.stopTimer();
        if (doc != nullptr && editRegion != nullptr)
            doc->previewEdit (editRegion, c);
    }
    else if (previews.hasWaiting())
        previewTimer.startTimer (juce::jmax (1, (int) std::ceil (previews.wait (now))));
    else
        previewTimer.stopTimer();
}

void NazoriAudioProcessorEditor::undo()
{
    if (doc != nullptr)
        doc->undo();
    poll();
}

void NazoriAudioProcessorEditor::redo()
{
    if (doc != nullptr)
        doc->redo();
    poll();
}

void NazoriAudioProcessorEditor::setCompareMode (int m)
{
    if (doc != nullptr)
        doc->setCompareMode (juce::jlimit (0, 2, m));
    poll();
}

void NazoriAudioProcessorEditor::stepEvent (int delta)
{
    if (doc == nullptr || editRegion == nullptr || delta == 0)
        return;
    // the controller returns one of its active events (alive now): it becomes the selected event and its track the
    // selected track
    if (const auto* r = doc->stepEvent (editRegion, delta))
    {
        selectedRegion = r;
        if (auto* sequence = r->getRegionSequence())
            selected = sequence;
        poll();
    }
}

bool NazoriAudioProcessorEditor::noteRoom (int note, ui::EditNote& out)
{
    return doc != nullptr && editRegion != nullptr && doc->getNoteRoom (editRegion, note, out);
}

bool NazoriAudioProcessorEditor::attackRange (int note, ui::EditNote& out)
{
    return doc != nullptr && editRegion != nullptr && doc->getAttackRange (editRegion, note, out);
}

void NazoriAudioProcessorEditor::suggestScale()
{
    // synchronous in the controller (a few ms): the answer is in the event's EditView at the next poll
    if (doc != nullptr && editRegion != nullptr)
        doc->suggestScale (editRegion);
    poll();
}

void NazoriAudioProcessorEditor::setTrackView (bool b)
{
    trackViewWanted = b;
    poll();                                     // (switches the controller and fetches the track's events)
}

//==============================================================================
void NazoriAudioProcessorEditor::documentGoingAway()
{
    previews.clear();
    previewTimer.stopTimer();
    doc = nullptr;
    editorView = nullptr;
    trackSequences.clear();
    selected = nullptr;
    selectedRegion = nullptr;
    editRegion = nullptr;
    lastShown = nullptr;
    lastEventOfTrack.clear();
}

void NazoriAudioProcessorEditor::onNewSelection (const juce::ARAViewSelection& sel)
{
    // the event the user selected in the host: its track is selected and its curves (or its notes) are shown
    for (auto* r : sel.getPlaybackRegions<juce::ARAPlaybackRegion>())
        if (r != nullptr && r->getRegionSequence() != nullptr)
        {
            selected = r->getRegionSequence();
            selectedRegion = r;
            break;
        }
}

//==============================================================================
// The test command "ui ...": the open window's own controls, used as a person uses them. What goes wrong between the
// window, its 15 Hz state and the controller (a field closed while the user types, a button whose render is never made,
// a cancelled drag that stays in the sound) shows neither in the controller's commands nor in a view on a fake model.
//   state | last                           the window's state / the last edit it sent
//   notes [FROM [TO]] | areas              i:t0:t1:u0:u1:centre:original:auto:pinned:autoU0:autoU1:soft:drift:vibrato:
//                                          gain:formant:transition:attack:muted:driftStart:vibratoStart:transitionWorks
//   select [NOTE ...] | tool N | snap N | page N | trackview 0|1 | open 0|1 | fit | zoomsel
//   box NOTE | hit NOTE FX FY              where a note is drawn / what is at that fraction of its box
//   begin NOTE FX FY CLICKS [MODS] | beginxy X Y CLICKS [MODS] | drag DX DY [MODS] | end [MODS] | cancel
//   key NAME [MODS]                        up down left right delete escape space or a letter; MODS: shift ctrl alt
//   edit FIELD | typekey FIELD CHAR|return | editing FIELD | value FIELD      a double-click and typing into a field
//   typed FIELD TEXT | fdrag FIELD PIXELS [fine] | fend FIELD | freset FIELD
//   press BUTTON | resetmenu ID            (a press arrives with the next turn of the message loop)
//   hostselect TRACK N                     the host selects the track's N-th event
//   size W H | scale S | shot FILE [SCALE]
//   window                                 which event the window shows and how it is set up (ui::WindowState, the view)
//   view simple|full                       as the switch in the header does
//   playhead                               the play position's line: where, playing, painted strips, the last one's ms
//   zoom FACTOR | scroll SECONDS           as the zoom buttons / the wheel do
//   knob NAME V1 [V2 ...] | pitchbox       a knob dragged through these values; the toolbar's cents (compact layout)
//   mix ROW BAR [V1 ...]                   a track row's bar (pitch timing level all) dragged through these values
juce::String NazoriAudioProcessorEditor::uiTest (const juce::StringArray& t)
{
    using namespace nazori::ui;
    if (mainView == nullptr)
        return "error: no main view";
    auto& panel = mainView->getNotePanel();
    auto& canvas = panel.canvas;
    auto& insp = panel.inspector;
    const auto& k = t[1];
    auto mods = [&t] (int from)
    {
        int m = juce::ModifierKeys::leftButtonModifier;
        for (int i = from; i < t.size(); ++i)
            m |= t[i] == "shift" ? juce::ModifierKeys::shiftModifier : t[i] == "ctrl" ? juce::ModifierKeys::commandModifier
                 : t[i] == "alt" ? juce::ModifierKeys::altModifier : 0;
        return juce::ModifierKeys (m);
    };
    auto word = [] (const juce::String& s) { return s.replaceCharacters (" \n", "_|"); };
    auto num = [] (double v, int digits) { return juce::String (v, digits); };
    auto stateText = [&]
    {
        const auto* e = canvas.shownEdit();
        const auto& vs = mainView->getState();
        juce::String s ("ok tool=");
        s << (int) canvas.getTool() << " snap=" << (int) canvas.getSnap() << " sel=";
        for (int i : canvas.getSelection())
            s << i << ",";
        s << " notes=" << (e != nullptr ? (int) e->notes.size() : -1) << " ghosts=" << (e != nullptr ? (int) e->ghosts.size() : -1)
          << " mode=" << (e != nullptr ? (int) e->mode : -1) << " dragging=" << (int) canvas.isDragging()
          << " applied=" << canvas.appliedCount() << " previews=" << canvas.previewCount() << " clamped=" << (int) canvas.wasClamped()
          << " compare=" << vs.compareMode << " canUndo=" << (int) vs.canUndo << " undoLabel=" << word (vs.undoLabel)
          << " trackView=" << (int) panel.isTrackView()
          << " banner=" << (panel.bannerLabel.isVisible() ? word (panel.bannerLabel.getText()) : juce::String ("-"))
          << " feedback=" << word (canvas.getFeedback()) << " hint=" << word (mainView->hintLabel.getText())
          << " status=" << word (mainView->statusLabel.getText());
        return s;
    };

    if (k == "last")
    {
        const auto& c = canvas.lastCommand();
        juce::String s ("ok applied=");
        s << canvas.appliedCount() << " kind=" << (int) c.kind << " label=" << word (c.label) << " n=" << (int) c.changes.size();
        for (const auto& ch : c.changes)
            s << " [" << ch.index << " set=" << (int) ch.set << " reset=" << (int) ch.reset << " c=" << num (ch.centre, 2)
              << " on=" << num (ch.onsetOut, 4) << " end=" << num (ch.endOut, 4) << " d=" << num (ch.driftPct, 1)
              << " v=" << num (ch.vibratoPct, 1) << " g=" << num (ch.gainDb, 2) << " f=" << num (ch.formantCents, 1)
              << " tr=" << num (ch.transitionIn, 3) << " at=" << num (ch.attack, 3) << " h=" << (int) ch.timeHandles.size() << "]";
        return s;
    }
    if (k == "notes" || k == "areas")
    {
        const auto* e = canvas.shownEdit();
        if (e == nullptr)
            return "none";
        juce::String s;
        if (k == "areas")
        {
            s << "n=" << (int) e->protectedAreas.size() << " list=";
            for (const auto& a : e->protectedAreas)
                s << num (a.t0, 4) << ":" << num (a.t1, 4) << ":" << num (a.u0, 4) << ":" << num (a.u1, 4) << " ";
            return s;
        }
        s << "n=" << (int) e->notes.size() << " rev=" << (juce::int64) e->revision << " pv=" << (juce::int64) e->previewSerial << " list=";
        const int last = juce::jmin ((int) e->notes.size() - 1, t.size() > 3 ? t[3].getIntValue() : 499);
        for (int i = juce::jmax (0, t[2].getIntValue()); i <= last; ++i)
        {
            const auto& n = e->notes[(size_t) i];
            s << i;
            for (double v : { n.t0, n.t1, n.u0, n.u1 })
                s << ":" << num (v, 4);
            for (double v : { (double) n.centre, (double) n.originalCentre, (double) n.autoCentre })
                s << ":" << num (v, 2);
            s << ":" << (int) n.pinned << ":" << num (n.autoU0, 4) << ":" << num (n.autoU1, 4) << ":" << (int) n.softBefore
              << (int) n.softAfter << ":" << num (n.driftPct, 1) << ":" << num (n.vibratoPct, 1) << ":" << num (n.gainDb, 2)
              << ":" << num (n.formantCents, 1) << ":" << num (n.transitionIn, 3) << ":" << num (n.attack, 3) << ":" << (int) n.muted
              << ":" << num (n.driftStartPct, 1) << ":" << num (n.vibratoStartPct, 1) << ":" << (int) n.transitionWorks << " ";
        }
        return s;
    }
    if (k == "box")
    {
        const auto r = canvas.noteBox (t[2].getIntValue());
        return "ok " + num (r.getX(), 1) + " " + num (r.getY(), 1) + " " + num (r.getWidth(), 1) + " " + num (r.getHeight(), 1)
               + " pxPerSec=" + num (canvas.pixelsPerSecond(), 3) + " laneH=" + num (canvas.laneHeight(), 3)
               + " viewStart=" + num (canvas.viewStart(), 4) + " canvas=" + juce::String (canvas.getWidth()) + "x"
               + juce::String (canvas.getHeight());
    }

    if (k == "window")
    {
        const auto w = mainView->getWindowState();
        const auto& vs = mainView->getState();
        const auto* e = vs.edit.get();
        juce::String s ("ok track=");
        s << (vs.selectedTrack >= 0 ? word (vs.tracks[(size_t) vs.selectedTrack].name) : juce::String ("-"))
          << " event=" << (e != nullptr ? e->eventIndex : -1) << " songStart=" << num (e != nullptr ? e->songStart : -1.0, 4)
          << " open=" << (int) w.noteEditorOpen << " advanced=" << (int) w.advancedRow << " list=" << (int) w.listExpanded
          << " trackView=" << (int) w.trackView << " tool=" << w.tool << " snap=" << w.snap << " original=" << (int) w.showOriginal
          << " inspector=" << (int) w.inspectorShown << " page=" << w.inspectorPage << " link=" << w.inspectorLink
          << " places=" << (int) w.places.size() << " start=" << num (canvas.viewStart(), 4) << " pps=" << num (canvas.pixelsPerSecond(), 3)
          << " top=" << num (canvas.topCents(), 1) << " lane=" << num (canvas.laneHeight(), 3) << " compare=" << vs.compareMode
          << " follow=" << (int) theme->getFollowPlayback() << " view=" << (mainView->isSimple() ? "simple" : "full")
          << " hidden=" << mainView->hiddenSettings().size();
        // the window's size, that of what holds it, the scales, and where two controls at its edges are (in the window's pixels)
        const auto* holder = getParentComponent();
        s << " size=" << getWidth() << "x" << getHeight() << " holder=" << (holder != nullptr ? holder->getWidth() : 0) << "x" << (holder != nullptr ? holder->getHeight() : 0)
          << " chosen=" << num (chosenScale, 3) << " used=" << num (scale, 3);
        for (const auto& [name, c] : { std::pair<const char*, juce::Component*> { "gear", &mainView->gearButton }, { "bar", &mainView->hintLabel } })
        {
            const auto r = getLocalArea (c, c->getLocalBounds());
            s << " " << name << "=" << r.getX() << ":" << r.getY() << ":" << r.getRight() << ":" << r.getBottom();
        }
        return s;
    }
    if (k == "harmony")                             // harmony ROW [CHOICE]: the row's button and its menu's choice (TrackRow::kHarmony...)
    {
        auto* row = mainView->trackList.rows[t[2].getIntValue()];
        if (row == nullptr)
            return "error: no such row";
        if (t.size() > 3)
            row->harmonyMenuChosen (t[3].getIntValue());
        return "ok " + word (row->harmonyButton.getButtonText()) + " shown=" + juce::String ((int) row->harmonyButton.isVisible()) + " status="
               + word (row->statusLabel.getText()) + " hint=" + word (mainView->hintFor (&row->harmonyButton));
    }
    if (k == "song-keys")                           // song-keys [CHOICE]: the header's key button and its menu's choice (MainView::kKey...)
    {
        if (t.size() > 2)
        {
            (void) mainView->createKeyMenu();
            mainView->keyMenuChosen (t[2].getIntValue());
        }
        return "ok " + word (mainView->keyButton.getButtonText()) + " shown=" + juce::String ((int) mainView->keyButton.isVisible()) + " lines="
               + juce::String (mainView->curveView.lastKeyLines) + " hint=" + word (mainView->hintFor (&mainView->keyButton));
    }
    if (k == "harmony-notes")                       // the shown event's notes: interval (alone: "-"), "?" where in doubt; the keys of the view
    {
        const auto* e = canvas.shownEdit();
        if (e == nullptr)
            return "none";
        juce::String s ("ok n=");
        s << (int) e->notes.size() << " list=";
        for (const auto& n : e->notes)
            s << (! n.harmony ? juce::String ("d") : n.harmonyAlone ? juce::String ("-") : juce::String (n.harmonySteps)) << (isUnsure (n) ? "?" : "") << ",";
        s << " keys=";
        for (const auto& key : e->songKeys)
            s << num (key.first, 2) << ":" << key.second.key << (key.second.type == EditScale::Type::naturalMinor ? "m" : "") << ":" << num (key.second.tuningCents, 1) << ",";
        return s;
    }
    if (k == "macro")                               // macro CENTRE TARGET: the open macro panel at these values, for every note (ui::PitchMacro::Target)
    {
        ui::PitchMacro m;
        m.centrePct = t[2].getDoubleValue();
        m.target = (ui::PitchMacro::Target) juce::jlimit (0, 2, t[3].getIntValue());
        m.selectionOnly = false;
        panel.macroPanel.setMacro (m);
        return "ok " + word (panel.macroPanel.countLabel.getText()) + " target=" + juce::String ((int) panel.macroPanel.getMacro().target);
    }
    if (k == "knob")                                // knob NAME V1 [V2 ...]: one drag through these values
    {
        struct { const char* name; Knob& knob; } const knobs[] = {
            { "timing", mainView->timingKnob }, { "pitch", mainView->pitchKnob }, { "level", mainView->levelKnob }, { "detail", mainView->detailKnob },
            { "transpose", mainView->transposeKnob }, { "fine", mainView->fineKnob }, { "maxshift", mainView->maxShiftKnob } };
        for (const auto& x : knobs)
            if (t[2] == x.name)
            {
                x.knob.slider.onDragStart();
                for (int i = 3; i < t.size(); ++i)
                    x.knob.slider.setValue (t[i].getDoubleValue(), juce::sendNotificationSync);
                x.knob.slider.onDragEnd();
                return "ok " + word (x.knob.slider.getTextFromValue (x.knob.slider.getValue()));
            }
        return "error: no knob " + t[2];
    }
    if (k == "mix")                                 // mix ROW BAR V1 [V2 ...]: a row's bar (pitch timing level all) dragged through these values
    {
        auto* row = mainView->trackList.rows[t[2].getIntValue()];
        if (row == nullptr)
            return "error: no row " + t[2];
        auto& bar = t[3] == "pitch" ? row->pitchMix : t[3] == "timing" ? row->timingMix : t[3] == "level" ? row->levelMix : row->allMix;
        if (! bar.isShowing())
            return "error: not shown";
        if (t.size() > 4)
        {
            bar.onDragStart();
            for (int i = 4; i < t.size(); ++i)
                bar.setValue (t[i].getDoubleValue(), juce::sendNotificationSync);
            bar.onDragEnd();
        }
        juce::String said;
        for (const auto& x : bar.texts())
            said << word (x) << "/";
        return "ok " + said.upToLastOccurrenceOf ("/", false, false);
    }
    if (k == "pitchbox")
        return juce::String (panel.pitchBox.isVisible() ? "ok shown" : "ok hidden") + " name=" + word (panel.pitchBox.name.getText())
               + " cents=" + word (panel.pitchBox.cents.getText()) + " enabled=" + juce::String ((int) panel.pitchBox.up.isEnabled());
    if (k == "playhead")
    {
        const auto& line = canvas.playhead;
        const auto ruler = canvas.rulerArea();
        return "ok known=" + juce::String ((int) line.isKnown()) + " playing=" + juce::String ((int) line.isPlaying()) + " song="
               + num (line.songSeconds(), 4) + " x=" + (line.isInView() ? num (line.getX() + line.lineX(), 2) : juce::String ("-"))
               + " from=" + num (ruler.getX(), 1) + " to=" + num (ruler.getRight(), 1) + " ruler=" + num (ruler.getCentreY(), 1)
               + " repaints=" + juce::String (line.repaints()) + " strip_ms=" + num (canvas.lastStripMs, 3) + " whole_ms="
               + num (canvas.lastPaint().ms, 3) + " seek=" + juce::String ((int) canvas.getContext().canSeek)
               + " button=" + (! mainView->playButton.isVisible() ? "-" : mainView->playButton.icon == ui::IconButton::Icon::stop ? "stop" : "play")
               + " curveline=" + (mainView->curveView.playhead.isInView() ? num (mainView->curveView.playhead.lineX(), 2) : juce::String ("-"));
    }

    // gestures: a place inside a note's box, then the same calls as the mouse handlers'
    if (k == "hit" || k == "begin")
    {
        const auto r = canvas.noteBox (t[2].getIntValue());
        const juce::Point<float> at { r.getX() + t[3].getFloatValue() * r.getWidth(), r.getY() + t[4].getFloatValue() * r.getHeight() };
        if (k == "hit")
        {
            const auto h = canvas.hitAt (at);
            return "ok part=" + juce::String ((int) h.part) + " note=" + juce::String (h.note) + " handle=" + juce::String (h.handle);
        }
        testStart = testNow = at;
        canvas.beginGesture (at, mods (6), juce::jmax (1, t[5].getIntValue()));
        return stateText();
    }
    if (k == "beginxy")
    {
        testStart = testNow = { t[2].getFloatValue(), t[3].getFloatValue() };
        canvas.beginGesture (testStart, mods (5), juce::jmax (1, t[4].getIntValue()));
        return stateText();
    }
    if (k == "drag")
        canvas.dragGesture (testNow = testStart + juce::Point<float> (t[2].getFloatValue(), t[3].getFloatValue()), mods (4));
    else if (k == "end")
        canvas.endGesture (testNow, mods (2));
    else if (k == "cancel")
        canvas.cancelGesture();
    else if (k == "tool")
        canvas.setTool ((EditTool) t[2].getIntValue());
    else if (k == "snap")
        canvas.setSnap ((SnapMode) t[2].getIntValue());
    else if (k == "fit")
        canvas.fitEvent();
    else if (k == "zoomsel")
        canvas.zoomToSelection();
    else if (k == "zoom")
        canvas.zoomTime (t[2].getDoubleValue(), canvas.zoomAnchor());
    else if (k == "scroll")
        canvas.scrollTime (t[2].getDoubleValue());
    else if (k == "page")
        insp.setPage (t[2].getIntValue());
    else if (k == "trackview")
        panel.setTrackView (t[2].getIntValue() != 0);
    else if (k == "view")
        theme->setView (t[2] == "simple" ? ViewMode::simple : ViewMode::full);
    else if (k == "open")
        mainView->setNoteEditorOpen (t[2].getIntValue() != 0);
    else if (k == "resetmenu")
        insp.resetMenuChosen (t[2].getIntValue());
    else if (k == "scale")
        applyScale (t[2].getFloatValue());
    else if (k == "size")
        setSize (t[2].getIntValue(), t[3].getIntValue());
    else if (k == "select")
    {
        std::vector<int> notes;
        for (int i = 2; i < t.size(); ++i)
            notes.push_back (t[i].getIntValue());
        canvas.setSelection (notes);
    }
    else if (k == "key")
    {
        using K = juce::KeyPress;
        struct { const char* name; int code; } const named[] = { { "up", K::upKey }, { "down", K::downKey }, { "left", K::leftKey },
                                                                 { "right", K::rightKey }, { "delete", K::deleteKey },
                                                                 { "escape", K::escapeKey }, { "space", K::spaceKey } };
        int code = juce::CharacterFunctions::toUpperCase (t[2][0]);
        for (const auto& n : named)
            if (t[2] == n.name)
                code = n.code;
        const bool used = canvas.keyPressed (K (code, mods (3).withoutMouseButtons(), t[2].length() == 1 ? t[2][0] : juce::juce_wchar()));
        return (used ? "used " : "notused ") + stateText();
    }
    else if (k == "hostselect")             // (as onNewSelection)
    {
        const auto sequence = std::find_if (trackSequences.begin(), trackSequences.end(), [&t] (const juce::ARARegionSequence* s)
                                            { return juce::String::fromUTF8 (s->getName()) == t[2]; });
        const auto regions = sequence != trackSequences.end() ? (*sequence)->getPlaybackRegions() : std::vector<juce::ARAPlaybackRegion*>();
        if (! juce::isPositiveAndBelow (t[3].getIntValue(), (int) regions.size()))
            return "error: no event";
        selected = *sequence;
        selectedRegion = regions[(size_t) t[3].getIntValue()];
        return "ok";
    }
    else if (k == "shot")
    {
        const auto image = mainView->createComponentSnapshot (mainView->getLocalBounds(), true, t.size() > 3 ? t[3].getFloatValue() : 1.0f);
        juce::FileOutputStream out { juce::File (t[2]) };
        return out.openedOk() && out.setPosition (0) && out.truncate().wasOk() && juce::PNGImageFormat().writeImageToStream (image, out)
                   ? "ok " + juce::String (image.getWidth()) + "x" + juce::String (image.getHeight()) : juce::String ("error: cannot write");
    }
    else if (k == "press")
    {
        auto& compare = mainView->compareChoice.buttons;
        struct { const char* name; juce::Button* button; } const named[] = {
            { "reset", &insp.resetButton }, { "match", &insp.matchButton }, { "off", &insp.offButton }, { "mute", &insp.muteButton },
            { "link", &insp.linkButton }, { "compare0", compare[0] }, { "compare1", compare[1] }, { "compare2", compare[2] },
            { "undo", &mainView->undoButton }, { "redo", &mainView->redoButton }, { "track", &panel.trackViewButton },
            { "play", &mainView->playButton }, { "centup", &insp.centUp }, { "centdown", &insp.centDown },
            { "prev", &panel.prevButton }, { "next", &panel.nextButton }, { "macro", &panel.macroButton },
            { "macroapply", &panel.macroPanel.applyButton }, { "macrocancel", &panel.macroPanel.cancelButton },
            { "scale", &panel.scaleButton }, { "suggest", &panel.scaleChooser.suggestButton },
            { "scaleapply", &panel.scaleChooser.applyButton }, { "scalecancel", &panel.scaleChooser.cancelButton },
            { "advanced", &mainView->rowToggle }, { "fold", &mainView->trackList.foldButton }, { "original", &panel.originalButton },
            { "inspector", &panel.inspectorFold }, { "closeeditor", &panel.closeButton }, { "openeditor", &mainView->openEditorButton },
            { "simple", &mainView->viewSwitch.simpleButton }, { "full", &mainView->viewSwitch.fullButton },
            { "edit", &mainView->editButton }, { "listen", &mainView->listenButton } };
        for (const auto& n : named)
            if (t[2] == n.name)
            {
                if (! n.button->isEnabled())
                    return "disabled";
                n.button->triggerClick();
                return "ok clicked";
            }
        return "error: no button " + t[2];
    }
    else if (k != "state")
    {
        // the inspector's fields
        struct { const char* name; ValueField& field; juce::Button& reset; } const rows[] = {
            { "pitch", insp.pitchValue, insp.pitchReset }, { "cent", insp.centValue, insp.pitchReset },
            { "timing", insp.timingValue, insp.timingReset },
            { "length", insp.lengthValue, insp.lengthReset }, { "drift", insp.driftValue, insp.driftReset },
            { "vibrato", insp.vibratoValue, insp.vibratoReset },
            { "pitchStrength", insp.pitchStrengthValue, insp.pitchStrengthReset },
            { "timingStrength", insp.timingStrengthValue, insp.timingStrengthReset }, { "gain", insp.gainValue, insp.gainReset },
            { "formant", insp.formantValue, insp.formantReset }, { "transition", insp.transitionValue, insp.transitionReset },
            { "attack", insp.attackValue, insp.attackReset }, { "detail", insp.detailValue, insp.detailReset } };
        const auto* row = std::find_if (std::begin (rows), std::end (rows), [&t] (const auto& r) { return t[2] == r.name; });
        if (row == std::end (rows))
            return "error: unknown ui command or field: " + t.joinIntoString (" ");
        auto& f = row->field;
        if (k == "value")
            return "ok " + word (f.getText());
        if (k == "edit")
            f.showEditor();
        if (k == "edit" || k == "editing")
            return "ok editing=" + juce::String ((int) f.isBeingEdited()) + " text=" + word (f.getText (true)) + " value=" + word (f.getText())
                   + " enabled=" + juce::String ((int) f.isEnabled());
        if (k == "typekey")
        {
            auto* ed = f.getCurrentTextEditor();
            if (ed == nullptr)
                return "noeditor";
            const bool used = ed->keyPressed (t[3] == "return" ? juce::KeyPress (juce::KeyPress::returnKey)
                                                               : juce::KeyPress ((int) t[3][0], juce::ModifierKeys(), t[3][0]));
            return (used ? "used text=" : "notused text=") + word (f.getText (true));
        }
        if (k == "freset" && ! row->reset.isEnabled())
            return "disabled";
        if (k == "freset")
            row->reset.onClick();
        else if (k == "typed")
            f.onTyped (t.joinIntoString (" ", 3));
        else if (k == "fdrag")
            f.onDrag (t[3].getFloatValue(), t[4] == "fine");
        else if (k == "fend")
            f.onDragEnd();
        else
            return "error: unknown ui command " + k;
    }
    return stateText();
}
