#include "ModuleBase.h"
#include "ModuleMakers.h"

namespace hem
{
namespace
{
/**
    Differential-envelope transient shaper (stereo-linked, zero latency).
      eF : fast follower      (0.1 ms attack, 30 ms release)
      eA : slow-attack follower (Attack Time attack, 30 ms release)
      eR : slow-release follower (0.1 ms attack, Recovery release)
    transient excess = dB(eF) - dB(eA)  (> 0 only at onsets)
    sustain excess   = dB(eR) - dB(eF)  (> 0 only in decays)
    gain dB = attack% * transient + sustain% * sustain   (clamped +/-24 dB, 1 ms smoothing)
*/
class TransientArchitect final : public ModuleBase
{
protected:
    void bind (const Getter& get) override
    {
        pAttack = get ("attack"); pSustain = get ("sustain"); pAttTime = get ("attackTime");
        pRecovery = get ("recovery"); pMix = get ("mix"); pOut = get ("output");
    }

    void prepare (double, int) override {}

    void reset() noexcept override { eF = eA = eR = 0.0f; gSmooth = 0.0f; }

    void process (float* L, float* R, int n) noexcept override
    {
        const double fs = sampleRate;
        const float fastAtt = dsp::msToCoeff (fs, 0.1f), fastRel = dsp::msToCoeff (fs, 30.0f);
        const float slowAtt = dsp::msToCoeff (fs, pAttTime->load());
        const float susRel  = dsp::msToCoeff (fs, pRecovery->load());
        const float smooth  = dsp::msToCoeff (fs, 1.0f);
        const float att = pAttack->load() * 0.01f, sus = pSustain->load() * 0.01f;
        const float mix = pMix->load() * 0.01f, outGain = dsp::dbToGain (pOut->load());

        float maxAtt = 0.0f, maxSus = 0.0f;
        auto follow = [] (float env, float x, float a, float r) { return x > env ? x + a * (env - x) : x + r * (env - x); };

        for (int i = 0; i < n; ++i)
        {
            const float x = juce::jmax (std::abs (L[i]), std::abs (R[i]));
            eF = follow (eF, x, fastAtt, fastRel);
            eA = follow (eA, x, slowAtt, fastRel);
            eR = follow (eR, x, fastAtt, susRel);

            const float dF = dsp::gainToDb (eF + 1.0e-7f), dA = dsp::gainToDb (eA + 1.0e-7f), dR = dsp::gainToDb (eR + 1.0e-7f);
            const float aPart = att * juce::jlimit (0.0f, 24.0f, dF - dA);
            const float sPart = sus * juce::jlimit (0.0f, 24.0f, dR - dF);
            const float g = juce::jlimit (-24.0f, 24.0f, aPart + sPart);
            gSmooth = g + smooth * (gSmooth - g);

            if (std::abs (aPart) > std::abs (maxAtt)) maxAtt = aPart;
            if (std::abs (sPart) > std::abs (maxSus)) maxSus = sPart;

            const float lin = dsp::dbToGain (gSmooth);
            L[i] = (L[i] * (1.0f - mix) + L[i] * lin * mix) * outGain;
            R[i] = (R[i] * (1.0f - mix) + R[i] * lin * mix) * outGain;
        }

        telemetry.state[0].store (maxAtt);
        telemetry.state[1].store (maxSus);
    }

private:
    std::atomic<float>* pAttack = nullptr; std::atomic<float>* pSustain = nullptr; std::atomic<float>* pAttTime = nullptr;
    std::atomic<float>* pRecovery = nullptr; std::atomic<float>* pMix = nullptr; std::atomic<float>* pOut = nullptr;
    float eF = 0.0f, eA = 0.0f, eR = 0.0f, gSmooth = 0.0f;
};
}

ModuleInfo makeTransientArchitect()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 1; m.key = "m01"; m.name = "Transient Architect";
    m.plate = "01-Transient-Architect-Original-Faceplate.png";
    m.params = {
        f ("attack", "Attack Amount", -100.0f, 100.0f, 0.0f, U::percent),
        f ("sustain", "Sustain Amount", -100.0f, 100.0f, 0.0f, U::percent),
        f ("attackTime", "Attack Time", 1.0f, 50.0f, 10.0f, U::ms, 10.0f),
        f ("recovery", "Recovery", 20.0f, 1000.0f, 150.0f, U::ms, 150.0f),
        f ("mix", "Mix", 0.0f, 100.0f, 100.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        b_ ("bypass", "Bypass", false) };
    m.controls = {
        ctl::knob ("attack",     341, 692, 88, { 275, 774, 120, 39 }),
        ctl::knob ("sustain",    570, 688, 88, { 508, 774, 119, 39 }),
        ctl::knob ("attackTime", 800, 688, 88, { 739, 774, 120, 39 }),
        ctl::knob ("recovery",  1039, 690, 88, { 975, 774, 119, 39 }),
        ctl::knob ("mix",       1275, 690, 88, { 1216, 774, 119, 39 }),
        ctl::knob ("output",    1515, 690, 88, { 1456, 774, 119, 39 }),
        ctl::display (C::Display::waveCompare, { 306, 228, 1050, 276 }),
        ctl::meter (C::MeterSource::inL,  { 102, 220, 26, 213 }),
        ctl::meter (C::MeterSource::inR,  { 172, 220, 26, 213 }),
        ctl::meter (C::MeterSource::outL, { 1473, 220, 27, 213 }),
        ctl::meter (C::MeterSource::outR, { 1543, 219, 27, 214 }),
        ctl::readout (0, "db", { 78, 478, 145, 39 }),
        ctl::readout (1, "db", { 1450, 478, 144, 39 }),
        // drawn into the empty recessed panel top-left: the plate has no bypass socket (A/B compare)
        ctl::panelToggle ("bypass", "BYPASS", { 124, 64, 146, 46 }, juce::Colour (0xffff3b3b)) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new TransientArchitect()); };
    return m;
}
} // namespace hem
