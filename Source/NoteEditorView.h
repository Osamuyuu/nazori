// The note editor (DESIGN_edit.md 8): the selected event's notes on a semitone grid against output time, the
// reference's notes as ghosts, the pitch curves, the tools, the inspector and the editor's toolbar. Built only against
// ViewState / EditorActions (Source/ViewState.h) like the rest of the view, so tools/NazoriUiShot runs it on a fake
// model: NoteEditorView turns mouse and keys into a gesture API (beginGesture, dragGesture, endGesture, keyCommand)
// that the test calls directly, and every edit leaves as an EditCommand (EditorActions::applyEdit / previewEdit).
#pragma once

#include "EditorView.h"

#include <limits>
#include <optional>
#include <tuple>
#include <utility>

namespace nazori::ui
{

/** The tools (DESIGN_edit 8.2): P1 V P D M T S R, P2 볼륨 G (F1) and 포먼트 F (F2). */
enum class EditTool : uint8_t { select = 0, pitch, drift, vibrato, time, split, protect, gain, formant };
constexpr int kNumEditTools = 9;
/** 반음 / 반음·상대 / 기준 음 / 센트 (free, in steps of a cent; DESIGN_edit 8.3), 스케일 (P2 F5: the nearest note of the key / scale). */
enum class SnapMode : uint8_t { semitone = 0, semitoneRelative, reference, free, scale };
constexpr int kNumSnapModes = 5;

/** "A4", "C#5" (MIDI note number; 60 = C4). */
juce::String noteName (int midi);
/** "A4 +3¢": the nearest semitone and the offset in cents (-50 .. +49); "A4" when the offset rounds to 0. */
juce::String pitchText (double cents);
/** "+3¢", "-12¢", "0¢". */
juce::String centsText (double cents);
/** The tool's name (선택 ...) and its hint-bar text (what the mouse does, its key). */
juce::String toolName (EditTool);
juce::String toolHint (EditTool);
/** "C 장조", "A 화성 단조", "반음계", "사용자 지정 (5음)", "스케일 없음" (F5). */
juce::String scaleName (const EditScale&);
juce::String scaleTypeName (EditScale::Type);
/** "3도 위", "6도 아래", "한 옥타브 위": an interval in steps of the scale (0: "같은 음"). */
juce::String intervalText (int steps);
/** "화음: 3도 위", "화음 (기준이 쉬는 곳)": what a harmony's note sings against the reference. */
juce::String harmonyText (const EditNote&);
/** "C", "C#" ... (a pitch class 0..11). */
juce::String keyName (int pitchClass);
/** "-6.0 dB", "0 dB", "+3.5 dB"; "150 %" for a speed (1.5). */
juce::String dbText (double db);
juce::String speedText (double speed);
/** What a transition speed does (the drag's and the inspector's text): below 100 % how fast it really gets (a slow
    transition stops at either note's middle, range::reachedTransition). */
juce::String transitionReachText (double kappa);
/** The banner of the note editor for its event's state (DESIGN_edit 8.7), the most important one; empty: none. */
juce::String editBanner (const EditView&);
/** Its hint-bar explanation. */
juce::String editBannerHint (const EditView&);

//==============================================================================
/** The note view: lanes, notes, ghosts, curves, the 박자 띠 strip and the ruler; owns the tool, the snap mode, the
    selection, zoom and scroll; turns gestures into EditCommands. */
class NoteEditorView : public juce::Component,
                       private juce::ScrollBar::Listener
{
public:
    explicit NoteEditorView (EditorActions&);
    ~NoteEditorView() override;

    struct Context
    {
        juce::Colour noteColour { 0xffd9608a };   // the selected track's colour (blobs)
        bool link = true;                         // the knobs' 연동 (default of the inspector's own)
        double pitchAmount = 1.0, timingAmount = 1.0;   // the knobs (what 자동 strengths are)
        double detailAmount = 0.0;                // the 디테일 knob (what 자동 디테일 is)
        uint32_t features = 0;                    // the P2 parts the model takes (ViewState::features)
        bool canSeek = false;                     // the host takes a play position (a click in the ruler)
    };
    /** A new state of the event (nullptr: none). During a drag the drag's base stays; a view whose previewSerial is
        the drag's newest preview replaces the local preview (the composed result, DESIGN_edit 8.3). */
    void setEdit (std::shared_ptr<const EditView>, const Context&);
    /** What is drawn: the model's view, or during a drag its local preview. nullptr: no event. */
    const EditView* shownEdit() const noexcept;
    std::shared_ptr<const EditView> getEditPtr() const noexcept { return base; }
    const Context& getContext() const noexcept { return context; }

    void setTool (EditTool);
    EditTool getTool() const noexcept { return tool; }
    void setSnap (SnapMode);
    SnapMode getSnap() const noexcept { return snap; }
    void setShowOriginal (bool);
    bool isShowingOriginal() const noexcept { return showOriginal; }
    /** The Simple view's letters: the value beside a drag and what there is to read instead of notes. */
    void setLarge (bool);
    /** The model takes this P2 part (feature::); else its tool / field is refused with featureRefusal (). */
    bool hasFeature (uint32_t f) const noexcept { return (context.features & f) != 0; }
    static juce::String featureRefusal();
    /** The key / scale of the grid: a scale being chosen (setPreviewScale), else the event's. */
    const EditScale& gridScale() const noexcept;
    /** ... and where neither is set the song's key at this output time (EditView::songKeys). */
    EditScale scaleAt (double u) const;
    EditScale scaleAt (const EditNote& n) const { return scaleAt (0.5 * (n.u0 + n.u1)); }
    /** No scale is set: the grid goes by the song's keys. */
    bool followsSongKeys() const noexcept;
    bool hasScale() const noexcept { return gridScale().isSet() || followsSongKeys(); }
    /** While the scale chooser is open: the grid shows this scale (nullptr: the event's again). */
    void setPreviewScale (const EditScale*);
    /** The 음정 맞춤 macro's command for the notes it covers now (F4): their new centre / drift pins. Kind::none when
        it changes nothing (no note, every note already there). */
    EditCommand pitchMacroCommand (const PitchMacro&) const;
    /** A panel over the view is open (음정 맞춤, the scale chooser): the view takes no clicks and no gestures; the keys
        it would use do nothing (Esc: onModalEscape); every other key, Space above all, still goes to the host. */
    void setModal (bool);
    bool isModal() const noexcept { return modal; }
    std::function<void()> onModalEscape;
    /** Ctrl+Delete (the event's manual edits, all) and Ctrl+Shift+Delete (the track's): the panel's inspector does it. */
    std::function<void (bool track)> onResetEdits;
    /** The model took a commit. */
    std::function<void()> onApplied;

    //==============================================================================
    // gesture API (DESIGN_edit 8.8): component coordinates; the mouse handlers call exactly these
    /** clicks >= 2: the tool's double-click action (snap, 자동 <-> 0 %, onset to the ghost, merge, remove area). */
    void beginGesture (juce::Point<float> position, juce::ModifierKeys mods, int clicks = 1);
    void dragGesture (juce::Point<float> position, juce::ModifierKeys mods);
    void endGesture (juce::Point<float> position, juce::ModifierKeys mods);
    /** Drops a drag in progress (Esc): the preview is withdrawn, nothing is applied. */
    void cancelGesture();
    /** One key while the view has keyboard focus (DESIGN_edit 8.5). false: not used (Space above all), so the host
        gets it. */
    bool keyCommand (const juce::KeyPress&);
    bool isDragging() const noexcept;

    //==============================================================================
    /** transition: the mark between a note and its legato neighbour, or (where its speed can be changed,
        EditNote::transitionWorks) the rear part of the note before it (the pitch tool, F3); handle: a time handle inside
        a note, its head under the blob included (the 박자 tool, F6). */
    enum class Part : uint8_t { none, body, front, back, separation, area, areaStart, areaEnd, transition, handle };
    struct Hit
    {
        Part part = Part::none;
        int note = -1;          // body / front / back / transition / handle; separation: the note before it
        int area = -1;          // protected area
        int handle = -1;        // handle: its index in the note's timeHandles
    };
    /** What the mouse would act on at 'position' with the current tool. */
    Hit hitAt (juce::Point<float> position) const;
    /** The note before the transition whose mark is nearest to 'p', at most 'reach' pixels away; -1: none. */
    int transitionMarkAt (const EditView& e, juce::Point<float> p, float reach) const;

    // geometry (component coordinates)
    juce::Rectangle<float> plotArea() const noexcept;      // the lanes
    juce::Rectangle<float> stripArea() const noexcept;     // 박자 띠 (empty in a low view)
    juce::Rectangle<float> rulerArea() const noexcept;
    float xForTime (double u) const noexcept;
    double timeForX (float x) const noexcept;
    float yForCents (double cents) const noexcept;
    double centsForY (float y) const noexcept;
    /** A note's blob as drawn (shown position), in component coordinates. */
    juce::Rectangle<float> noteBox (int note) const;
    /** The centre of the mark of the transition into the note after 'note' (F3): on the boundary, halfway between the two
        blobs (beside both when the step is wider than a blob). */
    juce::Point<float> transitionMark (int note) const;
    float laneHeight() const noexcept { return laneH; }
    double pixelsPerSecond() const noexcept { return pxPerSec; }
    double viewStart() const noexcept { return viewU0; }
    double topCents() const noexcept { return topC; }

    void fitEvent();                                        // H
    void zoomToSelection();                                 // Z
    void zoomTime (double factor, float anchorX);           // Ctrl+wheel, + / -
    /** What the zoom buttons and keys keep in place: the play position while it is in view, else the middle. */
    float zoomAnchor() const noexcept;
    void zoomPitch (double factor, float anchorY);          // Alt+wheel
    void scrollTime (double seconds);                       // Shift+wheel
    void scrollPitch (double cents);                        // wheel

    /** Where the view of each event was scrolled and zoomed to by the user, the shown one's as it is now (the events shown as
        a whole are not in it). An event comes back at its place, also in the next window (WindowState::places). */
    std::map<uint64_t, WindowState::Place> getPlaces() const;
    void setPlaces (std::map<uint64_t, WindowState::Place>);
    /** Scrolls to this span of output time when little of it is in view (the track view: another event was chosen). */
    void reveal (double u0, double u1);

    const std::vector<int>& getSelection() const noexcept { return selection; }
    void setSelection (std::vector<int>);
    void selectAll();
    int getSelectedArea() const noexcept { return selectedArea; }

    //==============================================================================
    // what the editor did (the inspector, the panel and the tests read these)
    bool canEdit() const noexcept;
    /** Why the event cannot be edited (empty when it can). */
    juce::String refusal() const;
    /** Sends a committed edit (fills serial and label) and remembers it. */
    /** (the answer: what the model did with it; 'refused' too when nothing was sent) */
    EditAnswer apply (EditCommand);
    /** An edit made outside the note view (the inspector's value drags, 음정 맞춤): previewed and shown like a drag of the view;
        endExternal commits it (one undo step) or drops it. beginExternal: from the state shown now (previewExternal begins one
        too, when none runs). */
    void beginExternal();
    void previewExternal (const EditCommand&);
    void endExternal (bool commit);
    /** The state such an edit measures from (nullptr: none runs; Esc, an undo or another event can have ended it). */
    const EditView* externalBase() const noexcept { return drag.kind == DragKind::external ? drag.base.get() : nullptr; }
    /** Rises when the notes changed under such an edit (an undo, other notes): its maker makes it again. */
    int externalChangeCount() const noexcept { return externalChanges; }
    /** The notes 'notes' of 'was', an earlier state of the shown event(s), by their index now; the ones that are gone are left out. */
    std::vector<int> notesNow (const EditView& was, const std::vector<int>& notes) const;
    /** Something outside changed what the hint shows (the inspector shown or hidden). */
    void changedFromOutside() { changed (false); }
    /** The model's answer to the edit just applied (the adapter calls it right after EditorActions::applyEdit):
        applied keeps a drag's local preview until the model's next revision of the event, up to 10 s (a full render
        can take seconds); else it is dropped at once, and a refusal is said. Without an answer it stays at most 1.5 s. */
    void commitAnswered (EditAnswer);
    /** The selection's values for the hint bar while the inspector is hidden (compact layout); empty: none. */
    std::function<juce::String()> summary;
    const EditCommand& lastCommand() const noexcept { return last; }
    const EditCommand& lastPreview() const noexcept { return lastPreviewCommand; }
    int appliedCount() const noexcept { return numApplied; }
    int previewCount() const noexcept { return numPreviews; }
    /** The hint-bar text: a drag's live value or its limit, what the mouse is over, a refusal, else the tool's hint. */
    juce::String getFeedback() const;
    /** What the hint bar says about the part of the view at 'position' (a note, a ghost, a protected area, the
        박자 띠, the ruler); empty over plain lanes. */
    juce::String hoverHintAt (juce::Point<float> position) const;
    /** The last drag hit a limit of the free room (owner decision 5: true saturation) or of a value. */
    bool wasClamped() const noexcept { return clamped; }
    /** The hint bar says this at once, wherever the mouse is, for kNoticeMs (the inspector's: a value it had to stop;
        an edit that did not come out as asked), then as the view's feedback. */
    void showNotice (const juce::String& text);
    /** The selected notes up or down by so many cents, as the arrow keys do. */
    void nudgePitch (double cents) { applyPitchDelta (cents, ko (u8"음높이")); }
    /** That text while it is new, else empty. */
    juce::String getNotice() const;
    static constexpr int kNoticeMs = 6000;
    /** The attack speeds note 'note' of the shown event can reach (F6): EditView's, else the model's on request
        (EditorActions::attackRange, kept until the model's next state; at most kMaxRoomRequests asked per state), else
        the whole range 0.5 - 2. first > second (+inf / -inf): computed, no speed is placed as asked (범위 없음);
        [1, 1]: the note takes no attack anchor. */
    std::pair<double, double> attackReach (int note);

    /** Asks the model for the free room of the notes a time move or stretch of 'notes' is about to move (the first
        and last note of each run of consecutive notes) where EditView did not fill it (hasNoteRoom false: long takes;
        EditorActions::noteRoom). The answers are kept until the model's next state of the event. Drags, keys and
        double-clicks call it themselves; the inspector calls it before its timing and length changes. */
    void prepareRooms (const std::vector<int>& notes);
    /** How many rooms were asked from the model so far (EditorActions::noteRoom calls). */
    int roomRequests() const noexcept { return numRoomRequests; }
    /** At most this many rooms are asked at once (each costs the model a few ms on the message thread); notes past it
        are clamped by the editor's own limits, and the model's composition still stops them where the room ends. */
    static constexpr int kMaxRoomRequests = 24;

    /** Clamps a time move of 'notes' (indices of the shown event) by 'delta' seconds to their free room and the
        +-1 s rule; 'why' gets the hint when it clamps (else empty). */
    double clampMove (const std::vector<int>& notes, double delta, juce::String& why) const;
    /** Clamps a new onset (front edge) / end (back edge) of note n. */
    double clampFront (int n, double onset, juce::String& why) const;
    double clampBack (int n, double end, juce::String& why) const;
    /** Clamps a note's centre to +-1200 cents of the recording's ('why' as above; not touched when it does not clamp). */
    double clampCentre (const EditNote&, double centre, juce::String& why) const;
    /** What the notes beside moved or stretched ones do, as the composition plays it (decision 5, DESIGN_edit 7.4): a note
        nobody placed gives up room beyond the free room (its near edge moves, its far edge stays; the parts of a note that
        the user split go as one, up to a placed one) or, where it touches, follows the edge that moves away. Of a placed
        note that touches only the shared separation goes along. (note index, new u0, new u1) of each note that changes. */
    struct Span { int note = -1; double u0 = 0.0, u1 = 0.0; };
    std::vector<Span> neighbourSpans (const EditView&, const std::vector<Span>& moved) const;

    struct DrawnText
    {
        juce::String text;
        juce::Rectangle<float> box;     // where it was drawn
        float width = 0.0f;             // its own width
    };
    struct PaintStats
    {
        int notes = 0, ghosts = 0, selected = 0, badges = 0, areas = 0, neighbourPreviews = 0;
        int correctedColumns = 0, originalColumns = 0, referenceColumns = 0, lanes = 0;
        bool roomBar = false, clampMark = false, emptyText = false;
        int badgeKinds = 0;             // prop:: bits for which a badge was drawn
        std::vector<DrawnText> texts;   // every text painted (gutter, ruler, drag labels, empty text)
        double ms = 0.0;
        float lanesMs = 0.0f, notesMs = 0.0f, curvesMs = 0.0f, outlinesMs = 0.0f;   // parts of it
        // P2: time handles and transition marks drawn, muted notes (outlines only), formant marks, lanes of the scale
        // and off it (a scale set), event borders (the track view)
        int handles = 0, transitionMarks = 0, muted = 0, formantMarks = 0, scaleLanes = 0, offScaleLanes = 0, eventBorders = 0;
        int lockedTransitions = 0;      // marks drawn crossed: the speed cannot be changed there
        int keyLines = 0, keyNames = 0; // the song's keys: borders between two, names written
        int unsureMarks = 0;            // a harmony's notes that may be meant to be another
        std::vector<float> guides;      // where a time drag's limits are drawn (x)
        float minBlobHeight = 0.0f, maxBlobHeight = 0.0f;   // F9: the blobs' heights (loudness)
    };
    const PaintStats& lastPaint() const noexcept { return stats; }      // (of the last whole paint)
    double lastStripMs = 0.0;                                           // how long the last paint of a strip took (tests)

    std::function<void()> onToolChanged, onSnapChanged, onSelectionChanged, onFeedbackChanged, onViewChanged;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    bool keyPressed (const juce::KeyPress&) override;
    /** Keeps two releases from the host: that of an Alt key that was used here (Windows would open the host window's menu
        bar with it, and that takes the next key), and that of the Enter that ended a typed value (Studio One takes the
        keyboard back when Enter is released in a plug-in's window: the next Ctrl+Z or Delete would be the host's). */
    bool keyStateChanged (bool isKeyDown) override;
    /** The keyboard comes (back) to the notes: a value was typed, and the key that ended it is still down. */
    void takeKeyboard()
    {
        endKeyDown = true;
        if (isShowing())
            grabKeyboardFocus();
    }
    void focusLost (FocusChangeType) override { altUsed = endKeyDown = false; }
    juce::MouseCursor getMouseCursor() override;
    /** The cursor at 'position' for the current tool, the part under it and the drag in progress (getMouseCursor
        asks it at the mouse position). Over an event that cannot be edited only the plain cursors show. */
    juce::MouseCursor cursorAt (juce::Point<float> position) const;

    /** While a drag that moves something (pitch, time, edges, the rubber band, a protected area) reaches past an edge of
        the lanes, the view scrolls that way (DAW-style: the content under the pointer keeps following the pointer, so
        a note can be dragged beyond the visible range). An edge counts from kAutoScrollEdge pixels inside it, unless
        the drag started that close to it (then from the edge itself). The speed grows with the distance past it
        (40 + 20 px/s per pixel, at most kAutoScrollMaxSpeed); it is applied for the time since the last step (steps at
        least 10 ms apart, at most 50 ms counted), so it does not depend on how often the mouse reports. Mouse drags
        repeat while the button is held (beginDragAutoRepeat); the release itself never scrolls. */
    static constexpr float kAutoScrollEdge = 16.0f, kAutoScrollMaxSpeed = 1200.0f;
    static constexpr int kAutoScrollRepeatMs = 40;
    /** The pixels the last drag event scrolled (time, pitch; 0 when it did not). */
    juce::Point<float> lastAutoScroll() const noexcept { return lastScroll; }
    /** Milliseconds, for the auto-scroll's speed and a notice's age (tests replace it with their own clock). */
    std::function<double()> clock = [] { return juce::Time::getMillisecondCounterHiRes(); };

    juce::ScrollBar timeBar { false }, pitchBar { true };
    /** The host's play position over the lanes, the strip and the ruler. */
    PlayheadLine playhead;
    /** While the host plays: the view pages along when the line runs out of it (재생 위치 따라가기; asked each time). */
    std::function<bool()> followsPlayback;

private:
    enum class DragKind : uint8_t { none, pending, pitch, time, front, back, drift, vibrato, band, newArea, areaStart,
                                    areaEnd, areaMove, external, gain, formant, transition, handle };
    struct Drag
    {
        DragKind kind = DragKind::none;
        juce::Point<float> start, now;          // start: where the drag began, in the view as it is now (it follows a scroll)
        juce::Point<float> origin;              // where the drag began on screen (never moved)
        double startU = 0.0, startC = 0.0;      // ... in output time and cents (what 'start' follows)
        bool roomsAsked = false;                // the moved notes' free room was asked for (prepareRooms)
        int handle = -1;                        // a time handle being dragged (its index after the drag's start)
        juce::ModifierKeys mods;
        int note = -1;                          // the note under the mouse at the start
        int area = -1;
        std::vector<int> notes;                 // what moves (sorted)
        std::shared_ptr<const EditView> base;   // the event when the drag began
        EditCommand command;                    // what it would apply now
        bool moved = false;
        int previews = 0;                       // previews sent during this drag
        std::vector<int> bandBase;              // rubber band: the selection before (Ctrl / Shift add)
    };
    struct RoomBar
    {
        double lo = 0.0, loFree = 0.0, hiFree = 0.0, hi = 0.0;     // reachable / free spans of the moved block
        double at0 = 0.0, at1 = 0.0;                               // where the block is now
        bool hitLo = false, hitHi = false;
    };

    void scrollBarMoved (juce::ScrollBar*, double newRangeStart) override;
    /** The host plays at 'songSeconds', where the view does not reach: the page with it (its left part). */
    void followPlayhead (double songSeconds);
    /** A press in the ruler, and a drag along it: the host's play position goes there. */
    void seekTo (float x);
    void updateScrollBars();
    void clampView();
    /** During a drag: the drag's start follows a change of the view (scroll, zoom), so the drag keeps measuring from
        the content it began on. */
    void followView();
    /** One auto-scroll step for the drag at 'position' (see kAutoScrollEdge); true when the view moved. */
    bool autoScroll (juce::Point<float> position);
    /** dragGesture; 'scroll' false: the release (no auto-scroll step). */
    void dragTo (juce::Point<float> position, juce::ModifierKeys mods, bool scroll);
    /** How far a drag has gone along what it changes (against kDragThreshold): up and down for a pitch, volume ...
        drag, sideways for one in time. A click that slips across that direction changes nothing. */
    static float dragDistance (DragKind, juce::Point<float> d);
    /** 'e' with the free room of the run ends of 'notes' filled from the model where it was missing (a copy; 'e'
        itself when nothing was missing or the model knows none). */
    std::shared_ptr<const EditView> withRooms (std::shared_ptr<const EditView> e, const std::vector<int>& notes);
    /** The event the clamps read: the drag's base during a drag, else the model's view with the rooms asked so far. */
    std::shared_ptr<const EditView> roomBase() const;
    /** Sends a committed edit with a given serial (0: a new one). */
    void applyWithSerial (EditCommand, uint32_t serial);
    /** Drops the model's preview (Kind::none with a new serial, so the newest serial wins also for a drop). */
    void dropPreview();
    void changed (bool feedback = true);
    void setFeedback (const juce::String&, bool limit);
    void reshapeBody (EditView&, const EditNote& before, const NoteChange&) const;
    void buildPreview();
    void sendPreview();
    void finishDrag();
    void doubleClick (juce::Point<float>, juce::ModifierKeys);
    void selectFromClick (int note, juce::ModifierKeys);
    /** After a new state came ('was': the one before it, of the same view): every index held here (the selection, the note under
        the mouse, a drag's notes, a protected area) goes to its note's place in the new list, or goes with it. A drag goes on when
        its notes are all there, else it is over. True when the selection's indices changed. */
    bool followNotes (const EditView& was);
    /** The drag on the notes of the new state (at: the new index of each note); false: one of its notes is gone. */
    bool followDrag (const std::vector<int>& at);
    /** Ends a drag whose notes (or area) are gone: nothing is applied. */
    void endLostDrag();
    /** The view shows what the drag began on: a value back where it started. (Not 'base': it can hold the drag's preview, or lack
        a commit on its way.) */
    void showDragBase();
    /** The drag is over and nothing is applied: its preview is withdrawn, and what it began on is shown at once, until the model's
        view has caught up. */
    void leaveDrag();
    /** After a finished drag its preview (or what a dropped one began on) stays until the model's view shows the commit, or no
        longer shows the dropped preview, or it takes too long. True when it goes now. */
    bool modelCaughtUp();
    /** The new state with the values and curves 'was' had for its notes: what a drag measures from, or the preview of a commit on its
        way, when the list of notes changed meanwhile (the new state can hold the drag's own preview). */
    std::shared_ptr<EditView> withValuesOf (const EditView& was, const std::vector<int>& at) const;
    NoteChange changeFor (const EditView&, int note) const;
    double snapCentre (const EditView&, int note, double wanted, double startCentre, double delta, bool freeMode) const;
    int ghostFor (const EditView&, double u0, double u1) const;
    void applyPitchDelta (double cents, const juce::String& label);
    void applyTimeDelta (double seconds);
    void applyKeys (const EditCommand& c, const EditView& e);
    void paintLanes (juce::Graphics&, juce::Rectangle<float> plot, const EditView*);
    void paintKeys (juce::Graphics&, juce::Rectangle<float> plot, const EditView*);
    void paintCurves (juce::Graphics&, const EditView&);
    void paintNotes (juce::Graphics&, juce::Rectangle<float> plot, const EditView&);
    void paintStrip (juce::Graphics&, juce::Rectangle<float> strip, const EditView&);
    void paintRuler (juce::Graphics&, juce::Rectangle<float> ruler, const EditView*);
    void paintDragOverlay (juce::Graphics&, juce::Rectangle<float> plot, const EditView&);
    void drawText (juce::Graphics&, const juce::String&, juce::Rectangle<float>, juce::Justification, juce::Colour,
                   bool bold = false, float em = 13.0f);
    /** The value of a drag beside its note. */
    void drawPill (juce::Graphics&, const juce::String&, juce::Rectangle<float> note, juce::Colour textColour,
                   juce::Colour fill);
    int firstVisibleNote (const EditView&, double u) const;

    EditorActions& actions;
    std::shared_ptr<const EditView> base;           // the model's latest view
    std::shared_ptr<EditView> preview;              // a drag's local preview (or nullptr)
    Context context;
    EditTool tool = EditTool::select;
    SnapMode snap = SnapMode::semitone;
    bool showOriginal = true;
    std::vector<int> selection;
    int anchorNote = -1;
    int selectedArea = -1;
    int hoverNote = -1;
    Drag drag;
    uint32_t nextSerial = 1, lastPreviewSerial = 0;
    uint64_t awaitRevision = 0;                     // after a commit: keep the preview until a newer revision comes
    juce::uint32 awaitSince = 0, awaitTimeout = 1500;
    bool awaiting = false;                          // a commit's composed state is still to come
    bool dropping = false;                          // the model's view still shows the preview of a drag that was dropped
    std::vector<Span> neighbourPreview;             // the neighbours a drag moves (drawn dashed)
    RoomBar roomBar;
    EditCommand last, lastPreviewCommand;
    int numApplied = 0, numPreviews = 0, externalChanges = 0;
    juce::String feedback, hover, notice;
    /** Where the mouse was when 'feedback' was said: the note or area under it, and the part of the view. */
    using MousePlace = std::tuple<int, int, int>;
    MousePlace placeAt (juce::Point<float>) const;
    std::optional<MousePlace> saidOver;
    double noticeSince = 0.0;                       // (on 'clock')
    bool feedbackIsLimit = false, clamped = false;
    uint64_t fittedEvent = 0;
    bool accepted = false;                          // the model took the commit just sent (commitAnswered)
    EditAnswer answered = EditAnswer::refused;      // ... and its answer
    bool altUsed = false;                           // a key, a drag or the wheel took the Alt key held now
    bool endKeyDown = false;                        // Enter (Esc) ended a typed value and is not released yet
    bool pressSplit = false;                        // the last press with 나누기 split a note (a second click there
                                                    // does not merge it again)
    /** The notes (index, input start) whose place or length the newest commit set. Notes in a row are each limited as if
        they were alone, so together they can end up otherwise (EditNote::placeMissed, lengthMissed): said when the view
        of that commit comes. So is anything else that a note or an area does not get since then, compared with the view
        before the commit (centreMissed, strengthMissed, EditView::areaMissed). */
    std::vector<std::pair<int, double>> askedTimes;
    std::shared_ptr<const EditView> askedFrom;
    void checkAsked();
    bool fitted = false, autoFit = true;            // autoFit: the user has not zoomed or scrolled since the fit
    std::map<uint64_t, WindowState::Place> places;
    // a place the view was opened at: kept through the sizes the host gives a new window, until the user moves the view
    std::unique_ptr<WindowState::Place> opened;
    void userMoved() { autoFit = false; opened.reset(); }
    void keepPlace (const EditView&);
    void showPlace (const WindowState::Place&);
    double viewU0 = 0.0, pxPerSec = 100.0, topC = 7200.0;
    float laneH = 14.0f;
    juce::Point<float> lastScroll;
    double scrollClock = -1.0;                      // when the auto-scroll last stepped (< 0: not in an edge zone)
    // the model's view with the free room of some notes asked on request (prepareRooms); valid while 'base' is
    // roomedFrom (a newer state of the event drops it)
    std::shared_ptr<const EditView> roomed, roomedFrom;
    int numRoomRequests = 0;
    PaintStats stats;
    std::unique_ptr<EditScale> previewScale;        // the scale chooser's choice while it is open
    std::vector<std::pair<int, std::pair<double, double>>> attackAsked;    // attackReach's answers for 'base'
    int attackRequests = 0;
    bool modal = false;                             // a panel over the view (setModal)
    bool large = false;                             // the letters of the Simple view
    bool seeking = false;                           // a press in the ruler is held
    float soughtX = 0.0f;                           // where it last asked for
    // what paint draws: the notes and curves between these x, the note names. The play position moving over the view has
    // only thin strips of it painted again: there, what reaches into the strip (kPaintBefore: a note's badges run on to
    // the right of it), and lastPaint () stays that of the last whole paint
    float paintFrom = 0.0f, paintTo = 0.0f;
    bool paintGutter = true;
    static constexpr float kPaintBefore = 140.0f, kPaintAfter = 16.0f;
    static constexpr float kGutterW = 44.0f, kRulerH = 20.0f, kStripH = 20.0f, kBarW = 8.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NoteEditorView)
};

