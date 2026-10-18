#include "ModuleBase.h"
#include "ModuleMakers.h"

namespace hem
{
namespace
{
constexpr int kBands = 4;

/**
    4-band compressor.
    Split: LR4 @ x2 -> (low half, high half); low half -> allpass@x3 -> LR4@x1 -> b1,b2;
           high half -> allpass@x1 -> LR4@x3 -> b3,b4.
    Sum of the four bands is an allpass (flat magnitude). Each band: stereo-linked
    soft-knee (6 dB) compressor in the dB domain with its own attack/release/makeup.
    Mix blends against the *unprocessed band sum* (same phase), not the raw input,
    so partial mix never combs at the crossovers. Zero latency.
*/
class MultibandDynamics final : public ModuleBase
{
public:
    double curveDb (int, double) const override { return 0.0; }

protected:
    void bind (const Getter& get) override
    {
        pX[0] = get ("xover1"); pX[1] = get ("xover2"); pX[2] = get ("xover3");
        const char* ids[kBands][7] = {
            { "b1_thresh", "b1_ratio", "b1_attack", "b1_release", "b1_makeup", "b1_on", "b1_solo" },
            { "b2_thresh", "b2_ratio", "b2_attack", "b2_release", "b2_makeup", "b2_on", "b2_solo" },
            { "b3_thresh", "b3_ratio", "b3_attack", "b3_release", "b3_makeup", "b3_on", "b3_solo" },
            { "b4_thresh", "b4_ratio", "b4_attack", "b4_release", "b4_makeup", "b4_on", "b4_solo" } };
        for (int b = 0; b < kBands; ++b)
        {
            auto& p = band[(size_t) b];
            p.thresh = get (ids[b][0]); p.ratio = get (ids[b][1]); p.attack = get (ids[b][2]);
            p.release = get (ids[b][3]); p.makeup = get (ids[b][4]); p.on = get (ids[b][5]); p.solo = get (ids[b][6]);
        }
        pMix = get ("mix"); pOut = get ("output");
    }

    void prepare (double, int) override { cached = { -1.0f, -1.0f, -1.0f }; }

    void reset() noexcept override
    {
        for (auto& ch : chans)
        {
            ch.split2.reset(); ch.split1.reset(); ch.split3.reset(); ch.ap1.reset(); ch.ap3.reset();
        }
        for (auto& b : band) b.env = 0.0f;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        updateCrossovers();
        const double fs = sampleRate;
        bool anySolo = false;
        for (auto& b : band) anySolo = anySolo || b.solo->load() > 0.5f;

        struct BandRt { float thr, slope, att, rel, makeup; bool on, audible; };
        std::array<BandRt, kBands> rt {};
        for (int b = 0; b < kBands; ++b)
        {
            auto& p = band[(size_t) b];
            rt[(size_t) b] = { p.thresh->load(), 1.0f - 1.0f / juce::jmax (1.0f, p.ratio->load()),
                               dsp::msToCoeff (fs, p.attack->load()), dsp::msToCoeff (fs, p.release->load()),
                               p.makeup->load(), p.on->load() > 0.5f, ! anySolo || p.solo->load() > 0.5f };
        }
        const float mix = pMix->load() * 0.01f, outGain = dsp::dbToGain (pOut->load());
        std::array<float, kBands> maxGr {};

        for (int i = 0; i < n; ++i)
        {
            float bl[kBands], br[kBands];
            splitInto (chans[0], L[i], bl);
            splitInto (chans[1], R[i], br);

            float wetL = 0.0f, wetR = 0.0f, dryL = 0.0f, dryR = 0.0f;
            for (int b = 0; b < kBands; ++b)
            {
                auto& st = band[(size_t) b];
                const auto& r = rt[(size_t) b];
                float g = 1.0f;
                if (r.on)
                {
                    const float lvl = dsp::gainToDb (juce::jmax (std::abs (bl[b]), std::abs (br[b])));
                    const float over = lvl - r.thr;
                    constexpr float knee = 6.0f;
                    float target = 0.0f;
                    if (2.0f * std::abs (over) <= knee) target = r.slope * (over + knee * 0.5f) * (over + knee * 0.5f) / (2.0f * knee);
                    else if (over > 0.0f) target = r.slope * over;
                    st.env = target + (target > st.env ? r.att : r.rel) * (st.env - target);
                    maxGr[(size_t) b] = juce::jmax (maxGr[(size_t) b], st.env);
                    g = dsp::dbToGain (r.makeup - st.env);
                }
                if (r.audible)
                {
                    wetL += bl[b] * g; wetR += br[b] * g;
                    dryL += bl[b];     dryR += br[b];
                }
            }
            L[i] = (dryL + (wetL - dryL) * mix) * outGain;
            R[i] = (dryR + (wetR - dryR) * mix) * outGain;
        }

        for (int b = 0; b < kBands; ++b)
        {
            telemetry.peak[(size_t) b].publishMax (maxGr[(size_t) b]);
            telemetry.state[(size_t) b].store (maxGr[(size_t) b]);
        }
    }

private:
    struct Chan { dsp::LR4 split2, split1, split3; dsp::LR4Allpass ap1, ap3; };
    struct Band
    {
        std::atomic<float>* thresh = nullptr; std::atomic<float>* ratio = nullptr; std::atomic<float>* attack = nullptr;
        std::atomic<float>* release = nullptr; std::atomic<float>* makeup = nullptr; std::atomic<float>* on = nullptr;
        std::atomic<float>* solo = nullptr;
        float env = 0.0f;
    };

