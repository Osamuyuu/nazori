#include "NazoriTheme.h"

#include <atomic>
#include <cmath>

namespace nazori::ui
{

namespace
{
    std::atomic<int> gTheme { (int) ThemeId::Sakura };

    juce::File& settingsFileOverride()
    {
        static juce::File f;
        return f;
    }

    const char* viewName (ViewMode v) noexcept { return v == ViewMode::full ? "full" : "simple"; }

    juce::PropertiesFile::Options settingsOptions()
    {
        juce::PropertiesFile::Options o;
        o.applicationName = "Nazori";
        o.filenameSuffix = ".settings";
        o.folderName = "Nazori";
        o.osxLibrarySubFolder = "Application Support";
        o.storageFormat = juce::PropertiesFile::storeAsXML;
        o.millisecondsBeforeSaving = -1;   // saved explicitly
        return o;
    }

    juce::Colour c (juce::uint32 argb) { return juce::Colour (argb); }

    // cherry-blossom paper with dark cherry ink (the default)
    Palette makeSakura()
    {
        Palette p;
        p.light = true;
        p.bg = c (0xfff6e6ea);
        p.header = c (0xffefd3db);
        p.panel = c (0xfffff8fa);
        p.panelLine = c (0xffdcb6c2);
        p.text = c (0xff4f2836);
        p.textDim = c (0xff74495a);
        p.well = c (0xffedd9df);
        p.button = c (0xfffffdfb);
        p.buttonOn = c (0xffc23f70);
        p.buttonText = c (0xff5a2e3f);
        p.buttonTextOn = c (0xffffffff);
        p.accent = c (0xffc94a78);
        p.reference = c (0xff21699d);
        p.target = c (0xff6f5f67);
        p.corrected = c (0xffbd2a5f);
        p.grid = c (0xffecd5dc);
        p.ok = c (0xff287041);
        p.busy = c (0xff8b5407);
        p.error = c (0xffb02826);
        p.bar = c (0xfffbe4ec);
        p.barText = c (0xff5a3947);
        p.popupBg = c (0xfffff7fa);
        p.popupText = c (0xff5a3947);
        p.popupHeader = c (0xff74495a);
        p.popupHighlight = c (0xfff9d6e2);
        p.popupHighlightText = c (0xff4a2633);
        p.editorBg = c (0xffffffff);
        p.listenOn = c (0xffc22c4a);
        p.listenOnText = juce::Colours::white;
        return p;
    }

