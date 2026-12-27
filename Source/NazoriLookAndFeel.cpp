#include "NazoriLookAndFeel.h"

namespace nazori::ui
{

namespace { float gFontStretch = 1.0f; }

void setFontStretchForTesting (float stretch) { gFontStretch = stretch; }
float getFontStretch() noexcept { return gFontStretch; }

//==============================================================================
namespace mouse
{
    FineSlider::FineSlider()
    {
        // not JUCE's own Ctrl + drag: it hides the mouse and puts it back somewhere else, a jump for mouseDrag
        setVelocityModeParameters (1.0, 1, 0.0, false);
    }

    void FineSlider::mouseDown (const juce::MouseEvent& e)
    {
        held = ! isOther (e);
        if (! held)
            return;
        downPos = lastPos = fedPos = e.position;
        downProportion = valueToProportionOfLength (getValue());
        juce::Slider::mouseDown (e);
    }

    // juce::Slider works the value out from the distance to where the mouse went down. It is handed a position that follows the mouse,
    // by a tenth of each movement while a key for fine movement is down: pressing it or letting it go in the middle of a drag changes
    // the speed from there on, and the slider never jumps. What a drag went past the end is dropped before a fine movement: at a tenth
    // of the speed the way back over it would be ten times as long.
    void FineSlider::mouseDrag (const juce::MouseEvent& e)
    {
        if (! held)
            return;
        const auto step = e.position - lastPos;
        lastPos = e.position;
        if (isFine (e))
        {
            const double range = getMouseDragSensitivity(), moved = (fedPos.x - downPos.x) + (downPos.y - fedPos.y);
            fedPos.y += (float) (moved - juce::jlimit (-downProportion * range, (1.0 - downProportion) * range, moved));
        }
        fedPos += step * (isFine (e) ? 0.1f : 1.0f);
        juce::Slider::mouseDrag (e.withNewPosition (fedPos));
    }

    void FineSlider::mouseUp (const juce::MouseEvent& e)
    {
        if (std::exchange (held, false))
            juce::Slider::mouseUp (e);
    }

    void FineSlider::mouseDoubleClick (const juce::MouseEvent& e)
    {
        if (! isOther (e))
            juce::Slider::mouseDoubleClick (e);
    }

    // juce::Slider moves by one step at least for every message of the wheel. A mouse sends one for a notch, a touchpad or a wheel without
    // notches dozens of small ones: the knob ran to its end. Here what is less than a step is kept for the next message. Only a notch is a
    // step at least (a Mac sends less than that for a mouse's wheel turned slowly, and marks what comes from a touchpad as smooth).
    void FineSlider::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
    {
        if (! isScrollWheelEnabled())
        {
            juce::Slider::mouseWheelMove (e, wheel);            // (it goes to what is behind this)
            return;
        }
        if (held || e.mods.isAnyMouseButtonDown() || ! isEnabled())
            return;
        const float sideways = macWheel && e.mods.isShiftDown() ? wheel.deltaX : -wheel.deltaX;     // (a Mac makes "up" that while Shift is held)
        const float delta = (std::abs (wheel.deltaX) > std::abs (wheel.deltaY) ? sideways : wheel.deltaY) * (wheel.isReversed ? -1.0f : 1.0f);
        const bool notch = macWheel ? ! wheel.isSmooth : std::abs (delta) >= 0.23f;
        const bool twice = notch && e.eventTime == wheelTime;                                       // (Windows sometimes sends it twice)
        wheelTime = e.eventTime;
        if (twice || delta == 0.0f)
            return;
        hideTextBox (false);                                    // (a number that is being typed is taken)
        if (! juce::exactlyEqual (getValue(), wheelValue))      // (moved in another way since)
            wheelPos = valueToProportionOfLength (getValue());
        wheelPos = juce::jlimit (0.0, 1.0, wheelPos + (isFine (e) ? 0.015 : 0.15) * delta);         // as far as juce::Slider goes, or a tenth
        const auto range = getNormalisableRange();
        double value = range.snapToLegalValue (proportionOfLengthToValue (wheelPos));
        if (notch && juce::exactlyEqual (value, getValue()))
        {
            value = range.snapToLegalValue (value + (delta > 0.0f ? getInterval() : -getInterval()));
            wheelPos = valueToProportionOfLength (value);
        }
        if (! juce::exactlyEqual (value, getValue()))
        {
            const ScopedDragNotification drag (*this);
            setValue (value, juce::sendNotificationSync);
        }
        wheelValue = getValue();
    }
}

//==============================================================================
NazoriLookAndFeel::NazoriLookAndFeel()
{
    setDefaultSansSerifTypefaceName (uiTypefaceName());
    applyPalette (pal());
}

void NazoriLookAndFeel::applyPalette (const Palette& p)
{
    // start from JUCE's matching scheme so anything not themed below fits the background
    setColourScheme (p.light ? getLightColourScheme() : getDarkColourScheme());

    setColour (juce::ResizableWindow::backgroundColourId, p.bg);
    setColour (juce::Label::textColourId, p.text);
    setColour (juce::TextButton::buttonColourId, p.button);
    setColour (juce::TextButton::buttonOnColourId, p.buttonOn);
    setColour (juce::TextButton::textColourOffId, p.buttonText);
    setColour (juce::TextButton::textColourOnId, p.buttonTextOn);
    setColour (juce::Slider::textBoxTextColourId, p.text);
    setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour (juce::Slider::rotarySliderFillColourId, p.accent);
    setColour (juce::Slider::rotarySliderOutlineColourId, p.panelLine);
    setColour (juce::Slider::thumbColourId, p.accent);
    setColour (juce::PopupMenu::backgroundColourId, p.popupBg);
    setColour (juce::PopupMenu::textColourId, p.popupText);
    setColour (juce::PopupMenu::headerTextColourId, p.popupHeader);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, p.popupHighlight);
    setColour (juce::PopupMenu::highlightedTextColourId, p.popupHighlightText);
    setColour (juce::TextEditor::backgroundColourId, p.editorBg);
    setColour (juce::TextEditor::textColourId, p.popupText);
    setColour (juce::TextEditor::outlineColourId, p.panelLine);
    setColour (juce::TextEditor::focusedOutlineColourId, p.accent);
    setColour (juce::TextEditor::highlightColourId, p.accent.withAlpha (0.3f));
    setColour (juce::TextEditor::highlightedTextColourId, p.popupText);
    setColour (juce::CaretComponent::caretColourId, p.popupText);
    setColour (juce::Label::textWhenEditingColourId, p.popupText);
    setColour (juce::Label::backgroundWhenEditingColourId, p.editorBg);
    setColour (juce::Label::outlineWhenEditingColourId, p.accent);
    setColour (juce::ScrollBar::thumbColourId, p.panelLine);
}

