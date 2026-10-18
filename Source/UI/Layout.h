#pragma once

#include <juce_graphics/juce_graphics.h>

/**
    CNC CUT-OUT MAP for 00-Blank-DAW-Template-Original-Faceplate.png

    Reference space = the native asset size (1673 x 940 px). Every rectangle below
    was measured from the asset's pixels (luminance edge scans), except where
    marked ESTIMATED (read visually from the asset; verify on hardware).
    The canvas is scaled uniformly to the window with a fixed 16:9 aspect ratio,
    so these coordinates stay valid at any window size.
*/
namespace hem::layout
{
inline constexpr int kRefWidth  = 1673;
inline constexpr int kRefHeight = 940;

// ---- glass viewports (measured) ------------------------------------------
inline const juce::Rectangle<int> mainGlass      { 338, 150, 997, 521 };   // glass inner edge x 335..1337, y 147..673
inline const juce::Rectangle<int> bottomStrip    { 246, 746, 1181, 110 };  // x 243..1429, y 743..858
inline const juce::Rectangle<int> cornerScope    { 1496, 732, 142, 152 };  // x 1493..1640, y 729..886
inline const juce::Rectangle<int> inputReadout   { 66, 603, 199, 60 };     // x 63..267,  y 600..665
inline const juce::Rectangle<int> outputReadout  { 1424, 603, 202, 60 };   // x 1421..1628, y 600..665

// ---- painted LED meter columns (measured) ----------------------------------
// The template ships with every LED painted LIT. The UI masks the segments above
// the current level, so the lit artwork is revealed bottom-up by the audio level.
inline const juce::Rectangle<int> inMeterL  { 94, 190, 36, 395 };
inline const juce::Rectangle<int> inMeterR  { 185, 190, 36, 395 };
inline const juce::Rectangle<int> outMeterL { 1452, 190, 36, 395 };
inline const juce::Rectangle<int> outMeterR { 1543, 190, 36, 395 };
inline constexpr int kMeterSegments = 20;   // ~20 px pitch measured between y 192 and 581

// ---- painted chrome hit zones (ESTIMATED from the artwork) -----------------
inline const juce::Rectangle<int> hamburgerZone { 88, 56, 40, 34 };
inline const juce::Rectangle<int> fileZone      { 134, 56, 50, 34 };
inline const juce::Rectangle<int> editZone      { 194, 56, 50, 34 };
inline const juce::Rectangle<int> studioZone    { 254, 56, 70, 34 };
inline const juce::Rectangle<int> minimiseZone  { 1401, 46, 56, 52 };
inline const juce::Rectangle<int> maximiseZone  { 1466, 46, 56, 52 };
inline const juce::Rectangle<int> closeZone     { 1532, 46, 56, 52 };
inline const juce::Rectangle<int> dragZone      { 340, 0, 1050, 112 };   // title area for window dragging

// ---- regions excluded from the audio-reactive light mask -------------------
// (logo text, mascot, meters and glass are not "border lights")
inline const juce::Rectangle<int> lightExclusions[] = {
    { 470, 0, 680, 110 },   // crown + HYBRID ELITE MAFIA / STUDIO SUITE
    { 20, 715, 190, 200 },  // Ghost in the Machine mascot
    { 60, 130, 200, 470 },  // input meter well
    { 1415, 130, 200, 470 },// output meter well
    { 335, 147, 1003, 527 },// main glass
    { 243, 743, 1187, 116 },// bottom strip glass
    { 1493, 729, 148, 158 },// corner glass
    { 80, 52, 250, 42 },    // menu text
    { 1395, 40, 200, 64 },  // window buttons
};
} // namespace hem::layout
