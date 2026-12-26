#include "NazoriLookAndFeel.h"

namespace nazori::ui
{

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
    if (b.isEnabled())
    {
        if (down)       c = c.interpolatedWith (p.accent, 0.30f);
        else if (over)  c = c.interpolatedWith (p.accent, 0.15f);
    }
    const float corner = 5.0f;
    g.setColour (c.withMultipliedAlpha (b.isEnabled() ? 1.0f : 0.55f));
    g.fillRoundedRectangle (r, corner);
    g.setColour (b.getToggleState() ? p.accent : p.panelLine);
    g.drawRoundedRectangle (r, corner, 1.0f);
}

// JUCE squeezes button text sideways when it thinks it might not fit; draw it at its true width
void NazoriLookAndFeel::drawButtonText (juce::Graphics& g, juce::TextButton& b, bool, bool)
{
    g.setFont (getTextButtonFont (b, b.getHeight()));
    const auto colour = b.findColour (b.getToggleState() ? juce::TextButton::textColourOnId : juce::TextButton::textColourOffId);
    g.setColour (b.isEnabled() ? colour : faded (colour));
    g.drawText (b.getButtonText(), b.getLocalBounds(), juce::Justification::centred, false);
}

juce::Font NazoriLookAndFeel::getTextButtonFont (juce::TextButton&, int) { return uiFont (15.0f, true); }
juce::Font NazoriLookAndFeel::getLabelFont (juce::Label& l) { return uiFont (l.getFont().getHeight(), l.getFont().isBold()); }
juce::Font NazoriLookAndFeel::getPopupMenuFont() { return uiFont (16.0f); }

juce::Label* NazoriLookAndFeel::createSliderTextBox (juce::Slider& s)
{
    auto* l = LookAndFeel_V4::createSliderTextBox (s);
    l->setFont (uiFont (15.0f));
    l->setMinimumHorizontalScale (1.0f);
    l->setColour (juce::Label::textColourId, pal().text);
    l->setColour (juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    l->setColour (juce::Label::outlineColourId, juce::Colours::transparentBlack);
    return l;
}

juce::Slider::SliderLayout NazoriLookAndFeel::getSliderLayout (juce::Slider& s)
{
    // rotary knob on top, its value underneath, both inside the slider's bounds
    juce::Slider::SliderLayout layout;
    auto r = s.getLocalBounds();
    const int textH = s.getTextBoxPosition() == juce::Slider::NoTextBox ? 0 : 20;
    layout.textBoxBounds = r.removeFromBottom (textH);
    layout.sliderBounds = r;
    return layout;
}

} // namespace nazori::ui