void NazoriLookAndFeel::drawRotarySlider (juce::Graphics& g, int x, int y, int width, int height, float pos,
                                          float startAngle, float endAngle, juce::Slider& slider)
{
    const auto& p = pal();
    const auto bounds = juce::Rectangle<float> ((float) x, (float) y, (float) width, (float) height).reduced (3.0f);
    const float radius = juce::jmin (bounds.getWidth(), bounds.getHeight()) * 0.5f;
    const auto centre = bounds.getCentre();
    const float angle = startAngle + pos * (endAngle - startAngle);
    const float track = juce::jmax (3.0f, radius * 0.16f);
    const float arcR = radius - track * 0.5f;

    juce::Path bgArc;
    bgArc.addCentredArc (centre.x, centre.y, arcR, arcR, 0.0f, startAngle, endAngle, true);
    g.setColour (p.well);
    g.strokePath (bgArc, juce::PathStrokeType (track, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // bipolar parameters (transpose) are filled from the centre
    const bool bipolar = slider.getMinimum() < 0.0 && slider.getMaximum() > 0.0;
    const float from = bipolar ? (startAngle + endAngle) * 0.5f : startAngle;
    if (std::abs (angle - from) > 1.0e-3f)
    {
        juce::Path valueArc;
        valueArc.addCentredArc (centre.x, centre.y, arcR, arcR, 0.0f, juce::jmin (from, angle), juce::jmax (from, angle), true);
        g.setColour (slider.isEnabled() ? p.accent : p.textDim);
        g.strokePath (valueArc, juce::PathStrokeType (track, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    const float knobR = radius - track * 1.9f;
    g.setColour (p.button);
    g.fillEllipse (centre.x - knobR, centre.y - knobR, knobR * 2.0f, knobR * 2.0f);
    g.setColour (p.panelLine);
    g.drawEllipse (centre.x - knobR, centre.y - knobR, knobR * 2.0f, knobR * 2.0f, 1.0f);
    const juce::Point<float> tip (centre.x + std::sin (angle) * knobR * 0.8f, centre.y - std::cos (angle) * knobR * 0.8f);
    g.setColour (p.text);
    g.drawLine ({ centre, tip }, juce::jmax (2.2f, radius * 0.085f));
}

void NazoriLookAndFeel::drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour& bgColour,
                                              bool over, bool down)
{
    const auto& p = pal();
    auto r = b.getLocalBounds().toFloat().reduced (0.5f);
    auto c = bgColour;
    // lit in the red of "not the result is heard": darker under the mouse, so that the white letters stay readable; an outline of its own
    const bool listens = b.getToggleState() && bgColour == p.listenOn;
    if (listens)
        c = c.darker (down ? 0.25f : over ? 0.12f : 0.0f);
    else if (b.isEnabled())
    {
        if (down)       c = c.interpolatedWith (p.accent, 0.30f);
        else if (over)  c = c.interpolatedWith (p.accent, 0.15f);
    }
    const float corner = 5.0f;
    juce::Path shape;                   // (the halves of a two-part button are round at its ends only)
    const bool left = ! b.isConnectedOnLeft(), right = ! b.isConnectedOnRight();
    shape.addRoundedRectangle (r.getX(), r.getY(), r.getWidth(), r.getHeight(), corner, corner, left, right, left, right);
    g.setColour (c.withMultipliedAlpha (b.isEnabled() ? 1.0f : b.getToggleState() ? 0.3f : 0.55f));
    g.fillPath (shape);
    g.setColour (listens ? p.listenOn.darker (0.25f) : b.getToggleState() ? p.accent : p.panelLine);
    g.strokePath (shape, juce::PathStrokeType (1.0f));
}

// JUCE squeezes button text sideways when it thinks it might not fit; draw it at its true width
void NazoriLookAndFeel::drawButtonText (juce::Graphics& g, juce::TextButton& b, bool, bool)
{
    g.setFont (getTextButtonFont (b, b.getHeight()));
    // (a lit button that is switched off is pale: the text on it is not the lit one's)
    const auto colour = b.findColour (b.getToggleState() && b.isEnabled() ? juce::TextButton::textColourOnId : juce::TextButton::textColourOffId);
    g.setColour (b.isEnabled() ? colour : b.getToggleState() ? colour.withMultipliedAlpha (0.7f) : faded (colour));
    g.drawText (b.getButtonText(), b.getLocalBounds(), juce::Justification::centred, false);
}

juce::Font NazoriLookAndFeel::getTextButtonFont (juce::TextButton& b, int) { return buttonFont (b); }
juce::Font NazoriLookAndFeel::getLabelFont (juce::Label& l) { return uiFont (l.getFont().getHeight(), l.getFont().isBold()); }
juce::Font NazoriLookAndFeel::getPopupMenuFont() { return frameFont (13.5f); }

juce::Label* NazoriLookAndFeel::createSliderTextBox (juce::Slider& s)
{
    auto* l = LookAndFeel_V4::createSliderTextBox (s);
    l->setFont (frameFont (14.0f));
    l->setMinimumHorizontalScale (1.0f);
    l->setColour (juce::Label::textColourId, pal().text);
    l->setColour (juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    l->setColour (juce::Label::outlineColourId, juce::Colours::transparentBlack);
    // a click on the value types one: in the theme's colours, in the middle as the value itself
    const auto& p = pal();
    l->setColour (juce::TextEditor::backgroundColourId, p.editorBg);
    l->setColour (juce::TextEditor::textColourId, p.popupText);
    l->setColour (juce::TextEditor::highlightColourId, p.accent.withAlpha (0.3f));
    l->setColour (juce::TextEditor::highlightedTextColourId, p.popupText);
    l->setColour (juce::TextEditor::outlineColourId, p.accent);
    l->setColour (juce::TextEditor::focusedOutlineColourId, p.accent);
    l->onEditorShow = [l]
    {
        if (auto* ed = l->getCurrentTextEditor())
            ed->setJustification (juce::Justification::centred);
    };
    if (const auto* k = dynamic_cast<const KnobSlider*> (&s); k != nullptr && k->large)
    {
        l->setFont (frameFont (k->valueEm, true));
        l->setBorderSize ({ 0, 2, 0, 2 });
        l->setColour (juce::Label::backgroundColourId, p.button);
        l->setColour (juce::Label::outlineColourId, p.panelLine);
    }
    return l;
}

juce::Slider::SliderLayout NazoriLookAndFeel::getSliderLayout (juce::Slider& s)
{
    // rotary knob on top, its value underneath, both inside the slider's bounds
    juce::Slider::SliderLayout layout;
    if (const auto* k = dynamic_cast<const KnobSlider*> (&s); k != nullptr && k->large)
    {
        layout.sliderBounds = k->dial;
        layout.textBoxBounds = k->box;
        return layout;
    }
    auto r = s.getLocalBounds();
    const int textH = s.getTextBoxPosition() == juce::Slider::NoTextBox ? 0 : KnobSlider::kValueRow;
    layout.textBoxBounds = r.removeFromBottom (textH);
    layout.sliderBounds = r;
    return layout;
}

} // namespace nazori::ui