    // charcoal with amber
    Palette makeDark()
    {
        Palette p;
        p.light = false;
        p.bg = c (0xff15171c);
        p.header = c (0xff1c1f26);
        p.panel = c (0xff1f232b);
        p.panelLine = c (0xff2f3440);
        p.text = c (0xffe6e1d4);
        p.textDim = c (0xffa49f93);
        p.well = c (0xff2f3440);
        p.button = c (0xff262b35);
        p.buttonOn = c (0xfff2a93b);
        p.buttonText = c (0xffe6e1d4);
        p.buttonTextOn = c (0xff1a1508);
        p.accent = c (0xfff2a93b);
        p.reference = c (0xff6fb3e8);
        p.target = c (0xff8d93a3);
        p.corrected = c (0xfff2a93b);
        p.grid = c (0xff2a2f3a);
        p.ok = c (0xff7cc48c);
        p.busy = c (0xfff2c46b);
        p.error = c (0xffff6b5e);
        p.bar = c (0xff10131b);
        p.barText = c (0xffc9ced8);
        p.popupBg = c (0xff151924);
        p.popupText = c (0xffc9ced8);
        p.popupHeader = c (0xff8b93a3);
        p.popupHighlight = c (0xff2a3040);
        p.popupHighlightText = juce::Colours::white;
        p.editorBg = c (0xff151924);
        p.listenOn = c (0xffb3322a);
        p.listenOnText = juce::Colours::white;
        return p;
    }
}

const Palette& paletteFor (ThemeId id) noexcept
{
    static const Palette sakura = makeSakura();
    static const Palette dark = makeDark();
    return id == ThemeId::Dark ? dark : sakura;
}

const char* themeName (ThemeId id) noexcept { return id == ThemeId::Dark ? "Dark" : "Sakura"; }

ThemeId currentTheme() noexcept { return gTheme.load() == (int) ThemeId::Dark ? ThemeId::Dark : ThemeId::Sakura; }

const Palette& pal() noexcept { return paletteFor (currentTheme()); }

float contrast (juce::Colour a, juce::Colour b) noexcept
{
    auto luminance = [] (juce::Colour x)
    {
        auto lin = [] (float v) { return v <= 0.04045f ? v / 12.92f : std::pow ((v + 0.055f) / 1.055f, 2.4f); };
        return 0.2126f * lin (x.getFloatRed()) + 0.7152f * lin (x.getFloatGreen()) + 0.0722f * lin (x.getFloatBlue());
    };
    const float la = luminance (a), lb = luminance (b);
    return (juce::jmax (la, lb) + 0.05f) / (juce::jmin (la, lb) + 0.05f);
}

juce::Colour withContrast (juce::Colour col, juce::Colour on, float ratio)
{
    const auto end = contrast (juce::Colours::black, on) > contrast (juce::Colours::white, on) ? juce::Colours::black : juce::Colours::white;
    const auto solid = col.withAlpha (1.0f);
    for (float t = 0.0f; t < 1.0f; t += 0.04f)
        if (const auto x = solid.interpolatedWith (end, t); contrast (x, on) >= ratio)
            return x;
    return end;
}

juce::Colour faded (juce::Colour col) noexcept { return col.withMultipliedAlpha (pal().light ? 0.64f : 0.52f); }

//==============================================================================
juce::File ThemeManager::getSettingsFile()
{
    if (settingsFileOverride() != juce::File())
        return settingsFileOverride();
   #if NAZORI_TEST_HOOKS
    // (tests/check_shell.py: the window a scripted host opens neither reads nor writes what is saved on this computer)
    // (a relative path, too: never the saved settings of the person at this computer when a test named a file of its own)
    if (const auto f = juce::SystemStats::getEnvironmentVariable ("NAZORI_TEST_SETTINGS", {}); f.isNotEmpty())
        return juce::File::getCurrentWorkingDirectory().getChildFile (f);
   #endif
    return settingsOptions().getDefaultFile();
}

void ThemeManager::setSettingsFileForTesting (const juce::File& f) { settingsFileOverride() = f; }

ThemeId ThemeManager::loadSaved()
{
    const auto file = getSettingsFile();
    if (! file.existsAsFile())
        return ThemeId::Sakura;
    juce::PropertiesFile props (file, settingsOptions());
    return props.getValue ("theme") == themeName (ThemeId::Dark) ? ThemeId::Dark : ThemeId::Sakura;
}

ThemeManager::ThemeManager()
{
    gTheme = (int) ThemeId::Sakura;
    if (! readFile() && getSettingsFile().existsAsFile())
    {
        readsLeft = 5;
        startTimer (1000);
    }
}

bool ThemeManager::readFile()
{
    const auto file = getSettingsFile();
    if (! file.existsAsFile())
        return false;
    juce::PropertiesFile props (file, settingsOptions());
    if (! props.isValidFile())
        return false;
    gTheme = (int) (props.getValue ("theme") == themeName (ThemeId::Dark) ? ThemeId::Dark : ThemeId::Sakura);
    const double saved = props.getDoubleValue ("scale", 1.0);           // ("nan" and "x" are no scale)
    scale = std::isfinite (saved) && saved > 0.0 ? juce::jlimit (0.75f, 2.0f, (float) saved) : 1.0f;
    followPlayback = props.getBoolValue ("followPlayback", true);
    view = props.getValue ("view") == viewName (ViewMode::full) ? ViewMode::full : ViewMode::simple;
    return true;
}

void ThemeManager::timerCallback()
{
    const bool read = readFile();
    if (read || --readsLeft <= 0)
        stopTimer();
    if (read)
        sendSynchronousChangeMessage();
}

void ThemeManager::save (const juce::String& key, const juce::var& value)
{
    stopTimer();
    const auto file = getSettingsFile();
    if (file.existsAsFile() && ! file.hasWriteAccess())     // (JUCE tries for half a second to replace a write-protected file)
        return;
    juce::PropertiesFile props (file, settingsOptions());
    if (! file.existsAsFile() || ! props.isValidFile())     // nothing to read in it: all of it, as the windows show it
    {
        props.setValue ("theme", themeName (currentTheme()));
        props.setValue ("scale", (double) scale);
        props.setValue ("followPlayback", followPlayback);
        props.setValue ("view", viewName (view));
    }
    props.setValue (key, value);
    props.saveIfNeeded();
}

void ThemeManager::setScale (float s)
{
    scale = juce::jlimit (0.75f, 2.0f, s);
    save ("scale", (double) scale);
    sendSynchronousChangeMessage();
}

void ThemeManager::setFollowPlayback (bool b)
{
    followPlayback = b;
    save ("followPlayback", b);
}

void ThemeManager::setView (ViewMode v)
{
    view = v;
    save ("view", viewName (v));
    sendSynchronousChangeMessage();
}

void ThemeManager::setTheme (ThemeId id)
{
    gTheme = (int) id;
    save ("theme", themeName (id));
    sendSynchronousChangeMessage();
}

} // namespace nazori::ui
