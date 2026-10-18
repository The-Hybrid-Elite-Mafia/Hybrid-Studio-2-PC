#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
/** RBJ 2nd-order high-pass (message-thread free: coefficients are plain arithmetic). */
struct HighPass2
{
    void setup (double fs, double f) noexcept
    {
        const double w = juce::MathConstants<double>::twoPi * juce::jlimit (10.0, fs * 0.45, f) / fs;
        const double cw = std::cos (w), al = std::sin (w) / (2.0 * 0.7071067811865476);
        const double a0 = 1.0 + al;
        b0 = (1.0 + cw) * 0.5 / a0; b1 = -(1.0 + cw) / a0; b2 = b0;
        a1 = -2.0 * cw / a0; a2 = (1.0 - al) / a0;
    }
    float process (float xf) noexcept
    {
        const double x = xf, y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return (float) y;
    }
    void reset() noexcept { z1 = z2 = 0.0; }
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
};

/**
    Breath & mouth-noise control, 10 ms lookahead (reported latency) so both catch the start.

    BREATHS - a breath is quiet and noisy: its level sits well below the recent voice level and
      most of its energy is above LOW FOCUS. Detected when (10 ms level) is between -70 dBFS and
      (voice level - margin) and the share of energy above LOW FOCUS is high; margin and share
      follow DETECTION (more detection = louder, darker breaths count). The whole signal is
      turned down by REDUCTION, held for LENGTH after the breath ends, with 5 ms / 40 ms ramps.
    MOUTH TRANSIENTS - clicks and lip smacks are tiny bursts above HIGH FOCUS. Detected when the
      instantaneous high band jumps above its own 20 ms average by a ratio set by DETECTION. Only
      the band above HIGH FOCUS is turned down, by REDUCTION, from 1 ms before the click for LENGTH.
    LISTEN (either section) outputs only what that section removes. OUTPUT trims the result.

    State: 0 breath detection (0..1, history), 1 click detection (0..1, history),
           2 / 3 breath / click indicator (meter level), 4 / 5 input / output peak dBFS.
    Peak:  0 breath attenuation dB, 1 click attenuation dB (amber meters).
*/
class BreathMouthControl final : public ModuleBase
{
public:
    int getMaxLatency() const noexcept override { return (int) std::ceil (0.010 * sampleRate) + 2; }

protected:
    int latencySamples() const noexcept override { return look; }

    void bind (const Getter& get) override
    {
        pBDet = get ("breathDetect"); pBRed = get ("breathReduce"); pBLen = get ("breathLength"); pBListen = get ("breathListen");
        pMDet = get ("mouthDetect");  pMRed = get ("mouthReduce");  pMLen = get ("mouthLength");  pMListen = get ("mouthListen");
        pLow = get ("lowFocus"); pHigh = get ("highFocus"); pOut = get ("output");
    }

    void prepare (double fs, int) override
    {
        look = (int) std::lround (0.010 * fs);
        for (auto& d : delay) d.prepare (look + 4);
        gainRing.assign ((size_t) juce::nextPowerOfTwo (look + 4), 1.0f);
        ringMask = (int) gainRing.size() - 1;
        lastLow = lastHigh = -1.0f;
    }

