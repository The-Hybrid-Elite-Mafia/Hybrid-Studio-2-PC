#include "ModuleBase.h"
#include "ModuleMakers.h"
#include <complex>

namespace hem
{
namespace
{
constexpr int kMaxHarmonics = 16;

/**
    Harmonic notch comb for mains hum.
      f_k = k * (Base + Fine Tune), k = 1..Harmonics (skipped above 0.45 fs)
      Each harmonic: TPT-SVF bell cut of depth D at f_k, bandwidth = Notch Width (Hz), so Q = f_k / width.
    Detection: hum is a steady line at the mains frequency; a bass note or a kick near 50/60 Hz is not.
      The input is shifted down by the mains frequency and low-passed (about 1 Hz), then a sliding
      2.6 s window is searched for the one steady line within +/-0.7 Hz of it:
        steadiness = power of that line / all power in the window's narrow band (1 = pure hum)
        hum ratio (dB) = power of that line vs broadband energy (200 ms average), compared with a
        Sensitivity-dependent threshold (0 % -> needs -10 dB, 100 % -> -50 dB) over a 6 dB window
      confidence = ratio score * steadiness score (0 below 0.5, 1 above 0.75). Needs 0.6 s of sound.
      D = Attenuation * confidence, smoothed; coefficients only rebuilt when D or the frequency
      layout moves. Hum Detected LED = confidence > 0.5.
    Listen Removed outputs input - processed. Zero latency.
*/
class HumBuzzRemover final : public ModuleBase
{
protected:
    void bind (const Getter& get) override
    {
        pHarm = get ("harmonics"); pAtten = get ("attenuation"); pBase = get ("baseFreq"); pFine = get ("fineTune");
        pSens = get ("sensitivity"); pWidth = get ("notchWidth"); pOut = get ("output"); pListen = get ("listenRemoved");
    }

    void prepare (double, int) override { depthApplied = -1.0f; }

    void reset() noexcept override
    {
        for (auto& ch : notches) for (auto& f : ch) f.reset();
        for (auto& z : lp) z = {};
        ring.fill ({});
        ringPos = ringCount = hopCount = 0;
        oscPhase = 0.0;
        eAll = 0.0f; confidence = 0.0f; steady = 0.0f; linePower = 0.0f;
        depthApplied = -1.0f;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const double fs = sampleRate;
        const float base = (pBase->load() > 0.5f ? 60.0f : 50.0f) + pFine->load();
        // while the knob turns the newest notch fades in, so a harmonic never switches on with a click
        const float harmLive = juce::jlimit (1.0f, (float) kMaxHarmonics, pHarm->load());
        const int harmonics = juce::jlimit (1, kMaxHarmonics, (int) std::ceil (harmLive - 1.0e-3f));
        const float width = juce::jmax (0.2f, pWidth->load());

        // --- detection (on the input, before notching) ---
        if (std::abs (base - detFreq) > 1.0e-3f)
        {
            detFreq = base;
            ring.fill ({});
            ringPos = ringCount = 0;
            steady = linePower = 0.0f;
        }
        const float avg = dsp::msToCoeff (fs, 200.0f);
        const float lpC = dsp::msToCoeff (fs, 110.0f);
        const int hop = juce::jmax (1, (int) std::lround (kHopSeconds * fs));
        const double inc = (double) base / fs;
        for (int i = 0; i < n; ++i)
        {
            const float mono = 0.5f * (L[i] + R[i]);
            const float ph = (float) (oscPhase * juce::MathConstants<double>::twoPi);
            oscPhase += inc; if (oscPhase >= 1.0) oscPhase -= 1.0;
            std::complex<float> z (mono * std::cos (ph), -mono * std::sin (ph));
            for (auto& s : lp) { s = z + lpC * (s - z); z = s; }
            eAll = mono * mono + avg * (eAll - mono * mono);
            if (++hopCount >= hop)
            {
                hopCount = 0;
                ring[(size_t) ringPos] = z;
                ringPos = (ringPos + 1) % kRing;
                ringCount = juce::jmin (ringCount + 1, kRing);
                findLine();
            }
        }
        const float ratioDb = 10.0f * std::log10 ((linePower + 1.0e-12f) / (eAll + 1.0e-12f));
        const float levelDb = 10.0f * std::log10 (eAll + 1.0e-12f);
        const float thrDb = -10.0f - 0.4f * pSens->load();
        const float target = levelDb < -90.0f ? 0.0f
            : juce::jlimit (0.0f, 1.0f, (ratioDb - thrDb) / 6.0f + 0.5f) * juce::jlimit (0.0f, 1.0f, (steady - 0.5f) / 0.25f);
        confidence += (target - confidence) * juce::jlimit (0.0f, 1.0f, (float) n / (float) ((target > confidence ? 0.1 : 0.4) * fs));

        // --- notch layout / depth (rebuild only when it moved) ---
        const float depth = pAtten->load() * confidence;
        if (std::abs (harmLive - layoutHarm) > 1.0e-3f || std::abs (base - layoutBase) > 1.0e-3f || std::abs (width - layoutWidth) > 1.0e-3f
            || std::abs (depth - depthApplied) > 0.02f)
        {
            layoutHarm = harmLive; layoutBase = base; layoutWidth = width; depthApplied = depth;
            int count = 0;
            for (int k = 1; k <= harmonics; ++k)
            {
                const double fk = (double) k * base;
                if (fk > fs * 0.45) break;
                for (auto& ch : notches)
                    ch[(size_t) count].setup (fs, fk, fk / width, dsp::Svf::Type::peak, -depth * juce::jlimit (0.0f, 1.0f, harmLive - (float) (k - 1)));
                ++count;
            }
            activeCount = count;
        }

        const bool listen = pListen->load() > 0.5f;
        const float outGain = dsp::dbToGain (pOut->load());
        for (int i = 0; i < n; ++i)
        {
            float l = L[i], r = R[i];
            for (int k = 0; k < activeCount; ++k)
            {
                l = notches[0][(size_t) k].process (l);
                r = notches[1][(size_t) k].process (r);
            }
            L[i] = (listen ? L[i] - l : l) * outGain;
            R[i] = (listen ? R[i] - r : r) * outGain;
        }

        telemetry.state[0].store (confidence);
        telemetry.state[1].store (base);
        telemetry.state[2].store ((float) harmonics);
    }

private:
    SmoothParam* pHarm = nullptr; SmoothParam* pAtten = nullptr; SmoothParam* pBase = nullptr;
    SmoothParam* pFine = nullptr; SmoothParam* pSens = nullptr; SmoothParam* pWidth = nullptr;
    SmoothParam* pOut = nullptr; SmoothParam* pListen = nullptr;
    std::array<std::array<dsp::Svf, kMaxHarmonics>, 2> notches;
    /** Finds the strongest steady line in the window: a small DFT over +/-0.7 Hz. */
    void findLine() noexcept
    {
        if (ringCount < kMinRing) { steady = 0.0f; linePower = 0.0f; return; }
        float total = 0.0f, best = 0.0f;
        for (int k = 0; k < ringCount; ++k) total += std::norm (ring[(size_t) k]);
        for (int f = -kSearch; f <= kSearch; ++f)
        {
            const float w = juce::MathConstants<float>::twoPi * (float) (0.1 * f * kHopSeconds);
            const std::complex<float> step (std::cos (w), -std::sin (w));
            std::complex<float> rot (1.0f, 0.0f), sum (0.0f, 0.0f);
            for (int k = 0; k < ringCount; ++k)
            {
                sum += ring[(size_t) ((ringPos - ringCount + k + kRing) % kRing)] * rot;
                rot *= step;
            }
            best = juce::jmax (best, std::norm (sum));
        }
        const float count = (float) ringCount;
        steady = total > 1.0e-18f ? best / (count * total) : 0.0f;
        linePower = 2.0f * best / (count * count);      // a sine of amplitude A shifts down to A/2; its power is A*A/2
    }