//==============================================================================
/** The inspector's rows scroll with the wheel, but not under a value that is being dragged. */
class InspectorViewport : public juce::Viewport
{
public:
    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (! e.mods.isAnyMouseButtonDown())
            juce::Viewport::mouseWheelMove (e, w);
    }
};

/** A value of the inspector: drag up / down to change it (Shift, Ctrl, Cmd: fine), double-click to type it. */
class ValueField : public juce::Label
{
public:
    ValueField();
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void paint (juce::Graphics&) override;

    static constexpr float kFine = 0.25f;
    /** Pixels moved up since the press, those with a key for fine movement held counted as kFine of a pixel ('fine': all of them are
        still to be counted so). */
    std::function<void (float pixels, bool fine)> onDrag;
    std::function<void()> onDragEnd;
    /** The box to type in opened. */
    std::function<void()> onOpened;
    std::function<void (const juce::String&)> onTyped;
    /** Enter or Esc ended the typing (not a click elsewhere). */
    std::function<void()> onKeyEnd;
    bool isDragging() const noexcept { return dragging; }

private:
    /** Hears the editor's keys before it does: which one ended the typing. */
    struct EndKeys : public juce::KeyListener
    {
        bool keyPressed (const juce::KeyPress& k, juce::Component*) override
        {
            ended = k.isKeyCode (juce::KeyPress::returnKey) || k.isKeyCode (juce::KeyPress::escapeKey);
            return false;
        }
        bool ended = false;
    };
    juce::TextEditor* createEditorComponent() override;
    void editorShown (juce::TextEditor*) override;
    void editorAboutToBeHidden (juce::TextEditor*) override;
    EndKeys endKeys;
    void textWasEdited() override;
    float lastY = 0.0f, moved = 0.0f;
    bool held = false, dragging = false;
};

