#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
/**
    Chorus / Flanger / Phaser (one LFO, right channel 90 degrees ahead of left).
      CHORUS : delay = DELAY * (1 + 0.9 * depth * lfo), cubic interpolation, feedback optional.
      FLANGER: the same modulated delay; feedback is the usual flanger resonance (+/-95 %).
      PHASER : 2..12 first-order allpass stages; centre frequency swept +/- 2 octaves * depth
               around CENTER; feedback around the chain.
      RATE in Hz, or with TEMPO SYNC one LFO cycle per note value at TEMPO.
      out = dry * (1 - mix) + wet * mix, then Output. Zero latency.
*/
class ChorusFlangerPhaser final : public ModuleBase
{
public:
    static constexpr float kRateLo = 0.01f, kRateHi = 10.0f, kRateCentre = 1.0f;
    static constexpr double kMaxDelayMs = 30.0;

    juce::String getText (int) const override
    {
        if (pSync == nullptr) return {};
        if (pSync->load() > 0.5f)
            return dsp::kSyncDivisions[dsp::syncIndex (dsp::toNormalised (pRate->load(), kRateLo, kRateHi, kRateCentre))].name;
        const float r = pRate->load();
        return juce::String (r, r < 1.0f ? 2 : 1) + " Hz";
    }

    /** Display: modulation (-1..1) of channel `ch` at t (0..1 = the next 2 LFO cycles from now). */
    double curveDb (int ch, double t) const override
    {
        const auto shape = (dsp::LfoShape) juce::jlimit (0, 5, (int) std::lround (pShape->load()));
        const double ph = displayPhase.load() + 2.0 * t + (ch == 1 ? 0.25 : 0.0);
        const float held = shape == dsp::LfoShape::random ? (float) std::sin (std::floor (ph) * 12.9898) : 0.0f;
        return pDepth->load() * 0.01f * dsp::lfoValue (shape, ph, held);
    }

protected:
    void bind (const Getter& get) override
    {
        pMode = get ("mode"); pShape = get ("shape"); pSync = get ("sync"); pTempo = get ("tempo");
        pDepth = get ("depth"); pRate = get ("rate"); pFeedback = get ("feedback"); pMix = get ("mix");
        pOut = get ("output"); pDelay = get ("delay"); pCenter = get ("center"); pStages = get ("stages");
    }

    void prepare (double fs, int) override
    {
        for (auto& l : line) l.prepare ((int) std::ceil (kMaxDelayMs * 2.0 * 0.001 * fs) + 8);
        delaySmooth.setup (fs, 30.0f);
        for (auto& r : rndSmooth) r.setup (fs, 8.0f);
    }

    void reset() noexcept override
    {
        for (auto& l : line) l.reset();
        for (auto& ch : stages) for (auto& s : ch) s.reset();
        fbState = { 0.0f, 0.0f };
        phase = 0.0;
        held = { 0.0f, 0.0f };
        delaySmooth.snap (pDelay->load());
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const int mode = juce::jlimit (0, 2, (int) std::lround (pMode->load()));
        const auto shape = (dsp::LfoShape) juce::jlimit (0, 5, (int) std::lround (pShape->load()));
        const float depth = pDepth->load() * 0.01f;
        const float fb = juce::jlimit (-0.95f, 0.95f, pFeedback->load() * 0.01f);
        const float mix = pMix->load() * 0.01f, outGain = dsp::dbToGain (pOut->load());
        const int nStages = 2 * (1 + juce::jlimit (0, 5, (int) std::lround (pStages->load())));
        const double rateHz = pSync->load() > 0.5f
            ? 1.0 / dsp::syncSeconds (dsp::syncIndex (dsp::toNormalised (pRate->load(), kRateLo, kRateHi, kRateCentre)), pTempo->load())
            : (double) pRate->load();
        const double inc = rateHz / sampleRate;
        const float centre = pCenter->load();
        const float maxRead = (float) (line[0].size - 4);
        float* io[2] = { L, R };

        for (int i = 0; i < n; ++i)
        {
            const float baseMs = delaySmooth.process (pDelay->load());
            for (int c = 0; c < 2; ++c)
            {
                const double ph = phase + (c == 1 ? 0.25 : 0.0);
                if (shape == dsp::LfoShape::random)
                {
                    const double frac = ph - std::floor (ph);
                    if (frac < inc) held[(size_t) c] = rng.next();      // new random value each cycle
                }
                float lfo = dsp::lfoValue (shape, ph, held[(size_t) c]);
                if (shape == dsp::LfoShape::random || shape == dsp::LfoShape::square)
                    lfo = rndSmooth[(size_t) c].process (lfo);           // de-click steps

                const float x = io[c][i];
                float wet;
                if (mode < 2)
                {
                    const float dMs = baseMs * (1.0f + 0.9f * depth * lfo);
                    const float d = juce::jlimit (1.0f, maxRead, dMs * 0.001f * (float) sampleRate);
                    wet = dsp::hermite (line[(size_t) c], d);
                    line[(size_t) c].push (x + fb * wet);
                }
                else
                {
                    const double f = juce::jlimit (20.0, sampleRate * 0.45, (double) centre * std::pow (2.0, 2.0 * depth * lfo));
                    const float t = (float) std::tan (juce::MathConstants<double>::pi * f / sampleRate);
                    const float a = (t - 1.0f) / (t + 1.0f);
                    float y = x + fb * fbState[(size_t) c];
                    for (int s = 0; s < nStages; ++s) y = stages[(size_t) c][(size_t) s].process (y, a);
                    fbState[(size_t) c] = y;
                    wet = y;
                }
                io[c][i] = (x * (1.0f - mix) + wet * mix) * outGain;
            }
            phase += inc;
            if (phase >= 1.0) phase -= 1.0;
        }
        displayPhase.store (phase);
    }

private:
    std::atomic<float>* pMode = nullptr; std::atomic<float>* pShape = nullptr; std::atomic<float>* pSync = nullptr;
    std::atomic<float>* pTempo = nullptr; std::atomic<float>* pDepth = nullptr; std::atomic<float>* pRate = nullptr;
    std::atomic<float>* pFeedback = nullptr; std::atomic<float>* pMix = nullptr; std::atomic<float>* pOut = nullptr;
    std::atomic<float>* pDelay = nullptr; std::atomic<float>* pCenter = nullptr; std::atomic<float>* pStages = nullptr;

