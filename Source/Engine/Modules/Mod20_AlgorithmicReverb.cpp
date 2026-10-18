#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
/**
    Algorithmic reverb: 8-line feedback delay network.
      Input   : PREDELAY (0..250 ms) -> 4 Schroeder allpass diffusers per channel
                (gain = 0.75 * DIFFUSION, Plate 0.85).
      Network : 8 delay lines, lengths from the algorithm's prime-ish set * SIZE (0.5x..2x),
                each modulated by its own sine (MOD DEPTH up to 1 ms, MOD RATE), a one-pole
                DAMPING low-pass (20 kHz at 0 % .. 1.5 kHz at 100 %) and the DECAY gain
                g = 10^(-3 * length / RT60). Mixed by an orthonormal 8x8 Hadamard matrix.
      Early reflections: ROOM 6 taps, HALL 4 taps, PLATE none (from the predelay line).
      Output  : lines summed with two orthogonal sign patterns -> L / R.
      out = dry * (1 - mix) + wet * mix (SOLO WET: wet only), then Output. Zero latency.
*/
class AlgorithmicReverb final : public ModuleBase
{
public:
    static constexpr int kLines = 8;
    static constexpr double kMaxLineSeconds = 0.20, kMaxPredelay = 0.25;

    /** Display: curve 0 = theoretical level (dB) at fraction t of the view window;
        curve 1 = the window length in seconds. */
    double curveDb (int curve, double t) const override
    {
        const double rt = pDecay->load();
        const double window = juce::jlimit (1.0, 20.0, rt * 1.25 + pPredelay->load() * 0.001);
        if (curve == 1) return window;
        const double time = t * window - pPredelay->load() * 0.001;
        if (time < 0.0) return -90.0;
        return -60.0 * time / rt;
    }

protected:
    void bind (const Getter& get) override
    {
        pAlgo = get ("algorithm"); pSolo = get ("soloWet"); pSize = get ("size"); pDecay = get ("decay");
        pPredelay = get ("predelay"); pDiff = get ("diffusion"); pModDepth = get ("modDepth"); pModRate = get ("modRate");
        pDamp = get ("damping"); pMix = get ("mix"); pOut = get ("output");
    }

    void prepare (double fs, int) override
    {
        for (auto& l : lines) l.prepare ((int) std::ceil (kMaxLineSeconds * fs) + 8);
        for (auto& ch : diffusers) for (auto& d : ch) d.prepare ((int) std::ceil (0.03 * fs) + 8);
        for (auto& p : pre) p.prepare ((int) std::ceil ((kMaxPredelay + 0.12) * fs) + 8);
        for (auto& s : lenSmooth) s.setup (fs, 200.0f);
    }

