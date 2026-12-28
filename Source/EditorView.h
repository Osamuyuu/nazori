// The editor's view: built only against ViewState / EditorActions (Source/ViewState.h), so the same code runs in the
// plug-in and in tools/NazoriUiShot. Laid out for any logical size (Studio One embeds ARA editors at arbitrary sizes);
// the UI scale setting zooms the whole view.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "NazoriLookAndFeel.h"
#include "ViewState.h"

#include <cmath>
#include <functional>
#include <limits>

namespace nazori::ui
{

constexpr int kDefaultWidth = 1040, kDefaultHeight = 640;   // logical size of a new editor
constexpr int kMinWidth = 900, kMinHeight = 330;            // below this the view is laid out at this size and clipped
constexpr int kWideControls = 1000;                        // narrower: the main row's knobs closer together
constexpr int kCompactBelowHeight = 440;                    // lower than this: one row of controls at a time
constexpr int kEditorBothRowsHeight = kDefaultHeight;       // with the note editor: both rows of controls from this height
                                                            // (lower: one row at a time, the editor gets the room)
constexpr int kOneLineHints = 1380;                         // the hint bar: one line from this width, else two

/** The scale a window of this size is drawn with: the one that was chosen, or as much of it as leaves room for the smallest view. A
    host decides the size of its panel (Studio One), and every control has to stay in it. */
float fittingScale (float chosen, int width, int height) noexcept;
/** The size a window opens with: the one it would like, as far as the work area of the screen has room for it under the host's title
    bar (an empty area: not known, everything fits). */
juce::Point<int> openingSize (int width, int height, juce::Rectangle<int> workArea) noexcept;

/** Keyboard focus (DESIGN_edit 8.5): the buttons, viewports and labels under 'root' neither take the focus nor move it
    on a click, so the note view is the one part of the window that takes it (a click in it) and every other click
    leaves it where it is; keys the focused view does not use go on to the host. */
void noKeyboardFocus (juce::Component& root);

class NoteEditorPanel;

//==============================================================================
class GearButton : public mouse::LeftOnly<juce::Button>
{
public:
    GearButton() : mouse::LeftOnly<juce::Button> ("settings") {}
    void paintButton (juce::Graphics&, bool over, bool down) override;
};

/** A small button with a drawn icon (arrows and the like are drawn, not typed: font coverage varies); what it does is
    in its hint. */
class IconButton : public mouse::LeftOnly<juce::Button>
{
public:
    enum class Icon { undo, redo, reset, previous, next, zoomIn, zoomOut, fit, close, foldLeft, foldRight, menu, play, stop, minus, plus };
    explicit IconButton (Icon);
    void paintButton (juce::Graphics&, bool over, bool down) override;
    Icon icon;
};

/** Mutually exclusive choice (radio buttons in a row). */
class ChoiceButtons : public juce::Component
{
public:
    explicit ChoiceButtons (const juce::StringArray& labels);
    void setSelected (int index);
    int getSelected() const noexcept { return selected; }
    int getIdealWidth() const;
    /** The height of the choices' text (15 unless set), or its em size. */
    void setChoiceHeight (float);
    void setChoiceEm (float);
    void resized() override;

    std::function<void (int)> onChange;
    juce::OwnedArray<juce::TextButton> buttons;

private:
    int selected = 0;
};

/** 간단히 | 전체: a two-part button, the chosen half in the on colour. While the Simple view is shown the right half also says how many
    of the settings that only the full view shows are away from their defaults and act now ("전체 (3)"). */
class ViewSwitch : public juce::Component
{
public:
    ViewSwitch();
    void show (ViewMode, int numHidden);
    /** Wide enough for every count: nothing moves when it changes. */
    int getIdealWidth() const;
    void resized() override;

    static constexpr int kMostHidden = 10;
    static constexpr float kTextEm = 14.0f;
    mouse::PushButton simpleButton, fullButton;
    std::function<void (ViewMode)> onChange;

private:
    int widthOf (const juce::String&) const;
};

/** A labelled rotary knob with its value underneath. In the Simple view it is larger: its name and its value (in a box) beside
    it, and under them a few words on what it does. A click on the value types one. */
class Knob : public juce::Component
{
public:
    /** 'typedUnit': what a typed number is divided by (100 for a share in %). */
    Knob (const juce::String& title, double min, double max, double step, double defaultValue,
          std::function<juce::String (double)> format, double typedUnit = 1.0, const juce::String& captionText = {});
    void resized() override;
    bool isBeingDragged() const;