    void updateCrossovers() noexcept
    {
        // enforce ordering x1 < x2 < x3 with a 1/3-octave gap
        float x1 = pX[0]->load(), x2 = pX[1]->load(), x3 = pX[2]->load();
        x2 = juce::jmax (x2, x1 * 1.26f);
        x3 = juce::jmax (x3, x2 * 1.26f);
        const std::array<float, 3> now { x1, x2, x3 };
        if (now == cached)
            return;
        cached = now;
        for (auto& c : chans)
        {
            c.split1.setup (sampleRate, x1); c.split2.setup (sampleRate, x2); c.split3.setup (sampleRate, x3);
            c.ap1.setup (sampleRate, x1); c.ap3.setup (sampleRate, x3);
        }
    }

    static void splitInto (Chan& c, float x, float* out) noexcept
    {
        float lo, hi;
        c.split2.split (x, lo, hi);
        c.split1.split (c.ap3.process (lo), out[0], out[1]);
        c.split3.split (c.ap1.process (hi), out[2], out[3]);
    }

    std::array<std::atomic<float>*, 3> pX {};
    std::array<Band, kBands> band;
    std::atomic<float>* pMix = nullptr; std::atomic<float>* pOut = nullptr;
    std::array<Chan, 2> chans;
    std::array<float, 3> cached { -1.0f, -1.0f, -1.0f };
};
}

ModuleInfo makeMultibandDynamics()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 4; m.key = "m04"; m.name = "Multiband Dynamics";
    m.plate = "04-Multiband-Dynamics-Original-Faceplate.png";
    m.params = {
        f ("xover1", "Low / Mid", 20.0f, 1000.0f, 120.0f, U::hz, 150.0f),
        f ("xover2", "Mid / High Mid", 200.0f, 6000.0f, 1000.0f, U::hz, 1000.0f),
        f ("xover3", "High Mid / High", 1000.0f, 16000.0f, 5000.0f, U::hz, 5000.0f) };

    const char* bandNames[] = { "Low", "Low Mid", "High Mid", "High" };
    static const char* idTable[4][7] = {
        { "b1_thresh", "b1_ratio", "b1_attack", "b1_release", "b1_makeup", "b1_on", "b1_solo" },
        { "b2_thresh", "b2_ratio", "b2_attack", "b2_release", "b2_makeup", "b2_on", "b2_solo" },
        { "b3_thresh", "b3_ratio", "b3_attack", "b3_release", "b3_makeup", "b3_on", "b3_solo" },
        { "b4_thresh", "b4_ratio", "b4_attack", "b4_release", "b4_makeup", "b4_on", "b4_solo" } };
    const char* suffix[] = { " Threshold", " Ratio", " Attack", " Release", " Makeup", " Band On", " Solo" };
    for (int b = 0; b < 4; ++b)
    {
        auto nm = [&] (int k) { return juce::String (bandNames[b]) + suffix[k]; };
        m.params.push_back (f (idTable[b][0], nm (0), -60.0f, 0.0f, -18.0f, U::db));
        m.params.push_back (f (idTable[b][1], nm (1), 1.0f, 20.0f, 2.0f, U::ratio, 4.0f));
        m.params.push_back (f (idTable[b][2], nm (2), 0.1f, 200.0f, 10.0f, U::ms, 10.0f));
        m.params.push_back (f (idTable[b][3], nm (3), 5.0f, 2000.0f, 150.0f, U::ms, 150.0f));
        m.params.push_back (f (idTable[b][4], nm (4), -12.0f, 24.0f, 0.0f, U::db));
        m.params.push_back (b_ (idTable[b][5], nm (5), true));
        m.params.push_back (b_ (idTable[b][6], nm (6), false));
    }
    m.params.push_back (f ("mix", "Mix", 0.0f, 100.0f, 100.0f, U::percent));
    m.params.push_back (f ("output", "Output Gain", -24.0f, 12.0f, 0.0f, U::db));
    m.params.push_back (b_ ("bypass", "Bypass", false));

