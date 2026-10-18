#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"
#include "Vocoder.h"

namespace hem
{
namespace
{
const juce::StringArray& keyNames()
{
    static const juce::StringArray k { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return k;
}

/** Semitone sets for each SCALE choice. */
constexpr int kScales[][12] = {
    { 1,1,1,1,1,1,1,1,1,1,1,1 },   // Chromatic
    { 1,0,1,0,1,1,0,1,0,1,0,1 },   // Major
    { 1,0,1,1,0,1,0,1,1,0,1,0 },   // Natural Minor
    { 1,0,1,1,0,1,0,1,1,0,0,1 },   // Harmonic Minor
    { 1,0,1,0,1,0,0,1,0,1,0,0 },   // Major Pentatonic
    { 1,0,0,1,0,1,0,1,0,0,1,0 },   // Minor Pentatonic
    { 1,0,0,1,0,1,1,1,0,0,1,0 } }; // Blues

juce::String noteText (float midi, bool withCents)
{
    if (midi <= 0.0f) return "--";
    const int n = (int) std::lround (midi);
    const int cents = (int) std::lround ((midi - (float) n) * 100.0f);
    auto t = keyNames()[((n % 12) + 12) % 12] + juce::String (n / 12 - 1);
    if (withCents) t << "  " << (cents >= 0 ? "+" : "") << juce::String (cents) << " c";
    return t;
}

/**
    Pitch / formant processor (real time, stereo).
      Phase vocoder: 2048-point FFT, hop 512, Hann windows; latency 2047 samples (reported,
      the dry path for MIX is delayed to match).
      PITCH fader (+/-12 semitones) + FINE (+/-100 cents) move the pitch; the spectral envelope
      stays in place, so the voice keeps its formants (no chipmunk).
      FORMANT fader (+/-12 semitones) + FINE move the envelope on its own (bigger / smaller voice
      without changing the note).
      CORRECTION: the input pitch is tracked every hop (McLeod normalised square difference,
      60 Hz - 1 kHz, from an FFT autocorrelation). With CORRECTION ENABLE on, each note is pulled
      towards the nearest note of KEY / SCALE by CORRECTION AMOUNT, gliding at SPEED
      (0 % = instant / robotic, 100 % = 300 ms glide). Neutral settings pass the signal unchanged.
    State: 0 / 1 = input / output pitch (MIDI note, 0 = none), 2 / 3 = input / output peak dBFS. Text 0 / 1 = input / output note.
*/
class PitchFormant final : public ModuleBase
{
public:
    static constexpr int kOrder = 11, kN = 1 << kOrder, kHop = kN / 4, kK = kN / 2 + 1;
    int getMaxLatency() const noexcept override { return kN - 1; }

    juce::String getText (int which) const override
    {
        return noteText (telemetry.state[(size_t) (which == 0 ? 0 : 1)].load(), true);
    }

protected:
    int latencySamples() const noexcept override { return kN - 1; }

    void bind (const Getter& get) override
    {
        pPitch = get ("pitch"); pFine = get ("pitchFine"); pForm = get ("formant"); pFormFine = get ("formantFine");
        pKey = get ("key"); pScale = get ("scale"); pCorr = get ("correction"); pAmt = get ("amount"); pSpeed = get ("speed");
        pMix = get ("mix"); pOut = get ("output");
    }

    void prepare (double, int) override
    {
        dsp::periodicHann (window.data(), kN);
        for (auto& c : pv) c.prepare (kN, sampleRate);
        for (auto& d : dry) d.prepare (kN + 2);
    }

    void reset() noexcept override
    {
        for (auto& b : inRing) b.fill (0.0f);
        for (auto& b : outAcc) b.fill (0.0f);
        for (auto& c : pv) c.reset();
        for (auto& d : dry) d.reset();
        pos = 0; corrSemis = 0.0f; lastMidi = 0.0f;
        telemetry.state[0].store (0.0f); telemetry.state[1].store (0.0f);
    }

    void process (float* L, float* R, int n) noexcept override
    {
        float* io[2] = { L, R };
        const float mix = pMix->load() * 0.01f, outGain = dsp::dbToGain (pOut->load());
        float inMax = 0.0f;
        for (int i = 0; i < n; ++i) inMax = juce::jmax (inMax, std::abs (L[i]), std::abs (R[i]));
        for (int i = 0; i < n; ++i)
        {
            const int w = (int) (pos % kN);
            for (int c = 0; c < 2; ++c) inRing[(size_t) c][(size_t) w] = io[c][i];
            if ((pos + 1) % kHop == 0 && pos + 1 >= kN) frame (w);
            const int o = (int) ((pos + 1) % kN);
            for (int c = 0; c < 2; ++c)
            {
                dry[(size_t) c].push (io[c][i]);
                const float d = dry[(size_t) c].tap (kN - 1);
                const float wet = outAcc[(size_t) c][(size_t) o];
                outAcc[(size_t) c][(size_t) o] = 0.0f;
                io[c][i] = (d * (1.0f - mix) + wet * mix) * outGain;
            }
            ++pos;
        }
        float outMax = 0.0f;
        for (int i = 0; i < n; ++i) outMax = juce::jmax (outMax, std::abs (L[i]), std::abs (R[i]));
        const float fall = 20.0f * (float) n / (float) sampleRate;
        inPk = juce::jmax (juce::jmax (-120.0f, dsp::gainToDb (inMax)), inPk - fall);
        outPk = juce::jmax (juce::jmax (-120.0f, dsp::gainToDb (outMax)), outPk - fall);
        telemetry.state[2].store (inPk);
        telemetry.state[3].store (outPk);
    }

private:
    /** McLeod pitch method on the newest frame; returns MIDI note or 0. */
    float detect (int newest) noexcept
    {
        constexpr int maxLag = 800;   // ~60 Hz at 48 kHz
        std::fill (acf.begin(), acf.end(), 0.0f);
        for (int k = 0; k < kN; ++k)
        {
            const auto idx = (size_t) ((newest + 1 + k) % kN);
            mono[(size_t) k] = 0.5f * (inRing[0][idx] + inRing[1][idx]);
            acf[(size_t) k] = mono[(size_t) k];
        }
        acfFft.performRealOnlyForwardTransform (acf.data(), true);   // 4096 point, zero padded
        for (int b = 0; b <= kN; ++b)
        {
            const float re = acf[(size_t) (2 * b)], im = acf[(size_t) (2 * b + 1)];
            acf[(size_t) (2 * b)] = re * re + im * im; acf[(size_t) (2 * b + 1)] = 0.0f;
        }
        acfFft.performRealOnlyInverseTransform (acf.data());          // r(tau) in acf[0..]
        // m(tau) = sum x[j]^2 + x[j+tau]^2 over the overlap
        double total = 0.0;
        for (int k = 0; k < kN; ++k) total += (double) mono[(size_t) k] * mono[(size_t) k];
        if (total < 1.0e-6) return 0.0f;
        double m = 2.0 * total;
        const int minLag = juce::jmax (2, (int) (sampleRate / 1000.0));
        const int lagMax = juce::jmin (maxLag * (int) (sampleRate / 48000.0 + 0.5), kN / 2);
        float best = 0.0f; int bestLag = -1;
        bool wentNegative = false;
        for (int tau = 1; tau < lagMax; ++tau)
        {
            m -= (double) mono[(size_t) (tau - 1)] * mono[(size_t) (tau - 1)] + (double) mono[(size_t) (kN - tau)] * mono[(size_t) (kN - tau)];
            nsdf[(size_t) tau] = m > 1.0e-9 ? (float) (2.0 * acf[(size_t) tau] / m) : 0.0f;
        }
        nsdf[0] = 1.0f;
        float maxPeak = 0.0f;
        for (int tau = minLag; tau < lagMax - 1; ++tau)
        {
            if (nsdf[(size_t) tau] < 0.0f) wentNegative = true;
            if (wentNegative && nsdf[(size_t) tau] > nsdf[(size_t) tau - 1] && nsdf[(size_t) tau] >= nsdf[(size_t) tau + 1])
                maxPeak = juce::jmax (maxPeak, nsdf[(size_t) tau]);
        }
        wentNegative = false;
        for (int tau = minLag; tau < lagMax - 1; ++tau)
        {
            if (nsdf[(size_t) tau] < 0.0f) wentNegative = true;
            if (wentNegative && nsdf[(size_t) tau] > nsdf[(size_t) tau - 1] && nsdf[(size_t) tau] >= nsdf[(size_t) tau + 1]
                && nsdf[(size_t) tau] >= 0.85f * maxPeak)
            { bestLag = tau; best = nsdf[(size_t) tau]; break; }
        }
        if (bestLag < 0 || best < 0.6f) return 0.0f;
        const float a = nsdf[(size_t) bestLag - 1], b = nsdf[(size_t) bestLag], c = nsdf[(size_t) bestLag + 1];
        const float den = a - 2.0f * b + c;
        const float shift = std::abs (den) > 1.0e-9f ? 0.5f * (a - c) / den : 0.0f;
        const double f0 = sampleRate / ((double) bestLag + shift);
        if (f0 < 60.0 || f0 > 1000.0) return 0.0f;
        return (float) (69.0 + 12.0 * std::log2 (f0 / 440.0));
    }

    void frame (int newest) noexcept
    {
        const float midi = detect (newest);
        float target = 0.0f;
        if (midi > 0.0f && pCorr->load() > 0.5f)
        {
            const int key = juce::jlimit (0, 11, (int) std::lround (pKey->load()));
            const int scale = juce::jlimit (0, 6, (int) std::lround (pScale->load()));
            float bestNote = midi, bestDist = 100.0f;
            for (int nte = (int) midi - 2; nte <= (int) midi + 2; ++nte)
            {
                const int deg = ((nte - key) % 12 + 12) % 12;
                if (! kScales[scale][deg]) continue;
                const float d = std::abs ((float) nte - midi);
                if (d < bestDist) { bestDist = d; bestNote = (float) nte; }
            }
            target = (bestNote - midi) * pAmt->load() * 0.01f;
        }
        const float glideSec = 0.3f * pSpeed->load() * 0.01f;
        const float a = glideSec <= 0.0f ? 0.0f : std::exp (-(float) kHop / (float) (glideSec * sampleRate));
        corrSemis = target + (corrSemis - target) * a;
        if (midi <= 0.0f) corrSemis *= a;   // unvoiced: relax back

        const float semis = pPitch->load() + pFine->load() * 0.01f + corrSemis;
        const float p = std::pow (2.0f, semis / 12.0f);
        const float fr = std::pow (2.0f, (pForm->load() + pFormFine->load() * 0.01f) / 12.0f);
        telemetry.state[0].store (midi);
        telemetry.state[1].store (midi > 0.0f ? midi + semis : 0.0f);

        constexpr float norm = 1.0f / 1.5f;
        for (int c = 0; c < 2; ++c)
        {
            auto& s = spec[(size_t) c];
            std::fill (s.begin(), s.end(), 0.0f);
            for (int k = 0; k < kN; ++k) s[(size_t) k] = inRing[(size_t) c][(size_t) ((newest + 1 + k) % kN)] * window[(size_t) k];
            fft.performRealOnlyForwardTransform (s.data(), true);
            pv[(size_t) c].transform (s.data(), kHop, kHop, p, fr);
            fft.performRealOnlyInverseTransform (s.data());
            for (int k = 0; k < kN; ++k)
                outAcc[(size_t) c][(size_t) ((newest + 1 + k) % kN)] += s[(size_t) k] * window[(size_t) k] * norm;
        }
    }

    std::atomic<float>* pPitch = nullptr; std::atomic<float>* pFine = nullptr; std::atomic<float>* pForm = nullptr;
    std::atomic<float>* pFormFine = nullptr; std::atomic<float>* pKey = nullptr; std::atomic<float>* pScale = nullptr;
    std::atomic<float>* pCorr = nullptr; std::atomic<float>* pAmt = nullptr; std::atomic<float>* pSpeed = nullptr;
    std::atomic<float>* pMix = nullptr; std::atomic<float>* pOut = nullptr;

    juce::dsp::FFT fft { kOrder }, acfFft { kOrder + 1 };
    std::array<float, kN> window {}, mono {};
    std::array<float, kN * 4> acf {};
    std::array<float, kN> nsdf {};
    std::array<std::array<float, kN>, 2> inRing {}, outAcc {};
    std::array<std::array<float, 2 * kN>, 2> spec {};
    std::array<dsp::PvChannel, 2> pv;
    std::array<dsp::DelayLine, 2> dry;
    juce::int64 pos = 0;
    float corrSemis = 0.0f, lastMidi = 0.0f, inPk = -120.0f, outPk = -120.0f;
};
}

ModuleInfo makePitchFormant()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 17; m.key = "m17"; m.name = "Pitch / Formant Processor";
    m.plate = "17-Pitch-Formant-Processor-Original-Faceplate.png";
    m.params = {
        f ("pitch", "Pitch", -12.0f, 12.0f, 0.0f, U::semitones, 0.0f, 1.0f),
        f ("pitchFine", "Pitch Fine", -100.0f, 100.0f, 0.0f, U::none),
        f ("formant", "Formant", -12.0f, 12.0f, 0.0f, U::semitones, 0.0f, 1.0f),
        f ("formantFine", "Formant Fine", -100.0f, 100.0f, 0.0f, U::none),
        c ("key", "Key", keyNames(), 0),
        c ("scale", "Scale", { "Chromatic", "Major", "Minor", "Harmonic Minor", "Major Pentatonic", "Minor Pentatonic", "Blues" }, 0),
        b_ ("correction", "Correction Enable", false),
        f ("amount", "Correction Amount", 0.0f, 100.0f, 100.0f, U::percent),
        f ("speed", "Speed", 0.0f, 100.0f, 30.0f, U::percent),
        f ("mix", "Mix", 0.0f, 100.0f, 100.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        b_ ("bypass", "Bypass", false) };
    m.controls = {
        ctl::fader ("pitch", { 232, 262, 106, 295 }, { 219, 572, 132, 36 }),
        ctl::knob ("pitchFine", 451, 460, 70, { 382, 553, 134, 38 }),
        ctl::fader ("formant", { 1172, 262, 106, 295 }, { 1159, 572, 132, 35 }),
        ctl::knob ("formantFine", 1388, 458, 70, { 1321, 553, 134, 38 }),
        ctl::combo ("key", { 370, 762, 128, 48 }),
        ctl::combo ("scale", { 521, 762, 124, 48 }),
        ctl::toggle ("correction", { 670, 740, 126, 86 }, juce::Colour (0xff3bff8a)),
        ctl::knob ("amount", 897, 798, 66, { 835, 844, 127, 37 }),
        ctl::knob ("speed", 1065, 800, 66, { 1004, 844, 124, 37 }),
        ctl::knob ("mix", 1265, 778, 64, { 1202, 844, 128, 37 }),
        ctl::knob ("output", 1430, 782, 64, { 1369, 844, 124, 37 }),
        ctl::toggle ("bypass", { 1526, 722, 90, 93 }, juce::Colour (0xffff3b3b)),
        ctl::display (C::Display::pitchTrack, { 586, 255, 501, 256 }),
        ctl::readout (0, "mtext", { 604, 572, 196, 37 }),
        ctl::readout (1, "mtext", { 872, 572, 196, 37 }),
        ctl::readout (2, "dbfs", { 64, 571, 92, 36 }),
        ctl::readout (3, "dbfs", { 1515, 571, 94, 37 }),
        ctl::meter (C::MeterSource::inL,  { 74, 262, 29, 286 }),
        ctl::meter (C::MeterSource::inR,  { 116, 262, 29, 286 }),
        ctl::meter (C::MeterSource::outL, { 1527, 262, 29, 286 }),
        ctl::meter (C::MeterSource::outR, { 1569, 262, 29, 286 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new PitchFormant()); };
    return m;
}
} // namespace hem