    /** The large form's sizes. */
    struct Large
    {
        int dial, boxW, boxH;
        float name, value, caption;         // the letters' em sizes
        int height() const noexcept { return dial + 4 + captionRow(); }
        int nameRow() const noexcept { return lineOf (name) + 4; }
        int captionRow() const noexcept { return lineOf (caption) + 6; }
        bool operator== (const Large& o) const noexcept
        {
            return dial == o.dial && boxW == o.boxW && boxH == o.boxH && name == o.name && value == o.value && caption == o.caption;
        }
    };
    /** The large form, or the small one (nullptr). */
    void setLarge (const Large*);
    bool isLarge() const noexcept { return slider.large; }
    int largeWidth (const Large&) const;

    juce::Label label, caption;
    KnobSlider slider;

private:
    Large form {};
};

/** A share (0 .. 100 %) as a bar, filled as far as its value, with its name and the value on it. A drag moves it (1 % a
    pixel; with Ctrl, Cmd or Shift a tenth), a double-click sets 100 %. */
class ShareBar : public mouse::FineSlider
{
public:
    static constexpr float kTextEm = 13.0f;
    explicit ShareBar (const juce::String& name);
    /** The value, and another text for it than "80 %" (empty: that), unless the user holds the bar. */
    void show (double share, const juce::String& text = {});
    void paint (juce::Graphics&) override;
    /** What stands on the bar (one text alone when another text is set). */
    std::vector<juce::String> texts() const;
    void mouseDoubleClick (const juce::MouseEvent&) override;

    const juce::String name;
    std::function<void()> onReset;      // a double-click, where 100 % is not the bar's own value alone

private:
    juce::String other;
    const int down;                     // (px) what puts the ink of the letters, not their line, in the middle
};

class TrackRow : public juce::Component
{
public:
    TrackRow();
    void update (const TrackView&, bool selected);
    /** 58, and more with the harmony button and the track's mix (a target). */
    int idealHeight() const noexcept { return ! hasMix() ? kRowHeight : narrow ? kNarrowMixRowHeight : kMixRowHeight; }
    bool hasMix() const noexcept { return view.role == Role::target; }
    static constexpr int kRowHeight = 58, kMixRowHeight = 84, kNarrowMixRowHeight = 76;
    static constexpr float kNameEm = 14.0f, kTextEm = 13.0f;
    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;

    mouse::PushButton refButton, targetButton;
    juce::Label nameLabel, statusLabel;
    juce::Label shareLabel;             // "일치도 94%": the engine's weighted matched share (targets with one), where there is room
    /** A target: what it sings against the reference ("자동: 3도 위", "더블", "화음: 6도 아래"), and a menu to say it. */
    mouse::PushButton harmonyButton;
    juce::PopupMenu createHarmonyMenu() const;
    void harmonyMenuChosen (int);
    static constexpr int kHarmonyAuto = 1, kHarmonyDouble = 2, kHarmonyVoice = 3;
    /** The track's own share of 음정 강도, 박자 강도 and 레벨 맞춤; in a narrow row one bar for the three (a drag keeps their
        proportions). */
    ShareBar pitchMix, timingMix, levelMix, allMix;
    std::function<void (Role)> onRole;
    std::function<void()> onSelect;
    /** The user moved a bar: the track's mix now, what it is called in the history, and the drag it is part of. */
    std::function<void (const TrackMix&, const juce::String& what, int gesture)> onMix;
    TrackView view;
    bool selected = false;
    /** Narrow (next to the note editor): name and a short status, no role buttons; the full status in the hint. */
    void setNarrow (bool);
    bool isNarrow() const noexcept { return narrow; }