    static constexpr double kHopSeconds = 0.04;
    static constexpr int kRing = 65, kMinRing = 15, kSearch = 7;
    std::array<std::complex<float>, kRing> ring {};
    std::array<std::complex<float>, 2> lp {};
    int ringPos = 0, ringCount = 0, hopCount = 0;
    double oscPhase = 0.0;
    float steady = 0.0f, linePower = 0.0f;
    float detFreq = -1.0f, eAll = 0.0f, confidence = 0.0f, depthApplied = -1.0f;
    float layoutHarm = -1.0f;
    int activeCount = 0;
    float layoutBase = -1.0f, layoutWidth = -1.0f;
};
}

ModuleInfo makeHumBuzzRemover()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 10; m.key = "m10"; m.name = "Hum & Buzz Remover";
    m.plate = "10-Hum-Buzz-Remover-Original-Faceplate.png";
    m.params = {
        f ("harmonics", "Harmonics", 1.0f, 16.0f, 8.0f, U::none, 0.0f, 1.0f),
        f ("attenuation", "Attenuation", 0.0f, 60.0f, 30.0f, U::db),
        c ("baseFreq", "Base Frequency", { "50 Hz", "60 Hz" }, 1),
        f ("fineTune", "Fine Tune", -2.0f, 2.0f, 0.0f, U::hz, 0.0f, 0.1f),
        f ("sensitivity", "Sensitivity", 0.0f, 100.0f, 70.0f, U::percent),
        f ("notchWidth", "Notch Width", 0.5f, 20.0f, 3.0f, U::hz, 3.0f),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        b_ ("listenRemoved", "Listen Removed", false),
        b_ ("bypass", "Bypass", false) };
    m.controls = {
        ctl::knob ("harmonics",   385, 746, 86, { 313, 823, 135, 42 }),
        ctl::knob ("attenuation", 597, 743, 86, { 526, 825, 142, 40 }),
        ctl::knob ("sensitivity", 1076, 743, 86, { 1010, 824, 136, 41 }),
        ctl::knob ("notchWidth",  1300, 743, 86, { 1232, 822, 138, 43 }),
        ctl::knob ("output",      1523, 744, 86, { 1451, 821, 141, 44 }),
        ctl::radio ("baseFreq", 0, { 733, 688, 96, 64 }),
        ctl::radio ("baseFreq", 1, { 846, 688, 96, 64 }),
        ctl::stepper ("fineTune", { 910, 782, 32, 28 }, { 910, 814, 32, 28 }, { 733, 783, 162, 57 }),
        ctl::toggle ("listenRemoved", { 1414, 490, 182, 42 }, juce::Colour (0xfff5c44a)),
        ctl::toggle ("bypass", { 1414, 546, 182, 42 }, juce::Colour (0xffff3b3b)),
        ctl::led (0, 167, 563, 18),
        ctl::display (C::Display::spectrumHarmonics, { 366, 252, 980, 272 }),
        ctl::meter (C::MeterSource::inL,  { 123, 220, 25, 251 }),
        ctl::meter (C::MeterSource::inR,  { 184, 220, 25, 251 }),
        ctl::meter (C::MeterSource::outL, { 1464, 220, 25, 235 }),
        ctl::meter (C::MeterSource::outR, { 1524, 220, 24, 235 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new HumBuzzRemover()); };
    return m;
}
} // namespace hem
