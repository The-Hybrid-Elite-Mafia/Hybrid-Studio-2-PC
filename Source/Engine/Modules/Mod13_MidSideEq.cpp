#include "ModuleBase.h"
#include "ModuleMakers.h"

namespace hem
{
namespace
{
constexpr int kBandsPerChannel = 5;
const char* const kTypes[] = { "Bell", "Low Shelf", "High Shelf", "Low Cut", "High Cut" };

dsp::Svf::Type toSvf (int t)
{
    switch (t)
    {
        case 1:  return dsp::Svf::Type::lowShelf;
        case 2:  return dsp::Svf::Type::highShelf;
        case 3:  return dsp::Svf::Type::highpass;
        case 4:  return dsp::Svf::Type::lowpass;
        default: return dsp::Svf::Type::peak;
    }
}

/**
    M = (L+R)/2, S = (L-R)/2 -> 5 TPT-SVF bands on each -> S * Width -> solo -> L = M+S, R = M-S.
    Band coefficients are rebuilt only when that band's freq/gain/Q/type changes.
    Mid Solo outputs M on both sides; Side Solo outputs S / -S. Zero latency.
*/
class MidSideEq final : public ModuleBase
{
public:
    double curveDb (int which, double freq) const override
    {
        double db = 0.0;
        for (int b = 0; b < kBandsPerChannel; ++b)
        {
            const auto& p = params[(size_t) which][(size_t) b];
            if (p.on->load() < 0.5f) continue;
            dsp::Svf f;
            f.setup (sampleRate, p.freq->load(), p.q->load(), toSvf ((int) p.type->load()), p.gain->load());
            db += f.magnitudeDb (sampleRate, freq);
        }
        return db;
    }

protected:
    void bind (const Getter& get) override
    {
        for (int c = 0; c < 2; ++c)
            for (int b = 0; b < kBandsPerChannel; ++b)
            {
                const juce::String p = juce::String (c == 0 ? "m" : "s") + juce::String (b + 1) + "_";
                auto& bp = params[(size_t) c][(size_t) b];
                bp.freq = get ((p + "freq").toRawUTF8()); bp.gain = get ((p + "gain").toRawUTF8());
                bp.q = get ((p + "q").toRawUTF8()); bp.on = get ((p + "on").toRawUTF8()); bp.type = get ((p + "type").toRawUTF8());
            }
        pWidth = get ("width"); pMidSolo = get ("midSolo"); pSideSolo = get ("sideSolo"); pOut = get ("output");
    }

    void prepare (double fs, int) override
    {
        for (auto& c : cache) for (auto& b : c) b.fill (-1.0e9f);
        width.reset (fs, 0.02); out.reset (fs, 0.02);
    }

    void reset() noexcept override
    {
        for (auto& c : filters) for (auto& f : c) f.reset();
        width.setCurrentAndTargetValue (pWidth->load() * 0.01f);
        out.setCurrentAndTargetValue (dsp::dbToGain (pOut->load()));
    }

    void process (float* L, float* R, int n) noexcept override
    {
        std::array<std::array<bool, kBandsPerChannel>, 2> on {};
        for (int c = 0; c < 2; ++c)
            for (int b = 0; b < kBandsPerChannel; ++b)
            {
                const auto& p = params[(size_t) c][(size_t) b];
                const std::array<float, 4> now { p.freq->load(), p.gain->load(), p.q->load(), p.type->load() };
                if (now != cache[(size_t) c][(size_t) b])
                {
                    cache[(size_t) c][(size_t) b] = now;
                    filters[(size_t) c][(size_t) b].setup (sampleRate, now[0], now[2], toSvf ((int) now[3]), now[1]);
                }
                on[(size_t) c][(size_t) b] = p.on->load() > 0.5f;
            }

        width.setTargetValue (pWidth->load() * 0.01f);
        out.setTargetValue (dsp::dbToGain (pOut->load()));
        const bool midSolo = pMidSolo->load() > 0.5f, sideSolo = pSideSolo->load() > 0.5f;

        for (int i = 0; i < n; ++i)
        {
            float m = 0.5f * (L[i] + R[i]);
            float s = 0.5f * (L[i] - R[i]);
            for (int b = 0; b < kBandsPerChannel; ++b)
            {
                if (on[0][(size_t) b]) m = filters[0][(size_t) b].process (m);
                if (on[1][(size_t) b]) s = filters[1][(size_t) b].process (s);
            }
            s *= width.getNextValue();
            const float g = out.getNextValue();
            if (midSolo && ! sideSolo)      { L[i] = m * g; R[i] = m * g; }
            else if (sideSolo && ! midSolo) { L[i] = s * g; R[i] = -s * g; }
            else                            { L[i] = (m + s) * g; R[i] = (m - s) * g; }
        }
    }

private:
    struct BandParams
    {
        std::atomic<float>* freq = nullptr; std::atomic<float>* gain = nullptr; std::atomic<float>* q = nullptr;
        std::atomic<float>* on = nullptr; std::atomic<float>* type = nullptr;
    };
    std::array<std::array<BandParams, kBandsPerChannel>, 2> params;
    std::array<std::array<dsp::Svf, kBandsPerChannel>, 2> filters;
    std::array<std::array<std::array<float, 4>, kBandsPerChannel>, 2> cache {};
    std::atomic<float>* pWidth = nullptr; std::atomic<float>* pMidSolo = nullptr;
    std::atomic<float>* pSideSolo = nullptr; std::atomic<float>* pOut = nullptr;
    juce::SmoothedValue<float> width, out;
};
}

ModuleInfo makeMidSideEq()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 13; m.key = "m13"; m.name = "Mid/Side EQ";
    m.plate = "13-Mid-Side-EQ-Original-Faceplate.png";

