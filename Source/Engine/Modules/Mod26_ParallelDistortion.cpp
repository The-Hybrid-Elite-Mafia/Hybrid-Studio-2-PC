#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"
#include "Oversampler.h"

namespace hem
{
namespace
{
/**
    Parallel distortion.
      wet = shape (drive * x) * makeup, computed at 1x / 2x / 4x (IIR oversampling, integer
            latency reported to the rack; the dry path is delayed by the same amount).
      Types: Soft Clip (tanh), Hard Clip, Tube (asymmetric, even harmonics), Fuzz (hard,
             high gain), Rectify (full-wave fold), Bit Crush (8-bit-style quantiser).
      makeup = 1 / sqrt(drive) keeps the wet roughly level as Drive rises.
      out = (dry * (1 - blend) + wet * blend) * Output; SOLO WET = wet only.
*/
class ParallelDistortion final : public ModuleBase
{
public:
    int getMaxLatency() const noexcept override { return 64; }

protected:
    int latencySamples() const noexcept override
    {
        return pOs == nullptr ? 0 : juce::jmin (64, oversampler.latency (juce::jlimit (0, 2, (int) std::lround (pOs->load()))));
    }

    void bind (const Getter& get) override
    {
        pDrive = get ("drive"); pBlend = get ("blend"); pOut = get ("output"); pType = get ("type");
        pOs = get ("oversampling"); pSolo = get ("soloWet");
    }

    void prepare (double fs, int maxBlockSize) override
    {
        oversampler.prepare (maxBlockSize);
        dryBuf.setSize (2, maxBlockSize, false, true, false);
        for (auto& d : dryDelay) d.prepare (64);
        juce::ignoreUnused (fs);
        currentOs = -1;
    }

    void reset() noexcept override
    {
        oversampler.reset();
        for (auto& d : dryDelay) d.reset();
        for (auto& h : dcX) h = 0.0f;
        for (auto& h : dcY) h = 0.0f;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const int osIndex = juce::jlimit (0, 2, (int) std::lround (pOs->load()));
        if (osIndex != currentOs)
        {
            oversampler.reset();
            currentOs = osIndex;
        }
        const int lat = oversampler.latency (osIndex);
        const int type = juce::jlimit (0, 5, (int) std::lround (pType->load()));
        const float drive = dsp::dbToGain (pDrive->load() * 0.4f);       // 0..40 dB
        const float makeup = 1.0f / std::sqrt (drive);
        const bool solo = pSolo->load() > 0.5f;
        const float blend = solo ? 1.0f : pBlend->load() * 0.01f;
        const float outGain = dsp::dbToGain (pOut->load());

        // dry copy, delayed by the oversampling latency so dry and wet stay phase-aligned
        float* dl = dryBuf.getWritePointer (0);
        float* dr = dryBuf.getWritePointer (1);
        for (int i = 0; i < n; ++i)
        {
            dryDelay[0].push (L[i]); dryDelay[1].push (R[i]);
            dl[i] = dryDelay[0].tap (lat); dr[i] = dryDelay[1].tap (lat);
        }

        oversampler.process (osIndex, L, R, n, sampleRate, [&] (float* l, float* r, int m, double)
        {
            for (int i = 0; i < m; ++i)
            {
                l[i] = shape (type, l[i] * drive) * makeup;
                r[i] = shape (type, r[i] * drive) * makeup;
            }
        });

        for (int i = 0; i < n; ++i)
        {
            // remove the DC that Tube / Rectify create (10 Hz one-pole high-pass)
            const float R1 = 1.0f - (float) (juce::MathConstants<double>::twoPi * 10.0 / sampleRate);
            float* io[2] = { L, R };
            for (int c = 0; c < 2; ++c)
            {
                const float x = io[c][i];
                const float y = x - dcX[(size_t) c] + R1 * dcY[(size_t) c];
                dcX[(size_t) c] = x; dcY[(size_t) c] = y;
                io[c][i] = y;
            }
            L[i] = (dl[i] * (1.0f - blend) + L[i] * blend) * outGain;
            R[i] = (dr[i] * (1.0f - blend) + R[i] * blend) * outGain;
        }

    }

private:
    static float shape (int type, float x) noexcept
    {
        switch (type)
        {
            case 0: return std::tanh (x);                                                     // soft clip
            case 1: return juce::jlimit (-1.0f, 1.0f, x);                                      // hard clip
            case 2: { const float y = x >= 0.0f ? std::tanh (x) : std::tanh (0.6f * x) / 0.6f * 0.8f;   // tube: softer, lower negative half
                      return y - 0.08f * y * y; }
            case 3: return juce::jlimit (-0.7f, 0.7f, std::tanh (3.0f * x)) / 0.7f;            // fuzz
            case 4: return std::tanh (std::abs (x));                                            // rectify (octave-up; DC removed afterwards)
            case 5: { const float q = 32.0f; return std::round (juce::jlimit (-1.0f, 1.0f, x) * q) / q; }   // bit crush
            default: break;
        }
        return x;
    }

    std::atomic<float>* pDrive = nullptr; std::atomic<float>* pBlend = nullptr; std::atomic<float>* pOut = nullptr;
    std::atomic<float>* pType = nullptr; std::atomic<float>* pOs = nullptr; std::atomic<float>* pSolo = nullptr;
    dsp::Oversampler oversampler;
    juce::AudioBuffer<float> dryBuf;
    std::array<dsp::DelayLine, 2> dryDelay;
    std::array<float, 2> dcX {}, dcY {};
    int currentOs = -1;
};
}

ModuleInfo makeParallelDistortion()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 26; m.key = "m26"; m.name = "Parallel Distortion";
    m.plate = "26-Parallel-Distortion-Original-Faceplate.png";
    m.params = {
        f ("drive", "Drive", 0.0f, 100.0f, 40.0f, U::percent),
        f ("blend", "Blend", 0.0f, 100.0f, 35.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        c ("type", "Distortion Type", { "Soft Clip", "Hard Clip", "Tube", "Fuzz", "Rectify", "Bit Crush" }, 0),
        c ("oversampling", "Oversampling", { "1x  (no oversampling)", "2x", "4x" }, 1),
        b_ ("soloWet", "Solo Wet", false),
        b_ ("bypass", "Bypass", false) };
    m.controls = {
        ctl::knob ("drive", 474, 708, 106, { 381, 816, 186, 49 }),
        ctl::knob ("blend", 784, 711, 106, { 694, 816, 183, 49 }),
        ctl::knob ("output", 1091, 708, 106, { 1003, 816, 183, 49 }),
        ctl::combo ("type", { 1289, 612, 310, 55 }),
        ctl::combo ("oversampling", { 1284, 738, 316, 50 }),
        ctl::toggle ("soloWet", { 1258, 812, 175, 53 }, juce::Colour (0xfff5c44a)),
        ctl::toggle ("bypass", { 1442, 812, 170, 53 }, juce::Colour (0xffff3b3b)),
        ctl::display (C::Display::scopeCompare, { 302, 260, 1086, 238 }),
        ctl::meter (C::MeterSource::inL,  { 100, 227, 22, 276 }),
        ctl::meter (C::MeterSource::inR,  { 149, 227, 22, 276 }),
        ctl::meter (C::MeterSource::outL, { 1502, 227, 23, 276 }),
        ctl::meter (C::MeterSource::outR, { 1550, 227, 22, 276 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new ParallelDistortion()); };
    return m;
}
} // namespace hem