    // ---- faceplate (ring fits + detected value boxes) ----
    m.controls = {
        ctl::knob ("xover1", 316, 198, 52, { 404, 199, 148, 37 }),
        ctl::knob ("xover2", 678, 199, 52, { 774, 199, 158, 37 }),
        ctl::knob ("xover3", 1058, 199, 52, { 1144, 199, 162, 37 }),
        ctl::knob ("mix",    1533, 616, 42, { 1490, 660, 95, 26 }),
        ctl::knob ("output", 1531, 764, 42, { 1490, 807, 96, 28 }),
        ctl::toggle ("bypass", { 1468, 855, 140, 42 }, juce::Colour (0xffff3b3b)),
        ctl::presetsZone ({ 84, 66, 165, 48 }),
        ctl::presetName ({ 258, 70, 104, 40 }),
        ctl::closeZone ({ 1326, 66, 138, 48 }),
        ctl::closeZone ({ 1480, 66, 118, 48 }),
        ctl::display (C::Display::grHistory, { 412, 776, 988, 112 }, 4),
        ctl::meter (C::MeterSource::inL,  { 1503, 219, 18, 107 }),
        ctl::meter (C::MeterSource::inR,  { 1557, 220, 18, 106 }),
        ctl::meter (C::MeterSource::outL, { 1503, 417, 18, 105 }),
        ctl::meter (C::MeterSource::outR, { 1557, 417, 18, 105 }) };

