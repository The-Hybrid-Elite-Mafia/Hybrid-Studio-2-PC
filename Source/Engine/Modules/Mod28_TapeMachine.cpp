#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"
#include "Oversampler.h"

namespace hem
{
namespace
{
/**
    Analog tape colour.
      DRIVE    : 0..18 dB into an asymmetric tape curve (tanh with a small bias = mostly odd plus
                 some even harmonics), level-compensated so small signals stay at unity.
                 Runs at 1x / 2x / 4x (IIR oversampling, integer latency reported).
      HEAD BUMP: playback-head low-end bump: +0..6 dB bell at 80 Hz with a -0..2 dB dip at 160 Hz.
      HF LOSS  : 12 dB/oct roll-off from 20 kHz (0 %) down to 5 kHz (100 %).
      out = (dry * (1 - mix) + tape * mix) * Output; dry delayed by the oversampling latency.
*/
class TapeMachine final : public ModuleBase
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
        pDrive = get ("drive"); pBump = get ("headBump"); pHf = get ("hfLoss"); pMix = get ("mix");
        pOut = get ("output"); pOs = get ("oversampling");
    }

    void prepare (double, int maxBlockSize) override
    {
        oversampler.prepare (maxBlockSize);
        dryBuf.setSize (2, maxBlockSize, false, true, false);
        for (auto& d : dryDelay) d.prepare (64);
        currentOs = -1;
        lastBump = lastHf = -1.0f;
    }

    void reset() noexcept override
    {
        oversampler.reset();
        for (auto& d : dryDelay) d.reset();
        for (auto& f : bump) f.reset();
        for (auto& f : dip) f.reset();
        for (auto& f : hf) f.reset();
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

        const float bumpAmt = pBump->load() * 0.01f, hfAmt = pHf->load() * 0.01f;
        if (bumpAmt != lastBump)
        {
            for (auto& f : bump) f.setup (sampleRate, 80.0, 1.2, dsp::Svf::Type::peak, 6.0 * bumpAmt);
            for (auto& f : dip)  f.setup (sampleRate, 160.0, 1.4, dsp::Svf::Type::peak, -2.0 * bumpAmt);
            lastBump = bumpAmt;
        }
        if (hfAmt != lastHf)
        {
            const double fc = 20000.0 * std::pow (0.25, (double) hfAmt);
            for (auto& f : hf) f.setup (sampleRate, juce::jmin (fc, sampleRate * 0.45), 0.6, dsp::Svf::Type::lowpass);
            lastHf = hfAmt;
        }

        const float drive = dsp::dbToGain (pDrive->load() * 0.18f);
        const float mix = pMix->load() * 0.01f, outGain = dsp::dbToGain (pOut->load());
        constexpr float bias = 0.12f;
        const float biasOut = std::tanh (bias);

        float* dl = dryBuf.getWritePointer (0);
        float* dr = dryBuf.getWritePointer (1);
        for (int i = 0; i < n; ++i)
        {
            dryDelay[0].push (L[i]); dryDelay[1].push (R[i]);
            dl[i] = dryDelay[0].tap (lat); dr[i] = dryDelay[1].tap (lat);
        }

        oversampler.process (osIndex, L, R, n, sampleRate, [&] (float* l, float* r, int m, double)
        {
            // slope of tanh at the bias point, so the curve has unity small-signal gain
            const float norm = 1.0f / (drive * (1.0f - biasOut * biasOut));
            for (int i = 0; i < m; ++i)
            {
                l[i] = (std::tanh (drive * l[i] + bias) - biasOut) * norm;
                r[i] = (std::tanh (drive * r[i] + bias) - biasOut) * norm;
            }
        });

        for (int i = 0; i < n; ++i)
        {
            float tl = hf[0].process (dip[0].process (bump[0].process (L[i])));
            float tr = hf[1].process (dip[1].process (bump[1].process (R[i])));
            L[i] = (dl[i] * (1.0f - mix) + tl * mix) * outGain;
            R[i] = (dr[i] * (1.0f - mix) + tr * mix) * outGain;
        }
    }

private:
    std::atomic<float>* pDrive = nullptr; std::atomic<float>* pBump = nullptr; std::atomic<float>* pHf = nullptr;
    std::atomic<float>* pMix = nullptr; std::atomic<float>* pOut = nullptr; std::atomic<float>* pOs = nullptr;
    dsp::Oversampler oversampler;
    juce::AudioBuffer<float> dryBuf;
    std::array<dsp::DelayLine, 2> dryDelay;
    std::array<dsp::Svf, 2> bump, dip, hf;
    int currentOs = -1;
    float lastBump = -1.0f, lastHf = -1.0f;
};
}

ModuleInfo makeTapeMachine()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 28; m.key = "m28"; m.name = "Tape Machine";
    m.plate = "28-Tape-Machine-Original-Faceplate.png";
    m.params = {
        f ("drive", "Drive", 0.0f, 100.0f, 30.0f, U::percent),
        f ("headBump", "Head Bump", 0.0f, 100.0f, 50.0f, U::percent),
        f ("hfLoss", "HF Loss", 0.0f, 100.0f, 25.0f, U::percent),
        f ("mix", "Mix", 0.0f, 100.0f, 100.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        c ("oversampling", "Oversampling", { "Oversampling  1x", "Oversampling  2x", "Oversampling  4x" }, 1),
        b_ ("bypass", "Bypass", false) };
    m.controls = {
        ctl::knob ("drive",    436, 692, 92, { 350, 787, 155, 40 }),
        ctl::knob ("headBump", 700, 690, 92, { 613, 788, 156, 39 }),
        ctl::knob ("hfLoss",   952, 687, 92, { 873, 787, 157, 41 }),
        ctl::knob ("mix",     1215, 693, 92, { 1135, 787, 156, 40 }),
        ctl::knob ("output",  1485, 686, 92, { 1408, 787, 153, 40 }),
        ctl::combo ("oversampling", { 626, 862, 422, 40 }),
        // the plate has no bypass socket: titanium button drawn in the empty bay left of OVERSAMPLING
        ctl::panelToggle ("bypass", "BYPASS", { 378, 862, 150, 40 }, juce::Colour (0xffff3b3b)),
        ctl::display (C::Display::waveCompare, { 344, 268, 1032, 220 }),
        ctl::meter (C::MeterSource::inL,  { 106, 223, 21, 274 }),
        ctl::meter (C::MeterSource::inR,  { 153, 223, 21, 274 }),
        ctl::meter (C::MeterSource::outL, { 1499, 224, 21, 273 }),
        ctl::meter (C::MeterSource::outR, { 1546, 225, 21, 273 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new TapeMachine()); };
    return m;
}
} // namespace hem
