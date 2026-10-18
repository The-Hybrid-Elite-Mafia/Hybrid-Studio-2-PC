#include "ModuleBase.h"
#include "ModuleMakers.h"

namespace hem
{
namespace
{
/**
    DC remove : 1st-order DC blocker (y = x - x1 + R*y1), corner ~2 Hz.
    HPF       : Butterworth high-pass at Subsonic Cutoff.
                6 dB/oct = one-pole; 12/24/48 dB/oct = 1/2/4 cascaded TPT-SVF sections with
                Butterworth pole Qs. Coefficients rebuilt only when cutoff/slope change.
    Readouts  : DC offset before/after = 1 s running mean of (L+R)/2.
    Zero latency.
*/
class DcSubsonicCleaner final : public ModuleBase
{
protected:
    void bind (const Getter& get) override
    {
        pCut = get ("cutoff"); pDc = get ("dcRemove"); pHpf = get ("hpfEnable"); pSlope = get ("slope");
    }

    void prepare (double fs, int) override
    {
        dcR = (float) std::exp (-2.0 * juce::MathConstants<double>::pi * 2.0 / fs);
        meanCoeff = dsp::msToCoeff (fs, 1000.0f);
        builtCut = -1.0f; builtSlope = -1;
    }

    void reset() noexcept override
    {
        for (auto& ch : sections) for (auto& s : ch) s.reset();
        x1 = { 0, 0 }; y1 = { 0, 0 }; op1x = { 0, 0 }; op1y = { 0, 0 };
        meanIn = meanOut = 0.0f;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const float cut = pCut->load();
        const int slope = juce::jlimit (0, 3, (int) pSlope->load());
        if (std::abs (cut - builtCut) > 1.0e-4f || slope != builtSlope)
            rebuild (cut, slope);

        const bool dcOn = pDc->load() > 0.5f, hpfOn = pHpf->load() > 0.5f;
        float* ch[2] = { L, R };

        for (int i = 0; i < n; ++i)
            meanIn = 0.5f * (L[i] + R[i]) + meanCoeff * (meanIn - 0.5f * (L[i] + R[i]));

        for (int c = 0; c < 2; ++c)
        {
            float* x = ch[c];
            for (int i = 0; i < n; ++i)
            {
                float v = x[i];
                if (dcOn)
                {
                    const float y = v - x1[(size_t) c] + dcR * y1[(size_t) c];
                    x1[(size_t) c] = v; y1[(size_t) c] = y; v = y;
                }
                if (hpfOn)
                {
                    if (slope == 0)
                    {
                        const float y = opA * (op1y[(size_t) c] + v - op1x[(size_t) c]);
                        op1x[(size_t) c] = v; op1y[(size_t) c] = y; v = y;
                    }
                    else
                    {
                        for (int s = 0; s < numSections; ++s)
                            v = sections[(size_t) c][(size_t) s].process (v);
                    }
                }
                x[i] = v;
            }
        }

        for (int i = 0; i < n; ++i)
            meanOut = 0.5f * (L[i] + R[i]) + meanCoeff * (meanOut - 0.5f * (L[i] + R[i]));

        telemetry.state[0].store (meanIn);
        telemetry.state[1].store (meanOut);
    }

private:
    void rebuild (float cut, int slope) noexcept
    {
        builtCut = cut; builtSlope = slope;
        // one-pole HPF coefficient (RC form)
        const double rc = 1.0 / (2.0 * juce::MathConstants<double>::pi * cut);
        opA = (float) (rc / (rc + 1.0 / sampleRate));
        static constexpr double q12[] = { 0.70710678 };
        static constexpr double q24[] = { 0.54119610, 1.30656296 };
        static constexpr double q48[] = { 0.50979558, 0.60134489, 0.89997622, 2.56291545 };
        const double* qs = slope == 1 ? q12 : (slope == 2 ? q24 : q48);
        numSections = slope == 1 ? 1 : (slope == 2 ? 2 : (slope == 3 ? 4 : 0));
        for (auto& ch : sections)
            for (int s = 0; s < numSections; ++s)
                ch[(size_t) s].setup (sampleRate, cut, qs[s], dsp::Svf::Type::highpass);
    }

    std::atomic<float>* pCut = nullptr; std::atomic<float>* pDc = nullptr;
    std::atomic<float>* pHpf = nullptr; std::atomic<float>* pSlope = nullptr;
    std::array<std::array<dsp::Svf, 4>, 2> sections;
    std::array<float, 2> x1 {}, y1 {}, op1x {}, op1y {};
    float dcR = 0.999f, opA = 0.999f, meanCoeff = 0.999f, meanIn = 0.0f, meanOut = 0.0f, builtCut = -1.0f;
    int builtSlope = -1, numSections = 0;
};
}

ModuleInfo makeDcSubsonicCleaner()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 11; m.key = "m11"; m.name = "DC / Subsonic Cleaner";
    m.plate = "11-DC-Subsonic-Cleaner-Original-Faceplate.png";
    m.params = {
        f ("cutoff", "Subsonic Cutoff", 5.0f, 80.0f, 20.0f, U::hz, 20.0f),
        b_ ("dcRemove", "DC Remove", true),
        b_ ("hpfEnable", "HPF Enable", true),
        c ("slope", "Slope", { "6 dB/oct", "12 dB/oct", "24 dB/oct", "48 dB/oct" }, 2),
        b_ ("bypass", "Bypass", false) };

    auto slopeCombo = ctl::combo ("slope", { 1017, 662, 222, 48 });
    slopeCombo.valueBox = { 1015, 608, 226, 47 };
    m.controls = {
        ctl::knob ("cutoff", 558, 716, 116, { 442, 824, 226, 47 }),
        ctl::toggleWithState ("dcRemove",  { 810, 603, 78, 66 }, { 812, 680, 74, 30 }),
        ctl::toggleWithState ("hpfEnable", { 810, 773, 78, 66 }, { 812, 849, 74, 30 }),
        ctl::toggleWithState ("bypass",    { 1076, 780, 102, 68 }, { 1088, 854, 78, 30 }),
        slopeCombo,
        ctl::readout (0, "dc", { 1336, 614, 254, 77 }),
        ctl::readout (1, "dc", { 1336, 778, 254, 76 }),
        ctl::display (C::Display::dcSignal, { 328, 246, 1044, 242 }),
        ctl::meter (C::MeterSource::inL,  { 98, 223, 34, 281 }),
        ctl::meter (C::MeterSource::inR,  { 162, 223, 33, 281 }),
        ctl::meter (C::MeterSource::outL, { 1477, 223, 33, 281 }),
        ctl::meter (C::MeterSource::outR, { 1540, 223, 33, 281 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new DcSubsonicCleaner()); };
    return m;
}
} // namespace hem
