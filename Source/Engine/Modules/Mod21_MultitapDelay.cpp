#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
constexpr int kTaps = 8;
const char* const kTapIds[kTaps][7] = {
    { "t1_time", "t1_fb", "t1_pan", "t1_level", "t1_on", "t1_solo", "t1_mute" },
    { "t2_time", "t2_fb", "t2_pan", "t2_level", "t2_on", "t2_solo", "t2_mute" },
    { "t3_time", "t3_fb", "t3_pan", "t3_level", "t3_on", "t3_solo", "t3_mute" },
    { "t4_time", "t4_fb", "t4_pan", "t4_level", "t4_on", "t4_solo", "t4_mute" },
    { "t5_time", "t5_fb", "t5_pan", "t5_level", "t5_on", "t5_solo", "t5_mute" },
    { "t6_time", "t6_fb", "t6_pan", "t6_level", "t6_on", "t6_solo", "t6_mute" },
    { "t7_time", "t7_fb", "t7_pan", "t7_level", "t7_on", "t7_solo", "t7_mute" },
    { "t8_time", "t8_fb", "t8_pan", "t8_level", "t8_on", "t8_solo", "t8_mute" } };

/**
    8-tap delay.
      Each tap is its own delay line (max 2 s) fed by the mono input, with its own feedback
      loop, pan (equal power) and level. ON enables a tap, MUTE silences it, SOLO plays only
      soloed taps. The summed taps go through the optional Low Cut / High Cut, then
      out = dry * (1 - mix) + taps * mix, then Output.
      TEMPO SYNC: each TIME knob picks a note value at TEMPO. Time changes glide (50 ms).
      Zero latency.
*/
class MultitapDelay final : public ModuleBase
{
public:
    static constexpr double kMaxSeconds = 2.0;
    static constexpr float kTimeLo = 1.0f, kTimeHi = 2000.0f, kTimeCentre = 300.0f;

    juce::String getText (int tap) const override
    {
        if (tap < 0 || tap >= kTaps || pSync == nullptr) return {};
        const float t = taps[(size_t) tap].time->load();
        if (pSync->load() > 0.5f)
            return dsp::kSyncDivisions[dsp::syncIndex (dsp::toNormalised (t, kTimeLo, kTimeHi, kTimeCentre))].name;
        return formatValue (t, ParamSpec::Unit::ms);
    }

    /** Display hook: effective time (ms) and level (0..1, 0 = silent) of a tap. */
    void tapInfo (int tap, float& ms, float& level) const noexcept
    {
        const auto& t = taps[(size_t) tap];
        ms = (float) (delaySeconds (t.time->load()) * 1000.0);
        level = audible (tap) ? t.level->load() * 0.01f : 0.0f;
    }

protected:
    void bind (const Getter& get) override
    {
        for (int k = 0; k < kTaps; ++k)
        {
            auto& t = taps[(size_t) k];
            t.time = get (kTapIds[k][0]); t.fb = get (kTapIds[k][1]); t.pan = get (kTapIds[k][2]); t.level = get (kTapIds[k][3]);
            t.on = get (kTapIds[k][4]); t.solo = get (kTapIds[k][5]); t.mute = get (kTapIds[k][6]);
        }
        pLowCut = get ("lowCut"); pLowOn = get ("lowCutOn"); pHighCut = get ("highCut"); pHighOn = get ("highCutOn");
        pSync = get ("sync"); pTempo = get ("tempo"); pMix = get ("mix"); pOut = get ("output");
    }

    void prepare (double fs, int) override
    {
        for (auto& t : taps)
        {
            t.line.prepare ((int) std::ceil (kMaxSeconds * fs) + 8);
            t.timeSmooth.setup (fs, 50.0f);
            t.gainSmooth[0].setup (fs, 20.0f);
            t.gainSmooth[1].setup (fs, 20.0f);
        }
        lastLow = lastHigh = -1.0f;
    }

