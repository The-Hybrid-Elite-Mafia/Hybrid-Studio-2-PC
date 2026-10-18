#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
constexpr int kBands = 8;

dsp::Svf::Type svfType (int t) noexcept
{
    using T = dsp::Svf::Type;
    switch (t)
    {
        case 1: return T::lowShelf;
        case 2: return T::highShelf;
        case 3: return T::highpass;    // Low Cut
        case 4: return T::lowpass;     // High Cut
        case 5: return T::notch;
        default: return T::peak;       // Bell
    }
}
bool hasGain (int t) noexcept { return t <= 2; }

/**
    Dynamic EQ, eight bands (TPT state-variable filters: Bell, Low/High Shelf, Low/High Cut, Notch).
      Every band: FREQ / GAIN / Q, BAND ON, TYPE.
      Dynamics (edited for the band chosen with the BAND ONE..EIGHT buttons, stored per band):
        the band's own region of the input (band-pass at FREQ / Q, both channels summed) is
        followed with ATTACK / RELEASE; the amount it is over THRESHOLD moves the band's gain
        by up to MAX RANGE dB - down (MODE Down: tames a region only when it gets loud) or
        up (MODE Up: lifts it only when it is loud). 1 dB over = 1 dB of movement.
        Dynamics act on Bell and Shelf bands (cuts and notch have no gain to move).
      Coefficients refresh every 16 samples while a band is dynamic; static bands only on change.
    curveDb (0, f) = the current total response (static gains + live dynamic movement).
    State 0..7 = live dynamic movement per band (dB).
*/
class DynamicEqEight final : public ModuleBase
{
public:
    double curveDb (int curve, double freq) const override
    {
        if (curve != 0 || bands[0].freq == nullptr) return 0.0;
        double total = 0.0;
        for (int b = 0; b < kBands; ++b)
        {
            const auto& p = bands[(size_t) b];
            if (p.on->load() < 0.5f) continue;
            const int t = juce::jlimit (0, 5, (int) std::lround (p.type->load()));
            dsp::Svf f;
            const float g = hasGain (t) ? p.gain->load() + telemetry.state[(size_t) b].load() : 0.0f;
            f.setup (sampleRate, p.freq->load(), p.q->load(), svfType (t), g);
            total += f.magnitudeDb (sampleRate, freq);
        }
        return total;
    }

protected:
    void bind (const Getter& get) override
    {
        for (int b = 0; b < kBands; ++b)
        {
            const juce::String k = "b" + juce::String (b + 1) + "_";
            auto g = [&] (const char* s) { return get ((k + s).toRawUTF8()); };
            auto& p = bands[(size_t) b];
            p.freq = g ("freq"); p.gain = g ("gain"); p.q = g ("q"); p.on = g ("on"); p.type = g ("type");
            p.thr = g ("thr"); p.range = g ("range"); p.att = g ("att"); p.rel = g ("rel"); p.dyn = g ("dyn"); p.mode = g ("mode");
        }
        pOut = get ("output");
    }

    void prepare (double, int) override { for (auto& s : st) s.dirty = true; }

