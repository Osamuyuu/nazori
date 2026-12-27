#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "NazoriTheme.h"

#include <limits>
#include <utility>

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

/** 1; the tests draw everything with letters this much wider (a Mac's font is wider than the one of Windows). */
void setFontStretchForTesting (float);
float getFontStretch() noexcept;

inline juce::Font uiFont (float height, bool bold = false)
{
    const juce::Font f (juce::FontOptions (uiTypefaceName(), height, bold ? juce::Font::bold : juce::Font::plain));
    return getFontStretch() != 1.0f ? f.withHorizontalScale (getFontStretch()) : f;
}

/** The same font by its em size, what a text program calls "15 px" (uiFont counts the height of a line as JUCE does: with Malgun
    Gothic 1.33 times that). Everything in the window's frame is measured this way. */
inline juce::Font frameFont (float em, bool bold = false)
{
    const juce::Font f (juce::FontOptions (uiTypefaceName(), em, bold ? juce::Font::bold : juce::Font::plain).withPointHeight (em));
    return getFontStretch() != 1.0f ? f.withHorizontalScale (getFontStretch()) : f;
}

/** The height of a line of letters of this em size (rounded up a little: the same on both systems). */
inline int lineOf (float em) noexcept { return juce::roundToInt (em * 1.34f); }

/** Smallest text anywhere in the editor (logical points). */
constexpr float kMinFontHeight = 15.0f;

inline juce::String ko (const char* utf8) { return juce::String::fromUTF8 (utf8); }

/** The text shown in the hint bar while the mouse is over a component (looked up through its parents). */
inline void setHint (juce::Component& c, const juce::String& text) { c.getProperties().set ("hint", text); }

/** The hint texts name the Windows keys; on a Mac the same modifiers are Cmd and Option (whose last sound wants another ending). */
inline juce::String keyNames (const juce::String& text, bool mac)
{
    return mac ? text.replace ("Ctrl", "Cmd").replace (ko (u8"Alt를"), ko (u8"Option을")).replace ("Alt", "Option") : text;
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

/** A button's letters by their em size (instead of textHeight). */
inline void setTextEm (juce::Component& c, float em) { c.getProperties().set ("textEm", em); }
/** The font of a button's or a choice's text. */
inline juce::Font buttonFont (const juce::Component& c)
{
    const auto& em = c.getProperties()["textEm"];
    return em.isVoid() ? uiFont (textHeight (c), true) : frameFont ((float) em, true);
}

/** How the mouse works on every control of the window. */
namespace mouse
{
    /** The right and the middle button: JUCE's buttons and sliders take them for the left one; here they do nothing. */
    inline bool isOther (const juce::MouseEvent& e) { return e.mods.isRightButtonDown() || e.mods.isMiddleButtonDown(); }
    /** Ctrl, Cmd or Shift is held: a tenth of the way. */
    inline bool isFine (const juce::MouseEvent& e) { return e.mods.isCtrlDown() || e.mods.isCommandDown() || e.mods.isShiftDown(); }

    /** A button that only the left button of the mouse presses. */
    template <typename Base>
    class LeftOnly : public Base
    {
    public:
        explicit LeftOnly (const juce::String& name = {}) : Base (name) {}
        void mouseDown (const juce::MouseEvent& e) override { held = ! isOther (e); if (held) Base::mouseDown (e); }
        void mouseDrag (const juce::MouseEvent& e) override { if (held) Base::mouseDrag (e); }
        void mouseUp (const juce::MouseEvent& e) override   { if (std::exchange (held, false)) Base::mouseUp (e); }

    private:
        bool held = false;
    };
    using PushButton = LeftOnly<juce::TextButton>;

    /** A slider that only the left button of the mouse moves, a tenth as far while Ctrl, Cmd or Shift is held; its wheel goes as far
        as it is turned, in however many messages that arrives, and does nothing during a drag. */
    class FineSlider : public juce::Slider
    {
    public:
        FineSlider();
        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseDoubleClick (const juce::MouseEvent&) override;
        void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
        /** The left button went down on it and is still down. */
        bool isHeld() const noexcept { return held; }

        /** Whose wheel it is (the tests try both): a Mac marks what comes from a touchpad, on Windows a notch is known by its size. */
       #if JUCE_MAC
        static inline bool macWheel = true;
       #else
        static inline bool macWheel = false;
       #endif

    private:
        bool held = false;
        juce::Point<float> downPos, lastPos, fedPos;    // the mouse (at the press, last), and the position juce::Slider gets
        double downProportion = 0.0;                    // where the slider was at the press
        juce::Time wheelTime;
        double wheelPos = 0.0, wheelValue = std::numeric_limits<double>::quiet_NaN();   // where the wheel is (between two steps, too), and the value it left
    };
}

/** The slider of a knob. Small: the knob with its value under it. Large (the Simple view): the knob at 'dial', the value in a
    box of its own at 'box'; the look and feel lays it out and makes the box. */
class KnobSlider : public mouse::FineSlider
{
public:
    static constexpr int kValueRow = 22;    // the small form's value under the knob
    bool large = false;
    juce::Rectangle<int> dial, box;
    float valueEm = 14.0f;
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
