#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
/**
    Rotary / Tremolo / Autopan.
      TREMOLO : gain = 1 - depth * (1 - lfo) / 2. WIDTH offsets the right channel's LFO by up
                to half a cycle (0 = both sides together, 100 % = alternating).
      AUTOPAN : the signal is moved left/right (equal-power) by the LFO * depth. WIDTH keeps
                that much of the original stereo image (0 = mono source panned).
      ROTARY  : rotating-speaker model. 800 Hz LR4 split into horn (highs) and drum (lows).
                Each rotor: amplitude modulation, Doppler (modulated delay: horn 0.35 ms,
                drum 0.15 ms at full depth) and two virtual mics spread by WIDTH.
                SLOW / FAST / BRAKE set the target speed; rotors accelerate / brake with
                ROTARY RAMP (seconds to reach ~63 % of the change). FAST horn = SPEED Hz,
                SLOW horn = 0.12 * SPEED, drum = 0.85 * horn. BRAKE stops both rotors.
      SPEED in Hz, or with TEMPO SYNC one cycle per note value at TEMPO (tremolo / autopan;
      rotary keeps Hz). out = dry * (1 - mix) + wet * mix, then Output. Zero latency.
*/
class RotaryTremoloAutopan final : public ModuleBase
{
public:
    static constexpr float kSpeedLo = 0.1f, kSpeedHi = 12.0f, kSpeedCentre = 2.0f;

    juce::String getText (int) const override
    {
        if (pSync == nullptr) return {};
        if (pSync->load() > 0.5f && (int) std::lround (pMode->load()) != 0)
            return dsp::kSyncDivisions[dsp::syncIndex (dsp::toNormalised (pSpeed->load(), kSpeedLo, kSpeedHi, kSpeedCentre))].name;
        const float s = pSpeed->load();
        return juce::String (s, s < 1.0f ? 2 : 1) + " Hz";
    }

    /** Display: left (0) / right (1) gain-or-position curve over the next 2 cycles, -1..1. */
    double curveDb (int ch, double t) const override
    {
        const int mode = (int) std::lround (pMode->load());
        const float depth = pDepth->load() * 0.01f, width = pWidth->load() * 0.01f;
        const double ph = displayPhase.load() + 2.0 * t;
        if (mode == 0)   // rotary: horn position seen by the left / right mic
            return depth * std::cos ((ph + (ch == 0 ? -0.25 : 0.25) * width) * juce::MathConstants<double>::twoPi);
        const auto shape = (dsp::LfoShape) juce::jlimit (0, 5, (int) std::lround (pShape->load()));
        const double off = mode == 1 ? (ch == 1 ? 0.5 * width : 0.0) : 0.0;
        const float held = shape == dsp::LfoShape::random ? (float) std::sin (std::floor (ph + off) * 12.9898) : 0.0f;
        const float v = depth * dsp::lfoValue (shape, ph + off, held);
        return mode == 2 && ch == 1 ? -v : v;
    }

protected:
    void bind (const Getter& get) override
    {
        pMode = get ("mode"); pSync = get ("sync"); pTempo = get ("tempo"); pSpeed = get ("speed"); pDepth = get ("depth");
        pWidth = get ("width"); pMix = get ("mix"); pOut = get ("output"); pRotor = get ("rotor"); pRamp = get ("ramp");
        pShape = get ("shape");
    }

    void prepare (double fs, int) override
    {
        for (auto& x : split) x.setup (fs, 800.0);
        for (auto& l : hornLine) l.prepare ((int) std::ceil (0.002 * fs) + 8);
        for (auto& l : drumLine) l.prepare ((int) std::ceil (0.002 * fs) + 8);
        for (auto& s : stepSmooth) s.setup (fs, 6.0f);
    }

