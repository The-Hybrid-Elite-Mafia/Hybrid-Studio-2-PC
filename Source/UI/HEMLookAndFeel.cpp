#include "HEMLookAndFeel.h"

namespace hem
{
HEMLookAndFeel::HEMLookAndFeel()
{
    setColour (juce::ResizableWindow::backgroundColourId, juce::Colours::black);
    setColour (juce::Label::textColourId, colours::text);
    setColour (juce::Slider::textBoxTextColourId, colours::text);
    setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    setColour (juce::ComboBox::textColourId, colours::text);
    setColour (juce::ComboBox::backgroundColourId, colours::glass);
    setColour (juce::ComboBox::outlineColourId, colours::cyan.withAlpha (0.5f));
    setColour (juce::ComboBox::arrowColourId, colours::cyan);
    setColour (juce::PopupMenu::backgroundColourId, juce::Colour (0xf20a0e13));
    setColour (juce::PopupMenu::textColourId, colours::text);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, colours::cyan.withAlpha (0.25f));
    setColour (juce::PopupMenu::highlightedTextColourId, juce::Colours::white);
    setColour (juce::PopupMenu::headerTextColourId, colours::gold);
    setColour (juce::TextButton::buttonColourId, juce::Colour (0xff10161d));
    setColour (juce::TextButton::buttonOnColourId, colours::cyan);
    setColour (juce::TextButton::textColourOffId, colours::text);
    setColour (juce::TextButton::textColourOnId, juce::Colours::black);
    setColour (juce::AlertWindow::backgroundColourId, juce::Colour (0xff0a0e13));
    setColour (juce::AlertWindow::textColourId, colours::text);
    setColour (juce::AlertWindow::outlineColourId, colours::cyan);
    setColour (juce::TextEditor::backgroundColourId, colours::glass);
    setColour (juce::TextEditor::textColourId, colours::text);
    setColour (juce::TextEditor::outlineColourId, colours::cyan.withAlpha (0.5f));
    setColour (juce::ProgressBar::foregroundColourId, colours::cyan);
    setColour (juce::ProgressBar::backgroundColourId, colours::glass);
}

juce::Colour HEMLookAndFeel::accentOf (const juce::Component& c, juce::Colour fallback)
{
    const auto v = c.getProperties()[props::accent];
    return v.isVoid() ? fallback : juce::Colour ((juce::uint32) (juce::int64) v);
}

void HEMLookAndFeel::drawLearnHalo (juce::Graphics& g, juce::Rectangle<float> area, const juce::Component& c)
{
    if ((bool) c.getProperties()[props::learning])
    {
        const float phase = (float) (juce::Time::getMillisecondCounter() % 600) / 600.0f;
        g.setColour (colours::amber.withAlpha (0.35f + 0.5f * std::abs (std::sin (phase * juce::MathConstants<float>::pi))));
        g.drawRoundedRectangle (area.reduced (0.5f), 4.0f, 2.0f);
    }
    else if ((bool) c.getProperties()[props::mapped])
    {
        g.setColour (colours::gold);
        g.fillEllipse (area.getRight() - 6.0f, area.getY() + 1.0f, 4.0f, 4.0f);
    }
}