    const int rowY[4] = { 331, 446, 567, 685 };
    const int boxY[4] = { 327, 445, 564, 682 };
    const int knobX[5] = { 274, 451, 619, 797, 966 };
    const int boxX[5] = { 321, 494, 667, 843, 1016 };
    const int btnY[4] = { 289, 407, 526, 644 };
    const int grY[4] = { 281, 399, 517, 635 };
    for (int b = 0; b < 4; ++b)
    {
        for (int k = 0; k < 5; ++k)
            m.controls.push_back (ctl::knob (idTable[b][k], knobX[k], rowY[b], 41, { boxX[k], boxY[b], 67, 31 }));
        m.controls.push_back (ctl::toggle (idTable[b][5], { 1134, btnY[b], 122, 30 }, juce::Colour (0xff3bff7a)));
        m.controls.push_back (ctl::toggle (idTable[b][6], { 1134, btnY[b] + 40, 122, 30 }, juce::Colour (0xfff5c44a)));
        m.controls.push_back (ctl::meter (C::MeterSource::peakCell, { 1314, grY[b], 19, 82 }, b, true));
        m.controls.push_back (ctl::meter (C::MeterSource::peakCell, { 1363, grY[b], 18, 82 }, b, true));
    }
    // Factory starting points (plain values; anything unlisted = default). Tweak to taste.
    auto bands = [] (float t1, float r1, float a1, float rl1, float m1,
                     float t2, float r2, float a2, float rl2, float m2,
                     float t3, float r3, float a3, float rl3, float m3,
                     float t4, float r4, float a4, float rl4, float m4)
    {
        return std::vector<std::pair<juce::String, float>> {
            { "b1_thresh", t1 }, { "b1_ratio", r1 }, { "b1_attack", a1 }, { "b1_release", rl1 }, { "b1_makeup", m1 },
            { "b2_thresh", t2 }, { "b2_ratio", r2 }, { "b2_attack", a2 }, { "b2_release", rl2 }, { "b2_makeup", m2 },
            { "b3_thresh", t3 }, { "b3_ratio", r3 }, { "b3_attack", a3 }, { "b3_release", rl3 }, { "b3_makeup", m3 },
            { "b4_thresh", t4 }, { "b4_ratio", r4 }, { "b4_attack", a4 }, { "b4_release", rl4 }, { "b4_makeup", m4 } };
    };
    auto with = [] (std::vector<std::pair<juce::String, float>> v, std::initializer_list<std::pair<juce::String, float>> extra)
    {
        for (auto& e : extra) v.push_back (e);
        return v;
    };
    m.factoryPresets = {
        { "Init", {} },
        { "Gentle Glue", bands (-20, 1.8f, 30, 200, 1,  -20, 1.8f, 30, 200, 1,  -20, 1.8f, 30, 200, 1,  -20, 1.8f, 30, 200, 1) },
        { "Mix Bus Control", bands (-18, 2.5f, 30, 250, 1.5f,  -20, 2.0f, 20, 180, 1.5f,  -22, 2.0f, 10, 120, 1.5f,  -24, 1.8f, 5, 100, 1.5f) },
        { "Tight Low End", with (bands (-24, 4.0f, 10, 120, 2,  0, 1, 10, 150, 0,  0, 1, 10, 150, 0,  0, 1, 10, 150, 0), { { "xover1", 100.0f } }) },
        { "Vocal De-Harsh", with (bands (0, 1, 10, 150, 0,  0, 1, 10, 150, 0,  -28, 4.0f, 3, 80, 0,  -30, 3.0f, 2, 60, 0),
                                  { { "xover2", 1500.0f }, { "xover3", 4500.0f } }) },
        { "Drum Bus Punch", with (bands (-22, 3.0f, 25, 120, 2,  -20, 2.5f, 15, 100, 1.5f,  -22, 2.0f, 10, 90, 1,  -24, 2.0f, 5, 80, 1),
                                  { { "mix", 70.0f } }) },
        { "Master Tame", with (bands (-14, 1.5f, 30, 300, 0.5f,  -14, 1.5f, 30, 300, 0.5f,  -14, 1.5f, 30, 300, 0.5f,  -14, 1.5f, 30, 300, 0.5f),
                               { { "xover1", 120.0f }, { "xover2", 1000.0f }, { "xover3", 6000.0f } }) },
        // Suno / AI-music artifact presets (see docs/SUNO-PRESETS.md)
        { "Suno: Master Glue", with (bands (-16, 1.7f, 30, 250, 0,  -18, 1.5f, 25, 200, 0,  -22, 1.7f, 10, 120, 0,  -26, 2.0f, 4, 80, 0),
                                     { { "xover1", 120.0f }, { "xover2", 1000.0f }, { "xover3", 6000.0f } }) },
        { "Suno: Fizz Control (> 6 kHz)", with (bands (0, 1, 10, 150, 0,  0, 1, 10, 150, 0,  -28, 1.8f, 5, 80, 0,  -31, 2.5f, 2, 60, 0),
                                                { { "xover1", 120.0f }, { "xover2", 1500.0f }, { "xover3", 6000.0f } }) },
        { "Suno: Fizz Control Strong", with (bands (0, 1, 10, 150, 0,  0, 1, 10, 150, 0,  -30, 2.2f, 5, 80, 0,  -34, 3.2f, 2, 60, 0),
                                             { { "xover1", 120.0f }, { "xover2", 1500.0f }, { "xover3", 6000.0f } }) },
        { "Suno: Drum Stem Glue", with (bands (-22, 3.0f, 25, 120, 1,  -20, 2.5f, 15, 100, 1,  -22, 2.0f, 10, 90, 0,  -26, 2.0f, 3, 70, 0),
                                        { { "mix", 70.0f } }) },
        { "Suno: Vocal Stem Control", with (bands (0, 1, 10, 150, 0,  -24, 2.0f, 15, 150, 0,  -26, 2.5f, 5, 90, 0,  -30, 3.0f, 2, 60, 0),
                                            { { "xover1", 150.0f }, { "xover2", 1200.0f }, { "xover3", 5000.0f } }) },
        { "Suno: Bass Stem Control", with (bands (-20, 2.5f, 30, 200, 0,  -20, 2.0f, 20, 150, 0,  0, 1, 10, 150, 0,  0, 1, 10, 150, 0),
                                           { { "xover1", 100.0f }, { "xover2", 400.0f } }) },
        { "Suno: Low-Mid Mud Control", with (bands (0, 1, 10, 150, 0,  -24, 2.5f, 20, 180, 0,  0, 1, 10, 150, 0,  0, 1, 10, 150, 0),
                                             { { "xover1", 150.0f }, { "xover2", 500.0f } }) } };

    m.create = [] { return std::unique_ptr<ModuleBase> (new MultibandDynamics()); };
    return m;
}
} // namespace hem