    static juce::String selectHint();

private:
    void showMix();
    juce::String fullStatus, shortStatus;   // the status text, and the shorter one used when the row is narrow
    bool narrow = false;
    TrackMix dragged;                       // the mix when the drag began
    int gesture = 0;
};

/** The status of a narrow track row ("분석 42%", "완료 · 편집 12" ...). */
juce::String narrowStateText (const TrackView&);

class TrackList : public juce::Component
{
public:
    TrackList();
    /** A track that is newly selected is scrolled into view; after that the list stays where the user scrolls it. */
    void setTracks (const std::vector<TrackView>&, int selected);
    /** Next to the note editor (DESIGN_edit 8.1): narrow (the strip) or not, with the button that switches it. 'over': wide where
        there is no room for it beside the editor, lying over the editor's left part. */
    void setEditorMode (bool foldable, bool narrow, bool over = false);
    bool isNarrow() const noexcept { return narrow; }
    bool isOver() const noexcept { return over; }
    void paint (juce::Graphics&) override;
    void resized() override;

    juce::Label title, emptyLabel;
    juce::Viewport viewport;
    juce::Component content;
    juce::OwnedArray<TrackRow> rows;
    IconButton foldButton { IconButton::Icon::foldLeft };
    std::function<void (int, Role)> onRole;
    std::function<void (int)> onSelect;
    std::function<void (int, const TrackMix&, const juce::String& what, int gesture)> onMix;
    std::function<void()> onFold;

private:
    bool isInView (int row) const;
    bool narrow = false, foldable = false, over = false;
    int selectedRow = -1;
    bool toShow = false;                // the selected row has yet to be scrolled into view (the list had no size)
    int restTop = 0, placedTop = 0;     // where the user scrolled the list to, and where the last layout put it
};

/** Reference, original and corrected pitch over time, and the timing shift (min / max per pixel column). */
/** The host's play position over a view (the note view, the curves): a line, over a ruler with a small head. It asks the
    model for the position itself (EditorActions::playPosition), fastMs apart while the host plays, and only the strips
    where the line was and is are painted again. It takes no clicks. The view sets its bounds and says where a song time
    lies in it. */
class PlayheadLine : public juce::Component,
                     private juce::Timer
{
public:
    explicit PlayheadLine (EditorActions&);
    ~PlayheadLine() override { stopTimer(); }

    /** The x (in this component) of a song time; NaN: the view shows nothing to place it on. */
    std::function<float (double songSeconds)> xForSongTime;
    /** The line ran (or jumped) out of the view while the host plays, or the host starts to play outside of it: the view
        may go along. Not called when the view itself moved away from the line (viewMoved). */
    std::function<void (double songSeconds)> onLeft;
    /** Where the ruler begins in this component: the head is drawn there (< 0: no ruler). */
    void setRulerTop (float y) { rulerTop = y; }

    /** Asks for the position and moves the line (the timer does it; public for the tests). */
    void update();
    /** The view scrolled, zoomed or shows something else: the line at its new place at once. */
    void viewMoved();

    bool isKnown() const noexcept { return known; }
    bool isPlaying() const noexcept { return playing; }
    double songSeconds() const noexcept { return shown; }
    /** Where the line is (in this component); NaN: not in the view. */
    float lineX() const noexcept { return x; }
    bool isInView() const noexcept { return std::isfinite (x); }
    /** Strips asked to be painted again so far (tests: none while the host is stopped). */
    int repaints() const noexcept { return numRepaints; }
    /** Milliseconds (tests set their own). */
    std::function<double()> clock = [] { return juce::Time::getMillisecondCounterHiRes(); };

    void paint (juce::Graphics&) override;

    int fastMs = kFastMs;               // (the curve view's: slower, its paint is not made for strips)
    static constexpr int kFastMs = 16, kIdleMs = 50;
    /** Farther than this from where the line should be: it jumps there; nearer: it leans to it (the host tells the
        position in steps of its blocks). */
    static constexpr double kJumpSeconds = 0.15, kLeanMs = 200.0;

private:
    void timerCallback() override { update(); }
    void moveTo (float newX);
    EditorActions& actions;
    bool known = false, playing = false;
    double shown = 0.0, lastMs = 0.0;
    float x = std::numeric_limits<float>::quiet_NaN(), rulerTop = -1.0f;
    int numRepaints = 0;
};

class CurveView : public juce::Component
{
public:
    explicit CurveView (EditorActions&);
    /** 'songStart': the song time of the curves' time 0 (NaN: not known, no play position is shown). */
    void setData (std::shared_ptr<const Curves>, const juce::String& emptyText, double maxShiftMs,
                  double songStart = std::numeric_limits<double>::quiet_NaN());
    void resized() override;
    PlayheadLine playhead;
    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent& e) override { if (! mouse::isOther (e)) seekTo (e.position.x, e.getNumberOfClicks() >= 2); }
    void mouseDrag (const juce::MouseEvent& e) override { if (! mouse::isOther (e)) seekTo (e.position.x, false); }
    /** The host takes a play position: a press or a drag moves it there, a double click also starts the playback. */
    void setCanSeek (bool);
    void seekTo (float x, bool play);