    static const char* ids[2][kBandsPerChannel][5];
    static std::vector<std::string> store;
    if (store.empty())
    {
        store.reserve (2 * kBandsPerChannel * 5);
        for (int c = 0; c < 2; ++c)
            for (int b = 0; b < kBandsPerChannel; ++b)
                for (int k = 0; k < 5; ++k)
                {
                    static const char* suffix[] = { "freq", "gain", "q", "on", "type" };
                    store.push_back (std::string (c == 0 ? "m" : "s") + std::to_string (b + 1) + "_" + suffix[k]);
                }
        for (int c = 0; c < 2; ++c)
            for (int b = 0; b < kBandsPerChannel; ++b)
                for (int k = 0; k < 5; ++k)
                    ids[c][b][k] = store[(size_t) ((c * kBandsPerChannel + b) * 5 + k)].c_str();
    }

    const float defFreq[] = { 80.0f, 250.0f, 1000.0f, 4000.0f, 12000.0f };
    const int defType[] = { 1, 0, 0, 0, 2 };
    for (int c = 0; c < 2; ++c)
        for (int b = 0; b < kBandsPerChannel; ++b)
        {
            const juce::String nm = juce::String (c == 0 ? "Mid " : "Side ") + juce::String (b + 1);
            m.params.push_back (f (ids[c][b][0], nm + " Freq", 20.0f, 20000.0f, defFreq[b], U::hz, 1000.0f));
            m.params.push_back (f (ids[c][b][1], nm + " Gain", -18.0f, 18.0f, 0.0f, U::db));
            m.params.push_back (f (ids[c][b][2], nm + " Q", 0.2f, 10.0f, 0.7f, U::none, 1.0f));
            m.params.push_back (b_ (ids[c][b][3], nm + " On", true));
            m.params.push_back (c_ (ids[c][b][4], nm + " Type", juce::StringArray (kTypes, 5), defType[b]));
        }
    m.params.push_back (f ("width", "Width", 0.0f, 200.0f, 100.0f, U::percent));
    m.params.push_back (b_ ("midSolo", "Mid Solo", false));
    m.params.push_back (b_ ("sideSolo", "Side Solo", false));
    m.params.push_back (f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db));
    m.params.push_back (b_ ("bypass", "Bypass", false));

    const int knobX[kBandsPerChannel][3] = { { 193, 281, 371 }, { 498, 588, 676 }, { 806, 892, 980 }, { 1109, 1197, 1287 }, { 1410, 1504, 1593 } };
    const int boxX[kBandsPerChannel][3] = { { 147, 244, 332 }, { 455, 550, 638 }, { 760, 856, 943 }, { 1065, 1160, 1249 }, { 1370, 1466, 1553 } };
    const int boxW[3] = { 86, 78, 79 };
    const int onX[kBandsPerChannel] = { 148, 456, 760, 1066, 1371 };
    const int typeX[kBandsPerChannel] = { 286, 593, 897, 1202, 1507 };
    const int knobY[2] = { 417, 639 }, boxY[2] = { 461, 683 }, btnY[2] = { 503, 726 };
    for (int c = 0; c < 2; ++c)
        for (int b = 0; b < kBandsPerChannel; ++b)
        {
            for (int k = 0; k < 3; ++k)
                m.controls.push_back (ctl::knob (ids[c][b][k], knobX[b][k], knobY[c], 42, { boxX[b][k], boxY[c], boxW[k], 31 }));
            m.controls.push_back (ctl::toggle (ids[c][b][3], { onX[b], btnY[c], 118, 30 }, c == 0 ? juce::Colour (0xff2ec8ff) : juce::Colour (0xffff8a1e)));
            m.controls.push_back (ctl::combo (ids[c][b][4], { typeX[b], btnY[c], 122, 30 }));
        }

    for (auto&& c : std::initializer_list<ControlSpec> {
             ctl::knob ("width", 571, 838, 48, { 636, 830, 116, 37 }),
             ctl::knob ("output", 1336, 838, 54, { 1406, 830, 104, 37 }),
             ctl::toggle ("midSolo", { 777, 820, 111, 46 }, juce::Colour (0xff2ec8ff)),
             ctl::toggle ("sideSolo", { 907, 820, 107, 46 }, juce::Colour (0xffff8a1e)),
             ctl::toggle ("bypass", { 1039, 820, 107, 46 }, juce::Colour (0xffff3b3b)),
             ctl::display (C::Display::curveWithSpectrumMid, { 244, 160, 566, 128 }),
             ctl::display (C::Display::curveWithSpectrumSide, { 886, 160, 566, 128 }),
             ctl::meter (C::MeterSource::inL,  { 75, 148, 19, 143 }),
             ctl::meter (C::MeterSource::inR,  { 120, 148, 19, 143 }),
             ctl::meter (C::MeterSource::outL, { 1531, 148, 19, 143 }),
             ctl::meter (C::MeterSource::outR, { 1577, 148, 19, 143 }) })
        m.controls.push_back (c);

    m.create = [] { return std::unique_ptr<ModuleBase> (new MidSideEq()); };
    return m;
}
} // namespace hem