    void reset() noexcept override
    {
        for (auto& d : delay) d.reset();
        std::fill (gainRing.begin(), gainRing.end(), 1.0f);
        for (auto& f : bandDet) f.reset();
        for (auto& f : clickDet) f.reset();
        for (auto& f : clickOut) f.reset();
        eAll = eHigh = 0.0; voiceDb = -120.0f;
        breathHold = 0; breathGain = 1.0f; breathAct = 0.0f;
        clickAvg = 0.0f; clickFrom = clickUntil = -1; clickGain = 1.0f; clickAct = 0.0f;
        pos = 0; ringWrite = 0;
        inPk = outPk = -120.0f;
        lastLow = lastHigh = -1.0f;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const float lowF = pLow->load(), highF = pHigh->load();
        if (lowF != lastLow)   { for (auto& f : bandDet) f.setup (sampleRate, lowF); lastLow = lowF; }
        if (highF != lastHigh) { for (auto& f : clickDet) f.setup (sampleRate, highF); for (auto& f : clickOut) f.setup (sampleRate, highF); lastHigh = highF; }

        const float bDet = pBDet->load() * 0.01f, mDet = pMDet->load() * 0.01f;
        const float quietMargin = 30.0f - 24.0f * bDet;          // dB below the voice
        const float hfShare = 0.75f - 0.5f * bDet;                // share of energy above LOW FOCUS
        const float clickRatio = 20.0f - 16.0f * mDet;            // jump over the 20 ms average
        const float bRedGain = dsp::dbToGain (-pBRed->load()), mRedGain = dsp::dbToGain (-pMRed->load());
        const int bHold = (int) (pBLen->load() * 0.001 * sampleRate);
        const int mLen = juce::jmax (1, (int) (pMLen->load() * 0.001 * sampleRate));
        const int pre = (int) (0.001 * sampleRate);
        const bool bListen = pBListen->load() > 0.5f, mListen = pMListen->load() > 0.5f;
        const float outGain = dsp::dbToGain (pOut->load());

        const double c10 = std::exp (-1.0 / (0.010 * sampleRate));
        const float voiceFall = (float) (20.0 / sampleRate);       // voice reference falls 20 dB/s
        const float c20 = dsp::msToCoeff (sampleRate, 20.0f);
        const float bDown = dsp::msToCoeff (sampleRate, 5.0f), bUp = dsp::msToCoeff (sampleRate, 40.0f);
        const float clickRamp = dsp::msToCoeff (sampleRate, 0.2f);
        const float actDecay = dsp::msToCoeff (sampleRate, 60.0f);

        float inMax = 0.0f, outMax = 0.0f, bGrMax = 0.0f, mGrMax = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            const float l = L[i], r = R[i];
            inMax = juce::jmax (inMax, std::abs (l), std::abs (r));
            const float m = 0.5f * (l + r);

            // ---- breath detection (input time) ----
            const float hp = bandDet[0].process (m);
            eAll  = c10 * eAll  + (1.0 - c10) * (double) m * m;
            eHigh = c10 * eHigh + (1.0 - c10) * (double) hp * hp;
            const float levelDb = eAll > 1.0e-14 ? (float) (10.0 * std::log10 (eAll)) : -140.0f;
            voiceDb = juce::jmax (levelDb, voiceDb - voiceFall);
            const float share = eAll > 1.0e-14 ? (float) (eHigh / eAll) : 0.0f;
            const bool isBreath = levelDb > -70.0f && levelDb < voiceDb - quietMargin && share > hfShare;
            if (isBreath) breathHold = bHold + 1;
            const bool attenuate = breathHold > 0;
            if (breathHold > 0) --breathHold;
            const float bTarget = attenuate ? bRedGain : 1.0f;
            breathGain = bTarget < breathGain ? bTarget + (breathGain - bTarget) * bDown : bTarget + (breathGain - bTarget) * bUp;
            breathAct = isBreath ? 1.0f : breathAct * actDecay;
            gainRing[(size_t) (ringWrite & ringMask)] = breathGain;

            // ---- click detection (input time) ----
            const float hc = juce::jmax (std::abs (clickDet[0].process (l)), std::abs (clickDet[1].process (r)));
            const bool click = hc > 0.001f && hc > clickRatio * clickAvg;
            clickAvg = c20 * clickAvg + (1.0f - c20) * hc;
            if (click)
            {
                if (clickUntil < pos - pre) clickFrom = pos - pre;   // a new window (else extend the current one)
                clickUntil = pos + mLen;
                clickAct = 1.0f;
            }
            else clickAct *= actDecay;

            // ---- output (delayed by the lookahead) ----
            delay[0].push (l); delay[1].push (r);
            const float dl = delay[0].tap (look), dr = delay[1].tap (look);
            const juce::int64 outPos = pos - look;
            const float gB = gainRing[(size_t) ((ringWrite - look) & ringMask)];
            const bool inClick = outPos >= clickFrom && outPos <= clickUntil;
            const float cTarget = inClick ? mRedGain : 1.0f;
            clickGain = cTarget + (clickGain - cTarget) * clickRamp;

            const float hl = clickOut[0].process (dl), hr = clickOut[1].process (dr);
            const float lowL = dl - hl, lowR = dr - hr;
            const float keptL = (lowL + hl * clickGain) * gB, keptR = (lowR + hr * clickGain) * gB;
            float ol, orr;
            if (bListen || mListen)
            {
                ol = orr = 0.0f;
                if (bListen) { ol += (lowL + hl * clickGain) * (1.0f - gB); orr += (lowR + hr * clickGain) * (1.0f - gB); }
                if (mListen) { ol += hl * (1.0f - clickGain); orr += hr * (1.0f - clickGain); }
            }
            else { ol = keptL; orr = keptR; }
            L[i] = ol * outGain; R[i] = orr * outGain;
            outMax = juce::jmax (outMax, std::abs (L[i]), std::abs (R[i]));
            bGrMax = juce::jmax (bGrMax, -dsp::gainToDb (gB));
            mGrMax = juce::jmax (mGrMax, -dsp::gainToDb (clickGain));
            ++pos; ++ringWrite;
        }

