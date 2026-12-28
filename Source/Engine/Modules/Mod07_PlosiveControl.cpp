#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
/**
    Plosive control ("p" / "b" pops).
      The signal is split by a Linkwitz-Riley crossover at FOCUS (flat sum, 0 latency).
      Low-band and high-band envelopes (ATTACK, fixed 80 ms fall) are compared: a pop is low-frequency
      energy that rises far above the rest of the voice. The low band is limited to
      (high-band level + margin), margin = +12 dB at SENSITIVITY 0 .. -12 dB at 100, but never
      reduced by more than REDUCTION, and only when the low band is above -50 dBFS.
      RELEASE sets how fast the low band comes back after a pop. It must not slow the detector:
      held high-band energy from the word before would hide the pop.
      LISTEN REMOVED outputs only what was taken away (low band * (1 - gain)).
    State: 0 = reduction dB (history), 1 = detected (LED). Peak 0 = reduction dB (meter).
*/
class PlosiveControl final : public ModuleBase
{
protected:
    void bind (const Getter& get) override
    {
        pSens = get ("sensitivity"); pRed = get ("reduction"); pAtt = get ("attack"); pRel = get ("release");
        pFocus = get ("focus"); pOut = get ("output"); pListen = get ("listen");
    }

    void prepare (double, int) override { lastFocus = -1.0f; }

    void reset() noexcept override
    {
        for (auto& x : xover) x.reset();
        envLow = envHigh = 0.0f;
        grDb = 0.0f;
        lastFocus = -1.0f;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const float focus = pFocus->load();
        if (focus != lastFocus)
        {
            for (auto& x : xover) x.setup (sampleRate, focus);
            lastFocus = focus;
        }
        const float aC = dsp::msToCoeff (sampleRate, pAtt->load());
        const float rC = dsp::msToCoeff (sampleRate, pRel->load());
        const float eC = dsp::msToCoeff (sampleRate, 80.0f);   // detector fall time
        const float margin = 12.0f - 0.24f * pSens->load();
        const float maxRed = pRed->load();
        const float outGain = dsp::dbToGain (pOut->load());
        const bool listen = pListen->load() > 0.5f;
        float maxGr = 0.0f;

        for (int i = 0; i < n; ++i)
        {
            float lowL, highL, lowR, highR;
            xover[0].split (L[i], lowL, highL);
            xover[1].split (R[i], lowR, highR);
            const float lo = juce::jmax (std::abs (lowL), std::abs (lowR));
            const float hi = juce::jmax (std::abs (highL), std::abs (highR));
            envLow  = lo > envLow  ? aC * envLow  + (1.0f - aC) * lo : eC * envLow  + (1.0f - eC) * lo;
            envHigh = hi > envHigh ? aC * envHigh + (1.0f - aC) * hi : eC * envHigh + (1.0f - eC) * hi;

            const float lowDb = dsp::gainToDb (envLow), highDb = dsp::gainToDb (envHigh);
            const float target = lowDb > -50.0f ? juce::jlimit (0.0f, maxRed, lowDb - (highDb + margin)) : 0.0f;
            grDb = target > grDb ? aC * grDb + (1.0f - aC) * target : rC * grDb + (1.0f - rC) * target;
            maxGr = juce::jmax (maxGr, grDb);

            const float g = dsp::dbToGain (-grDb);
            if (listen)
            {
                L[i] = lowL * (1.0f - g) * outGain;
                R[i] = lowR * (1.0f - g) * outGain;
            }
            else
            {
                L[i] = (lowL * g + highL) * outGain;
                R[i] = (lowR * g + highR) * outGain;
            }
        }
        telemetry.state[0].store (maxGr);
        telemetry.state[1].store (maxGr > 1.0f ? 1.0f : 0.0f);
        telemetry.peak[0].publishMax (maxGr);
    }

private:
    SmoothParam* pSens = nullptr; SmoothParam* pRed = nullptr; SmoothParam* pAtt = nullptr;
    SmoothParam* pRel = nullptr;  SmoothParam* pFocus = nullptr; SmoothParam* pOut = nullptr;
    SmoothParam* pListen = nullptr;
    std::array<dsp::LR4, 2> xover;
    float envLow = 0.0f, envHigh = 0.0f, grDb = 0.0f, lastFocus = -1.0f;
};
}

ModuleInfo makePlosiveControl()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 7; m.key = "m07"; m.name = "Plosive Control";
    m.plate = "07-Plosive-Control-Original-Faceplate.png";
    m.params = {
        f ("sensitivity", "Sensitivity", 0.0f, 100.0f, 50.0f, U::percent),
        f ("reduction", "Reduction", 0.0f, 24.0f, 12.0f, U::db),
        f ("attack", "Attack", 0.1f, 20.0f, 1.0f, U::ms, 2.0f),
        f ("release", "Release", 10.0f, 500.0f, 80.0f, U::ms, 80.0f),
        f ("focus", "Focus", 60.0f, 400.0f, 150.0f, U::hz, 150.0f),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        b_ ("listen", "Listen Removed", false),
        b_ ("bypass", "Bypass", false) };
    const char* order[] = { "sensitivity", "reduction", "attack", "release", "focus", "output" };
    const int kx[] = { 184, 444, 706, 964, 1229, 1496 };
    const int ky[] = { 626, 628, 626, 626, 626, 627 };
    const int bx[] = { 99, 365, 627, 887, 1150, 1415 };
    for (int k = 0; k < 6; ++k)
        m.controls.push_back (ctl::knob (order[k], kx[k], ky[k], 86, { bx[k], 711, 160, 39 }));
    for (auto&& c : std::initializer_list<ControlSpec> {
             ctl::toggle ("listen", { 590, 822, 231, 58 }, juce::Colour (0xfff5c44a)),
             ctl::toggle ("bypass", { 855, 822, 231, 58 }, juce::Colour (0xffff3b3b)),
             ctl::display (C::Display::grHistory, { 292, 212, 975, 224 }, 1),
             ctl::meter (C::MeterSource::inL,  { 93, 221, 26, 219 }),
             ctl::meter (C::MeterSource::inR,  { 139, 221, 27, 219 }),
             ctl::meter (C::MeterSource::outL, { 1508, 220, 27, 220 }),
             ctl::meter (C::MeterSource::outR, { 1554, 220, 27, 220 }),
             ctl::meter (C::MeterSource::peakCell, { 1366, 212, 26, 146 }, 0, true),
             ctl::led (1, 1380, 437, 20) })
        m.controls.push_back (c);
    m.create = [] { return std::unique_ptr<ModuleBase> (new PlosiveControl()); };
    return m;
}
} // namespace hem
