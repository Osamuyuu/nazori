// Themes (Sakura / Dark) and the UI scale, saved per computer (house convention, after kanna/plugin/Source/KannaTheme).
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace nazori::ui
{

enum class ThemeId { Sakura = 0, Dark = 1 };

/** Every colour the editor draws with; one instance per theme. */
struct Palette
{
    bool light = true;
    juce::Colour bg, header, panel, panelLine, text, textDim;
    juce::Colour button, buttonOn, buttonText, buttonTextOn, accent;
    juce::Colour reference, target, corrected, grid;          // the pitch view's curves
    juce::Colour ok, busy, error;
    juce::Colour bar, barText;                                 // hint bar
    juce::Colour popupBg, popupText, popupHeader, popupHighlight, popupHighlightText, editorBg;
};

const Palette& paletteFor (ThemeId) noexcept;
const char* themeName (ThemeId) noexcept;

/** The theme in effect for every Nazori editor in this process (message thread). */
ThemeId currentTheme() noexcept;
const Palette& pal() noexcept;

/** The UI scales offered in the settings menu. */
constexpr float kScales[] = { 0.75f, 1.0f, 1.25f, 1.5f, 2.0f };

/** The saved theme, UI scale and view setting, shared by all open editors through juce::SharedResourcePointer.
    Sakura at 100 %, following the playback, unless something else was picked. Saved in %APPDATA%\Nazori\Nazori.settings
    (macOS: ~/Library/Application Support/Nazori/Nazori.settings). */
class ThemeManager : public juce::ChangeBroadcaster
{
public:
    ThemeManager();

    void setTheme (ThemeId);
    void setScale (float);                 // 0.75 .. 2
    float getScale() const noexcept { return scale; }
    /** The note view goes along with the host's play position when that runs out of it (재생 위치 따라가기). */
    void setFollowPlayback (bool);
    bool getFollowPlayback() const noexcept { return followPlayback; }

    static ThemeId loadSaved();
    static juce::File getSettingsFile();
    static void setSettingsFileForTesting (const juce::File&);   // keeps the user's real settings untouched

private:
    float scale = 1.0f;
    bool followPlayback = true;
    JUCE_DECLARE_NON_COPYABLE (ThemeManager)
};

} // namespace nazori::ui
