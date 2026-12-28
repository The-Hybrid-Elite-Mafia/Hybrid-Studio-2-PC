#include "Overlays.h"
#include "PartsArt.h"
#include "HEMLookAndFeel.h"

namespace hem
{
//==============================================================================
LightingOverlay::LightingOverlay (const juce::Image& face)
{
    build (face, std::vector<juce::Rectangle<int>> (std::begin (layout::lightExclusions), std::end (layout::lightExclusions)));
}

LightingOverlay::LightingOverlay (const juce::Image& face, const std::vector<juce::Rectangle<int>>& exclusions)
{
    build (face, exclusions);
}

void LightingOverlay::build (const juce::Image& face, const std::vector<juce::Rectangle<int>>& exclusions)
{
    setInterceptsMouseClicks (false, false);
    const int w = face.getWidth(), h = face.getHeight();
    dimMask   = juce::Image (juce::Image::ARGB, w, h, true);
    cyanGlow  = juce::Image (juce::Image::ARGB, w, h, true);
    amberGlow = juce::Image (juce::Image::ARGB, w, h, true);

    if (! face.isValid())
        return;

    juce::Image::BitmapData src (face, juce::Image::BitmapData::readOnly);
    juce::Image::BitmapData dim (dimMask, juce::Image::BitmapData::writeOnly);
    juce::Image::BitmapData cy (cyanGlow, juce::Image::BitmapData::writeOnly);
    juce::Image::BitmapData am (amberGlow, juce::Image::BitmapData::writeOnly);

    auto excluded = [&exclusions] (int x, int y)
    {
        for (const auto& r : exclusions)
            if (r.contains (x, y)) return true;
        return false;
    };

    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            if (excluded (x, y))
                continue;

            const auto c = src.getPixelColour (x, y);
            const float hue = c.getHue() * 360.0f, sat = c.getSaturation(), bri = c.getBrightness();
            if (sat < 0.45f || bri < 0.55f)
                continue;

            const float strength = juce::jlimit (0.0f, 1.0f, (bri - 0.55f) / 0.45f) * juce::jlimit (0.0f, 1.0f, (sat - 0.45f) / 0.4f);
            const bool isCyan = hue >= 180.0f && hue <= 215.0f;
            const bool isAmber = hue >= 12.0f && hue <= 45.0f;
            if (! isCyan && ! isAmber)
                continue;

            ++litPixels;
            dim.setPixelColour (x, y, juce::Colours::black.withAlpha (strength));
            const auto boosted = c.interpolatedWith (juce::Colours::white, 0.45f).withAlpha (strength);
            (isCyan ? cy : am).setPixelColour (x, y, boosted);
        }
}

void LightingOverlay::setDrive (float c, float a)
{
    if (std::abs (c - cyan) + std::abs (a - amber) > 0.004f)
    {
        cyan = c;
        amber = a;
        repaint();
    }
}

void LightingOverlay::paint (juce::Graphics& g)
{
    const auto area = getLocalBounds().toFloat();
    const float activity = juce::jmax (cyan, amber);

    g.setOpacity (juce::jlimit (0.0f, 0.65f, 0.65f * (1.0f - activity)));
    g.drawImage (dimMask, area, juce::RectanglePlacement::stretchToFit);

    if (cyan > 0.01f)
    {
        g.setOpacity (juce::jlimit (0.0f, 1.0f, cyan));
        g.drawImage (cyanGlow, area, juce::RectanglePlacement::stretchToFit);
    }
    if (amber > 0.01f)
    {
        g.setOpacity (juce::jlimit (0.0f, 1.0f, amber));
        g.drawImage (amberGlow, area, juce::RectanglePlacement::stretchToFit);
    }
}

//==============================================================================
MeterMaskOverlay::MeterMaskOverlay (const std::array<juce::Rectangle<int>, 4>& cols, int segs) : segments (juce::jmax (1, segs))
{
    setInterceptsMouseClicks (false, false);
    for (size_t i = 0; i < 4; ++i)
        columns[i].area = cols[i];
}