    void reset() noexcept override
    {
        for (int k = 0; k < kTaps; ++k)
        {
            auto& t = taps[(size_t) k];
            t.line.reset();
            t.timeSmooth.snap ((float) (delaySeconds (t.time->load()) * sampleRate));
            t.gainSmooth[0].snap (0.0f);
            t.gainSmooth[1].snap (0.0f);
        }
        for (auto& f : lowCut) f.reset();
        for (auto& f : highCut) f.reset();
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const float lowF = pLowCut->load(), highF = pHighCut->load();
        if (lowF != lastLow)   { for (auto& f : lowCut)  f.setup (sampleRate, lowF, 0.7071, dsp::Svf::Type::highpass); lastLow = lowF; }
        if (highF != lastHigh) { for (auto& f : highCut) f.setup (sampleRate, highF, 0.7071, dsp::Svf::Type::lowpass); lastHigh = highF; }
        const bool lowOn = pLowOn->load() > 0.5f, highOn = pHighOn->load() > 0.5f;
        const float mix = pMix->load() * 0.01f, outGain = dsp::dbToGain (pOut->load());

        struct TapNow { float delay, fb, gL, gR; };
        std::array<TapNow, kTaps> now {};
        const float maxRead = (float) (taps[0].line.size - 4);
        for (int k = 0; k < kTaps; ++k)
        {
            auto& t = taps[(size_t) k];
            const float lvl = audible (k) ? t.level->load() * 0.01f : 0.0f;
            const float pan = juce::jlimit (-1.0f, 1.0f, t.pan->load() * 0.01f);
            const float a = (pan + 1.0f) * 0.25f * juce::MathConstants<float>::pi;
            now[(size_t) k] = { juce::jlimit (1.0f, maxRead, (float) (delaySeconds (t.time->load()) * sampleRate)),
                                juce::jlimit (0.0f, 0.95f, t.fb->load() * 0.01f), lvl * std::cos (a), lvl * std::sin (a) };
        }

        for (int i = 0; i < n; ++i)
        {
            const float x = 0.5f * (L[i] + R[i]);
            float wl = 0.0f, wr = 0.0f;
            for (int k = 0; k < kTaps; ++k)
            {
                auto& t = taps[(size_t) k];
                const auto& tn = now[(size_t) k];
                const float d = t.timeSmooth.process (tn.delay);
                const float y = t.line.tapFrac (juce::jmax (0.0f, d - 1.0f));
                t.line.push (x + tn.fb * y);
                wl += y * t.gainSmooth[0].process (tn.gL);
                wr += y * t.gainSmooth[1].process (tn.gR);
            }
            if (highOn) { wl = highCut[0].process (wl); wr = highCut[1].process (wr); }
            if (lowOn)  { wl = lowCut[0].process (wl);  wr = lowCut[1].process (wr); }
            L[i] = (L[i] * (1.0f - mix) + wl * mix) * outGain;
            R[i] = (R[i] * (1.0f - mix) + wr * mix) * outGain;
        }
    }

private:
    struct Tap
    {
        std::atomic<float>* time = nullptr; std::atomic<float>* fb = nullptr; std::atomic<float>* pan = nullptr;
        std::atomic<float>* level = nullptr; std::atomic<float>* on = nullptr; std::atomic<float>* solo = nullptr;
        std::atomic<float>* mute = nullptr;
        dsp::DelayLine line;
        dsp::Smoother timeSmooth;
        std::array<dsp::Smoother, 2> gainSmooth;
    };

    bool anySolo() const noexcept
    {
        for (const auto& t : taps) if (t.solo->load() > 0.5f && t.on->load() > 0.5f) return true;
        return false;
    }
    bool audible (int k) const noexcept
    {
        const auto& t = taps[(size_t) k];
        if (t.on->load() < 0.5f || t.mute->load() > 0.5f) return false;
        return ! anySolo() || t.solo->load() > 0.5f;
    }
    double delaySeconds (float timeMs) const noexcept
    {
        if (pSync->load() > 0.5f)
            return juce::jlimit (0.001, kMaxSeconds, dsp::syncSeconds (dsp::syncIndex (dsp::toNormalised (timeMs, kTimeLo, kTimeHi, kTimeCentre)), pTempo->load()));
        return juce::jlimit (0.001, kMaxSeconds, (double) timeMs * 0.001);
    }