        const float fall = 20.0f * (float) n / (float) sampleRate;
        inPk = juce::jmax (dsp::gainToDb (inMax), inPk - fall);
        outPk = juce::jmax (dsp::gainToDb (outMax), outPk - fall);
        telemetry.state[0].store (breathAct);
        telemetry.state[1].store (clickAct);
        telemetry.state[2].store (breathAct > 0.01f ? dsp::dbToGain (-48.0f + 51.0f * breathAct) : 0.0f);
        telemetry.state[3].store (clickAct > 0.01f ? dsp::dbToGain (-48.0f + 51.0f * clickAct) : 0.0f);
        telemetry.state[4].store (juce::jmax (-120.0f, inPk));
        telemetry.state[5].store (juce::jmax (-120.0f, outPk));
        telemetry.peak[0].publishMax (bGrMax);
        telemetry.peak[1].publishMax (mGrMax);
    }

private:
    std::atomic<float>* pBDet = nullptr; std::atomic<float>* pBRed = nullptr; std::atomic<float>* pBLen = nullptr; std::atomic<float>* pBListen = nullptr;
    std::atomic<float>* pMDet = nullptr; std::atomic<float>* pMRed = nullptr; std::atomic<float>* pMLen = nullptr; std::atomic<float>* pMListen = nullptr;
    std::atomic<float>* pLow = nullptr;  std::atomic<float>* pHigh = nullptr; std::atomic<float>* pOut = nullptr;
    int look = 441, ringMask = 0;
    std::array<dsp::DelayLine, 2> delay;
    std::vector<float> gainRing;
    std::array<HighPass2, 1> bandDet;
    std::array<HighPass2, 2> clickDet, clickOut;
    double eAll = 0.0, eHigh = 0.0;
    float voiceDb = -120.0f, breathGain = 1.0f, breathAct = 0.0f;
    int breathHold = 0;
    float clickAvg = 0.0f, clickGain = 1.0f, clickAct = 0.0f;
    juce::int64 clickFrom = -1, clickUntil = -1, pos = 0, ringWrite = 0;
    float inPk = -120.0f, outPk = -120.0f, lastLow = -1.0f, lastHigh = -1.0f;
};
}

