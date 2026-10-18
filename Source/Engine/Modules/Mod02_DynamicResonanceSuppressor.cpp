#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"
#include <juce_dsp/juce_dsp.h>

namespace hem
{
namespace
{
/**
    Dynamic resonance suppressor (spectral, stereo-linked).
      STFT: 2048-point FFT, hop 512 (75 % overlap), Hann analysis and synthesis windows
      (overlap-add sums to a constant 1.5, divided out). Latency = 2047 samples, reported.
      Per frame, the mid power spectrum (averaged over ~3 frames, in dB) is compared with its own smoothed envelope
      (a moving average over a constant-relative band: +/-25 % of the frequency at SELECTIVITY 0
      down to +/-4 % at 100, so higher selectivity reacts only to narrower peaks).
      Excess above the envelope minus a margin (12 dB at SENSITIVITY 0 .. 1 dB at 100) becomes
      reduction, limited to MAX REDUCTION, only between LOW LIMIT and HIGH LIMIT, weighted by the
      mode (BROAD = everywhere; VOCAL = full 800 Hz - 8 kHz, half elsewhere; HIGH = full above
      3 kHz, 30 % below). Each bin then follows ATTACK / RELEASE (per frame) and is smoothed over
      3 neighbouring bins. Both channels get the same gain, so the stereo image never moves.
      MIX blends dry and suppressed magnitudes (same phase, no comb filtering).
      SOLO DELTA outputs only what is removed.
    Display: 64 log bands of reduction (curveDb (0, f)), peak 0 = largest reduction dB.
*/
class ResonanceSuppressor final : public ModuleBase
{
public:
    static constexpr int kOrder = 11, kN = 1 << kOrder, kHop = kN / 4, kBins = kN / 2 + 1, kBands = 64;
    int getMaxLatency() const noexcept override { return kN - 1; }

    double curveDb (int curve, double freq) const override
    {
        if (curve != 0) return 0.0;
        const double t = std::log (juce::jlimit (20.0, 20000.0, freq) / 20.0) / std::log (1000.0);
        return bandGr[(size_t) juce::jlimit (0, kBands - 1, (int) (t * kBands))].load (std::memory_order_relaxed);
    }

protected:
    int latencySamples() const noexcept override { return kN - 1; }

    void bind (const Getter& get) override
    {
        pSens = get ("sensitivity"); pLow = get ("lowLimit"); pHigh = get ("highLimit"); pSel = get ("selectivity");
        pMax = get ("maxReduction"); pAtt = get ("attack"); pRel = get ("release"); pMix = get ("mix"); pOut = get ("output");
        pMode = get ("mode"); pDelta = get ("soloDelta");
    }

    void prepare (double, int) override
    {
        for (int k = 0; k < kN; ++k)   // periodic Hann: Hann^2 at hop N/4 sums to exactly 1.5
            window[(size_t) k] = (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * k / kN));
    }

    void reset() noexcept override
    {
        for (auto& b : inRing) b.fill (0.0f);
        for (auto& b : outAcc) b.fill (0.0f);
        gr.fill (0.0f);
        powSm.fill (0.0f);
        pos = 0;
        for (auto& b : bandGr) b.store (0.0f);
    }