    /** Pixels drawn per curve in the last paint (tests check the decimation). */
    int lastPointsDrawn = 0;
    /** Pixel columns of the timing strip shaded by the alignment's confidence in the last paint (tests). */
    int lastShadedColumns = 0;
    /** Lines drawn in the timing strip (displacement, applied) and their pixel columns, and whether / on how many
        columns the corrected curve was drawn (only on the spans where it differs from the original), in the last
        paint (tests). */
    int lastStripLines = 0;
    int lastStripPoints = 0;
    bool lastCorrectedDrawn = false;
    int lastCorrectedPoints = 0;
    juce::String emptyText;
    /** The song's keys: a line where one begins, its name beside it (at the left edge: the one the curves begin in). */
    void setKeys (const std::vector<SongKey>&);
    int lastKeyLines = 0, lastKeyNames = 0;     // drawn in the last paint (tests)

private:
    EditorActions& actions;
    std::shared_ptr<const Curves> source, curves;       // as given, and without the strays (hideStrays): what is drawn
    double maxShiftMs = 250.0, songStart = std::numeric_limits<double>::quiet_NaN();
    bool canSeek = false;
    std::vector<SongKey> keys;
};

//==============================================================================
/** Has the keyboard after something was changed in the window with the mouse and no part of the window has it: Ctrl+Z then
    takes back Nazori's last step, not the host's (MainView::takeKeys). Every other key goes on to the host. */
class HistoryKeys : public juce::Component
{
public:
    HistoryKeys()
    {
        setInterceptsMouseClicks (false, false);
        setWantsKeyboardFocus (true);
        setMouseClickGrabsKeyboardFocus (false);
    }
    std::function<bool (const juce::KeyPress&)> onKey;
    bool keyPressed (const juce::KeyPress& k) override { return onKey != nullptr && onKey (k); }
};

/** The text of the hint bar, in as many lines as it is high, broken between the words. */
class HintBar : public juce::Label
{
public:
    juce::StringArray linesOf (const juce::String&) const;
    /** The bar has room for the whole text. */
    bool fits (const juce::String&) const;
    void paint (juce::Graphics&) override;

private:
    int maxLines() const;
};