/** The inspector (DESIGN_edit 8.4): the selection's values; drag, type, reset. */
class NoteInspector : public juce::Component
{
public:
    explicit NoteInspector (NoteEditorView&);
    /** Shows the canvas's selection (call when the selection or the event changes). */
    void refresh();
    /** The height the rows need at this width (in the current form, or in the dense form or not). */
    int idealHeight (int width) const { return idealHeight (width, dense); }
    int idealHeight (int width, bool denseForm) const;
    /** The dense form, for a column too low for the rows (window heights 440 - 640 px): rows of 20 px instead of 24,
        원래 and 자동 on one line where both fit the width, buttons of 26 px. */
    void setDense (bool);
    bool isDense() const noexcept { return dense; }
    /** 원래 and 자동 fit on one line at this width (the dense form puts them there). */
    bool originalAndAutoOnOneLine (int width) const;
    /** [기준에 맞추기] and [보정 끄기] side by side at this width (else one under the other). */
    bool presetsSideBySide (int width) const;
    void resized() override;
    void paint (juce::Graphics&) override;
    void setLink (bool);
    bool isLinked() const noexcept { return link; }
    /** 연동 as set in the inspector itself (0 / 1); -1: it goes with the knobs'. */
    int getOwnLink() const noexcept { return linkSet ? (link ? 1 : 0) : -1; }
    void setOwnLink (int);
    /** "1음: A4 +3¢ · 박자 +12 ms ..." for the hint bar when the inspector is hidden (compact layout). */
    juce::String summary() const;
    /** The page: 0 기본 (8.4 P1), 1 고급 (P2: 볼륨, 음소거, 포먼트, 전환 속도, 어택, 디테일). */
    void setPage (int);
    int getPage() const noexcept { return page; }

