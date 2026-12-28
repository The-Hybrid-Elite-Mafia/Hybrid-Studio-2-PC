#include "HEMLookAndFeel.h"
#include "PartsArt.h"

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
namespace
{
    /** Where the lit stretch of the ring starts: the low end, or 0 on a knob that goes both ways. */
    float ringStart (juce::Slider& s, float startAngle, float endAngle)
    {
        const bool bipolar = s.getMinimum() < 0.0 && s.getMaximum() > 0.0;
        return bipolar ? startAngle + (float) s.valueToProportionOfLength (0.0) * (endAngle - startAngle) : startAngle;
    }

    parts::PaintedWords* paintedWords (const juce::Component& c)
    {
        return dynamic_cast<parts::PaintedWords*> (c.getProperties()[props::words].getObject());
    }
}

void HEMLookAndFeel::drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos,
                                       float startAngle, float endAngle, juce::Slider& s)
{
    if ((bool) s.getProperties()[props::cover])
    {
        drawPlateKnob (g, juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h), pos, startAngle, endAngle, s);
        return;
    }
    const auto bounds = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h);
    const float size = juce::jmin (bounds.getWidth(), bounds.getHeight());
    const auto accent = accentOf (s, colours::cyan);
    const bool cool = accent.getBlue() > accent.getRed();
    parts::drawKnob (g, bounds.getCentre(), size, startAngle, endAngle, ringStart (s, startAngle, endAngle),
                     startAngle + pos * (endAngle - startAngle), cool ? parts::KnobLight::cyan : parts::KnobLight::amber,
                     s.isMouseOverOrDragging());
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
    for (int i = 0; i <= 10; ++i)   // scale, cyan to amber like the faceplates
    {
        const float t = (float) i / 10.0f, a = startAngle + t * (endAngle - startAngle);
        g.setColour (colours::cyan.interpolatedWith (colours::amber, t).withAlpha (0.85f));
        g.drawLine ({ c.getPointOnCircumference (R * 0.93f, a), c.getPointOnCircumference (R * 0.995f, a) }, juce::jmax (1.0f, R * 0.03f));
    }
    parts::drawKnob (g, c, R * 1.83f, startAngle, endAngle, ringStart (s, startAngle, endAngle), angle,
                     parts::KnobLight::twoTone, s.isMouseOverOrDragging());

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

    // faceplate button: Steven's square button in its place, with the faceplate's own words on it
    if (auto* words = paintedWords (b))
    {
        if (! words->round.isEmpty())   // the faceplate shows a round key here: his power button
        {
            const auto full = b.getLocalBounds().toFloat();
            parts::drawPower (g, words->round.transformedBy (juce::AffineTransform::scale (full.getWidth(), full.getHeight())), on, over, down);
        }
        else
        {
            const auto full = b.getLocalBounds().toFloat();
            parts::drawButton (g, full, on, over, down, accent);
            parts::drawWords (g, *words, full, parts::textColour (on, accent));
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

    parts::drawButton (g, b.getLocalBounds().toFloat(), on, over, down, accent);
    if ((bool) b.getProperties()[props::power])
        parts::drawPower (g, powerArea (b), on, over, down);
    drawLearnHalo (g, r, b);
}

void HEMLookAndFeel::drawButtonText (juce::Graphics& g, juce::TextButton& b, bool, bool)
{
    if ((bool) b.getProperties()[props::overlay])
        return;   // label is painted on the faceplate

    const bool big = (bool) b.getProperties()[props::panel];
    g.setFont (big ? juce::Font (juce::FontOptions (juce::jlimit (12.0f, 19.0f, (float) b.getHeight() * 0.40f), juce::Font::bold))
                   : getTextButtonFont (b, b.getHeight()));
    g.setColour (parts::textColour (b.getToggleState(), accentOf (b, b.findColour (juce::TextButton::buttonOnColourId)))
                     .withMultipliedAlpha (b.isEnabled() ? 1.0f : 0.45f));
    auto r = parts::faceOf (b.getLocalBounds().toFloat()).toNearestInt().expanded (-1, 2);
    if ((bool) b.getProperties()[props::power]) r = r.withLeft (juce::roundToInt (powerArea (b).getRight())).withTrimmedRight (2);
    g.drawFittedText (b.getButtonText(), r, juce::Justification::centred, 1, 0.7f);
}

juce::Rectangle<float> HEMLookAndFeel::powerArea (const juce::Button& b)
{
    return b.getLocalBounds().toFloat().removeFromLeft ((float) b.getHeight());
}

juce::Font HEMLookAndFeel::getTextButtonFont (juce::TextButton&, int h)
{
    return juce::Font (juce::FontOptions (juce::jlimit (9.0f, 15.0f, (float) h * 0.55f), juce::Font::bold));
}

void HEMLookAndFeel::drawComboBox (juce::Graphics& g, int width, int height, bool, int, int, int, int, juce::ComboBox& box)
{
    const auto r = juce::Rectangle<float> (0, 0, (float) width, (float) height).reduced (0.5f);
    parts::drawButton (g, r, false, box.isMouseOver(), false, accentOf (box, colours::cyan));   // same frame as the buttons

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