    void process (float* L, float* R, int n) noexcept override
    {
        float* io[2] = { L, R };
        const float outGain = dsp::dbToGain (pOut->load());
        for (int i = 0; i < n; ++i)
        {
            const int w = (int) (pos % kN);
            for (int c = 0; c < 2; ++c) inRing[(size_t) c][(size_t) w] = io[c][i];
            if ((pos + 1) % kHop == 0 && pos + 1 >= kN)
                frame (w);
            // output sample pos - (kN - 1)
            const int o = (int) ((pos + 1) % kN);   // == (pos - (kN - 1)) mod kN
            for (int c = 0; c < 2; ++c)
            {
                io[c][i] = outAcc[(size_t) c][(size_t) o] * outGain;
                outAcc[(size_t) c][(size_t) o] = 0.0f;
            }
            ++pos;
        }
        telemetry.peak[0].publishMax (frameMaxGr);
    }

private:
    void frame (int newest) noexcept
    {
        const double fs = sampleRate;
        const float sens = pSens->load() * 0.01f, sel = pSel->load() * 0.01f;
        const float margin = 12.0f - 11.0f * sens;
        const float relWidth = 0.25f - 0.21f * sel;
        const float maxRed = pMax->load(), mix = pMix->load() * 0.01f;
        const double lo = pLow->load(), hi = pHigh->load();
        const int mode = juce::jlimit (0, 2, (int) std::lround (pMode->load()));
        const bool delta = pDelta->load() > 0.5f;
        const float frameSec = (float) kHop / (float) fs;
        const float aC = std::exp (-frameSec / juce::jmax (0.001f, pAtt->load() * 0.001f));
        const float rC = std::exp (-frameSec / juce::jmax (0.001f, pRel->load() * 0.001f));

        // windowed frames, oldest .. newest
        for (int c = 0; c < 2; ++c)
        {
            auto& s = spec[(size_t) c];
            std::fill (s.begin(), s.end(), 0.0f);
            for (int k = 0; k < kN; ++k)
                s[(size_t) k] = inRing[(size_t) c][(size_t) ((newest + 1 + k) % kN)] * window[(size_t) k];
            fft.performRealOnlyForwardTransform (s.data(), true);
        }

        // mid magnitude in dB, and its prefix sum for the frequency envelope
        for (int b = 0; b < kBins; ++b)
        {
            const float re = 0.5f * (spec[0][(size_t) (2 * b)] + spec[1][(size_t) (2 * b)]);
            const float im = 0.5f * (spec[0][(size_t) (2 * b + 1)] + spec[1][(size_t) (2 * b + 1)]);
            // a short average over frames (~30 ms) so random noise flicker is not mistaken for a resonance
            powSm[(size_t) b] = 0.6f * powSm[(size_t) b] + 0.4f * (re * re + im * im);
            magDb[(size_t) b] = 10.0f * std::log10 (powSm[(size_t) b] + 1.0e-20f);
            prefix[(size_t) b + 1] = prefix[(size_t) b] + magDb[(size_t) b];
        }

        const double binHz = fs / kN;
        for (int b = 1; b < kBins - 1; ++b)
        {
            const double f = b * binHz;
            float target = 0.0f;
            if (f >= lo && f <= hi)
            {
                const int half = juce::jmax (2, (int) std::lround (b * relWidth));
                const int a0 = juce::jmax (1, b - half), a1 = juce::jmin (kBins - 1, b + half);
                const float env = (prefix[(size_t) a1 + 1] - prefix[(size_t) a0]) / (float) (a1 - a0 + 1);
                float weight = 1.0f;
                if (mode == 1) weight = (f >= 800.0 && f <= 8000.0) ? 1.0f : 0.5f;
                if (mode == 2) weight = f >= 3000.0 ? 1.0f : 0.3f;
                target = juce::jlimit (0.0f, maxRed, (magDb[(size_t) b] - env - margin) * weight);
            }
            raw[(size_t) b] = target;
        }
        raw[0] = raw[(size_t) kBins - 1] = 0.0f;

        frameMaxGr = 0.0f;
        std::array<float, kBands> bandMax {};
        for (int b = 0; b < kBins; ++b)
        {
            const float t = (raw[(size_t) juce::jmax (0, b - 1)] + raw[(size_t) b] + raw[(size_t) juce::jmin (kBins - 1, b + 1)]) / 3.0f;
            float& g = gr[(size_t) b];
            g = t > g ? aC * g + (1.0f - aC) * t : rC * g + (1.0f - rC) * t;
            frameMaxGr = juce::jmax (frameMaxGr, g);
            const double f = juce::jmax (20.0, b * binHz);
            const int band = juce::jlimit (0, kBands - 1, (int) (std::log (f / 20.0) / std::log (1000.0) * kBands));
            bandMax[(size_t) band] = juce::jmax (bandMax[(size_t) band], g);

            const float gain = dsp::dbToGain (-g);
            const float apply = delta ? mix * (1.0f - gain) : 1.0f - mix + mix * gain;
            for (int c = 0; c < 2; ++c)
            {
                spec[(size_t) c][(size_t) (2 * b)] *= apply;
                spec[(size_t) c][(size_t) (2 * b + 1)] *= apply;
            }
        }
        for (int k = 0; k < kBands; ++k) bandGr[(size_t) k].store (bandMax[(size_t) k], std::memory_order_relaxed);

        // inverse, synthesis window, overlap-add onto the samples of this frame
        constexpr float norm = 1.0f / 1.5f;
        for (int c = 0; c < 2; ++c)
        {
            auto& s = spec[(size_t) c];
            fft.performRealOnlyInverseTransform (s.data());
            for (int k = 0; k < kN; ++k)
            {
                const auto idx = (size_t) ((newest + 1 + k) % kN);
                outAcc[(size_t) c][idx] += s[(size_t) k] * window[(size_t) k] * norm;
            }
        }
    }