    std::array<dsp::DelayLine, 2> line;
    std::array<std::array<dsp::Allpass1, 12>, 2> stages;
    std::array<float, 2> fbState { 0.0f, 0.0f }, held { 0.0f, 0.0f };
    std::array<dsp::Smoother, 2> rndSmooth;
    dsp::Smoother delaySmooth;
    dsp::Rng rng;
    double phase = 0.0;
    std::atomic<double> displayPhase { 0.0 };
};
}

ModuleInfo makeChorusFlangerPhaser()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 23; m.key = "m23"; m.name = "Chorus / Flanger / Phaser";
    m.plate = "23-Chorus-Flanger-Phaser-Original-Faceplate.png";
    m.params = {
        c ("mode", "Effect Mode", { "Chorus", "Flanger", "Phaser" }, 0),
        c ("shape", "LFO Shape", dsp::lfoShapeNames(), 0),
        b_ ("sync", "Tempo Sync", false),
        f ("tempo", "Tempo", 40.0f, 240.0f, 120.0f, U::none, 0.0f, 1.0f),
        f ("depth", "Depth", 0.0f, 100.0f, 50.0f, U::percent),
        f ("rate", "Rate", ChorusFlangerPhaser::kRateLo, ChorusFlangerPhaser::kRateHi, 0.8f, U::hz, ChorusFlangerPhaser::kRateCentre),
        f ("feedback", "Feedback", -95.0f, 95.0f, 0.0f, U::percent),
        f ("mix", "Mix", 0.0f, 100.0f, 50.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        f ("delay", "Delay", 0.5f, (float) ChorusFlangerPhaser::kMaxDelayMs, 7.0f, U::ms, 5.0f),
        f ("center", "Center", 100.0f, 8000.0f, 800.0f, U::hz, 1000.0f),
        c ("stages", "Stages", { "2", "4", "6", "8", "10", "12" }, 2),
        b_ ("bypass", "Bypass", false) };

    m.controls = {
        ctl::radio ("mode", 0, { 275, 553, 178, 50 }, juce::Colour (0xff2ec8ff)),
        ctl::radio ("mode", 1, { 468, 553, 178, 50 }, juce::Colour (0xff2ec8ff)),
        ctl::radio ("mode", 2, { 665, 553, 178, 50 }, juce::Colour (0xff2ec8ff)),
        ctl::combo ("shape", { 889, 558, 188, 46 }),
        ctl::toggle ("sync", { 1153, 563, 42, 42 }, juce::Colour (0xfff5c44a)),
        ctl::stepper ("tempo", { 1266, 557, 160, 24 }, { 1266, 581, 160, 24 }, { 1266, 557, 160, 48 }),
        ctl::toggle ("bypass", { 1506, 563, 42, 42 }, juce::Colour (0xffff3b3b)),
        ctl::knob ("depth", 356, 755, 64, { 298, 828, 116, 42 }),
        ctl::knobTextBox ("rate", 524, 756, 64, { 467, 828, 115, 42 }),
        ctl::readout (0, "mtext", { 467, 828, 115, 42 }),
        ctl::knob ("feedback", 693, 757, 64, { 638, 828, 114, 42 }),
        ctl::knob ("mix", 862, 755, 64, { 805, 828, 113, 42 }),
        ctl::knob ("output", 1030, 757, 64, { 974, 828, 115, 42 }),
        ctl::knob ("delay", 1231, 763, 62, { 1171, 839, 116, 40 }),
        ctl::knob ("center", 1409, 763, 62, { 1353, 839, 116, 40 }),
        ctl::combo ("stages", { 1497, 757, 115, 57 }),
        ctl::display (C::Display::lfoCurves, { 327, 220, 1048, 212 }),
        ctl::meter (C::MeterSource::inL,  { 101, 239, 22, 227 }),
        ctl::meter (C::MeterSource::inR,  { 162, 239, 23, 227 }),
        ctl::meter (C::MeterSource::outL, { 1488, 239, 23, 227 }),
        ctl::meter (C::MeterSource::outR, { 1549, 239, 23, 227 }) };

    m.create = [] { return std::unique_ptr<ModuleBase> (new ChorusFlangerPhaser()); };
    return m;
}
} // namespace hem