    void reset() noexcept override
    {
        for (auto& s : st)
        {
            for (auto& f : s.main) f.reset();
            s.side.reset();
            s.envDb = -120.0f; s.offset = 0.0f; s.dirty = true;
        }
        outSm = -1.0f;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const float outTarget = dsp::dbToGain (pOut->load());
        if (outSm < 0.0f) outSm = outTarget;
        const float outC = dsp::msToCoeff (sampleRate, 10.0f);

        struct Live { bool on, dyn, up; int type; float freq, gain, q, thr, range, aC, rC; };
        std::array<Live, kBands> lv {};
        for (int b = 0; b < kBands; ++b)
        {
            const auto& p = bands[(size_t) b];
            auto& v = lv[(size_t) b];
            v.on = p.on->load() > 0.5f;
            v.type = juce::jlimit (0, 5, (int) std::lround (p.type->load()));
            v.dyn = v.on && p.dyn->load() > 0.5f && hasGain (v.type);
            v.up = p.mode->load() > 0.5f;
            v.freq = p.freq->load(); v.gain = p.gain->load(); v.q = p.q->load();
            v.thr = p.thr->load(); v.range = p.range->load();
            v.aC = dsp::msToCoeff (sampleRate, p.att->load()); v.rC = dsp::msToCoeff (sampleRate, p.rel->load());
            auto& s = st[(size_t) b];
            if (v.freq != s.freq || v.gain != s.gain || v.q != s.q || v.type != s.type)
            {
                s.freq = v.freq; s.gain = v.gain; s.q = v.q; s.type = v.type; s.dirty = true;
                s.side.setup (sampleRate, v.freq, juce::jmax (0.3f, v.q), dsp::Svf::Type::bandpass);
            }
            if (! v.dyn && s.offset != 0.0f) { s.offset = 0.0f; s.dirty = true; }
        }

        for (int i0 = 0; i0 < n; i0 += 16)
        {
            const int m = juce::jmin (16, n - i0);
            for (int b = 0; b < kBands; ++b)
            {
                const auto& v = lv[(size_t) b];
                auto& s = st[(size_t) b];
                if (! v.on) continue;
                if (v.dyn)
                {
                    float peak = 0.0f;
                    for (int i = i0; i < i0 + m; ++i)
                        peak = juce::jmax (peak, std::abs (s.side.process (0.5f * (L[i] + R[i]))));
                    const float db = dsp::gainToDb (peak);
                    const float c = db > s.envDb ? v.aC : v.rC;
                    const float k = std::pow (c, (float) m);           // per-sample coefficient over m samples
                    s.envDb = db + (s.envDb - db) * k;
                    const float over = juce::jlimit (0.0f, v.range, s.envDb - v.thr);
                    const float off = v.up ? over : -over;
                    if (std::abs (off - s.offset) > 0.01f) { s.offset = off; s.dirty = true; }
                }
                if (s.dirty)
                {
                    for (auto& f : s.main) f.setup (sampleRate, v.freq, v.q, svfType (v.type), v.gain + s.offset);
                    s.dirty = false;
                }
                for (int i = i0; i < i0 + m; ++i)
                {
                    L[i] = s.main[0].process (L[i]);
                    R[i] = s.main[1].process (R[i]);
                }
            }
            for (int i = i0; i < i0 + m; ++i)
            {
                outSm = outTarget + (outSm - outTarget) * outC;
                L[i] *= outSm; R[i] *= outSm;
            }
        }
        for (int b = 0; b < kBands; ++b) telemetry.state[(size_t) b].store (st[(size_t) b].offset);
    }

private:
    struct Params
    {
        std::atomic<float>* freq = nullptr; std::atomic<float>* gain = nullptr; std::atomic<float>* q = nullptr;
        std::atomic<float>* on = nullptr;   std::atomic<float>* type = nullptr; std::atomic<float>* thr = nullptr;
        std::atomic<float>* range = nullptr; std::atomic<float>* att = nullptr; std::atomic<float>* rel = nullptr;
        std::atomic<float>* dyn = nullptr;  std::atomic<float>* mode = nullptr;
    };
    struct State
    {
        std::array<dsp::Svf, 2> main;
        dsp::Svf side;
        float freq = -1.0f, gain = 0.0f, q = 0.0f, envDb = -120.0f, offset = 0.0f;
        int type = -1;
        bool dirty = true;
    };
    std::array<Params, kBands> bands;
    std::array<State, kBands> st;
    std::atomic<float>* pOut = nullptr;
    float outSm = -1.0f;
};
}