    juce::Label title, emptyLabel;
    juce::Label pitchLabel, originalLabel, autoLabel, timingLabel, lengthLabel, driftLabel, vibratoLabel,
                pitchStrengthLabel, timingStrengthLabel, gatedNote;
    ValueField pitchValue, timingValue, lengthValue, driftValue, vibratoValue, pitchStrengthValue, timingStrengthValue;
    IconButton pitchReset, timingReset, lengthReset, driftReset, vibratoReset, pitchStrengthReset, timingStrengthReset;
    // under 음높이: how far the note is from its name's pitch, in cents (drag, type), and a cent down / up (Shift: 10)
    juce::Label centLabel;
    ValueField centValue;
    IconButton centDown, centUp;
    mouse::PushButton linkButton, resetButton, matchButton, offButton;
    IconButton resetMenuButton;
    // the 고급 page (P2); under 전환 속도 how fast a slow transition really gets or that it cannot be changed, under 어택
    // the speeds the note can reach
    juce::Label gainLabel, formantLabel, transitionLabel, attackLabel, detailLabel, transitionReach, attackReach;
    ValueField gainValue, formantValue, transitionValue, attackValue, detailValue;
    IconButton gainReset, formantReset, transitionReset, attackReset, detailReset;
    mouse::PushButton muteButton;

