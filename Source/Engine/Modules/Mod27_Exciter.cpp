#include "ModuleBase.h"
#include "ModuleMakers.h"

namespace hem
{
namespace
{
constexpr int kBands = 3;

/**
    3-band harmonic exciter.
    Split: LR4 @ Low/Mid and Mid/High (with allpass phase compensation on the low band),
           so the band sum is flat when nothing is added.
    Per band: harmonics h = shape(d*x)/d - x, with d = 1 + 9*Amount and
              shape(v) = tanh(v) + 0.5*Amount*v^2/(1+v^2)   (odd harmonics from tanh, even from the
              bounded square term); the DC the square term creates is removed by a 10 Hz DC blocker.
              band out = x + Mix * h * 2.
    Amount = 0 adds nothing (bit-transparent band). Solo / Band On per band.
    Harmonic Activity LED = RMS of added harmonics per band. Zero latency.
*/
class Exciter final : public ModuleBase
{
protected:
    void bind (const Getter& get) override
    {
        pX1 = get ("xover1"); pX2 = get ("xover2"); pOut = get ("output");
        const char* ids[kBands][4] = { { "low_amount", "low_mix", "low_on", "low_solo" },
                                       { "mid_amount", "mid_mix", "mid_on", "mid_solo" },
                                       { "high_amount", "high_mix", "high_on", "high_solo" } };
        for (int b = 0; b < kBands; ++b)
        {
            band[(size_t) b].amount = get (ids[b][0]); band[(size_t) b].mix = get (ids[b][1]);
            band[(size_t) b].on = get (ids[b][2]); band[(size_t) b].solo = get (ids[b][3]);
        }
    }

    void prepare (double fs, int) override
    {
        built = { -1.0f, -1.0f };
        outGain.reset (fs, 0.02);
        dcR = (float) std::exp (-2.0 * juce::MathConstants<double>::pi * 10.0 / fs);
    }

    void reset() noexcept override
    {
        for (auto& c : chans) { c.s1.reset(); c.s2.reset(); c.ap2.reset(); c.dc = {}; }
        outGain.setCurrentAndTargetValue (dsp::dbToGain (pOut->load()));
    }

