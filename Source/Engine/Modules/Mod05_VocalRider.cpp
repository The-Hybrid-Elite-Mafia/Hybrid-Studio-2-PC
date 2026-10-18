#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
/**
    Vocal rider: automatic gain riding towards a target level (no compression artefacts: it is a
    slow, smooth gain change, like a mixer moving the fader).
      Level = RMS of (L+R)/2 over 50 ms (FAST) or 300 ms (SLOW).
      While the level is above SENSITIVITY (the noise floor), the wanted gain is
      TARGET - level, limited to +MAX BOOST / -MAX CUT. Below it the gain holds (breaths and
      silence are not pulled up). The gain glides there with 100 ms (FAST) / 500 ms (SLOW).
      The GAIN RIDER fader adds a manual offset (+/-12 dB) on top, then OUTPUT GAIN.
    State: 0 = level dB, 1 = ride gain dB (auto + fader), 2 = activity (meter level), 3 = ride dB.
*/
class VocalRider final : public ModuleBase
{
protected:
    void bind (const Getter& get) override
    {
        pSens = get ("sensitivity"); pTarget = get ("target"); pBoost = get ("maxBoost"); pCut = get ("maxCut");
        pOut = get ("outputGain"); pSpeed = get ("speed"); pFader = get ("rider");
    }

    void prepare (double, int) override {}

    void reset() noexcept override
    {
        ms = 0.0;
        rideDb = 0.0f;
        gainSm = -1.0f;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const bool fast = pSpeed->load() > 0.5f;
        const double detC = std::exp (-1.0 / ((fast ? 0.05 : 0.3) * sampleRate));
        const float rideC = dsp::msToCoeff (sampleRate, fast ? 100.0f : 500.0f);
        const float gate = pSens->load(), target = pTarget->load();
        const float maxBoost = pBoost->load(), maxCut = pCut->load();
        const float fader = pFader->load(), outDb = pOut->load();
        const float smC = dsp::msToCoeff (sampleRate, 5.0f);

        float levelDb = -120.0f;
        for (int i = 0; i < n; ++i)
        {
            const double m = 0.5 * ((double) L[i] + (double) R[i]);
            ms = detC * ms + (1.0 - detC) * m * m;
            levelDb = ms > 1.0e-12 ? (float) (10.0 * std::log10 (ms)) : -120.0f;
            if (levelDb > gate)
            {
                const float want = juce::jlimit (-maxCut, maxBoost, target - levelDb);
                rideDb = want + (rideDb - want) * rideC;
            }
            const float g = dsp::dbToGain (rideDb + fader + outDb);
            if (gainSm < 0.0f) gainSm = g;
            gainSm = g + (gainSm - g) * smC;
            L[i] *= gainSm;
            R[i] *= gainSm;
        }
        const float span = juce::jmax (1.0f, juce::jmax (maxBoost, maxCut));
        const float activity = juce::jlimit (0.0f, 1.0f, std::abs (rideDb) / span);
        telemetry.state[0].store (levelDb);
        telemetry.state[1].store (rideDb + fader);
        telemetry.state[2].store (dsp::dbToGain (-48.0f + 51.0f * activity) * (activity > 0.001f ? 1.0f : 0.0f));
        telemetry.state[3].store (rideDb);
    }

private:
    std::atomic<float>* pSens = nullptr; std::atomic<float>* pTarget = nullptr; std::atomic<float>* pBoost = nullptr;
    std::atomic<float>* pCut = nullptr;  std::atomic<float>* pOut = nullptr;    std::atomic<float>* pSpeed = nullptr;
    std::atomic<float>* pFader = nullptr;
    double ms = 0.0;
    float rideDb = 0.0f, gainSm = -1.0f;
};
}

ModuleInfo makeVocalRider()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 5; m.key = "m05"; m.name = "Vocal Rider";
    m.plate = "05-Vocal-Rider-Original-Faceplate.png";
    m.params = {
        f ("sensitivity", "Sensitivity", -70.0f, -20.0f, -50.0f, U::db),
        f ("target", "Target", -40.0f, -6.0f, -18.0f, U::db),
        f ("maxBoost", "Max Boost", 0.0f, 12.0f, 6.0f, U::db),
        f ("maxCut", "Max Cut", 0.0f, 12.0f, 6.0f, U::db),
        f ("outputGain", "Output Gain", -12.0f, 12.0f, 0.0f, U::db),
        f ("rider", "Gain Rider (manual)", -12.0f, 12.0f, 0.0f, U::db),
        c ("speed", "Speed", { "Slow", "Fast" }, 0),
        b_ ("bypass", "Bypass", false) };
    const auto amber = juce::Colour (0xffff8a1e);
    m.controls = {
        ctl::knob ("sensitivity", 162, 604, 74, { 93, 696, 140, 45 }),
        ctl::knob ("target",      387, 603, 74, { 317, 696, 140, 45 }),
        ctl::knob ("maxBoost",    608, 603, 74, { 535, 696, 141, 45 }),
        ctl::knob ("maxCut",     1070, 603, 74, { 998, 696, 141, 45 }),
        ctl::knob ("outputGain", 1288, 603, 74, { 1217, 696, 140, 45 }),
        ctl::fader ("rider", { 790, 506, 92, 282 }, { 757, 795, 157, 41 }),
        ctl::radio ("speed", 0, { 1436, 529, 148, 45 }, amber),
        ctl::radio ("speed", 1, { 1436, 600, 148, 42 }, amber),
        ctl::toggle ("bypass", { 1423, 687, 174, 40 }, juce::Colour (0xffff3b3b)),
        ctl::display (C::Display::riderTrace, { 360, 236, 866, 174 }, 0, 12.0f),
        ctl::meterState (2, { 1285, 272, 35, 136 }),
        ctl::meter (C::MeterSource::inL,  { 139, 208, 31, 202 }),
        ctl::meter (C::MeterSource::inR,  { 196, 208, 31, 202 }),
        ctl::meter (C::MeterSource::outL, { 1444, 208, 31, 202 }),
        ctl::meter (C::MeterSource::outR, { 1502, 208, 31, 202 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new VocalRider()); };
    return m;
}
} // namespace hem
