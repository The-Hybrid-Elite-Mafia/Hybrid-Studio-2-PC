#include "ModuleBase.h"
#include "ModuleMakers.h"

namespace hem
{
namespace
{
/**
    Gate / downward expander with hysteresis, hold and lookahead.
      Detector  : stereo-linked peak follower (0.05 ms attack, 15 ms release) in dB.
      Gate      : opens above Threshold, closes below Threshold - Hysteresis after Hold.
                  Closed gain = Range (dB).
      Expander  : below Threshold, gain = max(Range, (level - threshold) * (Ratio - 1)).
      Smoothing : Attack (opening) / Release (closing), one-pole in dB.
      Lookahead : the audio path is delayed by Lookahead ms (detector is not), so the gate
                  opens before the transient. Reported as module latency.
      Sidechain : the detector listens to a KEY signal = input through a 12 dB/oct high-pass
                  (SC HPF) and 12 dB/oct low-pass (SC LPF). At 20 Hz / 20 kHz the respective
                  filter is switched out entirely. Typical use: HPF up to ~150 Hz so kick/rumble
                  bleed doesn't open a hi-hat or vocal gate.
      Key Listen: outputs the filtered KEY signal (delayed by the lookahead so it stays aligned),
                  so you hear exactly what the detector hears while dialling the filters.
*/
class SmartGate final : public ModuleBase
{
public:
    static constexpr double kMaxLookaheadMs = 10.0;
    int getMaxLatency() const noexcept override { return (int) std::ceil (kMaxLookaheadMs * 0.001 * sampleRate) + 1; }

protected:
    int latencySamples() const noexcept override
    {
        return (int) std::lround (juce::jlimit (0.0, kMaxLookaheadMs, (double) pLook->target()) * 0.001 * sampleRate);
    }

    void bind (const Getter& get) override
    {
        pMode = get ("mode"); pThr = get ("threshold"); pRatio = get ("ratio"); pAtt = get ("attack");
        pHold = get ("hold"); pRel = get ("release"); pHyst = get ("hysteresis"); pLook = get ("lookahead");
        pRange = get ("range"); pOut = get ("output"); pKey = get ("keyListen");
        pScHpf = get ("scHpf"); pScLpf = get ("scLpf");
    }

    void prepare (double, int) override
    {
        delayL.prepare (getMaxLatency());
        delayR.prepare (getMaxLatency());
        keyDelayL.prepare (getMaxLatency());
        keyDelayR.prepare (getMaxLatency());
        lookGlide.setup (sampleRate, 12.0f);
        builtHpf = builtLpf = -1.0f;
    }

    void reset() noexcept override
    {
        delayL.reset(); delayR.reset(); keyDelayL.reset(); keyDelayR.reset();
        for (auto& f : scHp) f.reset();
        for (auto& f : scLp) f.reset();
        env = 0.0f; gainDb = pRange != nullptr ? pRange->load() : -60.0f;
        open = false; holdCount = 0;
        if (pLook != nullptr) lookGlide.snap (latencySamples());
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const double fs = sampleRate;
        const bool expander = pMode->load() > 0.5f;
        const float thr = pThr->load(), hyst = pHyst->load(), range = pRange->load();
        const float ratio = juce::jmax (1.0f, pRatio->load());
        const float attC = dsp::msToCoeff (fs, juce::jmax (0.01f, pAtt->load()));
        const float relC = dsp::msToCoeff (fs, pRel->load());
        const int holdSamples = (int) std::lround (pHold->load() * 0.001 * fs);
        lookGlide.setTarget (latencySamples());
        const float outGain = dsp::dbToGain (pOut->load());
        const bool key = pKey->load() > 0.5f;
        const float detA = dsp::msToCoeff (fs, 0.05f), detR = dsp::msToCoeff (fs, 15.0f);

        const float hpf = pScHpf->load(), lpf = pScLpf->load();
        const bool useHpf = hpf > 20.5f, useLpf = lpf < 19990.0f;
        if (std::abs (hpf - builtHpf) > 1.0e-3f)
        {
            builtHpf = hpf;
            for (auto& f : scHp) f.setup (fs, hpf, 0.70710678, dsp::Svf::Type::highpass);
        }
        if (std::abs (lpf - builtLpf) > 1.0e-3f)
        {
            builtLpf = lpf;
            for (auto& f : scLp) f.setup (fs, lpf, 0.70710678, dsp::Svf::Type::lowpass);
        }

        float maxRed = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            float kl = L[i], kr = R[i];
            if (useHpf) { kl = scHp[0].process (kl); kr = scHp[1].process (kr); }
            if (useLpf) { kl = scLp[0].process (kl); kr = scLp[1].process (kr); }
            keyDelayL.push (kl);
            keyDelayR.push (kr);

            const float x = juce::jmax (std::abs (kl), std::abs (kr));
            env = x > env ? x + detA * (env - x) : x + detR * (env - x);
            const float lvl = dsp::gainToDb (env + 1.0e-9f);

            if (lvl > thr)                  { open = true; holdCount = holdSamples; }
            else if (lvl < thr - hyst)      { if (holdCount > 0) --holdCount; else open = false; }

            float target;
            if (! expander)
                target = open ? 0.0f : range;
            else
                target = (lvl >= thr || holdCount > 0) ? 0.0f : juce::jmax (range, (lvl - thr) * (ratio - 1.0f));

            gainDb = target + (target > gainDb ? attC : relC) * (gainDb - target);
            maxRed = juce::jmax (maxRed, -gainDb);

            delayL.push (L[i]);
            delayR.push (R[i]);
            lookGlide.advance();
            const float dl = lookGlide.readOnly (delayL), dr = lookGlide.readOnly (delayR);
            const float g = dsp::dbToGain (gainDb);
            L[i] = (key ? lookGlide.readOnly (keyDelayL) : dl * g) * outGain;
            R[i] = (key ? lookGlide.readOnly (keyDelayR) : dr * g) * outGain;
        }

