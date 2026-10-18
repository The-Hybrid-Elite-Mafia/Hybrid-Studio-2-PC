#include "Visualizers.h"

namespace hem
{
//==============================================================================
void SpectrumView::paintContent (juce::Graphics& g, juce::Rectangle<float> r)
{
    constexpr float topDb = 6.0f, bottomDb = -90.0f;
    auto dbToY = [&] (float db) { return juce::jmap (juce::jlimit (bottomDb, topDb, db), bottomDb, topDb, r.getBottom(), r.getY()); };

    g.setColour (juce::Colours::white.withAlpha (0.06f));
    for (float f : { 50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f })
        g.drawVerticalLine ((int) freqToX (f, r), r.getY(), r.getBottom());
    for (float db = -84.0f; db <= 0.0f; db += 12.0f)
        g.drawHorizontalLine ((int) dbToY (db), r.getX(), r.getRight());

    const auto& bins = hub.getSpectrumDb();
    const double fs = hub.getSampleRate();
    juce::Path p;
    p.startNewSubPath (r.getX(), r.getBottom());
    const int cols = juce::jmax (2, (int) r.getWidth());
    for (int c = 0; c < cols; ++c)
    {
        const float f = 20.0f * std::pow (1000.0f, (float) c / (float) (cols - 1));
        const float binF = f / (float) fs * (float) AnalysisHub::kFftSize;
        const int b0 = juce::jlimit (1, AnalysisHub::kNumBins - 2, (int) binF);
        const float frac = juce::jlimit (0.0f, 1.0f, binF - (float) b0);
        const float db = bins[(size_t) b0] + (bins[(size_t) b0 + 1] - bins[(size_t) b0]) * frac;
        p.lineTo (r.getX() + (float) c, dbToY (db + 4.5f * std::log2 (f / 1000.0f))); // +4.5 dB/oct tilt for musical display
    }
    p.lineTo (r.getRight(), r.getBottom());
    p.closeSubPath();

    g.setGradientFill (juce::ColourGradient (colours::cyan.withAlpha (0.45f), r.getX(), r.getY(),
                                             colours::amber.withAlpha (0.10f), r.getX(), r.getBottom(), false));
    g.fillPath (p);
    g.setColour (colours::cyan);
    g.strokePath (p, juce::PathStrokeType (1.2f));
}

//==============================================================================
SpectrogramView::SpectrogramView (AnalysisHub& h) : Card ("SPECTROGRAM"), hub (h)
{
    image = juce::Image (juce::Image::ARGB, 480, 192, true);
}

juce::Colour SpectrogramView::heat (float n)
{
    n = juce::jlimit (0.0f, 1.0f, n);
    if (n < 0.35f) return juce::Colours::black.interpolatedWith (juce::Colour (0xff0a2a6a), n / 0.35f);
    if (n < 0.65f) return juce::Colour (0xff0a2a6a).interpolatedWith (colours::cyan, (n - 0.35f) / 0.30f);
    if (n < 0.88f) return colours::cyan.interpolatedWith (colours::amber, (n - 0.65f) / 0.23f);
    return colours::amber.interpolatedWith (juce::Colours::white, (n - 0.88f) / 0.12f);
}

void SpectrogramView::pushColumn()
{
    const auto& bins = hub.getSpectrumDb();
    const double fs = hub.getSampleRate();
    const int h = image.getHeight();
    juce::Image::BitmapData bd (image, juce::Image::BitmapData::writeOnly);
    for (int y = 0; y < h; ++y)
    {
        const float f = 20.0f * std::pow (1000.0f, 1.0f - (float) y / (float) (h - 1));
        const int b = juce::jlimit (1, AnalysisHub::kNumBins - 1, (int) (f / (float) fs * (float) AnalysisHub::kFftSize));
        bd.setPixelColour (writeX, y, heat ((bins[(size_t) b] + 96.0f) / 96.0f));
    }
    writeX = (writeX + 1) % image.getWidth();
    repaint();
}

void SpectrogramView::paintContent (juce::Graphics& g, juce::Rectangle<float> r)
{
    // draw the ring buffer so the newest column is on the right
    const int w = image.getWidth(), h = image.getHeight();
    const float split = r.getWidth() * (float) (w - writeX) / (float) w;
    g.setImageResamplingQuality (juce::Graphics::lowResamplingQuality);
    const auto d = r.toNearestInt();
    const int splitPx = juce::roundToInt (split);
    g.drawImage (image, d.getX(), d.getY(), splitPx, d.getHeight(), writeX, 0, w - writeX, h);
    if (writeX > 0)
        g.drawImage (image, d.getX() + splitPx, d.getY(), d.getWidth() - splitPx, d.getHeight(), 0, 0, writeX, h);
}

//==============================================================================
void WaveformView::paintContent (juce::Graphics& g, juce::Rectangle<float> r)
{
    const auto& cols = hub.getWaveColumns();
    const int n = AnalysisHub::kWaveColumns;
    const int start = hub.getWaveWriteIndex();
    const float mid = r.getCentreY(), half = r.getHeight() * 0.5f;

    g.setColour (juce::Colours::white.withAlpha (0.07f));
    g.drawHorizontalLine ((int) mid, r.getX(), r.getRight());

    juce::Path p;
    for (int i = 0; i < n; ++i)
    {
        const auto [lo, hi] = cols[(size_t) ((start + i) % n)];
        const float x = r.getX() + r.getWidth() * (float) i / (float) n;
        p.addRectangle (x, mid - juce::jlimit (0.0f, 1.0f, hi) * half, juce::jmax (1.0f, r.getWidth() / (float) n),
                        juce::jmax (1.0f, (juce::jlimit (0.0f, 1.0f, hi) + juce::jlimit (0.0f, 1.0f, -lo)) * half));
    }
    g.setGradientFill (juce::ColourGradient (colours::amber, r.getX(), r.getY(), colours::cyan, r.getX(), mid, true));
    g.fillPath (p);
}

//==============================================================================
void PhaseScopeView::paintContent (juce::Graphics& g, juce::Rectangle<float> r)
{
    const auto sq = r.withSizeKeepingCentre (juce::jmin (r.getWidth(), r.getHeight()), juce::jmin (r.getWidth(), r.getHeight()));
    const auto c = sq.getCentre();
    const float rad = sq.getWidth() * 0.5f;

    g.setColour (juce::Colours::white.withAlpha (0.08f));
    g.drawEllipse (sq.reduced (1.0f), 1.0f);
    g.drawLine (c.x, sq.getY(), c.x, sq.getBottom(), 1.0f);
    g.drawLine (sq.getX(), c.y, sq.getRight(), c.y, 1.0f);

    hub.copyRecent (bufL.data(), bufR.data(), kPoints);
    g.setColour (colours::cyan.withAlpha (0.55f));
    for (int i = 0; i < kPoints; ++i)
    {
        const float side = (bufL[(size_t) i] - bufR[(size_t) i]) * 0.7071f;
        const float midv = (bufL[(size_t) i] + bufR[(size_t) i]) * 0.7071f;
        const float x = c.x + std::tanh (side) * rad;
        const float y = c.y - std::tanh (midv) * rad;
        g.fillRect (x, y, 1.6f, 1.6f);
    }
}

//==============================================================================
void CorrelationMeter::paintContent (juce::Graphics& g, juce::Rectangle<float> r)
{
    const float corr = hub.getCorrelation();
    g.setColour (juce::Colour (0xff05070a));
    g.fillRoundedRectangle (r, 3.0f);
    const float cx = r.getCentreX();
    const float x = cx + corr * r.getWidth() * 0.5f;
    g.setColour (corr < 0.0f ? colours::red : colours::cyan);
    g.fillRect (juce::Rectangle<float>::leftTopRightBottom (juce::jmin (cx, x), r.getY() + 2.0f, juce::jmax (cx, x), r.getBottom() - 2.0f));
    g.setColour (colours::text);
    g.setFont (juce::Font (juce::FontOptions (10.0f)));
    g.drawText ("-1", r.reduced (4.0f, 0.0f), juce::Justification::centredLeft);
    g.drawText ("+1", r.reduced (4.0f, 0.0f), juce::Justification::centredRight);
    g.drawText ("CORR " + juce::String (corr, 2), r, juce::Justification::centred);
}

//==============================================================================
void EqCurveView::poll()
{
    const std::array<float, 11> now {
        apvts.getRawParameterValue (pid::eqLowFreq)->load(),  apvts.getRawParameterValue (pid::eqLowGain)->load(),
        apvts.getRawParameterValue (pid::eqMid1Freq)->load(), apvts.getRawParameterValue (pid::eqMid1Gain)->load(),
        apvts.getRawParameterValue (pid::eqMid1Q)->load(),    apvts.getRawParameterValue (pid::eqMid2Freq)->load(),
        apvts.getRawParameterValue (pid::eqMid2Gain)->load(), apvts.getRawParameterValue (pid::eqMid2Q)->load(),
        apvts.getRawParameterValue (pid::eqHighFreq)->load(), apvts.getRawParameterValue (pid::eqHighGain)->load(),
        apvts.getRawParameterValue (pid::eqBypass)->load() };
    if (now != cache)
    {
        cache = now;
        repaint();
    }
}

void EqCurveView::paintContent (juce::Graphics& g, juce::Rectangle<float> r)
{
    constexpr double fs = 48000.0;
    const std::array<BiquadCoeffs, 4> bands {
        BiquadCoeffs::lowShelf (fs, cache[0], cache[1]),
        BiquadCoeffs::peak (fs, cache[2], cache[4], cache[3]),
        BiquadCoeffs::peak (fs, cache[5], cache[7], cache[6]),
        BiquadCoeffs::highShelf (fs, cache[8], cache[9]) };

    auto dbToY = [&] (double db) { return juce::jmap ((float) juce::jlimit (-18.0, 18.0, db), -18.0f, 18.0f, r.getBottom(), r.getY()); };

    g.setColour (juce::Colours::white.withAlpha (0.07f));
    for (int db = -12; db <= 12; db += 6)
        g.drawHorizontalLine ((int) dbToY (db), r.getX(), r.getRight());
    for (float f : { 100.0f, 1000.0f, 10000.0f })
        g.drawVerticalLine ((int) SpectrumView::freqToX (f, r), r.getY(), r.getBottom());

    const bool bypassed = cache[10] > 0.5f;
    juce::Path p;
    const int cols = juce::jmax (2, (int) r.getWidth());
    for (int c = 0; c < cols; ++c)
    {
        const double f = 20.0 * std::pow (1000.0, (double) c / (double) (cols - 1));
        double db = 0.0;
        if (! bypassed)
            for (const auto& b : bands) db += b.magnitudeDb (fs, f);
        const float x = r.getX() + (float) c, y = dbToY (db);
        if (c == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
    }
    g.setColour ((bypassed ? colours::dimText : colours::amber).withAlpha (0.3f));
    g.strokePath (p, juce::PathStrokeType (5.0f));
    g.setColour (bypassed ? colours::dimText : colours::amber);
    g.strokePath (p, juce::PathStrokeType (1.6f));
}

//==============================================================================
void LevelBar::setLevel (float v)
{
    const float target = gr ? juce::jlimit (0.0f, 1.0f, v / 12.0f)
                            : juce::jlimit (0.0f, 1.0f, (juce::Decibels::gainToDecibels (v, -60.0f) + 60.0f) / 63.0f);
    const float next = target > shown ? target : shown - 0.02f;   // instant attack, ~1.2 s fall
    if (std::abs (next - shown) > 0.002f)
    {
        shown = juce::jmax (0.0f, next);
        repaint();
    }
}

void LevelBar::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour (juce::Colour (0xff05070a));
    g.fillRoundedRectangle (r, 2.0f);
    if (gr)
    {
        auto bar = r.removeFromTop (r.getHeight() * shown);
        g.setColour (colours::amber);
        g.fillRoundedRectangle (bar, 2.0f);
    }
    else
    {
        auto bar = r.removeFromBottom (r.getHeight() * shown);
        g.setGradientFill (juce::ColourGradient (colours::green, 0.0f, (float) getHeight(), colours::red, 0.0f, 0.0f, false));
        g.fillRoundedRectangle (bar, 2.0f);
    }
}
} // namespace hem