    /** The menu 종류별로 되돌리기 (built and answered without a window, for the tests). Its answer is for the event it was opened on. */
    juce::PopupMenu createResetMenu() const;
    void resetMenuChosen (int);
    /** A field's box opened: what is typed there is for the notes selected now, whatever is selected or how many notes there are
        when it comes. */
    void boxOpened (ValueField&);
    /** Every manual edit of the event (of the selected notes' events; 'track': of the whole track) away, one undo step:
        Ctrl+Delete, Ctrl+Shift+Delete. The hint bar says what happened. */
    void resetEdits (bool track);
    /** The values shown were refreshed. */
    std::function<void()> onRefreshed;
    /** The name of the selected notes' pitch, where it is one ("A#4"; else empty). */
    juce::String noteNameShown() const { return nameShown; }
    bool hasSelection() const { return canvas.shownEdit() != nullptr && ! canvas.getSelection().empty(); }

private:
    void refreshValues();
    juce::String nameShown;
    void dragValue (int row, float pixels, bool fine);
    void endDrag();
    void typed (int row, const juce::String&);
    void resetProps (uint32_t bits, const juce::String& label);
    /** ↺ of 박자 (the note back at its automatic place, its length kept) and of 길이 (its automatic length, its place
        kept); with nothing else moved both ends are automatic again. */
    void resetTime (bool lengthRow);
    /** The selected notes event by event (the track view shows several): from the first to the last of each. */
    struct Run { uint64_t eventId = 0; double t0 = 0.0, t1 = 0.0; };       // (eventId 0: the event's own view)
    std::vector<Run> selectedRuns() const;
    /** Asks for the free room of each selected note on its own (at most NoteEditorView::kMaxRoomRequests notes; past
        that the editor's own limits hold, and the model's composition). */
    void prepareOwnRooms();
    /** Called by the values of a change (sendChange) that had to stop at a limit: why. The hint bar says it. */
    void limited (const juce::String& why);
    void setStrengths (double value, const juce::String& label);
    void sendChange (const std::function<void (NoteChange&, const EditNote&)>&, uint32_t bits, const juce::String& label,
                     bool preview);
    /** The notes an edit is for: the selection, or the notes the box of a typed value was opened on. */
    std::vector<int> targets() const;
    std::pair<uint64_t, uint64_t> shownEvent() const;