    void reset() noexcept override
    {
        for (auto& x : split) x.reset();
        for (auto& l : hornLine) l.reset();
        for (auto& l : drumLine) l.reset();
        phase = hornAngle = drumAngle = 0.0;
        hornRate = drumRate = targetRotor (0.12);
        held = { 0.0f, 0.0f };
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const int mode = juce::jlimit (0, 2, (int) std::lround (pMode->load()));
        const float depth = pDepth->load() * 0.01f, width = pWidth->load() * 0.01f;
        const float mix = pMix->load() * 0.01f, outGain = dsp::dbToGain (pOut->load());
        const auto shape = (dsp::LfoShape) juce::jlimit (0, 5, (int) std::lround (pShape->load()));

        if (mode == 0)
        {
            processRotary (L, R, n, depth, width, mix, outGain);
            displayPhase.store (hornAngle);
            return;
        }

        const double rateHz = pSync->load() > 0.5f
            ? 1.0 / dsp::syncSeconds (dsp::syncIndex (dsp::toNormalised (pSpeed->load(), kSpeedLo, kSpeedHi, kSpeedCentre)), pTempo->load())
            : (double) pSpeed->load();
        const double inc = rateHz / sampleRate;
        const double rOff = mode == 1 ? 0.5 * width : 0.0;

        for (int i = 0; i < n; ++i)
        {
            float lfo[2];
            for (int c = 0; c < 2; ++c)
            {
                const double ph = phase + (c == 1 ? rOff : 0.0);
                if (shape == dsp::LfoShape::random && (ph - std::floor (ph)) < inc) held[(size_t) c] = rng.next();
                float v = dsp::lfoValue (shape, ph, held[(size_t) c]);
                if (shape == dsp::LfoShape::random || shape == dsp::LfoShape::square || shape == dsp::LfoShape::sawUp || shape == dsp::LfoShape::sawDown)
                    v = stepSmooth[(size_t) c].process (v);
                lfo[c] = v;
            }
            const float dl = L[i], dr = R[i];
            float wl, wr;
            if (mode == 1)
            {
                wl = dl * (1.0f - depth * 0.5f * (1.0f - lfo[0]));
                wr = dr * (1.0f - depth * 0.5f * (1.0f - lfo[1]));
            }
            else
            {
                const float mono = 0.5f * (dl + dr);
                const float sl = mono + width * (dl - mono), sr = mono + width * (dr - mono);
                const float pan = juce::jlimit (-1.0f, 1.0f, depth * lfo[0]);
                const float a = (pan + 1.0f) * 0.25f * juce::MathConstants<float>::pi;
                // equal-power pan, normalised so the centre position is unity
                wl = sl * std::cos (a) * 1.41421356f;
                wr = sr * std::sin (a) * 1.41421356f;
            }
            L[i] = (dl * (1.0f - mix) + wl * mix) * outGain;
            R[i] = (dr * (1.0f - mix) + wr * mix) * outGain;
            phase += inc;
            if (phase >= 1.0) phase -= 1.0;
        }
        displayPhase.store (phase);
    }

private:
    double targetRotor (double factor) const noexcept { return (double) pSpeed->load() * factor; }

    void processRotary (float* L, float* R, int n, float depth, float width, float mix, float outGain) noexcept
    {
        const int rotor = juce::jlimit (0, 2, (int) std::lround (pRotor->load()));
        const double hornTarget = rotor == 2 ? 0.0 : targetRotor (rotor == 1 ? 1.0 : 0.12);
        const double drumTarget = hornTarget * 0.85;
        const double rampCoeff = std::exp (-1.0 / (juce::jmax (0.05f, pRamp->load()) * sampleRate));
        const double drumCoeff = std::exp (-1.0 / (juce::jmax (0.05f, pRamp->load()) * 1.6 * sampleRate));  // heavier drum
        const float hornDop = depth * 0.00035f * (float) sampleRate, drumDop = depth * 0.00015f * (float) sampleRate;
        const float micA = (float) (width * 0.25);   // mic offset in cycles (0 .. 90 degrees)
        constexpr double twoPi = juce::MathConstants<double>::twoPi;

        for (int i = 0; i < n; ++i)
        {
            hornRate = hornTarget + rampCoeff * (hornRate - hornTarget);
            drumRate = drumTarget + drumCoeff * (drumRate - drumTarget);
            hornAngle += hornRate / sampleRate; if (hornAngle >= 1.0) hornAngle -= 1.0;
            drumAngle += drumRate / sampleRate; if (drumAngle >= 1.0) drumAngle -= 1.0;

            const float dl = L[i], dr = R[i];
            const float mono = 0.5f * (dl + dr);
            float lo, hi;
            split[0].split (mono, lo, hi);

            hornLine[0].push (hi);
            drumLine[0].push (lo);
            const float hs = (float) std::sin (hornAngle * twoPi), ds = (float) std::sin (drumAngle * twoPi);
            const float hornSig = dsp::hermite (hornLine[0], 1.0f + hornDop * (1.0f + hs));
            const float drumSig = dsp::hermite (drumLine[0], 1.0f + drumDop * (1.0f + ds));

            auto micGain = [&] (double angle, double offset, float amount)
            { return 1.0f - amount * 0.5f * (1.0f - (float) std::cos ((angle + offset) * twoPi)); };
            const float hl = micGain (hornAngle, -micA, depth * 0.7f), hr = micGain (hornAngle, micA, depth * 0.7f);
            const float ql = micGain (drumAngle, -micA, depth * 0.35f), qr = micGain (drumAngle, micA, depth * 0.35f);
            const float wl = hornSig * hl + drumSig * ql;
            const float wr = hornSig * hr + drumSig * qr;
            L[i] = (dl * (1.0f - mix) + wl * mix) * outGain;
            R[i] = (dr * (1.0f - mix) + wr * mix) * outGain;
        }
    }