        telemetry.peak[0].publishMax (maxRed);
        telemetry.state[0].store (gainDb);
        telemetry.state[1].store (open || gainDb > range * 0.5f ? 1.0f : 0.0f);
    }

private:
    dsp::GlideDelay lookGlide;
    SmoothParam* pMode = nullptr; SmoothParam* pThr = nullptr; SmoothParam* pRatio = nullptr;
    SmoothParam* pAtt = nullptr; SmoothParam* pHold = nullptr; SmoothParam* pRel = nullptr;
    SmoothParam* pHyst = nullptr; SmoothParam* pLook = nullptr; SmoothParam* pRange = nullptr;
    SmoothParam* pOut = nullptr; SmoothParam* pKey = nullptr;
    SmoothParam* pScHpf = nullptr; SmoothParam* pScLpf = nullptr;
    dsp::DelayLine delayL, delayR, keyDelayL, keyDelayR;
    std::array<dsp::Svf, 2> scHp, scLp;
    float builtHpf = -1.0f, builtLpf = -1.0f;
    float env = 0.0f, gainDb = -60.0f;
    bool open = false;
    int holdCount = 0;
};
}

ModuleInfo makeSmartGate()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 8; m.key = "m08"; m.name = "Smart Gate / Expander";
    m.plate = "08-Smart-Gate-Expander-Original-Faceplate.png";
    m.params = {
        c ("mode", "Mode", { "Gate", "Expander" }, 0),
        f ("threshold", "Threshold", -80.0f, 0.0f, -40.0f, U::db),
        f ("ratio", "Ratio", 1.0f, 20.0f, 4.0f, U::ratio, 4.0f),
        f ("attack", "Attack", 0.01f, 50.0f, 0.5f, U::ms, 2.0f),
        f ("hold", "Hold", 0.0f, 500.0f, 30.0f, U::ms, 50.0f),
        f ("release", "Release", 5.0f, 2000.0f, 150.0f, U::ms, 150.0f),
        f ("hysteresis", "Hysteresis", 0.0f, 12.0f, 3.0f, U::db),
        f ("lookahead", "Lookahead", 0.0f, 10.0f, 0.0f, U::ms),
        f ("range", "Range", -80.0f, 0.0f, -60.0f, U::db),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        b_ ("keyListen", "Key Listen", false),
        offAt (f ("scHpf", "Sidechain High-Pass", 20.0f, 2000.0f, 20.0f, U::hz, 150.0f), true),
        offAt (f ("scLpf", "Sidechain Low-Pass", 1000.0f, 20000.0f, 20000.0f, U::hz, 5000.0f), false),
        b_ ("bypass", "Bypass", false) };

    const char* order[] = { "threshold", "ratio", "attack", "hold", "release", "hysteresis", "lookahead", "range", "output" };
    const int kx[] = { 290, 437, 583, 722, 866, 1025, 1201, 1369, 1538 };
    const juce::Rectangle<int> boxes[] = { { 237, 775, 104, 40 }, { 388, 775, 102, 40 }, { 533, 775, 100, 40 },
                                           { 673, 775, 101, 40 }, { 817, 775, 103, 40 }, { 971, 775, 114, 40 },
                                           { 1143, 775, 113, 40 }, { 1314, 776, 114, 39 }, { 1483, 775, 116, 40 } };
    for (int k = 0; k < 9; ++k)
        m.controls.push_back (ctl::knob (order[k], kx[k], 700, 66, boxes[k]));

    for (auto&& c : std::initializer_list<ControlSpec> {
             ctl::radio ("mode", 0, { 352, 513, 130, 50 }),
             ctl::radio ("mode", 1, { 512, 513, 130, 50 }),
             ctl::toggle ("keyListen", { 1144, 513, 184, 50 }, juce::Colour (0xfff5c44a)),
             ctl::toggle ("bypass", { 1359, 513, 188, 50 }, juce::Colour (0xffff3b3b)),
             ctl::display (C::Display::gateActivity, { 322, 200, 938, 242 }),
             ctl::meter (C::MeterSource::inL,  { 100, 222, 26, 239 }),
             ctl::meter (C::MeterSource::inR,  { 158, 222, 25, 239 }),
             ctl::meter (C::MeterSource::outL, { 1491, 222, 25, 239 }),
             ctl::meter (C::MeterSource::outR, { 1547, 222, 25, 239 }),
             ctl::meter (C::MeterSource::peakCell, { 1355, 240, 27, 130 }, 0, true),
             ctl::led (1, 1366, 438, 18),
             // ---- drawn into the two empty recessed panels at the top ----
             ctl::panelKnob ("scHpf", 145, 80, 33, { 192, 78, 148, 32 }),
             ctl::label ("SIDECHAIN  HIGH-PASS", { 188, 48, 158, 24 }),
             ctl::panelKnob ("scLpf", 1350, 82, 33, { 1398, 80, 150, 32 }),
             ctl::label ("SIDECHAIN  LOW-PASS", { 1394, 50, 160, 24 }) })
        m.controls.push_back (c);

    m.create = [] { return std::unique_ptr<ModuleBase> (new SmartGate()); };
    return m;
}
} // namespace hem