    NoteEditorView& canvas;
    bool link = true, linkSet = false, dense = false;
    int page = 0;
    bool dragHeld = false;                  // a field's drag runs (the button is down)
    juce::Component::SafePointer<ValueField> box;       // the open box, and the notes it was opened on
    std::shared_ptr<const EditView> boxView;
    std::vector<int> boxNotes;
    const std::vector<int>* typedFor = nullptr;         // during 'typed'
    mutable std::pair<uint64_t, uint64_t> menuEvent;    // the event the menu was opened on (createResetMenu)
    std::vector<int> rows;
    juce::String limitReason;               // of the change being made: the first reason, how many notes were stopped
    int numLimited = 0;
};

//==============================================================================
/** The track view (P2 F8): every event of the selected track in one note view on the song timeline. setEvents builds
    the view's EditView (each event's notes, ghosts, protected areas and curves shifted by its start against the first
    event's); the commands of that view come back here and go on to the model as each event's (NoteChange::eventId /
    EditCommand::eventId, the event's own note indices and output times). In the event view (not active) every call
    goes on unchanged. */
class TrackViewAdapter : public EditorActions
{
public:
    explicit TrackViewAdapter (EditorActions& model) : model (model) {}

    void setActive (bool b) noexcept { active = b; }
    bool isActive() const noexcept { return active; }
    /** The track's events in song order; 'current': the event the model shows (EditView::eventId). */
    void setEvents (const std::vector<std::shared_ptr<const EditView>>&, uint64_t current);
    /** The merged view (nullptr: no events). */
    std::shared_ptr<const EditView> merged() const noexcept { return view; }
    /** The event the model shows (setEvents), and its place in the merged view (false: not in it). */
    uint64_t current() const noexcept { return currentEvent; }
    bool currentSpan (double& u0, double& u1) const;
    /** A merged note's event and its index there (false: none). */
    bool sourceOf (int note, uint64_t& eventId, int& index) const;
    /** The command for the model: each part translated to its event (Kind::none when nothing is left). */
    EditCommand toModel (const EditCommand&) const;
    // EditorActions
    void setTrackRole (int i, Role r) override { model.setTrackRole (i, r); }
    void setParams (const Params& p) override { model.setParams (p); }
    void setCompare (bool b) override { model.setCompare (b); }
    void selectTrack (int i) override { model.selectTrack (i); }
    void applyEdit (const EditCommand&) override;
    void previewEdit (const EditCommand&) override;
    void undo() override { model.undo(); }
    void redo() override { model.redo(); }
    void setCompareMode (int m) override { model.setCompareMode (m); }
    void stepEvent (int d) override { model.stepEvent (d); }
    bool noteRoom (int note, EditNote& out) override;
    bool attackRange (int note, EditNote& out) override;
    void suggestScale() override { model.suggestScale(); }
    void setTrackView (bool b) override { model.setTrackView (b); }
    bool playPosition (double& s, bool& p) override { return model.playPosition (s, p); }
    bool setPlayPosition (double s) override { return model.setPlayPosition (s); }
    bool setPlaying (bool b) override { return model.setPlaying (b); }