ModuleInfo makeBreathMouthControl()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 6; m.key = "m06"; m.name = "Breath / Mouth Control";
    m.plate = "06-Breath-Mouth-Control-Original-Faceplate.png";
    m.params = {
        f ("breathDetect", "Breath Detection", 0.0f, 100.0f, 50.0f, U::percent),
        f ("breathReduce", "Breath Reduction", 0.0f, 30.0f, 10.0f, U::db),
        f ("breathLength", "Breath Length (hold)", 10.0f, 400.0f, 80.0f, U::ms, 80.0f),
        b_ ("breathListen", "Breath Listen", false),
        f ("mouthDetect", "Mouth Detection", 0.0f, 100.0f, 50.0f, U::percent),
        f ("mouthReduce", "Mouth Reduction", 0.0f, 30.0f, 12.0f, U::db),
        f ("mouthLength", "Mouth Length", 0.5f, 10.0f, 2.0f, U::ms, 2.0f),
        b_ ("mouthListen", "Mouth Listen", false),
        f ("lowFocus", "Low Focus", 200.0f, 4000.0f, 1000.0f, U::hz, 1000.0f),
        f ("highFocus", "High Focus", 1000.0f, 12000.0f, 3000.0f, U::hz, 3000.0f),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db, 0.0f, 0.5f),
        b_ ("bypass", "Bypass", false) };
    const auto gold = juce::Colour (0xfff5c44a), red = juce::Colour (0xffff3b3b);
    m.controls = {
        ctl::knob ("breathDetect", 400, 576, 67, { 345, 643, 113, 32 }),
        ctl::knob ("breathReduce", 562, 577, 67, { 508, 643, 113, 33 }),
        ctl::knob ("breathLength", 726, 577, 67, { 671, 643, 113, 32 }),
        ctl::knob ("mouthDetect", 1220, 578, 67, { 1165, 643, 113, 32 }),
        ctl::knob ("mouthReduce", 1382, 577, 67, { 1328, 643, 112, 32 }),
        ctl::knob ("mouthLength", 1546, 579, 67, { 1491, 644, 111, 31 }),
        ctl::knob ("lowFocus", 677, 819, 61, { 480, 844, 116, 36 }),
        ctl::knob ("highFocus", 943, 817, 61, { 766, 844, 109, 36 }),
        ctl::stepper ("output", { 1012, 844, 101, 18 }, { 1012, 862, 101, 18 }, { 1014, 846, 97, 32 }),
        ctl::toggle ("breathListen", { 120, 636, 119, 40 }, gold),
        ctl::toggle ("mouthListen", { 936, 635, 120, 42 }, gold),
        ctl::toggle ("bypass", { 1301, 57, 108, 48 }, red),
        ctl::toggle ("bypass", { 1150, 798, 105, 43 }, red),
        ctl::presetsZone ({ 90, 57, 161, 49 }),
        ctl::presetStep (-1, { 270, 58, 56, 50 }),
        ctl::presetStep (1, { 340, 58, 56, 50 }),
        ctl::closeZone ({ 1451, 61, 132, 49 }),
        ctl::display (C::Display::detectHistory, { 229, 197, 1219, 181 }),
        ctl::meterState (2, { 76, 530, 24, 76 }),
        ctl::meterState (2, { 123, 530, 24, 76 }),
        ctl::meter (C::MeterSource::peakCell, { 208, 530, 24, 76 }, 0, true),
        ctl::meter (C::MeterSource::peakCell, { 257, 530, 24, 76 }, 0, true),
        ctl::meterState (3, { 894, 530, 24, 76 }),
        ctl::meterState (3, { 941, 530, 24, 76 }),
        ctl::meter (C::MeterSource::peakCell, { 1026, 530, 24, 76 }, 1, true),
        ctl::meter (C::MeterSource::peakCell, { 1075, 530, 24, 76 }, 1, true),
        ctl::meter (C::MeterSource::inL,  { 83, 212, 21, 141 }),
        ctl::meter (C::MeterSource::inR,  { 121, 212, 21, 141 }),
        ctl::meter (C::MeterSource::outL, { 1532, 212, 21, 141 }),
        ctl::meter (C::MeterSource::outR, { 1569, 212, 22, 141 }),
        ctl::readout (4, "dbfs", { 65, 366, 94, 29 }),
        ctl::readout (5, "dbfs", { 1514, 366, 94, 29 }) };
    m.factoryPresets = {
        { "Init", {} },
        { "Gentle Breath Tame", { { "breathDetect", 40.0f }, { "breathReduce", 6.0f }, { "breathLength", 60.0f }, { "mouthReduce", 0.0f } } },
        { "Podcast Clean", { { "breathDetect", 55.0f }, { "breathReduce", 12.0f }, { "mouthDetect", 55.0f }, { "mouthReduce", 15.0f } } },
        { "Heavy Breath Removal", { { "breathDetect", 75.0f }, { "breathReduce", 24.0f }, { "breathLength", 150.0f } } },
        { "Mouth Clicks Only", { { "breathReduce", 0.0f }, { "mouthDetect", 60.0f }, { "mouthReduce", 18.0f }, { "mouthLength", 3.0f } } },
        { "Rap Vocal", { { "breathDetect", 45.0f }, { "breathReduce", 8.0f }, { "breathLength", 40.0f }, { "mouthDetect", 50.0f }, { "mouthReduce", 12.0f } } },
        // Suno / AI-music artifact presets (see docs/SUNO-PRESETS.md)
        { "Suno: Vocal Clicks", { { "breathReduce", 0.0f }, { "mouthDetect", 60.0f }, { "mouthReduce", 15.0f }, { "mouthLength", 2.5f }, { "highFocus", 3500.0f } } },
        { "Suno: Clicks + Crackle Strong", { { "breathReduce", 0.0f }, { "mouthDetect", 72.0f }, { "mouthReduce", 20.0f }, { "mouthLength", 3.0f }, { "highFocus", 3000.0f } } },
        { "Suno: Rap Vocal Stem", { { "breathDetect", 50.0f }, { "breathReduce", 6.0f }, { "breathLength", 50.0f }, { "mouthDetect", 55.0f }, { "mouthReduce", 12.0f }, { "highFocus", 3500.0f } } },
        { "Suno: Sung Vocal Stem", { { "breathDetect", 40.0f }, { "breathReduce", 3.0f }, { "breathLength", 70.0f }, { "mouthDetect", 50.0f }, { "mouthReduce", 10.0f }, { "highFocus", 3500.0f } } },
        { "Suno: Breathy Hiss Tails", { { "breathDetect", 60.0f }, { "breathReduce", 10.0f }, { "breathLength", 120.0f }, { "lowFocus", 2000.0f }, { "mouthReduce", 8.0f } } } };
    m.create = [] { return std::unique_ptr<ModuleBase> (new BreathMouthControl()); };
    return m;
}
} // namespace hem
