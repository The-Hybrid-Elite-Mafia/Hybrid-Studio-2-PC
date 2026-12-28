#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

/**
    Steven's 3D parts (Assets/Parts, from HybridCore): metal knobs, square buttons, power button.

    Nothing here is a finished picture of a control. A knob is three layers - the metal (never turns, so the
    light on it stays put), the light ring (shown only up to the real value) and the pointer (turned to the real
    value). A button is his square button cut in nine so its frame keeps its shape at any size. Every layer is
    resampled once for the exact pixel size it is shown at (window size x Windows zoom) and kept.
*/
namespace hem::parts
{
enum class KnobLight { cyan, amber, twoTone };   // twoTone: cyan up to the middle, amber above (the faceplates' own scale colours)

/** Angles in radians from 12 o'clock, like juce::Path::addCentredArc. The ring is lit from `fromAngle` to `angle`. */
void drawKnob (juce::Graphics&, juce::Point<float> centre, float diameter, float startAngle, float endAngle,
               float fromAngle, float angle, KnobLight, bool hot);

/** Square button stretched to `area`. Lit only when `on`. */
void drawButton (juce::Graphics&, juce::Rectangle<float> area, bool on, bool over, bool down, juce::Colour accent);

/** A step button on the Sequencer. `plays` false = the lane is in STEM mode: same 3D button, clearly dim, no colour. */
void drawStep (juce::Graphics&, juce::Rectangle<float> area, bool on, bool plays, bool beatShade, juce::Colour accent);
/** A lane name on the Sequencer, dim when the lane does not play steps. Returns the colour for its words. */
juce::Colour drawLaneName (juce::Graphics&, juce::Rectangle<float> area, bool plays);

/** Round power button, as large as fits in `area`. */
void drawPower (juce::Graphics&, juce::Rectangle<float> area, bool on, bool over, bool down);

/** Colour that reads on the button in this state. */
juce::Colour textColour (bool on, juce::Colour accent);

/** The flat part inside the frame. */
juce::Rectangle<float> faceOf (juce::Rectangle<float> area);

/** The words painted on a faceplate button, lifted off the faceplate so they can be shown on the 3D button. */
struct PaintedWords final : public juce::ReferenceCountedObject
{
    juce::Image mask;                                 // single-channel, just the words
    juce::Point<float> size;                          // of the words, as a part of the button (0..1)
    juce::Rectangle<float> round;                     // where the faceplate shows a round key (0..1 of the area), else empty
    static juce::ReferenceCountedObjectPtr<PaintedWords> lift (const juce::Image& plate, juce::Rectangle<int> area,
                                                                 float plateScale = 1.0f, bool dropLamp = false);
};
void drawWords (juce::Graphics&, const PaintedWords&, juce::Rectangle<float> area, juce::Colour);

/** Sharp resize (Lanczos over the real footprint, premultiplied). Public for the tests. */
juce::Image resized (const juce::Image& source, juce::Rectangle<int> part, int width, int height);
} // namespace hem::parts