    void process (float* L, float* R, int n) noexcept override
    {
        float x1 = pX1->load(), x2 = juce::jmax (pX2->load(), pX1->load() * 1.5f);
        const std::array<float, 2> now { x1, x2 };
        if (now != built)
        {
            built = now;
            for (auto& c : chans) { c.s1.setup (sampleRate, x1); c.s2.setup (sampleRate, x2); c.ap2.setup (sampleRate, x2); }
        }

        bool anySolo = false;
        for (auto& b : band) anySolo = anySolo || b.solo->load() > 0.5f;
        struct Rt { float d, amt, mix; bool active, audible; };
        std::array<Rt, kBands> rt {};
        for (int b = 0; b < kBands; ++b)
        {
            const float amt = band[(size_t) b].amount->load() * 0.01f;
            rt[(size_t) b] = { 1.0f + 9.0f * amt, amt, band[(size_t) b].mix->load() * 0.01f,
                               band[(size_t) b].on->load() > 0.5f && amt > 0.0f,
                               ! anySolo || band[(size_t) b].solo->load() > 0.5f };
        }
        outGain.setTargetValue (dsp::dbToGain (pOut->load()));

        std::array<double, kBands> energy {};
        float* io[2] = { L, R };
        for (int i = 0; i < n; ++i)
        {
            const float g = outGain.getNextValue();
            for (int c = 0; c < 2; ++c)
            {
                auto& ch = chans[(size_t) c];
                float lo, rest, mid, hi;
                ch.s1.split (io[c][i], lo, rest);
                lo = ch.ap2.process (lo);
                ch.s2.split (rest, mid, hi);
                float bandsIn[kBands] = { lo, mid, hi };

                float sum = 0.0f;
                for (int b = 0; b < kBands; ++b)
                {
                    const auto& r = rt[(size_t) b];
                    float y = bandsIn[b];
                    if (r.active)
                    {
                        const float v = r.d * y;
                        const float shaped = std::tanh (v) + 0.5f * r.amt * v * v / (1.0f + v * v);
                        float h = shaped / r.d - y;
                        auto& dc = ch.dc[(size_t) b];
                        const float hb = h - dc.x1 + dcR * dc.y1;   // DC blocker on the generated harmonics
                        dc.x1 = h; dc.y1 = hb; h = hb;
                        energy[(size_t) b] += (double) h * h;
                        y += r.mix * h * 2.0f;
                    }
                    if (r.audible) sum += y;
                }
                io[c][i] = sum * g;
            }
        }

        for (int b = 0; b < kBands; ++b)
            telemetry.state[(size_t) b].store ((float) std::sqrt (energy[(size_t) b] / (2.0 * juce::jmax (1, n))));
    }

private:
    struct Dc { float x1 = 0.0f, y1 = 0.0f; };
    struct Chan { dsp::LR4 s1, s2; dsp::LR4Allpass ap2; std::array<Dc, kBands> dc {}; };
    struct Band { std::atomic<float>* amount = nullptr; std::atomic<float>* mix = nullptr; std::atomic<float>* on = nullptr; std::atomic<float>* solo = nullptr; };
    std::array<Chan, 2> chans;
    std::array<Band, kBands> band;
    std::atomic<float>* pX1 = nullptr; std::atomic<float>* pX2 = nullptr; std::atomic<float>* pOut = nullptr;
    juce::SmoothedValue<float> outGain;
    float dcR = 0.999f;
    std::array<float, 2> built { -1.0f, -1.0f };
};
}

ModuleInfo makeExciter()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 27; m.key = "m27"; m.name = "Exciter";
    m.plate = "27-Exciter-Original-Faceplate.png";
    m.params = {
        f ("low_amount", "Low Amount", 0.0f, 100.0f, 0.0f, U::percent),
        f ("low_mix", "Low Mix", 0.0f, 100.0f, 50.0f, U::percent),
        b_ ("low_on", "Low Band On", true),
        b_ ("low_solo", "Low Solo", false),
        f ("mid_amount", "Mid Amount", 0.0f, 100.0f, 0.0f, U::percent),
        f ("mid_mix", "Mid Mix", 0.0f, 100.0f, 50.0f, U::percent),
        b_ ("mid_on", "Mid Band On", true),
        b_ ("mid_solo", "Mid Solo", false),
        f ("high_amount", "High Amount", 0.0f, 100.0f, 0.0f, U::percent),
        f ("high_mix", "High Mix", 0.0f, 100.0f, 50.0f, U::percent),
        b_ ("high_on", "High Band On", true),
        b_ ("high_solo", "High Solo", false),
        f ("xover1", "Low / Mid", 50.0f, 2000.0f, 300.0f, U::hz, 300.0f),
        f ("xover2", "Mid / High", 1000.0f, 12000.0f, 4000.0f, U::hz, 4000.0f),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        b_ ("bypass", "Bypass", false) };
    m.controls = {
        ctl::knob ("low_amount",  141, 560, 70, { 79, 624, 125, 36 }),
        ctl::knob ("low_mix",     330, 561, 70, { 268, 624, 125, 36 }),
        ctl::knob ("mid_amount",  679, 563, 70, { 617, 624, 123, 36 }),
        ctl::knob ("mid_mix",     858, 560, 70, { 797, 624, 121, 36 }),
        ctl::knob ("high_amount", 1205, 563, 70, { 1141, 624, 123, 36 }),
        ctl::knob ("high_mix",    1382, 559, 70, { 1324, 624, 122, 36 }),
        ctl::knob ("xover1", 640, 817, 66, { 573, 865, 141, 36 }),
        ctl::knob ("xover2", 1025, 815, 66, { 956, 865, 141, 36 }),
        ctl::knob ("output", 1377, 801, 68, { 1313, 865, 133, 36 }),
        ctl::toggle ("low_on",   { 438, 474, 102, 42 }, juce::Colour (0xff3bff7a)),
        ctl::toggle ("low_solo", { 438, 532, 102, 42 }, juce::Colour (0xfff5c44a)),
        ctl::toggle ("mid_on",   { 957, 474, 102, 42 }, juce::Colour (0xff3bff7a)),
        ctl::toggle ("mid_solo", { 957, 532, 102, 42 }, juce::Colour (0xfff5c44a)),
        ctl::toggle ("high_on",  { 1489, 474, 108, 42 }, juce::Colour (0xff3bff7a)),
        ctl::toggle ("high_solo",{ 1489, 532, 108, 42 }, juce::Colour (0xfff5c44a)),
        ctl::toggle ("bypass",   { 1487, 780, 124, 54 }, juce::Colour (0xffff3b3b)),
        ctl::led (0, 488, 643, 13, juce::Colour (0xffff8a1e), 60.0f),
        ctl::led (1, 1008, 643, 13, juce::Colour (0xffff8a1e), 60.0f),
        ctl::led (2, 1544, 643, 13, juce::Colour (0xffff8a1e), 60.0f),
        ctl::display (C::Display::spectrum, { 258, 194, 1184, 168 }),
        ctl::meter (C::MeterSource::inL,  { 89, 188, 19, 172 }),
        ctl::meter (C::MeterSource::inR,  { 135, 189, 19, 171 }),
        ctl::meter (C::MeterSource::outL, { 1518, 188, 18, 172 }),
        ctl::meter (C::MeterSource::outR, { 1563, 188, 19, 172 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new Exciter()); };
    return m;
}
} // namespace hem