    std::atomic<float>* pMode = nullptr; std::atomic<float>* pSync = nullptr; std::atomic<float>* pTempo = nullptr;
    std::atomic<float>* pSpeed = nullptr; std::atomic<float>* pDepth = nullptr; std::atomic<float>* pWidth = nullptr;
    std::atomic<float>* pMix = nullptr; std::atomic<float>* pOut = nullptr; std::atomic<float>* pRotor = nullptr;
    std::atomic<float>* pRamp = nullptr; std::atomic<float>* pShape = nullptr;

    std::array<dsp::LR4, 1> split;
    std::array<dsp::DelayLine, 1> hornLine, drumLine;
    std::array<dsp::Smoother, 2> stepSmooth;
    std::array<float, 2> held { 0.0f, 0.0f };
    dsp::Rng rng;
    double phase = 0.0, hornAngle = 0.0, drumAngle = 0.0, hornRate = 0.0, drumRate = 0.0;
    std::atomic<double> displayPhase { 0.0 };
};
}

ModuleInfo makeRotaryTremoloAutopan()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 24; m.key = "m24"; m.name = "Rotary / Tremolo / Autopan";
    m.plate = "24-Rotary-Tremolo-Autopan-Original-Faceplate.png";
    m.params = {
        c ("mode", "Effect Mode", { "Rotary", "Tremolo", "Autopan" }, 1),
        b_ ("sync", "Tempo Sync", false),
        f ("tempo", "Tempo", 40.0f, 240.0f, 120.0f, U::none, 0.0f, 1.0f),
        f ("speed", "Speed", RotaryTremoloAutopan::kSpeedLo, RotaryTremoloAutopan::kSpeedHi, 5.0f, U::hz, RotaryTremoloAutopan::kSpeedCentre),
        f ("depth", "Depth", 0.0f, 100.0f, 60.0f, U::percent),
        f ("width", "Width", 0.0f, 100.0f, 80.0f, U::percent),
        f ("mix", "Mix", 0.0f, 100.0f, 100.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        c ("rotor", "Rotary Speed", { "Slow", "Fast", "Brake" }, 0),
        f ("ramp", "Rotary Ramp", 0.1f, 5.0f, 1.2f, U::seconds, 1.0f),
        c ("shape", "Mod Shape", dsp::lfoShapeNames(), 0),
        b_ ("bypass", "Bypass", false) };

    m.controls = {
        ctl::radio ("mode", 0, { 277, 515, 217, 58 }, juce::Colour (0xff2ec8ff)),
        ctl::radio ("mode", 1, { 516, 515, 218, 58 }, juce::Colour (0xff2ec8ff)),
        ctl::radio ("mode", 2, { 757, 515, 219, 58 }, juce::Colour (0xff2ec8ff)),
        ctl::toggle ("sync", { 1049, 527, 112, 42 }, juce::Colour (0xfff5c44a)),
        ctl::stepper ("tempo", { 1207, 525, 168, 22 }, { 1207, 547, 168, 22 }, { 1207, 525, 168, 44 }),
        ctl::toggle ("bypass", { 1426, 523, 155, 50 }, juce::Colour (0xffff3b3b)),
        ctl::knobTextBox ("speed", 311, 715, 72, { 242, 787, 141, 39 }),
        ctl::readout (0, "mtext", { 242, 787, 141, 39 }),
        ctl::knob ("depth", 510, 713, 72, { 442, 787, 141, 39 }),
        ctl::knob ("width", 711, 715, 72, { 643, 787, 141, 39 }),
        ctl::knob ("mix", 911, 713, 72, { 844, 787, 140, 39 }),
        ctl::knob ("output", 1114, 713, 72, { 1045, 787, 140, 39 }),
        ctl::radio ("rotor", 0, { 1248, 640, 137, 42 }, juce::Colour (0xff3bff7a)),
        ctl::radio ("rotor", 1, { 1248, 695, 137, 42 }, juce::Colour (0xfff5c44a)),
        ctl::radio ("rotor", 2, { 1248, 749, 137, 42 }, juce::Colour (0xffff3b3b)),
        ctl::knob ("ramp", 1530, 712, 72, { 1463, 787, 140, 39 }),
        ctl::combo ("shape", { 1239, 859, 278, 42 }),
        ctl::display (C::Display::lfoCurves, { 299, 229, 1071, 199 }),
        ctl::meter (C::MeterSource::inL,  { 97, 210, 20, 265 }),
        ctl::meter (C::MeterSource::inR,  { 144, 210, 20, 265 }),
        ctl::meter (C::MeterSource::outL, { 1507, 210, 21, 265 }),
        ctl::meter (C::MeterSource::outR, { 1555, 210, 20, 265 }) };

    m.create = [] { return std::unique_ptr<ModuleBase> (new RotaryTremoloAutopan()); };
    return m;
}
} // namespace hem
