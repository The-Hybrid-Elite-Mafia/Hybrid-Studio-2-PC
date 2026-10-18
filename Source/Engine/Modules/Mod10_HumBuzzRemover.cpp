#include "ModuleBase.h"
#include "ModuleMakers.h"

namespace hem
{
namespace
{
constexpr int kMaxHarmonics = 16;

/**
    Harmonic notch comb for mains hum.
      f_k = k * (Base + Fine Tune), k = 1..Harmonics (skipped above 0.45 fs)
      Each harmonic: TPT-SVF bell cut of depth D at f_k, bandwidth = Notch Width (Hz), so Q = f_k / width.
    Detection: narrow band-pass (Q 30) at the fundamental vs broadband energy (200 ms averages).
      hum ratio (dB) is compared with a Sensitivity-dependent threshold
      (0 % -> needs -10 dB, 100 % -> -50 dB) giving a 0..1 confidence over a 6 dB window.
      D = Attenuation * confidence, smoothed per block; coefficients only rebuilt when D or
      the frequency layout moves. Hum Detected LED = confidence > 0.5.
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
        detBp.reset();
        eHum = eAll = 0.0f; confidence = 0.0f;
        depthApplied = -1.0f;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const double fs = sampleRate;
        const float base = (pBase->load() > 0.5f ? 60.0f : 50.0f) + pFine->load();
        const int harmonics = juce::jlimit (1, kMaxHarmonics, (int) std::lround (pHarm->load()));
        const float width = juce::jmax (0.2f, pWidth->load());

        // --- detection (on the input, before notching) ---
        if (std::abs (base - detFreq) > 1.0e-3f)
        {
            detFreq = base;
            detBp.setup (fs, base, 30.0, dsp::Svf::Type::bandpass);
        }
        const float avg = dsp::msToCoeff (fs, 200.0f);
        for (int i = 0; i < n; ++i)
        {
            const float mono = 0.5f * (L[i] + R[i]);
            const float b = detBp.process (mono);
            eHum = b * b + avg * (eHum - b * b);
            eAll = mono * mono + avg * (eAll - mono * mono);
        }
        const float ratioDb = 10.0f * std::log10 ((eHum + 1.0e-12f) / (eAll + 1.0e-12f));
        const float levelDb = 10.0f * std::log10 (eAll + 1.0e-12f);
        const float thrDb = -10.0f - 0.4f * pSens->load();
        const float target = levelDb < -90.0f ? 0.0f : juce::jlimit (0.0f, 1.0f, (ratioDb - thrDb) / 6.0f + 0.5f);
        confidence += (target - confidence) * juce::jlimit (0.0f, 1.0f, (float) n / (float) (0.1 * fs));

        // --- notch layout / depth (rebuild only when it moved) ---
        const float depth = pAtten->load() * confidence;
        if (harmonics != layoutHarm || std::abs (base - layoutBase) > 1.0e-3f || std::abs (width - layoutWidth) > 1.0e-3f
            || std::abs (depth - depthApplied) > 0.25f)
        {
            layoutHarm = harmonics; layoutBase = base; layoutWidth = width; depthApplied = depth;
            int count = 0;
            for (int k = 1; k <= harmonics; ++k)
            {
                const double fk = (double) k * base;
                if (fk > fs * 0.45) break;
                for (auto& ch : notches)
                    ch[(size_t) count].setup (fs, fk, fk / width, dsp::Svf::Type::peak, -depth);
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
    std::atomic<float>* pHarm = nullptr; std::atomic<float>* pAtten = nullptr; std::atomic<float>* pBase = nullptr;
    std::atomic<float>* pFine = nullptr; std::atomic<float>* pSens = nullptr; std::atomic<float>* pWidth = nullptr;
    std::atomic<float>* pOut = nullptr; std::atomic<float>* pListen = nullptr;
    std::array<std::array<dsp::Svf, kMaxHarmonics>, 2> notches;
    dsp::Svf detBp;
    float detFreq = -1.0f, eHum = 0.0f, eAll = 0.0f, confidence = 0.0f, depthApplied = -1.0f;
    int layoutHarm = -1, activeCount = 0;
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