    std::array<Tap, kTaps> taps;
    std::atomic<float>* pLowCut = nullptr; std::atomic<float>* pLowOn = nullptr; std::atomic<float>* pHighCut = nullptr;
    std::atomic<float>* pHighOn = nullptr; std::atomic<float>* pSync = nullptr; std::atomic<float>* pTempo = nullptr;
    std::atomic<float>* pMix = nullptr; std::atomic<float>* pOut = nullptr;
    std::array<dsp::Svf, 2> lowCut, highCut;
    float lastLow = -1.0f, lastHigh = -1.0f;
};
}

bool multitapInfo (const ModuleBase& m, int tap, float& ms, float& level)
{
    if (auto* mt = dynamic_cast<const MultitapDelay*> (&m)) { mt->tapInfo (tap, ms, level); return true; }
    return false;
}

ModuleInfo makeMultitapDelay()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 21; m.key = "m21"; m.name = "Multitap Delay";
    m.plate = "21-Multitap-Delay-Original-Faceplate.png";

    const float defTime[kTaps]  = { 125.0f, 250.0f, 375.0f, 500.0f, 625.0f, 750.0f, 875.0f, 1000.0f };
    const float defPan[kTaps]   = { -60.0f, 60.0f, -40.0f, 40.0f, -20.0f, 20.0f, -10.0f, 10.0f };
    const float defLevel[kTaps] = { 90.0f, 75.0f, 62.0f, 52.0f, 42.0f, 34.0f, 27.0f, 21.0f };
    for (int k = 0; k < kTaps; ++k)
    {
        const juce::String nm = "Tap " + juce::String (k + 1);
        m.params.push_back (f (kTapIds[k][0], nm + " Time", MultitapDelay::kTimeLo, MultitapDelay::kTimeHi, defTime[k], U::ms, MultitapDelay::kTimeCentre));
        m.params.push_back (f (kTapIds[k][1], nm + " Feedback", 0.0f, 95.0f, 0.0f, U::percent));
        m.params.push_back (f (kTapIds[k][2], nm + " Pan", -100.0f, 100.0f, defPan[k], U::percent));
        m.params.push_back (f (kTapIds[k][3], nm + " Level", 0.0f, 100.0f, defLevel[k], U::percent));
        m.params.push_back (b_ (kTapIds[k][4], nm + " On", k < 4));
        m.params.push_back (b_ (kTapIds[k][5], nm + " Solo", false));
        m.params.push_back (b_ (kTapIds[k][6], nm + " Mute", false));
    }
    m.params.push_back (f ("lowCut", "Low Cut", 20.0f, 2000.0f, 100.0f, U::hz, 200.0f));
    m.params.push_back (b_ ("lowCutOn", "Low Cut Enable", false));
    m.params.push_back (f ("highCut", "High Cut", 1000.0f, 20000.0f, 8000.0f, U::hz, 5000.0f));
    m.params.push_back (b_ ("highCutOn", "High Cut Enable", false));
    m.params.push_back (b_ ("sync", "Tempo Sync", false));
    m.params.push_back (f ("tempo", "Tempo", 40.0f, 240.0f, 120.0f, U::none, 0.0f, 1.0f));
    m.params.push_back (f ("mix", "Mix", 0.0f, 100.0f, 40.0f, U::percent));
    m.params.push_back (f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db));
    m.params.push_back (b_ ("bypass", "Bypass", false));

    // knob centres (ring fits) and value boxes (detected), tap columns left to right
    const int timeX[kTaps] = { 77, 284, 490, 689, 887, 1091, 1295, 1501 };
    const int fbX[kTaps]   = { 170, 379, 583, 783, 980, 1182, 1388, 1597 };
    const int panX[kTaps]  = { 75, 282, 492, 692, 886, 1094, 1294, 1502 };
    const int lvlX[kTaps]  = { 168, 380, 584, 783, 979, 1182, 1390, 1596 };
    const int boxL[kTaps]  = { 39, 246, 454, 655, 852, 1057, 1258, 1464 };
    const int boxR[kTaps]  = { 132, 338, 544, 744, 942, 1146, 1350, 1556 };
    const int onX[kTaps]   = { 37, 243, 449, 650, 848, 1052, 1254, 1459 };
    const int soloX[kTaps] = { 97, 302, 509, 709, 907, 1110, 1314, 1519 };
    const int muteX[kTaps] = { 159, 365, 570, 770, 968, 1171, 1375, 1581 };
    for (int k = 0; k < kTaps; ++k)
    {
        const juce::Rectangle<int> timeBox { boxL[k], 498, 74, 26 };
        m.controls.push_back (ctl::knobTextBox (kTapIds[k][0], timeX[k], 440, 40, timeBox));
        m.controls.push_back (ctl::readout (k, "mtext", timeBox));
        m.controls.push_back (ctl::knob (kTapIds[k][1], fbX[k], 440, 40, { boxR[k], 498, 78, 26 }));
        m.controls.push_back (ctl::knob (kTapIds[k][2], panX[k], 575, 40, { boxL[k], 634, 74, 26 }));
        m.controls.push_back (ctl::knob (kTapIds[k][3], lvlX[k], 575, 40, { boxR[k], 634, 78, 26 }));
        m.controls.push_back (ctl::toggle (kTapIds[k][4], { onX[k], 675, 52, 37 }, juce::Colour (0xff3bff7a)));
        m.controls.push_back (ctl::toggle (kTapIds[k][5], { soloX[k], 675, 56, 37 }, juce::Colour (0xfff5c44a)));
        m.controls.push_back (ctl::toggle (kTapIds[k][6], { muteX[k], 675, 56, 37 }, juce::Colour (0xffff3b3b)));
    }
    for (auto&& c : std::initializer_list<ControlSpec> {
             ctl::knob ("lowCut", 464, 840, 45, { 421, 882, 96, 27 }),
             ctl::toggle ("lowCutOn", { 541, 820, 113, 45 }, juce::Colour (0xff3bff7a)),
             ctl::knob ("highCut", 759, 843, 45, { 712, 882, 99, 27 }),
             ctl::toggle ("highCutOn", { 838, 820, 111, 44 }, juce::Colour (0xff3bff7a)),
             ctl::toggle ("sync", { 1040, 775, 117, 45 }, juce::Colour (0xfff5c44a)),
             ctl::stepper ("tempo", { 1041, 855, 116, 19 }, { 1041, 874, 116, 19 }, { 1041, 855, 116, 38 }),
             ctl::knob ("mix", 1260, 834, 52, { 1215, 879, 92, 30 }),
             ctl::knob ("output", 1427, 832, 52, { 1377, 879, 93, 30 }),
             ctl::toggle ("bypass", { 1521, 819, 96, 43 }, juce::Colour (0xffff3b3b)),
             ctl::display (C::Display::tapTimeline, { 330, 172, 1053, 128 }),
             ctl::meter (C::MeterSource::inL,  { 89, 100, 23, 200 }),
             ctl::meter (C::MeterSource::inR,  { 165, 100, 22, 200 }),
             ctl::meter (C::MeterSource::outL, { 1483, 101, 22, 200 }),
             ctl::meter (C::MeterSource::outR, { 1557, 101, 22, 200 }) })
        m.controls.push_back (c);

    m.create = [] { return std::unique_ptr<ModuleBase> (new MultitapDelay()); };
    return m;
}
} // namespace hem