//==============================================================================
void HEMLookAndFeel::drawSilverDisc (juce::Graphics& g, juce::Point<float> c, float bodyR)
{
    juce::ColourGradient body (juce::Colour (0xffcdd1d5), c.x - bodyR * 0.35f, c.y - bodyR * 0.45f,
                               juce::Colour (0xff6f757c), c.x + bodyR * 0.9f, c.y + bodyR * 0.95f, true);
    body.addColour (0.55, juce::Colour (0xffa4a9af));
    g.setGradientFill (body);
    g.fillEllipse (c.x - bodyR, c.y - bodyR, bodyR * 2.0f, bodyR * 2.0f);
    for (int i = 0; i < 180; ++i)   // fine radial brushing: alternating light and dark hairlines
    {
        const float a = (float) i / 180.0f * juce::MathConstants<float>::twoPi;
        const bool light = i % 2 == 0;
        g.setColour ((light ? juce::Colours::white : juce::Colour (0xff4a5058)).withAlpha (light ? 0.16f : 0.10f));
        g.drawLine ({ c.getPointOnCircumference (bodyR * 0.06f, a), c.getPointOnCircumference (bodyR * 0.97f, a) }, 0.7f);
    }
    {   // soft gloss highlight, upper left
        juce::Graphics::ScopedSaveState save (g);
        juce::Path clip;
        clip.addEllipse (c.x - bodyR, c.y - bodyR, bodyR * 2.0f, bodyR * 2.0f);
        g.reduceClipRegion (clip);
        juce::ColourGradient gloss (juce::Colours::white.withAlpha (0.28f), c.x - bodyR * 0.45f, c.y - bodyR * 0.55f,
                                    juce::Colours::white.withAlpha (0.0f), c.x + bodyR * 0.2f, c.y + bodyR * 0.2f, true);
        g.setGradientFill (gloss);
        g.fillEllipse (c.x - bodyR, c.y - bodyR, bodyR * 2.0f, bodyR * 2.0f);
    }
    g.setColour (juce::Colour (0xfff2f4f6).withAlpha (0.85f));                // machined rim
    g.drawEllipse (c.x - bodyR, c.y - bodyR, bodyR * 2.0f, bodyR * 2.0f, 1.6f);
    g.setColour (juce::Colours::black.withAlpha (0.7f));
    g.drawEllipse (c.x - bodyR - 1.5f, c.y - bodyR - 1.5f, (bodyR + 1.5f) * 2.0f, (bodyR + 1.5f) * 2.0f, 1.2f);
}