class MainView : public juce::Component,
                 private juce::Timer,
                 private juce::ChangeListener
{
public:
    explicit MainView (EditorActions&);
    ~MainView() override;

    void setState (const ViewState&);
    const ViewState& getState() const noexcept { return state; }

    void paint (juce::Graphics&) override;
    void resized() override;

    // settings menu: public so the UI test can build and answer it without opening a window
    juce::PopupMenu createSettingsMenu() const;
    void settingsMenuChosen (int);
    juce::String hintFor (juce::Component*) const;
    /** The hint bar's text with the mouse over nothing: in the full view, and in the Simple one (what the plug-in does). */
    static juce::String defaultHint();
    static juce::String simpleHint();
    bool hintFits (const juce::String& text) const { return hintLabel.fits (text); }
    void runTimerNow() { timerCallback(); }
    /** The scale the window is drawn with: smaller than the one that was chosen where the host's panel has no room for that
        (the settings menu says so). */
    void setShownScale (float);
    /** Milliseconds (tests set their own). */
    std::function<double()> clock = [] { return juce::Time::getMillisecondCounterHiRes(); };
    /** Every control and text with a name, for the layout tests. */
    std::vector<std::pair<juce::String, juce::Component*>> layoutParts();

    juce::Label titleLabel, subtitleLabel, statusLabel;
    mouse::PushButton compareButton;
    GearButton gearButton;
    TrackList trackList;
    CurveView curveView;
    juce::Label legendRef, legendTarget, legendCorrected;
    juce::Label mainTitle, advancedTitle;
    Knob timingKnob, pitchKnob, levelKnob, detailKnob, transposeKnob, fineKnob, maxShiftKnob, timingTolKnob, pitchTolKnob;
    mouse::PushButton linkButton, protectButton;
    juce::Label octaveLabel, matchLabel, flexLabel, protectLabel;
    ChoiceButtons octaveChoice, matchChoice, flexChoice;
    HintBar hintLabel;
    juce::Label versionLabel;
    mouse::PushButton rowToggle;        // compact layout: switches between the main and the advanced row

    // the Simple view (ThemeManager::getView): one row with 박자 강도, 연동, 음정 강도, 레벨 맞춤, large and each with a few words
    // on what it does, and 음 편집; the tracks, the curves and the note editor as in the full view
    ViewSwitch viewSwitch;
    mouse::PushButton editButton;       // 음 편집: opens the note editor and closes it (lit while it is open)
    mouse::PushButton listenButton;     // "원본 듣는 중 — 누르면 끕니다": while something else than the result is heard
    juce::Label linkCaption, editCaption;
    bool isSimple() const noexcept { return simple; }
    /** Every setting that only the full view shows, is away from its default and acts now: "조옮김 +2 st" ... */
    juce::StringArray hiddenSettings() const;
    std::function<void (float)> onScaleChanged;

    // the note editor (DESIGN_edit 8.1): shown in the curve view's place while the model has an event for it
    // (ViewState::edit) and the user has not closed it; the header then has 원본 / 자동 / 최종 and undo / redo
    ChoiceButtons compareChoice;
    IconButton undoButton, redoButton;
    /** ▶ / ■: the host's transport, where it takes such requests (ViewState::canSeek); with either view. */
    IconButton playButton;
    HistoryKeys historyKeys;
    /** Ctrl+Z, Ctrl+Shift+Z / Ctrl+Y, and the keys that take every edit back; false: not one of them. */
    bool historyKey (const juce::KeyPress&);
    mouse::PushButton openEditorButton; // the curve view's layout with an event to edit: back to the note editor
    /** "조: G 장조 → 1:32 A 장조": the keys of the song, in the subtitle's place once they are known; a click opens a menu that
        changes them, adds one at the play position, or has them found again. */
    mouse::PushButton keyButton;
    juce::PopupMenu createKeyMenu() const;
    void keyMenuChosen (int);
    /** The button's text in 'room' px: every key, else as many as fit and how often it changes. */
    juce::String songKeysText (float room) const;
    /** The menu's ids: section 'i' becomes the key 'choice' (0 .. 11: major, 12 .. 23: minor, by the tonic), or goes with the one
        before it (kKeyRemove); from the play position on a new one; found again. */
    static constexpr int kKeyBase = 1000, kKeyStride = 32, kKeyRemove = 24, kKeyHere = 900, kKeyFind = 899;
    NoteEditorPanel& getNotePanel() noexcept { return *notePanel; }
    bool showsNoteEditor() const noexcept;
    void setNoteEditorOpen (bool);
    bool isNoteEditorOpen() const noexcept { return editorOpen; }
    /** How the window is set up, for the next one (WindowState); setWindowState before the first setState. */
    WindowState getWindowState() const;
    void setWindowState (const WindowState&);

    bool isCompact() const noexcept { return compact; }
    bool isShowingAdvancedRow() const noexcept { return showAdvanced; }
    /** One row of controls at a time (with the toggle): the compact layout, and the note editor below
        kEditorBothRowsHeight. */
    bool isShowingOneControlRow() const noexcept { return oneRow; }
    /** The note editor was closed (x) or opened again ([음 편집]): the adapter tells the model at once. */
    std::function<void (bool open)> onNoteEditorOpenChanged;

private:
    void timerCallback() override;
    /** The view got (or changed) its parent, and with it the plug-in's look and feel: the parts JUCE colours when it
        makes them (the knobs' value boxes) were made with the default one, white on Sakura. */
    void parentHierarchyChanged() override { applyTheme(); }
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void applyTheme();
    /** The view that is saved, shown: what is being typed goes in first. */
    void showView();
    void layoutFullControls (int width);
    void layoutSimpleControls (int width);
    void refreshSwitch();
    void refreshEditButton();
    /** What is heard is not the result (원본, or 자동 보정 alone in the note editor). */
    bool listensToOther() const noexcept;
    /** gesture: values with the same one are one step of the history (0: a step of its own). */
    void sendParams (const Params&, const juce::String& what, int gesture = 0);
    void refreshControls();
    void refreshStatus();
    void refreshEditorHeader();
    void refreshPlayButton();
    void refreshKeyButton();
    /** Something was changed here: the keyboard comes to the window if it is elsewhere (HistoryKeys). */
    void takeKeys();
    /** level 0: everything; 1: the gated state in its short form; 2: also the reference's name shortened; 3: also
        without the selected track's edit count (its row shows it); 4: without the reference (the list shows it); 5: also
        without the number of targets, if there is anything else to say. */
    juce::String statusText (int level = 0) const;

    EditorActions& actions;
    ViewState state;
    Params shown;                       // what the controls show (the user's last edit wins until the model agrees)
    juce::SharedResourcePointer<ThemeManager> theme;
    float lastScale = 0.0f, shownScale = 0.0f;
    void refreshGearHint();
    juce::Rectangle<int> headerArea, controlsArea, barArea;
    bool compact = false, showAdvanced = false, oneRow = false;
    bool simple = false, simpleTall = false;
    juce::Rectangle<int> linkLines[2];  // from 연동 to the two knobs it ties together
    std::unique_ptr<NoteEditorPanel> notePanel;
    bool editorOpen = true, listExpanded = false;
    bool listOver = false;              // the wide list lies over the note editor (no room beside it), until it is folded again
    bool listHasRoom = false;
    bool hasState = false;              // the model's first state came
    juce::Rectangle<int> keyArea;       // the subtitle's place, free for keyButton (empty: something else stands there)
    mutable double keyMenuTime = 0.0;   // the play position its menu was opened at, and the keys it was about
    mutable std::vector<SongKey> keyMenuKeys;
    // the knob being turned: its values are one step (a wheel's notches too, less than kGestureMs apart)
    int gesture = 0;
    const void* gestureKnob = nullptr;
    double gestureMs = 0.0;
    Params gestureStart;                // the settings when that step began: linked knobs keep the difference they had then
    static constexpr double kGestureMs = 700.0;
};

