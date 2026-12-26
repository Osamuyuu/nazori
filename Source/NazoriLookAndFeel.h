#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "NazoriTheme.h"

namespace nazori::ui
{

/** A system font that has Hangul glyphs (house convention). */
inline juce::String uiTypefaceName()
{
   #if JUCE_MAC || JUCE_IOS
    return "Apple SD Gothic Neo";
   #else
    return "Malgun Gothic";
   #endif
}

inline juce::Font uiFont (float height, bool bold = false)
{
    return juce::Font (juce::FontOptions (uiTypefaceName(), height, bold ? juce::Font::bold : juce::Font::plain));
}

/** Smallest text anywhere in the editor (logical points). */
constexpr float kMinFontHeight = 15.0f;

inline juce::String ko (const char* utf8) { return juce::String::fromUTF8 (utf8); }

/** The text shown in the hint bar while the mouse is over a component (looked up through its parents). */
inline void setHint (juce::Component& c, const juce::String& text) { c.getProperties().set ("hint", text); }

/** The hint texts name the Windows keys; on a Mac the same modifiers are Cmd and Option. */
inline juce::String keyNames (const juce::String& text, bool mac)
{
    return mac ? text.replace ("Ctrl", "Cmd").replace ("Alt", "Option") : text;
}

/** ... of the system this is built for. */
inline juce::String keyNames (const juce::String& text)
{
   #if JUCE_MAC
    return keyNames (text, true);
   #else
    return keyNames (text, false);
   #endif
}

/** A button's or a choice's text height other than 15 (the Simple view's are larger). */
inline void setTextHeight (juce::Component& c, float height) { c.getProperties().set ("textHeight", height); }
inline float textHeight (const juce::Component& c) { return (float) c.getProperties().getWithDefault ("textHeight", 15.0f); }

/** The slider of a knob. Small: the knob with its value under it. Large (the Simple view): the knob at 'dial', the value in a
    box of its own at 'box'; the look and feel lays it out and makes the box. */
class KnobSlider : public juce::Slider
{
public:
    bool large = false;
    juce::Rectangle<int> dial, box;
    float valueHeight = 15.0f;
};

class NazoriLookAndFeel : public juce::LookAndFeel_V4
{
public:
    NazoriLookAndFeel();

    /** Re-colours everything drawn through this look-and-feel (call sendLookAndFeelChange() afterwards). */
    void applyPalette (const Palette&);

    void drawRotarySlider (juce::Graphics&, int x, int y, int width, int height, float sliderPos,
                           float rotaryStartAngle, float rotaryEndAngle, juce::Slider&) override;
    void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour& backgroundColour,
                               bool isMouseOverButton, bool isButtonDown) override;
    void drawButtonText (juce::Graphics&, juce::TextButton&, bool isMouseOverButton, bool isButtonDown) override;
    juce::Font getTextButtonFont (juce::TextButton&, int buttonHeight) override;
    juce::Font getLabelFont (juce::Label&) override;
    juce::Font getPopupMenuFont() override;
    juce::Label* createSliderTextBox (juce::Slider&) override;
    juce::Slider::SliderLayout getSliderLayout (juce::Slider&) override;
};

} // namespace nazori::ui
