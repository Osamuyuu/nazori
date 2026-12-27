// Themes (Sakura / Dark) and the UI scale, saved per computer (house convention, after kanna/plugin/Source/KannaTheme).
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace nazori::ui
{

enum class ThemeId { Sakura = 0, Dark = 1 };

/** How much the window shows: 간단히 (Simple), the few controls that are needed, large, each with a few words on what it does;
    전체 (Full), every control. */
enum class ViewMode { simple = 0, full = 1 };

/** Every colour the editor draws with; one instance per theme. */
struct Palette
{
    bool light = true;
    juce::Colour bg, header, panel, panelLine, text, textDim;
    juce::Colour well;                                         // what a value's arc or bar lies in (at least 3 : 1 to it)
    juce::Colour button, buttonOn, buttonText, buttonTextOn, accent;
    juce::Colour reference, target, corrected, grid;          // the pitch view's curves
    juce::Colour ok, busy, error;
    juce::Colour bar, barText;                                 // hint bar
    juce::Colour popupBg, popupText, popupHeader, popupHighlight, popupHighlightText, editorBg;
    juce::Colour listenOn, listenOnText;                       // something else than the result is heard: red, as in all sister plug-ins
};

const Palette& paletteFor (ThemeId) noexcept;
const char* themeName (ThemeId) noexcept;

/** The theme in effect for every Nazori editor in this process (message thread). */
ThemeId currentTheme() noexcept;
const Palette& pal() noexcept;

/** The contrast of two opaque colours (1 .. 21, as the WCAG counts it). */
float contrast (juce::Colour, juce::Colour) noexcept;
/** 'c', made darker or lighter (the same hue) until it has at least this contrast against 'on': for the colours a host gives its
    tracks. */
juce::Colour withContrast (juce::Colour c, juce::Colour on, float ratio);
/** A colour of something that is switched off now: weaker, still readable (at least 3 : 1). */
juce::Colour faded (juce::Colour) noexcept;

/** The UI scales offered in the settings menu. */
constexpr float kScales[] = { 0.75f, 1.0f, 1.25f, 1.5f, 2.0f };

/** The saved theme, UI scale and view settings, shared by all open editors through juce::SharedResourcePointer.
    Sakura at 100 %, the Simple view, following the playback, unless something else was picked. Saved in %APPDATA%\Nazori\Nazori.settings
    (macOS: ~/Library/Application Support/Nazori/Nazori.settings). */
class ThemeManager : public juce::ChangeBroadcaster,
                     private juce::Timer
{
public:
    ThemeManager();

    void setTheme (ThemeId);
    void setScale (float);                 // 0.75 .. 2
    float getScale() const noexcept { return scale; }
    /** The note view goes along with the host's play position when that runs out of it (재생 위치 따라가기). */
    void setFollowPlayback (bool);
    bool getFollowPlayback() const noexcept { return followPlayback; }
    /** 간단히 or 전체, for every open window at once. */
    void setView (ViewMode);
    ViewMode getView() const noexcept { return view; }

    static ThemeId loadSaved();
    static juce::File getSettingsFile();
    static void setSettingsFileForTesting (const juce::File&);   // keeps the user's real settings untouched

private:
    void timerCallback() override;
    /** Takes what the file says; false: it cannot be read (another program holds it, it is half written, damaged): it says nothing. */
    bool readFile();
    void save (const juce::String& key, const juce::var& value);
    int readsLeft = 0;                      // the file was there but could not be read when the window opened: tried again, once a second
    float scale = 1.0f;
    bool followPlayback = true;
    ViewMode view = ViewMode::simple;
    JUCE_DECLARE_NON_COPYABLE (ThemeManager)
};

} // namespace nazori::ui