MeterMaskOverlay::MeterMaskOverlay()
{
    setInterceptsMouseClicks (false, false);
    columns[0].area = layout::inMeterL;
    columns[1].area = layout::inMeterR;
    columns[2].area = layout::outMeterL;
    columns[3].area = layout::outMeterR;
}

float MeterMaskOverlay::toDisplay (float linear)
{
    // -48 dBFS .. +3 dBFS across the 20 painted segments (green/yellow/red bands)
    const float db = juce::Decibels::gainToDecibels (linear, -100.0f);
    return juce::jlimit (0.0f, 1.0f, (db + 48.0f) / 51.0f);
}

void MeterMaskOverlay::update (Column& c, float linear, juce::uint32 now)
{
    const float target = toDisplay (linear);
    c.level = target > c.level ? target : juce::jmax (target, c.level - 0.012f);
    if (target >= c.hold) { c.hold = target; c.holdTime = now; }
    else if (now - c.holdTime > 1200) c.hold = juce::jmax (c.level, c.hold - 0.01f);
}

void MeterMaskOverlay::setLevels (float inL, float inR, float outL, float outR)
{
    const auto now = juce::Time::getMillisecondCounter();
    update (columns[0], inL, now);
    update (columns[1], inR, now);
    update (columns[2], outL, now);
    update (columns[3], outR, now);
    repaint();
}

void MeterMaskOverlay::paint (juce::Graphics& g)
{
    const auto mask = juce::Colour (0xff07090b).withAlpha (0.86f);
    for (const auto& c : columns)
    {
        const auto a = c.area.toFloat();
        const float segH = a.getHeight() / (float) segments;
        const int litSegs = (int) std::ceil (c.level * (float) segments);
        const int holdSeg = (int) std::ceil (c.hold * (float) segments) - 1;

        g.setColour (mask);
        for (int s = litSegs; s < segments; ++s)
        {
            if (s == holdSeg && c.hold > 0.02f)
                continue;   // peak-hold segment stays lit
            const float yTop = a.getBottom() - (float) (s + 1) * segH;
            g.fillRect (a.getX() - 2.0f, yTop, a.getWidth() + 4.0f, segH + 0.5f);
        }
    }
}

//==============================================================================
void ReadoutCard::setLines (juce::String l1, juce::String l2)
{
    if (l1 != a || l2 != b)
    {
        a = std::move (l1);
        b = std::move (l2);
        repaint();
    }
}

void ReadoutCard::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (6.0f, 4.0f);
    g.setColour (colours::gold);
    g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
    g.drawText (title, r.removeFromTop (14.0f), juce::Justification::centredLeft);
    g.setColour (colours::cyan);
    g.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::plain)));
    g.drawText (a, r.removeFromTop (r.getHeight() * 0.5f), juce::Justification::centredLeft);
    g.setColour (colours::amber);
    g.drawText (b, r, juce::Justification::centredLeft);
}

//==============================================================================
void HitZone::paintButton (juce::Graphics& g, bool over, bool down)
{
    if (auto* words = dynamic_cast<parts::PaintedWords*> (getProperties()[props::words].getObject()))
    {
        const auto full = getLocalBounds().toFloat();
        parts::drawButton (g, full, false, over, down, glowColour);
        parts::drawWords (g, *words, full, parts::textColour (false, glowColour));
        return;
    }
    if (! (over || down))
        return;
    const auto r = getLocalBounds().toFloat().reduced (2.0f);
    g.setColour (glowColour.withAlpha (down ? 0.35f : 0.18f));
    g.fillRoundedRectangle (r, 6.0f);
    g.setColour (glowColour.withAlpha (0.8f));
    g.drawRoundedRectangle (r, 6.0f, 1.2f);
}

//==============================================================================
void DragZone::mouseDown (const juce::MouseEvent& e)
{
    if (auto* top = getTopLevelComponent())
        dragger.startDraggingComponent (top, e.getEventRelativeTo (top));
}

void DragZone::mouseDrag (const juce::MouseEvent& e)
{
    if (auto* top = getTopLevelComponent())
        dragger.dragComponent (top, e.getEventRelativeTo (top), nullptr);
}
} // namespace hem
