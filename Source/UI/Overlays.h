#pragma once

#include "Engine/Telemetry.h"
#include "HEMLookAndFeel.h"
#include "Layout.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <vector>

namespace hem
{
/**
    Audio-reactive environmental lighting.

    The neon cyan / amber border lights are part of the pre-rendered faceplate.
    At load time (message thread, once) this overlay extracts two masks from the
    faceplate's own pixels:
        cyan  : hue ~185-205 deg, high saturation + brightness
        amber : hue ~15-45 deg,   high saturation + brightness
    excluding logo/mascot/meters/glass (Layout::lightExclusions).

    Per frame it draws, over the background:
        1. a black "dim" pass through the combined mask (lights sink when quiet)
        2. a brightened "glow" pass of each colour (lights flare with the music)
    Cyan follows output RMS, amber follows transient triggers + limiter GR.
*/
class LightingOverlay final : public juce::Component
{
public:
    explicit LightingOverlay (const juce::Image& faceplate);   // main template (Layout::lightExclusions)
    /** Any other plate: `exclusions` are in the image's own pixels (logo, meters, painted LEDs...). */
    LightingOverlay (const juce::Image& faceplate, const std::vector<juce::Rectangle<int>>& exclusions);

    /** Message thread, per frame. Inputs are already-smoothed 0..1 drives. */
    void setDrive (float cyanDrive, float amberDrive);
    void paint (juce::Graphics&) override;

    int getLitPixelCount() const noexcept { return litPixels; }

private:
    void build (const juce::Image& face, const std::vector<juce::Rectangle<int>>& exclusions);
    juce::Image dimMask, cyanGlow, amberGlow;
    float cyan = 0.0f, amber = 0.0f;
    int litPixels = 0;
};

/**
    The faceplate's LED meters are painted fully lit. This overlay re-darkens
    every segment above the current level (and below the peak-hold segment),
    so the painted artwork itself becomes the live meter.
*/
class MeterMaskOverlay final : public juce::Component
{
public:
    MeterMaskOverlay();   // main template meters (Layout.h)
    /** Any plate: four painted LED columns (in the overlay's coordinates) with `segments` LEDs each. */
    MeterMaskOverlay (const std::array<juce::Rectangle<int>, 4>& columns, int segments);
    void setLevels (float inL, float inR, float outL, float outR);   // linear peaks
    void paint (juce::Graphics&) override;

private:
    struct Column
    {
        juce::Rectangle<int> area;
        float level = 0.0f;      // 0..1 (display scale)
        float hold = 0.0f;
        juce::uint32 holdTime = 0;
    };

    static float toDisplay (float linear);
    void update (Column&, float linear, juce::uint32 now);

    std::array<Column, 4> columns;
    int segments = layout::kMeterSegments;
};

/** Numeric readouts in the empty wells under the meters. */
class ReadoutCard final : public juce::Component
{
public:
    explicit ReadoutCard (juce::String heading) : title (std::move (heading)) { setInterceptsMouseClicks (false, false); }
    void setLines (juce::String line1, juce::String line2);
    void paint (juce::Graphics&) override;
private:
    juce::String title, a, b;
};

/** Invisible hit zone over painted chrome (menu words, window buttons):
    adds a programmatic hover glow only, never a painted duplicate. */
class HitZone final : public juce::Button
{
public:
    explicit HitZone (const juce::String& name, juce::Colour glow) : juce::Button (name), glowColour (glow) {}
    void paintButton (juce::Graphics&, bool over, bool down) override;
private:
    juce::Colour glowColour;
};

/** Title-bar drag area for the borderless window. Double-click toggles maximise. */
class DragZone final : public juce::Component
{
public:
    std::function<void()> onDoubleClick;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override { if (onDoubleClick) onDoubleClick(); }
private:
    juce::ComponentDragger dragger;
};
} // namespace hem
