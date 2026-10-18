#pragma once

#include "AnalysisHub.h"
#include "HEMLookAndFeel.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace hem
{
/** Base visual card: translucent so the faceplate glass stays visible underneath. */
class Card : public juce::Component
{
public:
    explicit Card (juce::String t) : title (std::move (t)) { setInterceptsMouseClicks (false, false); }

    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (1.0f);
        g.setColour (juce::Colours::black.withAlpha (0.35f));
        g.fillRoundedRectangle (r, 6.0f);
        g.setColour (colours::cyan.withAlpha (0.25f));
        g.drawRoundedRectangle (r, 6.0f, 1.0f);
        if (title.isNotEmpty())
        {
            g.setColour (colours::gold.withAlpha (0.85f));
            g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
            g.drawText (title, r.reduced (8.0f, 3.0f).removeFromTop (14.0f), juce::Justification::topLeft);
        }
        paintContent (g, getContentArea());
    }

protected:
    virtual void paintContent (juce::Graphics&, juce::Rectangle<float>) = 0;
    juce::Rectangle<float> getContentArea() const
    {
        auto r = getLocalBounds().toFloat().reduced (6.0f);
        if (title.isNotEmpty()) r.removeFromTop (14.0f);
        return r;
    }

private:
    juce::String title;
};

class SpectrumView final : public Card
{
public:
    explicit SpectrumView (AnalysisHub& h) : Card ("SPECTRUM"), hub (h) {}
    static float freqToX (float f, juce::Rectangle<float> r) { return r.getX() + r.getWidth() * std::log (f / 20.0f) / std::log (1000.0f); }
protected:
    void paintContent (juce::Graphics&, juce::Rectangle<float>) override;
private:
    AnalysisHub& hub;
};

class SpectrogramView final : public Card
{
public:
    explicit SpectrogramView (AnalysisHub& h);
    void pushColumn();   // call when the hub reports a new spectrum
protected:
    void paintContent (juce::Graphics&, juce::Rectangle<float>) override;
private:
    static juce::Colour heat (float norm);
    AnalysisHub& hub;
    juce::Image image;
    int writeX = 0;
};

class WaveformView final : public Card
{
public:
    explicit WaveformView (AnalysisHub& h, juce::String cardTitle = "WAVEFORM") : Card (std::move (cardTitle)), hub (h) {}
protected:
    void paintContent (juce::Graphics&, juce::Rectangle<float>) override;
private:
    AnalysisHub& hub;
};

class PhaseScopeView final : public Card
{
public:
    explicit PhaseScopeView (AnalysisHub& h, juce::String cardTitle = "PHASE") : Card (std::move (cardTitle)), hub (h)
    {
        bufL.resize (kPoints); bufR.resize (kPoints);
    }
protected:
    void paintContent (juce::Graphics&, juce::Rectangle<float>) override;
private:
    static constexpr int kPoints = 1024;
    AnalysisHub& hub;
    std::vector<float> bufL, bufR;
};

class CorrelationMeter final : public Card
{
public:
    explicit CorrelationMeter (AnalysisHub& h) : Card ({}), hub (h) {}
protected:
    void paintContent (juce::Graphics&, juce::Rectangle<float>) override;
private:
    AnalysisHub& hub;
};

/** Master EQ magnitude response, computed on the message thread from the APVTS atomics. */
class EqCurveView final : public Card
{
public:
    explicit EqCurveView (juce::AudioProcessorValueTreeState& s) : Card ("MASTER EQ"), apvts (s) {}
    void poll();   // per frame: repaint only when a band moved
protected:
    void paintContent (juce::Graphics&, juce::Rectangle<float>) override;
private:
    juce::AudioProcessorValueTreeState& apvts;
    std::array<float, 11> cache {};
};

/** Vertical lane/GR bar fed from telemetry on the message thread. */
class LevelBar final : public juce::Component
{
public:
    explicit LevelBar (bool isGainReduction = false) : gr (isGainReduction) { setInterceptsMouseClicks (false, false); }
    void setLevel (float linearOrDb);   // linear peak for levels, positive dB for GR
    void paint (juce::Graphics&) override;
private:
    bool gr;
    float shown = 0.0f;
};
} // namespace hem