ModuleInfo makeDynamicEqEight()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 3; m.key = "m03"; m.name = "Dynamic EQ Eight";
    m.plate = "03-Dynamic-EQ-Eight-Original-Faceplate.png";

    // parameter ids must outlive the ModuleInfo (ParamSpec / ControlSpec hold const char*)
    static const std::vector<std::string> ids = [] {
        std::vector<std::string> v;
        for (int b = 1; b <= kBands; ++b)
            for (const char* s : { "freq", "gain", "q", "on", "type", "thr", "range", "att", "rel", "dyn", "mode" })
                v.push_back ("b" + std::to_string (b) + "_" + s);
        return v;
    }();
    auto id = [] (int b, int field) { return ids[(size_t) (b * 11 + field)].c_str(); };

    const float freqs[kBands] = { 60.0f, 150.0f, 400.0f, 1000.0f, 2500.0f, 5000.0f, 8000.0f, 14000.0f };
    const int types[kBands] = { 1, 0, 0, 0, 0, 0, 0, 2 };
    const juce::StringArray typeNames { "Bell", "Low Shelf", "High Shelf", "Low Cut", "High Cut", "Notch" };
    for (int b = 0; b < kBands; ++b)
    {
        const juce::String n = "Band " + juce::String (b + 1) + " ";
        m.params.push_back (f (id (b, 0), n + "Freq", 20.0f, 20000.0f, freqs[b], U::hz, 1000.0f));
        m.params.push_back (f (id (b, 1), n + "Gain", -18.0f, 18.0f, 0.0f, U::db));
        m.params.push_back (f (id (b, 2), n + "Q", 0.1f, 10.0f, 0.71f, U::none, 1.0f));
        m.params.push_back (b_ (id (b, 3), n + "On", true));
        m.params.push_back (c (id (b, 4), n + "Type", typeNames, types[b]));
        m.params.push_back (f (id (b, 5), n + "Threshold", -60.0f, 0.0f, -24.0f, U::db));
        m.params.push_back (f (id (b, 6), n + "Max Range", 0.0f, 18.0f, 6.0f, U::db));
        m.params.push_back (f (id (b, 7), n + "Attack", 0.1f, 200.0f, 10.0f, U::ms, 10.0f));
        m.params.push_back (f (id (b, 8), n + "Release", 5.0f, 2000.0f, 150.0f, U::ms, 150.0f));
        m.params.push_back (b_ (id (b, 9), n + "Dynamic On", false));
        m.params.push_back (c (id (b, 10), n + "Mode", { "Down", "Up" }, 0));
    }
    m.params.push_back (c ("selected", "Selected Band", { "Band 1", "Band 2", "Band 3", "Band 4", "Band 5", "Band 6", "Band 7", "Band 8" }, 0));
    m.params.push_back (f ("output", "Global Output", -24.0f, 12.0f, 0.0f, U::db));
    m.params.push_back (b_ ("bypass", "Bypass", false));

    // knob centres from the painted rings; value boxes from the painted cyan boxes
    const int kx[kBands][3] = { { 55, 119, 181 }, { 259, 323, 387 }, { 463, 527, 588 }, { 668, 733, 794 },
                                { 869, 936, 1002 }, { 1074, 1142, 1203 }, { 1280, 1342, 1410 }, { 1484, 1551, 1612 } };
    const int ky[kBands][3] = { { 553, 551, 553 }, { 553, 553, 554 }, { 554, 551, 553 }, { 554, 554, 551 },
                                { 551, 553, 554 }, { 554, 553, 553 }, { 555, 554, 551 }, { 554, 553, 555 } };
    const juce::Rectangle<int> boxes[kBands][3] = {
        { { 31, 592, 50, 29 }, { 92, 592, 53, 29 }, { 157, 593, 50, 28 } },     { { 236, 592, 49, 29 }, { 298, 592, 52, 29 }, { 362, 592, 51, 29 } },
        { { 441, 593, 48, 27 }, { 501, 592, 53, 29 }, { 566, 592, 51, 29 } },   { { 645, 592, 49, 29 }, { 706, 592, 52, 29 }, { 770, 592, 51, 29 } },
        { { 851, 592, 49, 29 }, { 912, 592, 52, 29 }, { 976, 593, 51, 27 } },   { { 1056, 592, 49, 29 }, { 1117, 592, 51, 29 }, { 1180, 592, 52, 29 } },
        { { 1261, 592, 49, 29 }, { 1323, 592, 52, 29 }, { 1387, 593, 50, 27 } }, { { 1465, 592, 50, 29 }, { 1527, 592, 52, 29 }, { 1592, 592, 51, 29 } } };
    const auto amber = juce::Colour (0xffff8a1e), green = juce::Colour (0xff3bff8a);
    for (int b = 0; b < kBands; ++b)
    {
        for (int k = 0; k < 3; ++k)
            m.controls.push_back (ctl::knob (id (b, k), kx[b][k], ky[b][k], 34, boxes[b][k]));
        const int ox = (int) std::lround (204.2 * b);
        m.controls.push_back (ctl::toggle (id (b, 3), { 35 + ox, 630, 89, 41 }, green));
        m.controls.push_back (ctl::combo (id (b, 4), { 132 + ox, 630, 83, 41 }));
        const int sx = (int) std::lround (88 + 189.4 * b);
        m.controls.push_back (ctl::radio ("selected", b, { sx, 390, 170, 38 }, amber));
    }
    for (auto&& cs : std::initializer_list<ControlSpec> {
             ctl::selected (ctl::knob ("b#_thr", 419, 807, 47, { 369, 849, 107, 29 }), "selected"),
             ctl::selected (ctl::knob ("b#_range", 635, 810, 47, { 583, 849, 110, 30 }), "selected"),
             ctl::selected (ctl::knob ("b#_att", 853, 807, 47, { 802, 849, 110, 30 }), "selected"),
             ctl::selected (ctl::knob ("b#_rel", 1073, 806, 47, { 1019, 849, 108, 30 }), "selected"),
             ctl::selected (ctl::toggle ("b#_dyn", { 1212, 763, 137, 37 }, green), "selected"),
             ctl::selected (ctl::combo ("b#_mode", { 1252, 832, 98, 37 }), "selected"),
             ctl::knob ("output", 1514, 776, 42, { 1474, 822, 90, 27 }),
             ctl::toggle ("bypass", { 1436, 856, 128, 39 }, juce::Colour (0xffff3b3b)),
             ctl::display (C::Display::curveWithSpectrumMid, { 243, 150, 1233, 202 }),
             ctl::meter (C::MeterSource::inL,  { 71, 186, 20, 165 }),
             ctl::meter (C::MeterSource::inR,  { 108, 186, 20, 165 }),
             ctl::meter (C::MeterSource::outL, { 1543, 185, 20, 166 }),
             ctl::meter (C::MeterSource::outR, { 1580, 186, 20, 165 }),
             ctl::presetsZone ({ 70, 53, 204, 48 }),
             ctl::presetSave ({ 1331, 53, 130, 48 }),
             ctl::closeZone ({ 1480, 53, 124, 48 }) })
        m.controls.push_back (cs);

    m.factoryPresets = {
        { "Init", {} },
        { "Vocal De-Harsh", { { "b5_freq", 3200.0f }, { "b5_q", 2.0f }, { "b5_dyn", 1.0f }, { "b5_thr", -30.0f }, { "b5_range", 6.0f },
                              { "b6_freq", 6500.0f }, { "b6_q", 3.0f }, { "b6_dyn", 1.0f }, { "b6_thr", -32.0f }, { "b6_range", 8.0f }, { "selected", 4.0f } } },
        { "Tame Boomy Low End", { { "b2_freq", 180.0f }, { "b2_q", 1.4f }, { "b2_dyn", 1.0f }, { "b2_thr", -24.0f }, { "b2_range", 6.0f }, { "selected", 1.0f } } },
        { "Kick / Bass Duck", { { "b1_type", 0.0f }, { "b1_freq", 70.0f }, { "b1_q", 1.0f }, { "b1_dyn", 1.0f }, { "b1_thr", -20.0f }, { "b1_range", 5.0f } } },
        { "Air Lift When Loud", { { "b8_gain", 0.0f }, { "b8_dyn", 1.0f }, { "b8_mode", 1.0f }, { "b8_thr", -36.0f }, { "b8_range", 4.0f }, { "selected", 7.0f } } },
        { "Mud Cut + Clean Lows", { { "b1_type", 3.0f }, { "b1_freq", 30.0f }, { "b3_freq", 320.0f }, { "b3_gain", -3.0f }, { "b3_q", 1.2f } } },
        // Suno / AI-music artifact presets (see docs/SUNO-PRESETS.md)
        { "Suno: Cymbal Tame", { { "b1_type", 3.0f }, { "b1_freq", 25.0f },
                                 { "b6_freq", 7500.0f }, { "b6_q", 1.4f }, { "b6_dyn", 1.0f }, { "b6_thr", -36.0f }, { "b6_range", 5.0f }, { "b6_att", 3.0f }, { "b6_rel", 90.0f },
                                 { "b7_freq", 11500.0f }, { "b7_q", 1.2f }, { "b7_dyn", 1.0f }, { "b7_thr", -40.0f }, { "b7_range", 4.0f }, { "b7_att", 2.0f }, { "b7_rel", 80.0f }, { "selected", 5.0f } } },
        { "Suno: Cymbal Tame Strong", { { "b1_type", 3.0f }, { "b1_freq", 28.0f },
                                 { "b6_freq", 7000.0f }, { "b6_q", 1.2f }, { "b6_dyn", 1.0f }, { "b6_thr", -42.0f }, { "b6_range", 8.0f }, { "b6_att", 2.0f }, { "b6_rel", 80.0f },
                                 { "b7_freq", 11000.0f }, { "b7_q", 1.0f }, { "b7_dyn", 1.0f }, { "b7_thr", -46.0f }, { "b7_range", 7.0f }, { "b7_att", 2.0f }, { "b7_rel", 70.0f }, { "selected", 5.0f } } },
        { "Suno: Vocal Ring (dynamic)", { { "b4_freq", 2500.0f }, { "b4_q", 2.0f }, { "b4_dyn", 1.0f }, { "b4_thr", -30.0f }, { "b4_range", 4.0f }, { "b4_att", 2.0f }, { "b4_rel", 70.0f },
                                          { "b5_freq", 3600.0f }, { "b5_q", 2.0f }, { "b5_dyn", 1.0f }, { "b5_thr", -32.0f }, { "b5_range", 5.0f }, { "b5_att", 2.0f }, { "b5_rel", 70.0f },
                                          { "b6_freq", 5200.0f }, { "b6_q", 2.0f }, { "b6_dyn", 1.0f }, { "b6_thr", -34.0f }, { "b6_range", 4.0f }, { "b6_att", 2.0f }, { "b6_rel", 70.0f }, { "selected", 4.0f } } },
        { "Suno: Mix Clean-Up", { { "b1_type", 3.0f }, { "b1_freq", 28.0f }, { "b3_freq", 300.0f }, { "b3_gain", -2.5f }, { "b3_q", 1.3f },
                                  { "b4_freq", 3200.0f }, { "b4_q", 2.0f }, { "b4_dyn", 1.0f }, { "b4_thr", -32.0f }, { "b4_range", 4.0f }, { "b4_att", 2.0f }, { "b4_rel", 70.0f },
                                  { "b6_freq", 7500.0f }, { "b6_q", 1.4f }, { "b6_dyn", 1.0f }, { "b6_thr", -36.0f }, { "b6_range", 5.0f }, { "b6_att", 3.0f }, { "b6_rel", 90.0f },
                                  { "b7_freq", 11500.0f }, { "b7_q", 1.2f }, { "b7_dyn", 1.0f }, { "b7_thr", -40.0f }, { "b7_range", 4.0f }, { "b7_att", 2.0f }, { "b7_rel", 80.0f } } },
        { "Suno: Harsh Chorus", { { "b4_freq", 3000.0f }, { "b4_q", 1.5f }, { "b4_dyn", 1.0f }, { "b4_thr", -28.0f }, { "b4_range", 5.0f }, { "b4_att", 3.0f }, { "b4_rel", 100.0f },
                                  { "b5_freq", 4800.0f }, { "b5_q", 1.5f }, { "b5_dyn", 1.0f }, { "b5_thr", -30.0f }, { "b5_range", 5.0f }, { "b5_att", 3.0f }, { "b5_rel", 100.0f },
                                  { "b6_freq", 7500.0f }, { "b6_q", 1.4f }, { "b6_dyn", 1.0f }, { "b6_thr", -34.0f }, { "b6_range", 5.0f }, { "b6_att", 3.0f }, { "b6_rel", 90.0f }, { "selected", 3.0f } } },
        { "Suno: Rumble + Mud", { { "b1_type", 3.0f }, { "b1_freq", 32.0f }, { "b2_freq", 170.0f }, { "b2_q", 1.4f }, { "b2_dyn", 1.0f }, { "b2_thr", -22.0f }, { "b2_range", 5.0f }, { "b2_att", 20.0f }, { "b2_rel", 160.0f },
                                  { "b3_freq", 320.0f }, { "b3_gain", -2.5f }, { "b3_q", 1.3f }, { "selected", 1.0f } } },
        { "Suno: Vocal Stem", { { "b1_type", 3.0f }, { "b1_freq", 95.0f }, { "b3_freq", 280.0f }, { "b3_gain", -2.5f }, { "b3_q", 1.3f },
                                { "b4_freq", 3200.0f }, { "b4_q", 2.0f }, { "b4_dyn", 1.0f }, { "b4_thr", -32.0f }, { "b4_range", 4.5f }, { "b4_att", 2.0f }, { "b4_rel", 70.0f },
                                { "b5_freq", 6500.0f }, { "b5_q", 2.0f }, { "b5_dyn", 1.0f }, { "b5_thr", -32.0f }, { "b5_range", 4.5f }, { "b5_att", 2.0f }, { "b5_rel", 70.0f }, { "selected", 3.0f } } },
        { "Suno: Bass Stem", { { "b1_type", 3.0f }, { "b1_freq", 28.0f }, { "b3_freq", 250.0f }, { "b3_gain", -2.5f }, { "b3_q", 1.3f }, { "b8_type", 4.0f }, { "b8_freq", 5000.0f } } },
        { "Suno: Hats & Sibilance", { { "b5_freq", 6500.0f }, { "b5_q", 2.5f }, { "b5_dyn", 1.0f }, { "b5_thr", -34.0f }, { "b5_range", 6.0f }, { "b5_att", 1.0f }, { "b5_rel", 60.0f },
                                      { "b7_freq", 10000.0f }, { "b7_q", 1.5f }, { "b7_dyn", 1.0f }, { "b7_thr", -40.0f }, { "b7_range", 5.0f }, { "b7_att", 1.0f }, { "b7_rel", 60.0f }, { "selected", 4.0f } } } };
    m.create = [] { return std::unique_ptr<ModuleBase> (new DynamicEqEight()); };
    return m;
}
} // namespace hem