    /** A command nothing of which could go to an event (two events' notes merged ...): the editor drops its preview. */
    std::function<void()> onRefused;

private:
    struct Source { uint64_t eventId = 0; int index = -1; double offset = 0.0; bool editable = true; };
    EditorActions& model;
    bool active = false;
    uint64_t currentEvent = 0;
    std::vector<std::shared_ptr<const EditView>> events;
    std::vector<Source> notes;
    std::vector<std::pair<uint64_t, double>> offsets;      // per event: its id and its shift in the merged view
    std::shared_ptr<const EditView> view;
};

/** 음정 맞춤 (P2 F4, Melodyne's Correct Pitch): a panel over the note view. Its controls preview the result on the
    notes (the canvas's external preview); [적용] makes it one undo step, [취소] drops it. */
class PitchMacroPanel : public juce::Component
{
public:
    explicit PitchMacroPanel (NoteEditorView&);
    /** Shows it for the canvas's selection (the whole event when nothing is selected) and previews at once. */
    void open();
    /** [적용] (true) or [취소]. */
    void close (bool apply);
    PitchMacro getMacro() const;
    void setMacro (const PitchMacro&);
    /** The model's state changed: when the notes did under the open panel, its result is made again from them. */
    void refreshFromModel();
    /** The notes the macro changes now. */
    int changedNotes() const noexcept { return changed; }
    void resized() override;
    void paint (juce::Graphics&) override;
    /** Tall (the default), or wide and low (three rows) for a view lower than the tall form: with the view's letters, or with the largest
        below them for which 'room' has the place (another system's letters may be wider). */
    void setWide (bool, juce::Rectangle<int> room = {});
    bool isWide() const noexcept { return wide; }
    /** The Simple view's letters. */
    void setLarge (bool);
    int idealWidth() const;
    int idealHeight() const;
    int wideWidth() const;
    int wideHeight() const;

    juce::Label title, centreLabel, centreValue, driftLabel, driftValue, targetLabel, scopeLabel, countLabel;
    mouse::FineSlider centreSlider, driftSlider;
    ChoiceButtons targetChoice, scopeChoice;
    mouse::PushButton includeEdited, applyButton, cancelButton;
    std::function<void()> onClosed;

private:
    void update();
    void setLetters();
    int rowHeight() const;
    int labelColumn() const;
    int valueColumn() const;
    NoteEditorView& canvas;
    int changed = 0, changesSeen = 0;
    bool updating = false, wide = false, large = false;
    float em = 14.0f;                   // the names' and the buttons' letters now (setWide, setLarge)
    double transition = std::numeric_limits<double>::quiet_NaN();     // PitchMacro::transition (setMacro)
};

/** The key / scale chooser (P2 F5): a panel over the note view. The grid shows the choice at once (setPreviewScale);
    [적용] sets it (one undo step, EditCommand::Kind::setScale), [취소] leaves the event's. [기준에서 찾기] asks the model
    for the key of the reference's notes (EditorActions::suggestScale); its best three answers appear as buttons with
    their scores, the first one chosen (owner decision 2026-12-23), another one a click away. */
class ScaleChooser : public juce::Component
{
public:
    ScaleChooser (NoteEditorView&, EditorActions&);
    void open();
    void close (bool apply);
    /** The model's state changed (the suggestion may have come). */
    void refreshFromModel();
    void setScale (const EditScale&);
    const EditScale& getScale() const noexcept { return current; }
    juce::PopupMenu createTypeMenu() const;
    void typeMenuChosen (int);
    void resized() override;
    void paint (juce::Graphics&) override;
    /** As the 음정 맞춤 panel: tall, or wide and low with the largest letters that 'room' has the place for. */
    void setWide (bool, juce::Rectangle<int> room = {});
    bool isWide() const noexcept { return wide; }
    /** The Simple view's letters. */
    void setLarge (bool);
    int idealWidth() const;
    int wideWidth() const;
    int wideHeight() const;
    /** The tall form's height, with the custom degrees' row or not. */
    int heightWith (bool degreesRow) const;
    int idealHeight() const;

    juce::Label title, keyLabel, typeLabel, suggestionLabel, degreesLabel;
    juce::OwnedArray<mouse::PushButton> keyButtons, degreeButtons, suggestionButtons;
    mouse::PushButton typeButton, suggestButton, noneButton, applyButton, cancelButton;
    std::function<void()> onClosed;
    /** Its height changed (the custom degrees' row came or went): the owner places it again. */
    std::function<void()> onLayoutChanged;

private:
    void refresh();
    /** The width of the widest suggestion button (any key, major or minor, its score). */
    int suggestionWidth() const;
    void setLetters();
    int rowHeight() const;
    int keyWidth() const;
    int labelColumn() const;
    int typeWidth() const;
    bool large = false;
    float em = 14.0f;                   // the letters now
    /** The custom degrees and the suggestion: in the wide form they share the third row (the degrees while custom). */
    void updateVisibility();
    NoteEditorView& canvas;
    EditorActions& actions;
    EditScale current;
    std::vector<KeySuggestion> seen;        // the answer shown (a new one chooses its first key)
    bool wide = false, customRow = false;
};