    std::atomic<float>* pSens = nullptr; std::atomic<float>* pLow = nullptr; std::atomic<float>* pHigh = nullptr;
    std::atomic<float>* pSel = nullptr;  std::atomic<float>* pMax = nullptr; std::atomic<float>* pAtt = nullptr;
    std::atomic<float>* pRel = nullptr;  std::atomic<float>* pMix = nullptr; std::atomic<float>* pOut = nullptr;
    std::atomic<float>* pMode = nullptr; std::atomic<float>* pDelta = nullptr;

    juce::dsp::FFT fft { kOrder };
    std::array<float, kN> window {};
    std::array<std::array<float, kN>, 2> inRing {}, outAcc {};
    std::array<std::array<float, 2 * kN>, 2> spec {};
    std::array<float, kBins> magDb {}, raw {}, gr {}, powSm {};
    std::array<float, kBins + 1> prefix {};
    std::array<std::atomic<float>, kBands> bandGr {};
    juce::int64 pos = 0;
    float frameMaxGr = 0.0f;
};
}

ModuleInfo makeDynamicResonanceSuppressor()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 2; m.key = "m02"; m.name = "Dynamic Resonance Suppressor";
    m.plate = "02-Dynamic-Resonance-Suppressor-Original-Faceplate.png";
    m.params = {
        f ("sensitivity", "Sensitivity", 0.0f, 100.0f, 50.0f, U::percent),
        f ("lowLimit", "Low Limit", 20.0f, 12000.0f, 100.0f, U::hz, 400.0f),
        f ("highLimit", "High Limit", 500.0f, 20000.0f, 16000.0f, U::hz, 6000.0f),
        f ("selectivity", "Selectivity", 0.0f, 100.0f, 50.0f, U::percent),
        f ("maxReduction", "Max Reduction", 0.0f, 24.0f, 9.0f, U::db),
        f ("attack", "Attack", 1.0f, 200.0f, 10.0f, U::ms, 20.0f),
        f ("release", "Release", 10.0f, 1000.0f, 120.0f, U::ms, 150.0f),
        f ("mix", "Mix", 0.0f, 100.0f, 100.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        c ("mode", "Mode", { "Broad", "Vocal", "High" }, 0),
        b_ ("soloDelta", "Solo Delta", false),
        b_ ("bypass", "Bypass", false) };
    const char* order[] = { "sensitivity", "lowLimit", "highLimit", "selectivity", "maxReduction", "attack", "release", "mix", "output" };
    const int kx[] = { 313, 468, 620, 778, 931, 1078, 1230, 1376, 1540 };
    const juce::Rectangle<int> boxes[] = { { 254, 809, 117, 40 }, { 416, 809, 112, 40 }, { 569, 809, 111, 40 }, { 720, 809, 112, 40 },
                                           { 873, 809, 113, 40 }, { 1026, 809, 109, 40 }, { 1173, 810, 109, 39 }, { 1321, 810, 114, 39 },
                                           { 1481, 810, 115, 39 } };
    for (int k = 0; k < 9; ++k)
        m.controls.push_back (ctl::knob (order[k], kx[k], 741, 66, boxes[k]));
    const auto amber = juce::Colour (0xffff8a1e);
    for (auto&& c : std::initializer_list<ControlSpec> {
             ctl::radio ("mode", 0, { 240, 556, 112, 42 }, amber),
             ctl::radio ("mode", 1, { 372, 556, 103, 42 }, amber),
             ctl::radio ("mode", 2, { 495, 556, 105, 42 }, amber),
             ctl::toggle ("soloDelta", { 1075, 555, 177, 44 }, juce::Colour (0xfff5c44a)),
             ctl::toggle ("bypass", { 1273, 555, 160, 44 }, juce::Colour (0xffff3b3b)),
             ctl::meter (C::MeterSource::peakCell, { 656, 566, 362, 32 }, 0, true),
             ctl::display (C::Display::spectrum, { 290, 226, 846, 246 }),
             ctl::display (C::Display::spectrogram, { 1198, 226, 228, 136 }),
             ctl::display (C::Display::reductionCurve, { 1198, 410, 228, 95 }, 0, 24.0f),
             ctl::meter (C::MeterSource::inL,  { 91, 243, 27, 249 }),
             ctl::meter (C::MeterSource::inR,  { 134, 243, 27, 249 }),
             ctl::meter (C::MeterSource::outL, { 1511, 243, 27, 249 }),
             ctl::meter (C::MeterSource::outR, { 1554, 243, 27, 249 }),
             ctl::presetsZone ({ 90, 62, 170, 58 }),
             ctl::closeZone ({ 1413, 62, 165, 58 }) })
        m.controls.push_back (c);
    m.factoryPresets = {
        { "Init", {} },
        { "Vocal Harshness", { { "mode", 1.0f }, { "sensitivity", 55.0f }, { "lowLimit", 800.0f }, { "highLimit", 10000.0f }, { "maxReduction", 8.0f } } },
        { "Gentle Mix Bus", { { "sensitivity", 35.0f }, { "selectivity", 40.0f }, { "maxReduction", 4.0f }, { "mix", 70.0f } } },
        { "Boomy Low Mids", { { "sensitivity", 55.0f }, { "lowLimit", 100.0f }, { "highLimit", 600.0f }, { "maxReduction", 10.0f } } },
        { "Sibilance / Air", { { "mode", 2.0f }, { "sensitivity", 60.0f }, { "lowLimit", 3000.0f }, { "maxReduction", 9.0f }, { "attack", 3.0f } } },
        { "Aggressive", { { "sensitivity", 80.0f }, { "selectivity", 70.0f }, { "maxReduction", 18.0f } } },
        // Suno / AI-music artifact presets (see docs/SUNO-PRESETS.md)
        { "Suno: Cymbal Shimmer", { { "mode", 2.0f }, { "sensitivity", 60.0f }, { "selectivity", 60.0f }, { "lowLimit", 4000.0f }, { "highLimit", 18000.0f }, { "maxReduction", 7.0f }, { "attack", 5.0f }, { "release", 80.0f } } },
        { "Suno: Cymbal Shimmer Strong", { { "mode", 2.0f }, { "sensitivity", 72.0f }, { "selectivity", 55.0f }, { "lowLimit", 3500.0f }, { "highLimit", 18000.0f }, { "maxReduction", 11.0f }, { "attack", 3.0f }, { "release", 60.0f } } },
        { "Suno: Metallic Vocal Ring", { { "mode", 1.0f }, { "sensitivity", 60.0f }, { "selectivity", 65.0f }, { "lowLimit", 800.0f }, { "highLimit", 9000.0f }, { "maxReduction", 7.0f }, { "attack", 5.0f }, { "release", 90.0f } } },
        { "Suno: Codec Fizz > 6 kHz", { { "mode", 2.0f }, { "sensitivity", 65.0f }, { "selectivity", 45.0f }, { "lowLimit", 6000.0f }, { "highLimit", 20000.0f }, { "maxReduction", 8.0f }, { "attack", 3.0f }, { "release", 70.0f } } },
        { "Suno: Whole Mix Gentle", { { "mode", 0.0f }, { "sensitivity", 45.0f }, { "selectivity", 65.0f }, { "lowLimit", 150.0f }, { "highLimit", 16000.0f }, { "maxReduction", 4.0f }, { "mix", 80.0f } } },
        { "Suno: Watery Sustains", { { "mode", 0.0f }, { "sensitivity", 55.0f }, { "selectivity", 45.0f }, { "lowLimit", 1000.0f }, { "highLimit", 12000.0f }, { "maxReduction", 6.0f }, { "attack", 10.0f }, { "release", 150.0f } } },
        { "Suno: Vocal Stem", { { "mode", 1.0f }, { "sensitivity", 58.0f }, { "selectivity", 60.0f }, { "lowLimit", 800.0f }, { "highLimit", 10000.0f }, { "maxReduction", 8.0f }, { "attack", 4.0f }, { "release", 80.0f } } },
        { "Suno: Synth / Guitar Fizz", { { "mode", 2.0f }, { "sensitivity", 62.0f }, { "selectivity", 50.0f }, { "lowLimit", 2500.0f }, { "highLimit", 14000.0f }, { "maxReduction", 8.0f }, { "attack", 4.0f }, { "release", 80.0f } } },
        { "Suno: Boxy Low Mids", { { "mode", 0.0f }, { "sensitivity", 55.0f }, { "selectivity", 55.0f }, { "lowLimit", 150.0f }, { "highLimit", 600.0f }, { "maxReduction", 6.0f }, { "attack", 15.0f }, { "release", 200.0f } } } };
    m.create = [] { return std::unique_ptr<ModuleBase> (new ResonanceSuppressor()); };
    return m;
}
} // namespace hem