//==============================================================================
/** Shown when the plug-in is not bound to ARA (an ordinary insert): explains how to add it as an Event FX. */
class NoticeView : public juce::Component,
                   private juce::ChangeListener
{
public:
    NoticeView();
    ~NoticeView() override;
    void paint (juce::Graphics&) override;
    void resized() override;
    std::vector<std::pair<juce::String, juce::Component*>> layoutParts();

    juce::Label titleLabel, bodyLabel, hintLabel, versionLabel;
    GearButton gearButton;
    std::function<void (float)> onScaleChanged;
    float shownScale = 0.0f;            // (as MainView::setShownScale)

private:
    void parentHierarchyChanged() override { applyTheme(); }        // (as MainView)
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void applyTheme();
    juce::SharedResourcePointer<ThemeManager> theme;
    float lastScale = 0.0f;
};

/** 'follow': 재생 위치 따라가기, on (1) or off (0); -1: not offered (no note view). 'shownScale': what the window is drawn with, where
    that is less than the scale that was chosen (0: the same). */
juce::PopupMenu createSettingsMenu (juce::LookAndFeel&, float currentScale, int follow = -1, float shownScale = 0.0f);
void settingsMenuChosen (ThemeManager&, int);

/** What was typed, in plain characters: an input method types full-width ones, and there are many kinds of dash and of blank. */
juce::String plainText (const juce::String& typed);
/** The first number in a typed text ("80 %", "+2 st", "-12,5 cent", "１２０", "1/3": 1); false: there is none. A comma is a decimal
    comma; it separates thousands ("1,200", also "1 200") where exactly three digits follow and the value goes to 1000 or further
    ('most'), or a decimal point comes after them ("1,200.5"). For every value box of the window. */