void HEMLookAndFeel::drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos,
                                       float startAngle, float endAngle, juce::Slider& s)
{
    if ((bool) s.getProperties()[props::cover])
    {
        drawPlateKnob (g, juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h), pos, startAngle, endAngle, s);
        return;
    }

    const auto bounds = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h).reduced (2.0f);
    const float size = juce::jmin (bounds.getWidth(), bounds.getHeight());
    const auto centre = bounds.getCentre();
    const float ringR = size * 0.5f - 1.0f;
    const float bodyR = ringR * 0.72f;
    const float angle = startAngle + pos * (endAngle - startAngle);
    const auto accent = accentOf (s, colours::cyan);
    const bool hot = s.isMouseOverOrDragging();

    // neon indicator ring: dim track, glowing value arc
    juce::Path track;
    track.addCentredArc (centre.x, centre.y, ringR, ringR, 0.0f, startAngle, endAngle, true);
    g.setColour (juce::Colour (0xff1a232c));
    g.strokePath (track, juce::PathStrokeType (size * 0.07f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    const bool bipolar = s.getMinimum() < 0.0 && s.getMaximum() > 0.0;
    const float zeroAngle = bipolar ? startAngle + (float) s.valueToProportionOfLength (0.0) * (endAngle - startAngle) : startAngle;
    juce::Path arc;
    arc.addCentredArc (centre.x, centre.y, ringR, ringR, 0.0f, juce::jmin (zeroAngle, angle), juce::jmax (zeroAngle, angle), true);
    g.setColour (accent.withAlpha (hot ? 0.35f : 0.22f));
    g.strokePath (arc, juce::PathStrokeType (size * 0.16f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour (accent);
    g.strokePath (arc, juce::PathStrokeType (size * 0.06f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // light brushed-aluminium body (same as the faceplate knobs) with a white pointer
    g.setColour (juce::Colour (0xff030406));
    g.fillEllipse (centre.x - bodyR - 2.0f, centre.y - bodyR - 2.0f, (bodyR + 2.0f) * 2.0f, (bodyR + 2.0f) * 2.0f);
    drawSilverDisc (g, centre, bodyR);

    const auto tip = centre.getPointOnCircumference (bodyR * 0.92f, angle);
    const auto base = centre.getPointOnCircumference (bodyR * 0.40f, angle);
    juce::Path ptr;
    ptr.startNewSubPath (base); ptr.lineTo (tip);
    g.setColour (juce::Colours::black.withAlpha (0.75f));
    g.strokePath (ptr, juce::PathStrokeType (juce::jmax (3.0f, size * 0.10f), juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour (juce::Colours::white);
    g.strokePath (ptr, juce::PathStrokeType (juce::jmax (1.8f, size * 0.055f), juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    drawLearnHalo (g, bounds, s);
}

void HEMLookAndFeel::drawTitaniumWell (juce::Graphics& g, juce::Rectangle<float> r, float corner, bool lit, juce::Colour accent)
{
    // brushed titanium bezel
    juce::ColourGradient bezel (juce::Colour (0xff9aa3ad), r.getX(), r.getY(), juce::Colour (0xff2a3037), r.getX(), r.getBottom(), false);
    bezel.addColour (0.45, juce::Colour (0xff5b636c));
    bezel.addColour (0.55, juce::Colour (0xff3b4249));
    g.setGradientFill (bezel);
    g.fillRoundedRectangle (r, corner);
    g.setColour (juce::Colours::black.withAlpha (0.7f));
    g.drawRoundedRectangle (r, corner, 1.0f);
    // fine machining lines
    g.setColour (juce::Colours::white.withAlpha (0.06f));
    for (float x = r.getX() + 3.0f; x < r.getRight() - 3.0f; x += 3.0f)
        g.drawVerticalLine ((int) x, r.getY() + 1.5f, r.getY() + 3.5f);
    // dark glass well
    const auto well = r.reduced (4.0f);
    juce::ColourGradient glass (juce::Colour (0xff0c1218), well.getX(), well.getY(), juce::Colour (0xff030406), well.getX(), well.getBottom(), false);
    g.setGradientFill (glass);
    g.fillRoundedRectangle (well, juce::jmax (2.0f, corner - 3.0f));
    g.setColour (juce::Colours::white.withAlpha (0.07f));
    g.drawHorizontalLine ((int) well.getY() + 1, well.getX() + 4.0f, well.getRight() - 4.0f);
    // neon edge
    g.setColour (accent.withAlpha (lit ? 0.95f : 0.35f));
    g.drawRoundedRectangle (well, juce::jmax (2.0f, corner - 3.0f), lit ? 1.8f : 1.0f);
    if (lit)
    {
        g.setColour (accent.withAlpha (0.25f));
        g.drawRoundedRectangle (r.expanded (2.0f), corner + 2.0f, 3.0f);
        g.setColour (accent.withAlpha (0.10f));
        g.fillRoundedRectangle (well, juce::jmax (2.0f, corner - 3.0f));
    }
}

void HEMLookAndFeel::drawPlateKnob (juce::Graphics& g, juce::Rectangle<float> full, float pos,
                                    float startAngle, float endAngle, juce::Slider& s)
{
    const auto c = full.getCentre();
    const float R = juce::jmin (full.getWidth(), full.getHeight()) * 0.5f;

    // 1) opaque backplate hides the painted knob (value box excluded)
    {
        juce::Graphics::ScopedSaveState save (g);
        const auto ex = juce::Rectangle<int>::fromString (s.getProperties()[props::exclude].toString());
        if (! ex.isEmpty())
            g.excludeClipRegion (ex);
        juce::ColourGradient plate (juce::Colour (0xff121820), c.x, c.y - R, juce::Colour (0xff04060a), c.x, c.y + R, false);
        g.setGradientFill (plate);
        g.fillEllipse (full);
    }

    const float angle = startAngle + pos * (endAngle - startAngle);
    const float ringR = R * 0.80f, ringW = juce::jmax (2.0f, R * 0.085f);
    auto sweepColour = [] (float t) { return colours::cyan.interpolatedWith (colours::amber, juce::jlimit (0.0f, 1.0f, t)); };

    // 2) ticks
    for (int i = 0; i <= 10; ++i)
    {
        const float t = (float) i / 10.0f;
        const float a = startAngle + t * (endAngle - startAngle);
        g.setColour (sweepColour (t).withAlpha (0.8f));
        g.drawLine ({ c.getPointOnCircumference (R * 0.92f, a), c.getPointOnCircumference (R * 0.99f, a) }, juce::jmax (1.0f, R * 0.025f));
    }

    // 3) two-tone dim track (blue left, orange right) like the artwork
    {
        const float midA = (startAngle + endAngle) * 0.5f;
        juce::Path left, right;
        left.addCentredArc (c.x, c.y, ringR, ringR, 0.0f, startAngle, midA, true);
        right.addCentredArc (c.x, c.y, ringR, ringR, 0.0f, midA, endAngle, true);
        const juce::PathStrokeType st (ringW, juce::PathStrokeType::curved, juce::PathStrokeType::butt);
        g.setColour (colours::cyan.withAlpha (0.45f));  g.strokePath (left, st);
        g.setColour (colours::amber.withAlpha (0.45f)); g.strokePath (right, st);
    }

    // 4) live value arc: colour follows the sweep (cyan -> amber), with glow
    {
        const bool bipolar = s.getMinimum() < 0.0 && s.getMaximum() > 0.0;
        const float from = bipolar ? startAngle + (float) s.valueToProportionOfLength (0.0) * (endAngle - startAngle) : startAngle;
        const float a0 = juce::jmin (from, angle), a1 = juce::jmax (from, angle);
        const int segs = juce::jmax (1, (int) ((a1 - a0) / 0.05f));
        for (int pass = 0; pass < 2; ++pass)
            for (int i = 0; i < segs; ++i)
            {
                const float s0 = a0 + (a1 - a0) * (float) i / (float) segs;
                const float s1 = a0 + (a1 - a0) * (float) (i + 1) / (float) segs + 0.004f;
                juce::Path seg;
                seg.addCentredArc (c.x, c.y, ringR, ringR, 0.0f, s0, s1, true);
                const auto col = sweepColour ((s0 - startAngle) / (endAngle - startAngle));
                g.setColour (pass == 0 ? col.withAlpha (s.isMouseOverOrDragging() ? 0.40f : 0.25f) : col);
                g.strokePath (seg, juce::PathStrokeType (pass == 0 ? ringW * 2.4f : ringW, juce::PathStrokeType::curved, juce::PathStrokeType::butt));
            }
    }

    // 5) light brushed-aluminium body (the original look: silver-white, radial brushing, soft gloss)
    const float bodyR = R * 0.74f;
    g.setColour (juce::Colour (0xff030406));                                   // dark seat ring
    g.fillEllipse (c.x - bodyR - 3.0f, c.y - bodyR - 3.0f, (bodyR + 3.0f) * 2.0f, (bodyR + 3.0f) * 2.0f);
    drawSilverDisc (g, c, bodyR);

    // 6) white pointer with a dark edge so it reads on the light body
    const auto tip = c.getPointOnCircumference (bodyR * 0.92f, angle);
    const auto base = c.getPointOnCircumference (bodyR * 0.40f, angle);
    juce::Path ptr;
    ptr.startNewSubPath (base); ptr.lineTo (tip);
    g.setColour (juce::Colours::black.withAlpha (0.75f));
    g.strokePath (ptr, juce::PathStrokeType (juce::jmax (4.0f, R * 0.11f), juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour (juce::Colours::white);
    g.strokePath (ptr, juce::PathStrokeType (juce::jmax (2.0f, R * 0.06f), juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    drawLearnHalo (g, full, s);
}

void HEMLookAndFeel::drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float sliderPos,
                                       float minSliderPos, float maxSliderPos, juce::Slider::SliderStyle style, juce::Slider& s)
{
    const auto area = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h);
    const auto accent = accentOf (s, colours::cyan);

    if (style == juce::Slider::LinearVertical && (bool) s.getProperties()[props::cover])
    {
        // plate fader: hide the painted cap/slot, draw a machined slot, scale and a large cap
        const float cx = area.getCentreX();
        juce::ColourGradient bg (juce::Colour (0xff0d1116), area.getX(), area.getY(), juce::Colour (0xff050709), area.getRight(), area.getY(), false);
        g.setGradientFill (bg);
        g.fillRoundedRectangle (area, 6.0f);
        const float top = area.getY() + 30.0f, bottom = area.getBottom() - 30.0f;
        for (int i = 0; i <= 12; ++i)
        {
            const float y = top + (bottom - top) * (float) i / 12.0f;
            const bool major = i % 3 == 0;
            g.setColour (juce::Colours::white.withAlpha (major ? 0.45f : 0.22f));
            g.drawLine (area.getX() + 8.0f, y, cx - 14.0f, y, major ? 1.6f : 1.0f);
            g.drawLine (cx + 14.0f, y, area.getRight() - 8.0f, y, major ? 1.6f : 1.0f);
        }
        const auto slot = juce::Rectangle<float> (cx - 5.0f, area.getY() + 10.0f, 10.0f, area.getHeight() - 20.0f);
        g.setColour (juce::Colours::black);
        g.fillRoundedRectangle (slot, 5.0f);
        g.setColour (juce::Colours::white.withAlpha (0.12f));
        g.drawRoundedRectangle (slot, 5.0f, 1.0f);
        const auto accent = accentOf (s, colours::amber);
        const float zeroY = s.getMinimum() < 0.0 && s.getMaximum() > 0.0
                          ? (float) s.getPositionOfValue (0.0) : area.getBottom() - 10.0f;
        const auto fill = juce::Rectangle<float>::leftTopRightBottom (cx - 2.5f, juce::jmin (zeroY, sliderPos), cx + 2.5f, juce::jmax (zeroY, sliderPos));
        g.setColour (accent.withAlpha (0.3f)); g.fillRoundedRectangle (fill.expanded (3.0f, 0.0f), 3.0f);
        g.setColour (accent);                  g.fillRoundedRectangle (fill, 2.0f);
        const float capW = juce::jmin (area.getWidth() - 10.0f, 52.0f), capH = 64.0f;
        const auto cap = juce::Rectangle<float> (cx - capW * 0.5f, sliderPos - capH * 0.5f, capW, capH);
        juce::ColourGradient grad (juce::Colour (0xffd9dee3), cap.getX(), cap.getY(), juce::Colour (0xff3a4048), cap.getX(), cap.getBottom(), false);
        grad.addColour (0.48, juce::Colour (0xff8d959e));
        grad.addColour (0.52, juce::Colour (0xff2a2f35));
        g.setGradientFill (grad);
        g.fillRoundedRectangle (cap, 4.0f);
        g.setColour (juce::Colours::black.withAlpha (0.4f));
        for (float y = cap.getY() + 6.0f; y < cap.getBottom() - 4.0f; y += 4.0f)
            g.drawHorizontalLine ((int) y, cap.getX() + 4.0f, cap.getRight() - 4.0f);
        g.setColour (juce::Colours::black.withAlpha (0.8f));
        g.drawRoundedRectangle (cap, 4.0f, 1.2f);
        g.setColour (juce::Colours::white);
        g.fillRect (cap.withSizeKeepingCentre (capW - 8.0f, 2.5f));
        drawLearnHalo (g, area, s);
        return;
    }

    if (style == juce::Slider::LinearVertical)
    {
        const float cx = area.getCentreX();
        const auto groove = juce::Rectangle<float> (cx - 3.0f, area.getY(), 6.0f, area.getHeight());
        g.setColour (juce::Colour (0xff05070a));
        g.fillRoundedRectangle (groove, 3.0f);
        g.setColour (juce::Colours::white.withAlpha (0.08f));
        g.drawRoundedRectangle (groove, 3.0f, 1.0f);

        const auto fill = juce::Rectangle<float> (cx - 2.0f, sliderPos, 4.0f, area.getBottom() - sliderPos);
        g.setColour (accent.withAlpha (0.25f));
        g.fillRoundedRectangle (fill.expanded (3.0f, 0.0f), 3.0f);
        g.setColour (accent);
        g.fillRoundedRectangle (fill, 2.0f);

        // machined fader cap
        const float capW = juce::jmin ((float) w - 2.0f, 30.0f), capH = 16.0f;
        auto cap = juce::Rectangle<float> (cx - capW * 0.5f, sliderPos - capH * 0.5f, capW, capH);
        juce::ColourGradient grad (juce::Colour (0xff6b747e), cap.getX(), cap.getY(),
                                   juce::Colour (0xff15191e), cap.getX(), cap.getBottom(), false);
        g.setGradientFill (grad);
        g.fillRoundedRectangle (cap, 2.5f);
        g.setColour (juce::Colours::black.withAlpha (0.6f));
        g.drawRoundedRectangle (cap, 2.5f, 1.0f);
        g.setColour (colours::amber);
        g.fillRect (cap.withSizeKeepingCentre (capW - 6.0f, 2.0f));
    }
    else
    {
        LookAndFeel_V4::drawLinearSlider (g, x, y, w, h, sliderPos, minSliderPos, maxSliderPos, style, s);
    }

    drawLearnHalo (g, area, s);
}

void HEMLookAndFeel::drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&,
                                           bool over, bool down)
{
    const auto r = b.getLocalBounds().toFloat().reduced (1.0f);
    const bool on = b.getToggleState();
    const auto accent = accentOf (b, b.findColour (juce::TextButton::buttonOnColourId));

    if ((bool) b.getProperties()[props::panel])
    {
        drawTitaniumWell (g, r, 7.0f, on, accent);
        if (over || down)
        {
            g.setColour (accent.withAlpha (down ? 0.30f : 0.15f));
            g.fillRoundedRectangle (r.reduced (5.0f), 4.0f);
        }
        drawLearnHalo (g, r, b);
        return;
    }

    if ((bool) b.getProperties()[props::silver])
    {
        juce::ColourGradient grad (juce::Colour (0xffd3d7db), r.getX(), r.getY(), juce::Colour (0xff777d84), r.getX(), r.getBottom(), false);
        grad.addColour (0.5, juce::Colour (0xffadb2b8));
        g.setGradientFill (grad);
        g.fillRoundedRectangle (r, 4.0f);
        g.setColour (juce::Colours::white.withAlpha (0.35f));
        g.drawHorizontalLine ((int) r.getY() + 2, r.getX() + 4.0f, r.getRight() - 4.0f);
        if (over || down)
        {
            g.setColour (juce::Colours::white.withAlpha (down ? 0.10f : 0.22f));
            g.fillRoundedRectangle (r, 4.0f);
        }
        if (on)   // lit: coloured glow ring in the control's accent
        {
            g.setColour (accent.withAlpha (0.35f));
            g.drawRoundedRectangle (r.expanded (1.0f), 5.0f, 3.0f);
            g.setColour (accent);
            g.drawRoundedRectangle (r, 4.0f, 2.2f);
        }
        else
        {
            g.setColour (juce::Colours::black.withAlpha (0.75f));
            g.drawRoundedRectangle (r, 4.0f, 1.2f);
        }
        drawLearnHalo (g, r, b);
        return;
    }

    if ((bool) b.getProperties()[props::overlay])
    {
        // painted button stays visible; only the live lit state / hover glow is drawn on top
        if (on)
        {
            g.setColour (accent.withAlpha (0.30f));
            g.fillRoundedRectangle (r, 5.0f);
            g.setColour (accent.withAlpha (0.95f));
            g.drawRoundedRectangle (r, 5.0f, 2.2f);
            g.setColour (accent.withAlpha (0.35f));
            g.drawRoundedRectangle (r.expanded (2.0f), 6.0f, 3.0f);
        }
        if (over || down)
        {
            g.setColour (accent.withAlpha (down ? 0.35f : 0.18f));
            g.fillRoundedRectangle (r, 5.0f);
            g.setColour (accent.withAlpha (0.7f));
            g.drawRoundedRectangle (r, 5.0f, 1.2f);
        }
        drawLearnHalo (g, r, b);
        return;
    }

    if (on)
    {
        g.setColour (accent.withAlpha (0.30f));
        g.fillRoundedRectangle (r.expanded (1.0f), 4.0f);
        juce::ColourGradient grad (accent.brighter (0.3f), r.getX(), r.getY(), accent.darker (0.4f), r.getX(), r.getBottom(), false);
        g.setGradientFill (grad);
        g.fillRoundedRectangle (r.reduced (1.0f), 3.0f);
    }
    else
    {
        juce::ColourGradient grad (juce::Colour (0xff1b232b), r.getX(), r.getY(), juce::Colour (0xff0a0e12), r.getX(), r.getBottom(), false);
        g.setGradientFill (grad);
        g.fillRoundedRectangle (r, 3.0f);
    }

    g.setColour ((over || down) ? accent.withAlpha (0.9f) : accent.withAlpha (on ? 0.9f : 0.35f));
    g.drawRoundedRectangle (r, 3.0f, down ? 1.6f : 1.0f);

    drawLearnHalo (g, r, b);
}

void HEMLookAndFeel::drawButtonText (juce::Graphics& g, juce::TextButton& b, bool, bool)
{
    if ((bool) b.getProperties()[props::overlay])
        return;   // label is painted on the faceplate

    if ((bool) b.getProperties()[props::panel])
    {
        const bool on = b.getToggleState();
        const auto accent = accentOf (b, colours::red);
        auto r = b.getLocalBounds().toFloat().reduced (8.0f, 6.0f);
        // status LED on the left
        const auto led = r.removeFromLeft (r.getHeight() * 0.55f).withSizeKeepingCentre (9.0f, 9.0f);
        g.setColour (on ? accent : accent.withAlpha (0.18f));
        g.fillEllipse (led);
        if (on)
        {
            g.setColour (accent.withAlpha (0.35f));
            g.fillEllipse (led.expanded (4.0f));
        }
        const juce::Font f (juce::FontOptions (juce::jlimit (12.0f, 19.0f, (float) b.getHeight() * 0.40f), juce::Font::bold));
        g.setFont (f);
        if (on)   // neon bloom
        {
            g.setColour (accent.withAlpha (0.45f));
            g.drawFittedText (b.getButtonText(), r.toNearestInt().translated (0, 1), juce::Justification::centred, 1);
        }
        g.setColour (on ? accent.brighter (0.6f) : juce::Colour (0xffd5dde4));
        g.drawFittedText (b.getButtonText(), r.toNearestInt(), juce::Justification::centred, 1);
        return;
    }
    g.setFont (getTextButtonFont (b, b.getHeight()));
    if ((bool) b.getProperties()[props::silver])
    {
        g.setColour (juce::Colour (0xff10151a));
        g.drawFittedText (b.getButtonText(), b.getLocalBounds().reduced (2, 1), juce::Justification::centred, 1, 0.7f);
        return;
    }
    g.setColour (b.getToggleState() ? juce::Colours::black : colours::text);
    g.drawFittedText (b.getButtonText(), b.getLocalBounds().reduced (2, 1), juce::Justification::centred, 1, 0.7f);
}

juce::Font HEMLookAndFeel::getTextButtonFont (juce::TextButton&, int h)
{
    return juce::Font (juce::FontOptions (juce::jlimit (9.0f, 15.0f, (float) h * 0.55f), juce::Font::bold));
}

void HEMLookAndFeel::drawComboBox (juce::Graphics& g, int width, int height, bool, int, int, int, int, juce::ComboBox& box)
{
    const auto r = juce::Rectangle<float> (0, 0, (float) width, (float) height).reduced (0.5f);
    g.setColour (colours::glass);
    g.fillRoundedRectangle (r, 3.0f);
    g.setColour (accentOf (box, colours::cyan).withAlpha (box.isMouseOver() ? 0.9f : 0.45f));
    g.drawRoundedRectangle (r, 3.0f, 1.0f);

    juce::Path arrow;
    const float s = (bool) box.getProperties()[props::overlay] ? juce::jlimit (1.0f, 2.2f, (float) height / 18.0f) : 1.0f;
    const float ax = (float) width - 9.0f * s, ay = (float) height * 0.5f;
    arrow.addTriangle (ax - 3.5f * s, ay - 2.0f * s, ax + 3.5f * s, ay - 2.0f * s, ax, ay + 2.5f * s);
    g.setColour (colours::cyan);
    g.fillPath (arrow);

    drawLearnHalo (g, r, box);
}

juce::Font HEMLookAndFeel::getComboBoxFont (juce::ComboBox& box)
{
    if ((bool) box.getProperties()[props::overlay])   // dropdown mounted on a faceplate: larger bold text
        return juce::Font (juce::FontOptions (juce::jlimit (12.0f, 20.0f, (float) box.getHeight() * 0.42f), juce::Font::bold));
    return juce::Font (juce::FontOptions (juce::jlimit (9.0f, 14.0f, (float) box.getHeight() * 0.6f)));
}

void HEMLookAndFeel::positionComboBoxText (juce::ComboBox& box, juce::Label& label)
{
    const bool plate = (bool) box.getProperties()[props::overlay];
    label.setBounds (plate ? 8 : 2, 0, box.getWidth() - (plate ? 30 : 14), box.getHeight());
    label.setFont (getComboBoxFont (box));
    label.setJustificationType (plate ? juce::Justification::centred : juce::Justification::centredLeft);
    if (plate) label.setColour (juce::Label::textColourId, colours::cyan);
}

void HEMLookAndFeel::drawPopupMenuBackground (juce::Graphics& g, int width, int height)
{
    g.fillAll (findColour (juce::PopupMenu::backgroundColourId));
    g.setColour (colours::cyan.withAlpha (0.6f));
    g.drawRect (0, 0, width, height, 1);
}

juce::Font HEMLookAndFeel::getPopupMenuFont() { return juce::Font (juce::FontOptions (15.0f)); }

juce::Label* HEMLookAndFeel::createSliderTextBox (juce::Slider& s)
{
    auto* l = LookAndFeel_V4::createSliderTextBox (s);
    l->setFont (juce::Font (juce::FontOptions (11.0f)));
    l->setColour (juce::Label::textColourId, colours::text);
    l->setColour (juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    l->setColour (juce::Label::outlineColourId, juce::Colours::transparentBlack);
    return l;
}
} // namespace hem
