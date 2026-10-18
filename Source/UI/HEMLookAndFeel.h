#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace hem
{
namespace colours
{
    inline const juce::Colour cyan   { 0xff2ec8ff };
    inline const juce::Colour amber  { 0xffff8a1e };
    inline const juce::Colour gold   { 0xfff5c44a };
    inline const juce::Colour red    { 0xffff3b3b };
    inline const juce::Colour green  { 0xff3bff7a };
    inline const juce::Colour glass  { 0xff07090c };
    inline const juce::Colour panel  { 0xcc0b1016 };
    inline const juce::Colour text   { 0xffd8e6f0 };
    inline const juce::Colour dimText{ 0xff6f8796 };
}

/** Component property keys understood by the LookAndFeel. */
namespace props
{
    inline const juce::Identifier learning { "hemLearning" };   // bool: MIDI learn armed on this control
    inline const juce::Identifier mapped   { "hemMapped" };     // bool: has a MIDI CC mapping
    inline const juce::Identifier accent   { "hemAccent" };     // int ARGB: per-control neon colour
    inline const juce::Identifier cover    { "hemCover" };      // bool: knob paints an opaque backplate over the painted knob
    inline const juce::Identifier exclude  { "hemExclude" };    // "x y w h": local rect the cover must not paint (value box)
    inline const juce::Identifier overlay  { "hemOverlay" };    // bool: button over painted artwork (lit state only, no text)
    inline const juce::Identifier silver   { "hemSilver" };     // bool: button drawn in the light brushed-aluminium style (matches the knobs)
    inline const juce::Identifier panel    { "hemPanel" };      // bool: drawn titanium-bezel neon button (placed in empty plate space)
}

/** All interactive controls are rendered programmatically on top of the
    faceplate's empty glass/sockets - nothing interactive is baked into the PNG. */
class HEMLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    HEMLookAndFeel();

    void drawRotarySlider (juce::Graphics&, int x, int y, int w, int h, float pos,
                           float startAngle, float endAngle, juce::Slider&) override;

    void drawLinearSlider (juce::Graphics&, int x, int y, int w, int h, float sliderPos,
                           float minSliderPos, float maxSliderPos, juce::Slider::SliderStyle, juce::Slider&) override;

    void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour& backgroundColour,
                               bool isMouseOverButton, bool isButtonDown) override;
    void drawButtonText (juce::Graphics&, juce::TextButton&, bool isMouseOverButton, bool isButtonDown) override;

    void drawComboBox (juce::Graphics&, int width, int height, bool isButtonDown,
                       int buttonX, int buttonY, int buttonW, int buttonH, juce::ComboBox&) override;
    juce::Font getComboBoxFont (juce::ComboBox&) override;
    void positionComboBoxText (juce::ComboBox&, juce::Label&) override;

    void drawPopupMenuBackground (juce::Graphics&, int width, int height) override;
    juce::Font getPopupMenuFont() override;
    juce::Font getTextButtonFont (juce::TextButton&, int buttonHeight) override;
    juce::Label* createSliderTextBox (juce::Slider&) override;

    /** Knob mounted over a painted faceplate knob: opaque, artwork-matched styling. */
    void drawPlateKnob (juce::Graphics&, juce::Rectangle<float> area, float pos, float startAngle, float endAngle, juce::Slider&);

    /** Titanium bezel + dark glass well, shared by drawn plate additions (buttons, value boxes, displays). */
    static void drawTitaniumWell (juce::Graphics&, juce::Rectangle<float> area, float corner, bool lit, juce::Colour accent);

    /** Light brushed-aluminium disc shared by every knob (radial brushing, soft gloss, machined rim). */
    static void drawSilverDisc (juce::Graphics&, juce::Point<float> centre, float radius);

    static juce::Colour accentOf (const juce::Component& c, juce::Colour fallback);
    static void drawLearnHalo (juce::Graphics&, juce::Rectangle<float> area, const juce::Component&);
};
} // namespace hem