bool typedNumber (const juce::String& text, double& value, double most = 0.0);

juce::String stateText (const TrackView&);
/** The take-level states in Korean: the row / status line text, a shorter one for narrow rows, and the hint. */
juce::String takeStateText (TakeState);
juce::String takeStateShortText (TakeState);
juce::String takeStateHint (TakeState);
/** The same for a gated take with manual edits (DESIGN_edit 3.4): the automatic correction is off, the edits apply
    ("기준과 맞지 않아 자동 보정 안 함 · 수동 편집만 적용"); the silent states as above (no notes to edit). */
juce::String takeStateManualText (TakeState);
juce::String takeStateManualShortText (TakeState);
juce::String takeStateManualHint (TakeState);
/** A target without a reference whose events are corrected by hand only (TrackView::manualOnly, DESIGN_edit 3.5). */
juce::String manualOnlyText();
juce::String manualOnlyHint();
/** "한 옥타브 아래" where (nearly) all of the track was sung an octave away from the reference, "일부 ..." where some of it was;
    empty: none, or not known. And what that means. */
juce::String octaveText (const TrackView&, bool shortForm);
juce::String octaveHint (const TrackView&);
/** What was found of a target: "3도 위", "일부 3도 위", "더블" (empty: nothing yet, or nothing to compare); what its row's harmony
    button says, and the hint on it. */
juce::String harmonyFound (const TrackView&);
juce::String harmonyButtonText (const TrackView&);
juce::String harmonyHint (const TrackView&);
/** "G 장조", "E 단조" ("?" behind it when another key would do nearly as well). */
juce::String songKeyName (const SongKey&);
/** "1:32" */
juce::String songTime (double seconds);
/** "일치도 94%" (empty when the share is not known). */
juce::String shareText (float share);
/** Content cut at an event edge (TrackView::headLostSeconds / tailLostSeconds) is shown from this many seconds. */
constexpr float kLostShownSeconds = 0.005f;
bool hasLostContent (const TrackView&);
/** "앞 0.12초 잘림" / "뒤 ..." / "앞뒤 잘림" ("잘림" short; empty when nothing is lost) and its hint. */
juce::String lostText (const TrackView&, bool shortForm);
juce::String lostHint (const TrackView&);
/** Strokes a path of many separate pieces (a curve with gaps, many outlines). On a Mac one by one: CoreGraphics takes ten
    times as long for them in one stroke (300 notes in view: 300 ms for each picture). */
void strokePieces (juce::Graphics&, const juce::Path&, const juce::PathStrokeType&);
#if JUCE_MAC
inline constexpr bool kCurvesAsBars = true;
#else
inline constexpr bool kCurvesAsBars = false;
#endif
/** Draws a curve of straight lines that runs from left to right (each piece: x never falls), 'thickness' wide. On a Mac as one
    bar per pixel column: stroking it takes CoreGraphics twenty times as long. 'asBars': that way or the stroke (tests). */
void strokeCurve (juce::Graphics&, const juce::Path&, float thickness, bool asBars = kCurvesAsBars);
/** An event further from the reference than the correction may move it: "1.02초 늦음" (with "(이벤트 2개)" in the long
    form where there are more) and its hint, which says by how much to move the event. */
bool isFarOff (const TrackView&);
juce::String offText (const TrackView&, bool shortForm);
juce::String offHint (const TrackView&);
/** The error states (error, readError, tooLong, longEvent, memoryLimit, refused). */
bool isErrorState (TrackState);
/** What an error state means and what to do about it: tooLong (cut away what is not used), longEvent (split the event;
    the length that is corrected), memoryLimit (how much memory the event needs, the limit), refused (why the engine
    does not take the event's audio). Empty for the other states. */
juce::String errorHint (const TrackView&);
/** Events of a finished track with no reference under them (TrackView::uncoveredRegions). */
juce::String uncoveredHint (const TrackView&);

} // namespace nazori::ui