    void reset() noexcept override
    {
        for (auto& l : lines) l.reset();
        for (auto& ch : diffusers) for (auto& d : ch) d.reset();
        for (auto& p : pre) p.reset();
        damp.fill (0.0f);
        modPhase = 0.0;
        const auto& base = baseLengths();
        for (int i = 0; i < kLines; ++i) lenSmooth[(size_t) i].snap ((float) (base[(size_t) i] * sizeScale() * 0.001 * sampleRate));
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const int algo = juce::jlimit (0, 2, (int) std::lround (pAlgo->load()));
        const auto& base = baseLengths();
        const double scale = sizeScale();
        const double rt60 = juce::jmax (0.1f, pDecay->load());
        const float diffG = (algo == 2 ? 0.85f : 0.75f) * pDiff->load() * 0.01f;
        const float modDepth = pModDepth->load() * 0.01f * 0.001f * (float) sampleRate;    // up to 1 ms
        const double modInc = pModRate->load() / sampleRate;
        const double dampHz = 20000.0 * std::pow (1500.0 / 20000.0, (double) pDamp->load() * 0.01);
        const float dampA = (float) (1.0 - std::exp (-juce::MathConstants<double>::twoPi * juce::jmin (dampHz, sampleRate * 0.45) / sampleRate));
        const int preSamples = (int) std::lround (juce::jlimit (0.0, kMaxPredelay, pPredelay->load() * 0.001) * sampleRate);
        const bool solo = pSolo->load() > 0.5f;
        const float mix = solo ? 1.0f : pMix->load() * 0.01f, outGain = dsp::dbToGain (pOut->load());

        // diffuser lengths (ms) for this size; early-reflection taps (ms, gain, side)
        static constexpr float diffMs[4] = { 4.77f, 3.59f, 12.73f, 9.31f };
        struct Er { float ms, gain; int side; };
        static constexpr Er roomEr[6] = { { 7.1f, 0.55f, 0 }, { 11.3f, 0.48f, 1 }, { 17.9f, 0.40f, 0 }, { 23.3f, 0.34f, 1 }, { 29.9f, 0.28f, 0 }, { 37.1f, 0.22f, 1 } };
        static constexpr Er hallEr[4] = { { 19.7f, 0.30f, 0 }, { 27.1f, 0.26f, 1 }, { 41.3f, 0.20f, 0 }, { 53.9f, 0.16f, 1 } };
        const Er* er = algo == 0 ? hallEr : roomEr;
        const int erCount = algo == 0 ? 4 : (algo == 1 ? 6 : 0);
        const float maxLine = (float) (lines[0].size - 4);

        std::array<float, kLines> gains {};
        for (int k = 0; k < kLines; ++k)
        {
            const double lenSec = base[(size_t) k] * scale * 0.001;
            gains[(size_t) k] = (float) std::pow (10.0, -3.0 * lenSec / rt60);
        }

        for (int i = 0; i < n; ++i)
        {
            pre[0].push (L[i]);
            pre[1].push (R[i]);
            float in[2] = { pre[0].tap (preSamples), pre[1].tap (preSamples) };

            // early reflections (from the predelayed input)
            float erOut[2] = { 0.0f, 0.0f };
            for (int e = 0; e < erCount; ++e)
            {
                const int d = preSamples + (int) (er[e].ms * (float) scale * 0.001f * (float) sampleRate);
                erOut[er[e].side] += pre[(size_t) er[e].side].tap (juce::jmin (d, pre[0].size - 4)) * er[e].gain;
            }

            // input diffusion
            for (int c = 0; c < 2; ++c)
                for (int d = 0; d < 4; ++d)
                {
                    const int len = juce::jmax (1, (int) (diffMs[d] * (float) scale * (c == 0 ? 1.0f : 1.07f) * 0.001f * (float) sampleRate));
                    auto& line = diffusers[(size_t) c][(size_t) d];
                    const float delayed = line.tap (juce::jmin (len - 1, line.size - 4));
                    const float v = in[c] + diffG * delayed;
                    line.push (v);
                    in[c] = delayed - diffG * v;
                }

            // read the network
            std::array<float, kLines> y {};
            for (int k = 0; k < kLines; ++k)
            {
                const float target = (float) (base[(size_t) k] * scale * 0.001 * sampleRate);
                const float len = lenSmooth[(size_t) k].process (target);
                const float mod = modDepth * (float) std::sin ((modPhase + 0.125 * k) * juce::MathConstants<double>::twoPi);
                const float d = juce::jlimit (2.0f, maxLine, len + mod - 1.0f);
                float v = dsp::hermite (lines[(size_t) k], d);
                damp[(size_t) k] += dampA * (v - damp[(size_t) k]);
                y[(size_t) k] = damp[(size_t) k] * gains[(size_t) k];
            }
            modPhase += modInc;
            if (modPhase >= 1.0) modPhase -= 1.0;

            // orthonormal 8-point Hadamard mix
            hadamard (y);
            for (int k = 0; k < kLines; ++k)
                lines[(size_t) k].push (y[(size_t) k] + (k % 2 == 0 ? in[0] : in[1]) * 0.5f);

            // outputs: two orthogonal sign patterns over the (pre-mix) line outputs
            const float wl = (y[0] + y[1] + y[2] + y[3] - y[4] - y[5] + y[6] - y[7]) * 0.5f + erOut[0];
            const float wr = (y[0] - y[1] + y[2] - y[3] + y[4] - y[5] - y[6] + y[7]) * 0.5f + erOut[1];
            L[i] = (L[i] * (1.0f - mix) + wl * mix) * outGain;
            R[i] = (R[i] * (1.0f - mix) + wr * mix) * outGain;
        }
    }

private:
    static void hadamard (std::array<float, kLines>& v) noexcept
    {
        for (int h = 1; h < kLines; h <<= 1)
            for (int i = 0; i < kLines; i += h << 1)
                for (int j = i; j < i + h; ++j)
                {
                    const float a = v[(size_t) j], b = v[(size_t) (j + h)];
                    v[(size_t) j] = a + b;
                    v[(size_t) (j + h)] = a - b;
                }
        constexpr float norm = 0.35355339f;   // 1 / sqrt(8)
        for (auto& x : v) x *= norm;
    }

