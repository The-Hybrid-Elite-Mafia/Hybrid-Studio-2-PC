#include "ModuleBase.h"
#include "ModuleMakers.h"

namespace hem
{
namespace
{
constexpr int kBands = 4;

/**
    4-band stereo imager.
    Split: the same phase-compensated LR4 tree as Multiband Dynamics
           (LR4 @ x2; low half -> AP@x3 -> LR4@x1; high half -> AP@x1 -> LR4@x3),
           so with all bands at 100 % width / 0 dB the output is an allpass of the input.
    Per band: M/S -> S * Width (0..200 %) -> L/R -> Output gain. Band On = off passes the band
              untouched; Solo isolates bands. Width/gain are smoothed (20 ms).
    Per-band audio (post-processing) feeds the 4 vectorscopes through the aux FIFO
    (8 channels, written only while the plate is open). Zero latency.
*/
class MultibandImager final : public ModuleBase
{
public:
    MultibandImager() { setAuxChannels (2 * kBands); }

protected:
    void bind (const Getter& get) override
    {
        pX[0] = get ("xover1"); pX[1] = get ("xover2"); pX[2] = get ("xover3");
        static const char* ids[kBands][4] = { { "b1_width", "b1_output", "b1_on", "b1_solo" },
                                              { "b2_width", "b2_output", "b2_on", "b2_solo" },
                                              { "b3_width", "b3_output", "b3_on", "b3_solo" },
                                              { "b4_width", "b4_output", "b4_on", "b4_solo" } };
        for (int b = 0; b < kBands; ++b)
        {
            band[(size_t) b].width = get (ids[b][0]); band[(size_t) b].output = get (ids[b][1]);
            band[(size_t) b].on = get (ids[b][2]); band[(size_t) b].solo = get (ids[b][3]);
        }
        pMaster = get ("master");
    }

    void prepare (double fs, int maxBlockSize) override
    {
        cached = { -1.0f, -1.0f, -1.0f };
        for (auto& b : band) { b.w.reset (fs, 0.02); b.g.reset (fs, 0.02); }
        master.reset (fs, 0.02);
        auxScratch.setSize (2 * kBands, maxBlockSize, false, true, false);
    }

    void reset() noexcept override
    {
        for (auto& c : chans) { c.split2.reset(); c.split1.reset(); c.split3.reset(); c.ap1.reset(); c.ap3.reset(); }
        for (auto& b : band)
        {
            b.w.setCurrentAndTargetValue (b.width->load() * 0.01f);
            b.g.setCurrentAndTargetValue (dsp::dbToGain (b.output->load()));
        }
        master.setCurrentAndTargetValue (dsp::dbToGain (pMaster->load()));
    }

    void process (float* L, float* R, int n) noexcept override
    {
        updateCrossovers();
        bool anySolo = false;
        for (auto& b : band) anySolo = anySolo || b.solo->load() > 0.5f;
        std::array<bool, kBands> on {}, audible {};
        for (int b = 0; b < kBands; ++b)
        {
            auto& bs = band[(size_t) b];
            on[(size_t) b] = bs.on->load() > 0.5f;
            audible[(size_t) b] = ! anySolo || bs.solo->load() > 0.5f;
            bs.w.setTargetValue (bs.width->load() * 0.01f);
            bs.g.setTargetValue (dsp::dbToGain (bs.output->load()));
        }
        master.setTargetValue (dsp::dbToGain (pMaster->load()));

        const bool feedScopes = uiListening.load (std::memory_order_relaxed);
        for (int i = 0; i < n; ++i)
        {
            float bl[kBands], br[kBands];
            split (chans[0], L[i], bl);
            split (chans[1], R[i], br);

            float outL = 0.0f, outR = 0.0f;
            for (int b = 0; b < kBands; ++b)
            {
                auto& bs = band[(size_t) b];
                const float w = bs.w.getNextValue(), g = bs.g.getNextValue();
                float l = bl[b], r = br[b];
                if (on[(size_t) b])
                {
                    const float mid = 0.5f * (l + r), side = 0.5f * (l - r) * w;
                    l = (mid + side) * g;
                    r = (mid - side) * g;
                }
                if (feedScopes)
                {
                    auxScratch.setSample (2 * b, i, l);
                    auxScratch.setSample (2 * b + 1, i, r);
                }
                if (audible[(size_t) b]) { outL += l; outR += r; }
            }
            const float mg = master.getNextValue();
            L[i] = outL * mg;
            R[i] = outR * mg;
        }

        if (feedScopes)
        {
            const float* ch[2 * kBands];
            for (int c = 0; c < 2 * kBands; ++c) ch[c] = auxScratch.getReadPointer (c);
            pushAux (ch, n);
        }
    }

private:
    struct Chan { dsp::LR4 split2, split1, split3; dsp::LR4Allpass ap1, ap3; };
    struct Band
    {
        std::atomic<float>* width = nullptr; std::atomic<float>* output = nullptr;
        std::atomic<float>* on = nullptr; std::atomic<float>* solo = nullptr;
        juce::SmoothedValue<float> w, g;
    };

