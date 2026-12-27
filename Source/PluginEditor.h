// The plug-in window: the ARA-facing adapter between NazoriDocumentController and the view (EditorView.h), which only
// knows ViewState / EditorActions. Not bound to ARA it shows the notice view instead.
//
// The note editor (DESIGN_edit.md 8): the event it shows is the selected track's event (the one selected in the host,
// else the one the track showed last, else its first in song order); the controller is told which one
// (setEditorEvent: nullptr while the editor is closed) and builds its EditView. Edits, previews (at most one per
// 100 ms, the newest wins), undo / redo, compare modes, 이전 / 다음 and the free room of dragged notes go to the
// controller for that event.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "DocumentController.h"
#include "EditorView.h"
#include "PluginProcessor.h"

#include <map>

class NazoriAudioProcessorEditor : public juce::AudioProcessorEditor,
                                   public juce::AudioProcessorEditorARAExtension,
                                   private nazori::ui::EditorActions,
                                   private nazori::DocumentClient,
                                   private juce::ARAEditorView::Listener,
                                   private juce::Timer
{
public:
    explicit NazoriAudioProcessorEditor (NazoriAudioProcessor&);
    ~NazoriAudioProcessorEditor() override;

    void mouseDown (const juce::MouseEvent&) override { clicked = true; }      // (of every part: the constructor)
    void resized() override;
    void parentHierarchyChanged() override;
    void paint (juce::Graphics&) override;
    /** The UI scale the user chose. The window asks for the size of a new one at it, no larger than the screen; what it is drawn with
        (getShownScale) is less where the host's panel has no room for the smallest view at it. The choice itself stays. */
    void applyScale (float scale);
    float getShownScale() const noexcept { return scale; }

    bool isShowingNotice() const noexcept { return notice != nullptr; }
    nazori::ui::MainView* getMainView() noexcept { return mainView.get(); }

    static constexpr double kPreviewIntervalMs = 100.0;    // previews to the controller at most this often
    static constexpr double kHostAnswersMs = 500.0;        // a host that resizes the window as asked has done so by then

private:
    // EditorActions
    void setTrackRole (int trackIndex, nazori::Role) override;
    void setTrackMix (int trackIndex, const nazori::TrackMix&, const juce::String& what, int gesture) override;
    void setParams (const nazori::Params&) override;
    void changeParams (const nazori::Params&, const juce::String& what, int gesture) override;
    void setCompare (bool) override;
    void selectTrack (int trackIndex) override;
    void applyEdit (const nazori::ui::EditCommand&) override;
    void previewEdit (const nazori::ui::EditCommand&) override;
    void undo() override;
    void redo() override;
    void setCompareMode (int) override;
    void stepEvent (int) override;
    bool noteRoom (int note, nazori::ui::EditNote&) override;
    // P2 (DESIGN_edit 2.3)
    bool attackRange (int note, nazori::ui::EditNote&) override;
    void suggestScale() override;
    void setSongKeys (const std::vector<nazori::ui::SongKey>&, const juce::String& what) override;
    void findSongKeys() override;
    void setTrackView (bool) override;
    bool playPosition (double& songSeconds, bool& playing) override;
    bool setPlayPosition (double songSeconds) override;
    bool setPlaying (bool) override;
    // DocumentClient
    void documentChanged() override {}
    void documentGoingAway() override;
    juce::String uiTest (const juce::StringArray&) override;
    // ARAEditorView::Listener
    void onNewSelection (const juce::ARAViewSelection&) override;

    void timerCallback() override;
    void attach();
    /** The work area of the screen the window is on, or before it has one of the screen with the mouse (there it is being opened). */
    juce::Rectangle<int> workArea() const;
    /** The host did not go along with a size this window asked for: the window takes the size of its panel. */
    void takePanelSize();
    /** The event a new window opens on. A host with an ARA editor per event (Studio One) opens the window of the event that
        was clicked: it is the one selected in the host that this instance plays; else the selected one; else (nothing is
        selected) this instance's own. */
    void chooseOpeningEvent();
    void poll();
    juce::Component* content() noexcept;
    /** The event of this track the note editor shows: the selected event when it is one of the track's active events,
        else the one the track showed last, else its first active event in song order (nullptr: none). The stored
        pointers are only compared with the track's live regions. Message thread. */
    const juce::ARAPlaybackRegion* eventOfTrack (juce::ARARegionSequence*) const;
    /** Sends the waiting preview when its time has come (previewTimer). */
    void sendWaitingPreview();

    struct PreviewTimer : juce::Timer
    {
        std::function<void()> onTimer;
        void timerCallback() override { if (onTimer) onTimer(); }
    };

    NazoriAudioProcessor& proc;
    juce::SharedResourcePointer<nazori::ui::ThemeManager> theme;   // before lnf: loads the saved theme first
    nazori::ui::NazoriLookAndFeel lnf;
    std::unique_ptr<nazori::ui::MainView> mainView;
    std::unique_ptr<nazori::ui::NoticeView> notice;
    nazori::NazoriDocumentController* doc = nullptr;
    juce::ARAEditorView* editorView = nullptr;
    std::vector<juce::ARARegionSequence*> trackSequences;          // index in the view -> sequence (last poll)
    juce::ARARegionSequence* selected = nullptr;
    // the event selected in the host, or by the editor (a track row, 이전 / 다음): its curves are shown when it is on
    // the selected track; compared only, never dereferenced (it may have been deleted since)
    const juce::ARAPlaybackRegion* selectedRegion = nullptr;
    // the event whose EditView the note editor shows (its edits, previews and rooms go there); compared only
    const juce::ARAPlaybackRegion* editRegion = nullptr;
    // with several windows open (poll): the event this one showed at its last poll (compared only), clicked since
    const juce::ARAPlaybackRegion* lastShown = nullptr;
    bool clicked = false;
    // per track: the event it showed last (to come back to it), compared only
    std::map<const juce::ARARegionSequence*, const juce::ARAPlaybackRegion*> lastEventOfTrack;
    nazori::ui::PreviewThrottle previews { kPreviewIntervalMs };
    PreviewTimer previewTimer;
    // the note editor asked for the track view (F8): the controller keeps it on while the editor shows an event
    bool trackViewWanted = false;
    float chosenScale = 1.0f, scale = 1.0f;     // the user's, and what the window is drawn with
    double askedMs = 0.0;                       // when the open window asked its host for another size (0: answered)
    juce::Point<float> testStart, testNow;      // uiTest's gesture

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NazoriAudioProcessorEditor)
};