/** Covers the note editor while a panel over it is open (음정 맞춤, the scale chooser): it takes the clicks (the panel is
    modal) and dims what is under it. Marked "overlay" (it overlaps the editor's parts by design). */
class ModalShade : public juce::Component
{
public:
    ModalShade();
    void paint (juce::Graphics&) override;
    /** Not dimmed (still covered): the note view, whose preview the open panel is about. */
    juce::Rectangle<int> clear;
};

//==============================================================================
/** The note editor as a whole: its toolbar (tools, snap, scale, view, event, 음정 맞춤, zoom), state banner, note view
    and inspector, and the panels over it (음정 맞춤, the scale chooser: over the note view where it is high enough,
    else over the toolbar and the note view in their wide, low form). */
/** The selection's pitch in the toolbar of the compact layout, which has no inspector: the note's name, its cents (the
    inspector's 센트: drag, type), a cent down / up. */
class PitchBox : public juce::Component
{
public:
    explicit PitchBox (NoteInspector&);
    /** As the inspector shows it now. */
    void refresh();
    /** The Simple view's letters. */
    void setLarge (bool);
    int getIdealWidth() const;
    void resized() override;

    juce::Label name;
    ValueField cents;
    IconButton down, up;

private:
    int centsWidth() const;
    int buttonSize() const noexcept { return large ? 32 : 26; }
    NoteInspector& inspector;
    bool large = false;
};

class NoteEditorPanel : public juce::Component
{
public:
    explicit NoteEditorPanel (EditorActions&);
    ~NoteEditorPanel() override;

    void setState (const ViewState&);
    /** Compact: toolbar in one row, inspector hidden (its values in the hint bar). */
    void setCompact (bool);
    bool isCompact() const noexcept { return compact; }
    /** The Simple view's form: one row with the four tools that are needed (선택, 음높이, 박자, 나누기), larger, and everything else in
        the 더 보기 menu; the inspector folded away (its values in the hint bar). */
    void setSimple (bool);
    bool isSimple() const noexcept { return simple; }
    void setInspectorShown (bool);
    /** The panel's part of a window's state (WindowState). 'restore' before the first setState; it tells the model nothing
        (the plug-in's window does). */
    void store (WindowState&) const;
    void restore (const WindowState&);
    /** The inspector is on screen (asked for, not compact, and the toolbar still fits next to it). */
    bool isInspectorShown() const noexcept { return inspectorNow; }
    /** The narrowest the editor column may be for the toolbar's required buttons (more: optional ones). */
    int toolbarMinWidth() const;
    static constexpr int kInspectorW = 236;
    void resized() override;
    void paint (juce::Graphics&) override;
    /** Every part with a name, for the layout tests. */
    std::vector<std::pair<juce::String, juce::Component*>> layoutParts();
    /** The menu of the orphaned edits ([목록]), built and answered without a window for the tests. */
    juce::PopupMenu createOrphanMenu() const;
    void orphanMenuChosen (int);

    /** The track view (F8) or the event's own (false). */
    void setTrackView (bool);
    bool isTrackView() const noexcept { return trackAdapter.isActive(); }
    /** The 음정 맞춤 panel / the scale chooser over the note view. */
    void openPitchMacro();
    void openScaleChooser();
    /** The 더 보기 menu: what the toolbar has no room for (the P2 tools, 스케일, 음정 맞춤, 트랙 보기); in the Simple view also the
        other tools, 맞춤 (kMenuSnapBase + the mode), 원래 곡선 and 전체. Its item ids: kMenuToolBase + the tool, kMenuScale,
        kMenuMacro, kMenuTrackView, kMenuOriginal, kMenuFit. */
    juce::PopupMenu createToolMenu() const;
    void toolMenuChosen (int);
    static constexpr int kMenuToolBase = 100, kMenuScale = 200, kMenuMacro = 201, kMenuTrackView = 202, kMenuOriginal = 203,
                         kMenuFit = 204, kMenuSnapBase = 300;

    TrackViewAdapter trackAdapter;      // (before the canvas: its actions)
    juce::OwnedArray<mouse::PushButton> toolButtons;
    mouse::PushButton toolMoreButton;    // the P2 tools as a menu when the row has no room for them
    juce::Label snapLabel;
    ChoiceButtons snapChoice;
    mouse::PushButton snapMenuButton;    // the snap choice as a menu (the compact layout, or a short row)
    mouse::PushButton scaleButton;       // the key / scale (F5)
    mouse::PushButton trackViewButton;   // 트랙 보기 (F8): on = the track view
    mouse::PushButton macroButton;       // 음정 맞춤 (F4)
    IconButton prevButton, nextButton;
    juce::Label eventLabel;
    IconButton zoomOutButton, zoomInButton, fitButton;
    mouse::PushButton originalButton;
    IconButton closeButton;
    juce::Label bannerLabel;
    mouse::PushButton bannerButton;
    NoteEditorView canvas;
    IconButton inspectorFold;
    juce::Label inspectorTitle;
    ChoiceButtons inspectorPage;        // 기본 | 고급
    InspectorViewport inspectorView;
    NoteInspector inspector;
    PitchBox pitchBox;                  // (after the inspector: it shows the inspector's values)
    ModalShade shade;
    PitchMacroPanel macroPanel;
    ScaleChooser scaleChooser;
    std::function<void()> onClose;

private:
    void refreshToolbar();
    void refreshBanner();
    /** The letters of the view: em px. */
    void setLetters();
    void refreshInspectorTitle();
    /** The inspector's rows at their height for the selection (the view scrolls when they are taller). */
    void fitInspector();
    /** The note view's event: the model's (event view) or the track's merged one. */
    void showEdit();
    void placeOverlays();
    void closeOverlays();
    /** The model takes a P2 property of the inspector's 고급 page. */
    bool hasInspectorPages() const noexcept;

    EditorActions& actions;
    ViewState state;
    /** This tool is in the 더 보기 menu now, not on the row. */
    bool isInMenu (int tool) const noexcept;
    bool compact = false, simple = false, pitchBoxFits = false, inspectorShown = true, inspectorNow = true;
    bool hasState = false;              // the model's state came (its features are known)
    // what the toolbar had no room for: in the 더 보기 menu (the P2 tools, the scale, 음정 맞춤, the view switch)
    bool menuTools = false, menuScale = false, menuMacro = false, menuTrack = false;
    juce::Rectangle<int> toolbarArea, bannerArea;
    mutable uint64_t listedEvent = 0;   // the event [목록] was opened on (createOrphanMenu)
};

} // namespace nazori::ui