    void updateCrossovers() noexcept
    {
        float x1 = pX[0]->load(), x2 = pX[1]->load(), x3 = pX[2]->load();
        x2 = juce::jmax (x2, x1 * 1.26f);
        x3 = juce::jmax (x3, x2 * 1.26f);
        const std::array<float, 3> now { x1, x2, x3 };
        if (now == cached) return;
        cached = now;
        for (auto& c : chans)
        {
            c.split1.setup (sampleRate, x1); c.split2.setup (sampleRate, x2); c.split3.setup (sampleRate, x3);
            c.ap1.setup (sampleRate, x1); c.ap3.setup (sampleRate, x3);
        }
    }

    static void split (Chan& c, float x, float* out) noexcept
    {
        float lo, hi;
        c.split2.split (x, lo, hi);
        c.split1.split (c.ap3.process (lo), out[0], out[1]);
        c.split3.split (c.ap1.process (hi), out[2], out[3]);
    }

    std::array<std::atomic<float>*, 3> pX {};
    std::array<Band, kBands> band;
    std::atomic<float>* pMaster = nullptr;
    juce::SmoothedValue<float> master;
    std::array<Chan, 2> chans;
    std::array<float, 3> cached { -1.0f, -1.0f, -1.0f };
    juce::AudioBuffer<float> auxScratch;
};
}

ModuleInfo makeMultibandImager()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 14; m.key = "m14"; m.name = "Multiband Imager";
    m.plate = "14-Multiband-Imager-Original-Faceplate.png";
    m.params = {
        f ("xover1", "Low / Mid", 40.0f, 1000.0f, 150.0f, U::hz, 150.0f),
        f ("xover2", "Mid / High Mid", 200.0f, 6000.0f, 1200.0f, U::hz, 1200.0f),
        f ("xover3", "High Mid / High", 1000.0f, 16000.0f, 6000.0f, U::hz, 6000.0f) };
    static const char* ids[kBands][4] = { { "b1_width", "b1_output", "b1_on", "b1_solo" },
                                          { "b2_width", "b2_output", "b2_on", "b2_solo" },
                                          { "b3_width", "b3_output", "b3_on", "b3_solo" },
                                          { "b4_width", "b4_output", "b4_on", "b4_solo" } };
    const char* names[] = { "Low", "Low Mid", "High Mid", "High" };
    for (int b = 0; b < kBands; ++b)
    {
        const juce::String nm (names[b]);
        m.params.push_back (f (ids[b][0], nm + " Width", 0.0f, 200.0f, 100.0f, U::percent));
        m.params.push_back (f (ids[b][1], nm + " Output", -24.0f, 12.0f, 0.0f, U::db));
        m.params.push_back (b_ (ids[b][2], nm + " Band On", true));
        m.params.push_back (b_ (ids[b][3], nm + " Solo", false));
    }
    m.params.push_back (f ("master", "Master Output", -24.0f, 12.0f, 0.0f, U::db));
    m.params.push_back (b_ ("bypass", "Bypass", false));

    m.controls = {
        ctl::knob ("xover1", 482, 300, 72, { 423, 368, 129, 30 }),
        ctl::knob ("xover2", 835, 297, 72, { 768, 369, 131, 29 }),
        ctl::knob ("xover3", 1179, 300, 72, { 1118, 369, 130, 29 }),
        ctl::knob ("master", 1546, 688, 82, { 1479, 758, 136, 35 }),
        ctl::toggle ("bypass", { 1476, 818, 144, 50 }, juce::Colour (0xffff3b3b)),
        ctl::meter (C::MeterSource::inL,  { 88, 156, 21, 302 }),
        ctl::meter (C::MeterSource::inR,  { 146, 156, 21, 302 }),
        ctl::meter (C::MeterSource::outL, { 1505, 156, 21, 302 }),
        ctl::meter (C::MeterSource::outR, { 1561, 156, 22, 302 }) };

    const int widthX[kBands] = { 320, 621, 920, 1218 }, outX[kBands] = { 448, 748, 1048, 1348 };
    const int wBoxX[kBands] = { 270, 570, 869, 1167 }, oBoxX[kBands] = { 398, 696, 998, 1295 };
    const int onX[kBands] = { 265, 565, 864, 1163 }, soloX[kBands] = { 396, 694, 993, 1292 };
    const int scopeX[kBands] = { 270, 569, 868, 1167 };
    for (int b = 0; b < kBands; ++b)
    {
        m.controls.push_back (ctl::knob (ids[b][0], widthX[b], 737, 58, { wBoxX[b], 791, 106, 27 }));
        m.controls.push_back (ctl::knob (ids[b][1], outX[b], 737, 58, { oBoxX[b], 791, 104, 27 }));
        m.controls.push_back (ctl::toggle (ids[b][2], { onX[b], 830, 114, 40 }, juce::Colour (0xff3bff7a)));
        m.controls.push_back (ctl::toggle (ids[b][3], { soloX[b], 830, 110, 40 }, juce::Colour (0xfff5c44a)));
        m.controls.push_back (ctl::display (C::Display::bandGoniometer, { scopeX[b], 492, 232, 152 }, b));
    }
    m.create = [] { return std::unique_ptr<ModuleBase> (new MultibandImager()); };
    return m;
}
} // namespace hem
