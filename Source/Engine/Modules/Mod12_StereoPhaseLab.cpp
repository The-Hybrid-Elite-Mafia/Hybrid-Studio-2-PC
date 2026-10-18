#include "ModuleBase.h"
#include "ModuleMakers.h"

namespace hem
{
namespace
{
/**
    Order: Swap L/R -> Invert L / Invert R -> M/S -> Width (S * width) -> Mono Bass
           (side keeps only its LR4 high band above Mono Bass freq) -> Mono (S = 0)
           -> L/R -> Balance -> Output.
    Balance: linear attenuation of the opposite side (centre = unity).
    Width/balance/output are smoothed (20 ms). Zero latency.
*/
class StereoPhaseLab final : public ModuleBase
{
protected:
    void bind (const Getter& get) override
    {
        pWidth = get ("width"); pMonoFreq = get ("monoBassFreq"); pBal = get ("balance"); pOut = get ("output");
        pMonoBassOn = get ("monoBassOn"); pMono = get ("mono"); pInvL = get ("invertL"); pInvR = get ("invertR"); pSwap = get ("swap");
    }

    void prepare (double fs, int) override
    {
        for (auto* s : { &width, &balL, &balR, &out })
            s->reset (fs, 0.02);
        builtFreq = -1.0f;
    }

    void reset() noexcept override
    {
        sideSplit.reset();
        width.setCurrentAndTargetValue (pWidth->load() * 0.01f);
        updateBalanceTargets (true);
        out.setCurrentAndTargetValue (dsp::dbToGain (pOut->load()));
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const float mf = pMonoFreq->load();
        if (std::abs (mf - builtFreq) > 1.0e-3f) { builtFreq = mf; sideSplit.setup (sampleRate, mf); }

        width.setTargetValue (pWidth->load() * 0.01f);
        updateBalanceTargets (false);
        out.setTargetValue (dsp::dbToGain (pOut->load()));

        const bool swap = pSwap->load() > 0.5f, invL = pInvL->load() > 0.5f, invR = pInvR->load() > 0.5f;
        const bool monoBass = pMonoBassOn->load() > 0.5f, mono = pMono->load() > 0.5f;

        for (int i = 0; i < n; ++i)
        {
            float l = swap ? R[i] : L[i];
            float r = swap ? L[i] : R[i];
            if (invL) l = -l;
            if (invR) r = -r;

            const float mid = 0.5f * (l + r);
            float side = 0.5f * (l - r) * width.getNextValue();
            if (monoBass)
            {
                float lo, hi;
                sideSplit.split (side, lo, hi);
                side = hi;
            }
            if (mono) side = 0.0f;

            const float g = out.getNextValue();
            L[i] = (mid + side) * balL.getNextValue() * g;
            R[i] = (mid - side) * balR.getNextValue() * g;
        }
    }

private:
    void updateBalanceTargets (bool snap) noexcept
    {
        const float b = juce::jlimit (-1.0f, 1.0f, pBal->load() * 0.01f);
        const float gl = b > 0.0f ? 1.0f - b : 1.0f;
        const float gr = b < 0.0f ? 1.0f + b : 1.0f;
        if (snap) { balL.setCurrentAndTargetValue (gl); balR.setCurrentAndTargetValue (gr); }
        else      { balL.setTargetValue (gl); balR.setTargetValue (gr); }
    }

    std::atomic<float>* pWidth = nullptr; std::atomic<float>* pMonoFreq = nullptr; std::atomic<float>* pBal = nullptr;
    std::atomic<float>* pOut = nullptr; std::atomic<float>* pMonoBassOn = nullptr; std::atomic<float>* pMono = nullptr;
    std::atomic<float>* pInvL = nullptr; std::atomic<float>* pInvR = nullptr; std::atomic<float>* pSwap = nullptr;
    juce::SmoothedValue<float> width, balL, balR, out;
    dsp::LR4 sideSplit;
    float builtFreq = -1.0f;
};
}

ModuleInfo makeStereoPhaseLab()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 12; m.key = "m12"; m.name = "Stereo Phase Lab";
    m.plate = "12-Stereo-Phase-Lab-Original-Faceplate.png";
    m.params = {
        f ("width", "Width", 0.0f, 200.0f, 100.0f, U::percent),
        f ("monoBassFreq", "Mono Bass", 20.0f, 500.0f, 120.0f, U::hz, 120.0f),
        f ("balance", "Balance", -100.0f, 100.0f, 0.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        b_ ("monoBassOn", "Mono Bass Enable", false),
        b_ ("mono", "Mono", false),
        b_ ("invertL", "Invert L", false),
        b_ ("invertR", "Invert R", false),
        b_ ("swap", "Swap L/R", false),
        b_ ("bypass", "Bypass", false) };
    m.controls = {
        ctl::knob ("width",        431, 604, 92, { 350, 695, 163, 39 }),
        ctl::knob ("monoBassFreq", 713, 606, 92, { 633, 695, 159, 39 }),
        ctl::knob ("balance",      993, 607, 92, { 909, 695, 163, 39 }),
        ctl::knob ("output",      1264, 604, 92, { 1187, 696, 161, 38 }),
        ctl::toggle ("monoBassOn", { 443, 805, 184, 68 }),
        ctl::toggle ("mono",       { 706, 805, 162, 68 }),
        ctl::toggle ("invertL",    { 938, 805, 164, 68 }, juce::Colour (0xffff8a1e)),
        ctl::toggle ("invertR",    { 1172, 805, 164, 68 }, juce::Colour (0xffff8a1e)),
        ctl::toggle ("swap",       { 1406, 805, 164, 68 }, juce::Colour (0xfff5c44a)),
        ctl::display (C::Display::goniometer,  { 336, 258, 444, 202 }),
        ctl::display (C::Display::correlation, { 864, 296, 480, 88 }),
        ctl::readout (0, "corr", { 1002, 400, 203, 45 }),
        ctl::meter (C::MeterSource::inL,  { 109, 274, 31, 378 }),
        ctl::meter (C::MeterSource::inR,  { 172, 266, 31, 386 }),
        ctl::meter (C::MeterSource::outL, { 1469, 274, 31, 378 }),
        ctl::meter (C::MeterSource::outR, { 1532, 274, 31, 378 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new StereoPhaseLab()); };
    return m;
}
} // namespace hem