    const std::array<double, kLines>& baseLengths() const noexcept
    {
        static constexpr std::array<double, kLines> hall  { 37.1, 41.9, 47.3, 53.7, 61.1, 67.9, 73.3, 79.7 };
        static constexpr std::array<double, kLines> room  { 11.3, 13.7, 16.1, 18.9, 21.7, 23.9, 27.1, 29.3 };
        static constexpr std::array<double, kLines> plate { 9.1, 11.9, 14.3, 17.7, 21.1, 24.3, 27.7, 31.3 };
        const int a = juce::jlimit (0, 2, (int) std::lround (pAlgo->load()));
        return a == 0 ? hall : (a == 1 ? room : plate);
    }
    double sizeScale() const noexcept { return 0.5 * std::pow (4.0, (double) pSize->load() * 0.01); }   // 0.5x .. 2x

    std::atomic<float>* pAlgo = nullptr; std::atomic<float>* pSolo = nullptr; std::atomic<float>* pSize = nullptr;
    std::atomic<float>* pDecay = nullptr; std::atomic<float>* pPredelay = nullptr; std::atomic<float>* pDiff = nullptr;
    std::atomic<float>* pModDepth = nullptr; std::atomic<float>* pModRate = nullptr; std::atomic<float>* pDamp = nullptr;
    std::atomic<float>* pMix = nullptr; std::atomic<float>* pOut = nullptr;

    std::array<dsp::DelayLine, kLines> lines;
    std::array<std::array<dsp::DelayLine, 4>, 2> diffusers;
    std::array<dsp::DelayLine, 2> pre;
    std::array<dsp::Smoother, kLines> lenSmooth;
    std::array<float, kLines> damp {};
    double modPhase = 0.0;
};
}

ModuleInfo makeAlgorithmicReverb()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 20; m.key = "m20"; m.name = "Algorithmic Reverb";
    m.plate = "20-Algorithmic-Reverb-Original-Faceplate.png";
    m.params = {
        c ("algorithm", "Algorithm", { "Hall", "Room", "Plate" }, 0),
        b_ ("soloWet", "Solo Wet", false),
        f ("size", "Size", 0.0f, 100.0f, 55.0f, U::percent),
        f ("decay", "Decay", 0.2f, 20.0f, 2.5f, U::seconds, 2.5f),
        f ("predelay", "Predelay", 0.0f, 250.0f, 20.0f, U::ms, 40.0f),
        f ("diffusion", "Diffusion", 0.0f, 100.0f, 75.0f, U::percent),
        f ("modDepth", "Mod Depth", 0.0f, 100.0f, 30.0f, U::percent),
        f ("modRate", "Mod Rate", 0.05f, 5.0f, 0.6f, U::hz, 0.8f),
        f ("damping", "Damping", 0.0f, 100.0f, 40.0f, U::percent),
        f ("mix", "Mix", 0.0f, 100.0f, 25.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        b_ ("bypass", "Bypass", false) };

    const char* order[] = { "size", "decay", "predelay", "diffusion", "modDepth", "modRate", "damping", "mix", "output" };
    const int kx[] = { 127, 309, 485, 663, 838, 1014, 1189, 1368, 1547 };
    const int ky[] = { 678, 683, 678, 679, 679, 680, 677, 681, 679 };
    const int bx[] = { 67, 249, 428, 602, 779, 953, 1132, 1306, 1484 };
    for (int k = 0; k < 9; ++k)
        m.controls.push_back (ctl::knob (order[k], kx[k], ky[k], 66, { bx[k], 743, 120, 36 }));
    for (auto&& c : std::initializer_list<ControlSpec> {
             ctl::radio ("algorithm", 0, { 441, 512, 151, 40 }, juce::Colour (0xff2ec8ff)),
             ctl::radio ("algorithm", 1, { 615, 512, 149, 40 }, juce::Colour (0xff2ec8ff)),
             ctl::radio ("algorithm", 2, { 787, 512, 152, 40 }, juce::Colour (0xff2ec8ff)),
             ctl::toggle ("soloWet", { 1040, 513, 148, 39 }, juce::Colour (0xfff5c44a)),
             ctl::toggle ("bypass", { 1211, 512, 139, 39 }, juce::Colour (0xffff3b3b)),
             ctl::display (C::Display::decayCurve, { 378, 246, 958, 198 }),
             ctl::meter (C::MeterSource::inL,  { 125, 152, 28, 281 }),
             ctl::meter (C::MeterSource::inR,  { 189, 152, 30, 281 }),
             ctl::meter (C::MeterSource::outL, { 1454, 152, 29, 281 }),
             ctl::meter (C::MeterSource::outR, { 1519, 152, 29, 281 }) })
        m.controls.push_back (c);
    m.create = [] { return std::unique_ptr<ModuleBase> (new AlgorithmicReverb()); };
    return m;
}
} // namespace hem
