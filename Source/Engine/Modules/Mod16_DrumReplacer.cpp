#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"
#include "Handoff.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace hem
{
namespace
{
/** One drum sample, resampled to the engine rate on the message thread. */
struct DrumSample final : public juce::ReferenceCountedObject
{
    using Ptr = juce::ReferenceCountedObjectPtr<DrumSample>;
    juce::AudioBuffer<float> audio;   // 2 channels at `rate`
    double rate = 48000.0;
    juce::String name;
};

/** Built-in starting sounds (so the plugin works before anything is loaded). */
juce::AudioBuffer<float> synthDrum (int kind, double fs)
{
    const int len = (int) (fs * (kind == 0 ? 0.45 : kind == 1 ? 0.3 : kind == 2 ? 0.09 : 0.35));
    juce::AudioBuffer<float> b (2, len);
    juce::Random rng (16 + kind);
    double phase = 0.0;
    float hp = 0.0f, prev = 0.0f;
    for (int i = 0; i < len; ++i)
    {
        const double t = i / fs;
        float v = 0.0f;
        const float noise = rng.nextFloat() * 2.0f - 1.0f;
        switch (kind)
        {
            case 0: {   // kick: 150 -> 48 Hz sweep, short click
                const double f = 48.0 + 102.0 * std::exp (-t * 30.0);
                phase += juce::MathConstants<double>::twoPi * f / fs;
                v = (float) (std::sin (phase) * std::exp (-t * 7.0)) + noise * 0.15f * (float) std::exp (-t * 400.0);
                break; }
            case 1: {   // snare: 190 Hz body + noise
                phase += juce::MathConstants<double>::twoPi * 190.0 / fs;
                v = (float) (0.5 * std::sin (phase) * std::exp (-t * 25.0)) + noise * 0.6f * (float) std::exp (-t * 14.0);
                break; }
            case 2: {   // closed hat: high-passed noise
                hp = 0.95f * (hp + noise - prev); prev = noise;
                v = hp * 0.7f * (float) std::exp (-t * 60.0);
                break; }
            default: {  // clap: three bursts and a tail
                hp = 0.8f * (hp + noise - prev); prev = noise;
                const double e = (t < 0.01 ? 1.0 : t < 0.02 ? 0.6 : t < 0.03 ? 0.8 : 0.0) * std::exp (-std::fmod (t, 0.01) * 300.0)
                               + 0.5 * std::exp (-(t - 0.03) * 18.0) * (t >= 0.03 ? 1.0 : 0.0);
                v = hp * (float) e * 0.8f;
                break; }
        }
        b.setSample (0, i, v); b.setSample (1, i, v);
    }
    return b;
}

/**
    Drum replacer / enhancer for the full mix.
      Detection (on the summed input): a fast envelope (0.5 ms attack, 10 ms release) jumping
      above a slow one (25 ms / 200 ms) by a margin set by SENSITIVITY (12 dB at 0 .. 3 dB at 100),
      while above an absolute floor (-40 .. -60 dBFS). RETRIGGER is the shortest time between hits.
      A 5 ms lookahead (reported latency) measures each hit's peak before its sample starts, so
      the sample lands exactly on the original hit. VELOCITY MATCH scales each sample by the hit's
      loudness relative to the loudest recent hit (0 % = every hit at full level).
      4 sample slots: LOAD (WAV/AIFF/FLAC/MP3, saved with the project), ENABLE, SOLO, LEVEL.
      Built-in kick / snare / hat / clap until you load your own; slot 1 is enabled by default.
      BLEND: 0 % = original only, 100 % = samples only. OUTPUT trims.
    State: 0 = detector level (0..1, history), 1 = trigger spike (history), 2 = trigger LED.
*/
class DrumReplacer final : public ModuleBase
{
public:
    static constexpr int kSlots = 4, kVoices = 6;

    DrumReplacer() { formats.registerBasicFormats(); }

    int getMaxLatency() const noexcept override { return (int) std::ceil (0.005 * sampleRate) + 2; }
    juce::String fileWildcard() const override { return "*.wav;*.aif;*.aiff;*.flac;*.mp3"; }

    void loadFileFor (int slot, const juce::File& f) override
    {
        if (! juce::isPositiveAndBelow (slot, kSlots)) return;
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (f));
        if (reader == nullptr || reader->lengthInSamples <= 0) { names[(size_t) slot] = "Cannot read file"; return; }
        const int frames = (int) std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (reader->sampleRate * 4.0));
        const int ch = (int) juce::jlimit (1u, 2u, reader->numChannels);
        juce::AudioBuffer<float> b (ch, frames);
        reader->read (&b, 0, frames, 0, true, ch > 1);
        sources[(size_t) slot] = std::move (b);
        sourceRates[(size_t) slot] = reader->sampleRate;
        names[(size_t) slot] = f.getFileNameWithoutExtension();
        paths[(size_t) slot] = f.getFullPathName();
        publishSlot (slot);
        if (state != nullptr)
            state->state.getOrCreateChildWithName ("drumrep_m16", nullptr).setProperty ("slot" + juce::String (slot + 1), paths[(size_t) slot], nullptr);
    }

    void onStateRestored() override
    {
        if (state == nullptr) return;
        const auto tree = state->state.getChildWithName ("drumrep_m16");
        for (int s = 0; s < kSlots; ++s)
        {
            const auto path = tree.getProperty ("slot" + juce::String (s + 1), "").toString();
            const juce::File f (path);
            if (! f.existsAsFile())   // this project uses the built-in sound (or its file is gone)
            {
                if (paths[(size_t) s].isNotEmpty()) { useBuiltIn (s); publishSlot (s); }
                if (path.isNotEmpty()) names[(size_t) s] = "Missing: " + f.getFileName();
                continue;
            }
            if (f.existsAsFile() && f.getFullPathName() != paths[(size_t) s]) loadFileFor (s, f);
        }
    }

    juce::String getText (int which) const override { return names[(size_t) juce::jlimit (0, kSlots - 1, which)]; }

protected:
    int latencySamples() const noexcept override { return look; }
    void bindState (juce::AudioProcessorValueTreeState& s, const ModuleInfo&) override { state = &s; }

    void bind (const Getter& get) override
    {
        pSens = get ("sensitivity"); pRetrig = get ("retrigger"); pVel = get ("velocity"); pBlend = get ("blend"); pOut = get ("output");
        for (int s = 0; s < kSlots; ++s)
        {
            const juce::String k = "s" + juce::String (s + 1) + "_";
            pOn[(size_t) s] = get ((k + "enable").toRawUTF8());
            pSolo[(size_t) s] = get ((k + "solo").toRawUTF8());
            pLevel[(size_t) s] = get ((k + "level").toRawUTF8());
        }
    }

    void prepare (double fs, int) override
    {
        look = (int) std::lround (0.005 * fs);
        for (auto& d : delay) d.prepare (look + 2);
        for (int s = 0; s < kSlots; ++s)
        {
            if (sources[(size_t) s].getNumSamples() == 0) useBuiltIn (s);
            publishSlot (s);
        }
    }

    void reset() noexcept override
    {
        for (auto& d : delay) d.reset();
        for (auto& v : voices) v = Voice {};
        fast = slow = 0.0f; hold = 0; pendingCount = -1; pendingPeak = 0.0f; refPeak = 0.05f; led = 0;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        std::array<DrumSample*, kSlots> smp {};
        for (int s = 0; s < kSlots; ++s) smp[(size_t) s] = slots[(size_t) s].current();

        const float sens = pSens->load() * 0.01f;
        const float margin = 12.0f - 9.0f * sens, floorDb = -40.0f - 20.0f * sens;
        const int retrig = (int) (pRetrig->load() * 0.001 * sampleRate);
        const float vel = pVel->load() * 0.01f, blend = pBlend->load() * 0.01f, outGain = dsp::dbToGain (pOut->load());
        bool anySolo = false;
        for (auto* p : pSolo) anySolo = anySolo || p->load() > 0.5f;
        std::array<float, kSlots> slotGain {};
        for (int s = 0; s < kSlots; ++s)
        {
            const bool on = pOn[(size_t) s]->load() > 0.5f && (! anySolo || pSolo[(size_t) s]->load() > 0.5f);
            slotGain[(size_t) s] = on ? dsp::dbToGain (pLevel[(size_t) s]->load()) : 0.0f;
        }
        const float fA = dsp::msToCoeff (sampleRate, 0.5f), fR = dsp::msToCoeff (sampleRate, 10.0f);
        const float sA = dsp::msToCoeff (sampleRate, 25.0f), sR = dsp::msToCoeff (sampleRate, 200.0f);
        const float refFall = dsp::msToCoeff (sampleRate, 4000.0f);
        float spike = 0.0f;

        for (int i = 0; i < n; ++i)
        {
            const float x = 0.5f * std::abs (L[i] + R[i]);
            fast = x > fast ? fA * fast + (1.0f - fA) * x : fR * fast + (1.0f - fR) * x;
            slow = x > slow ? sA * slow + (1.0f - sA) * x : sR * slow + (1.0f - sR) * x;
            refPeak = juce::jmax (0.02f, refPeak * refFall);
            if (hold > 0) --hold;
            if (pendingCount >= 0)
            {
                pendingPeak = juce::jmax (pendingPeak, x);
                if (pendingCount-- == 0) fire (pendingPeak, vel);
            }
            else if (hold == 0 && dsp::gainToDb (fast) > floorDb && dsp::gainToDb (fast) > dsp::gainToDb (slow) + margin)
            {
                pendingCount = look; pendingPeak = x; hold = juce::jmax (look + 1, retrig);
                led = (int) (0.1 * sampleRate);
                spike = 1.0f;
            }

            delay[0].push (L[i]); delay[1].push (R[i]);
            float ol = delay[0].tap (look), orr = delay[1].tap (look);
            float rl = 0.0f, rr = 0.0f;
            for (auto& v : voices)
            {
                if (v.slot < 0) continue;
                auto* sm = smp[(size_t) v.slot];
                if (sm == nullptr || v.pos >= sm->audio.getNumSamples()) { v.slot = -1; continue; }
                const float g = v.gain * slotGain[(size_t) v.slot];
                rl += sm->audio.getSample (0, v.pos) * g;
                rr += sm->audio.getSample (1, v.pos) * g;
                ++v.pos;
            }
            L[i] = (ol * (1.0f - blend) + rl * blend) * outGain;
            R[i] = (orr * (1.0f - blend) + rr * blend) * outGain;
        }
        led = juce::jmax (0, led - n);
        telemetry.state[0].store (juce::jlimit (0.0f, 1.0f, (dsp::gainToDb (fast) + 60.0f) / 60.0f));
        if (spike > 0.0f) spikeHold = (int) (0.06 * sampleRate);   // visible for 60 ms on the history
        spikeHold = juce::jmax (0, spikeHold - n);
        telemetry.state[1].store (spike > 0.0f || spikeHold > 0 ? 1.0f : 0.0f);
        telemetry.state[2].store (led > 0 ? 1.0f : 0.0f);
    }

private:
    struct Voice { int slot = -1; int pos = 0; float gain = 0.0f; };

    void fire (float peak, float vel) noexcept
    {
        refPeak = juce::jmax (refPeak, peak);
        const float norm = juce::jlimit (0.0f, 1.0f, peak / refPeak);
        const float g = 1.0f - vel + vel * norm;
        for (int s = 0; s < kSlots; ++s)
        {
            auto& v = voices[(size_t) nextVoice];
            nextVoice = (nextVoice + 1) % (kSlots * kVoices);
            v.slot = s; v.pos = 0; v.gain = g;
        }
    }

    void useBuiltIn (int s)
    {
        static const char* builtIn[] = { "Built-in Kick", "Built-in Snare", "Built-in Hat", "Built-in Clap" };
        sources[(size_t) s] = synthDrum (s, sampleRate); sourceRates[(size_t) s] = sampleRate;
        names[(size_t) s] = builtIn[s]; paths[(size_t) s] = {};
    }

    void publishSlot (int s)
    {
        const auto& src = sources[(size_t) s];
        if (src.getNumSamples() == 0) return;
        DrumSample::Ptr d (new DrumSample());
        d->name = names[(size_t) s]; d->rate = sampleRate;
        const double ratio = sourceRates[(size_t) s] / sampleRate;
        const int outLen = juce::jmax (1, (int) std::floor (src.getNumSamples() / ratio));
        d->audio.setSize (2, outLen);
        for (int c = 0; c < 2; ++c)
        {
            const float* in = src.getReadPointer (juce::jmin (c, src.getNumChannels() - 1));
            if (std::abs (ratio - 1.0) < 1.0e-9) d->audio.copyFrom (c, 0, in, juce::jmin (outLen, src.getNumSamples()));
            else { juce::LagrangeInterpolator li; li.process (ratio, in, d->audio.getWritePointer (c), outLen, src.getNumSamples(), 0); }
        }
        slots[(size_t) s].publish (d);
    }

    SmoothParam* pSens = nullptr; SmoothParam* pRetrig = nullptr; SmoothParam* pVel = nullptr;
    SmoothParam* pBlend = nullptr; SmoothParam* pOut = nullptr;
    std::array<SmoothParam*, kSlots> pOn {}, pSolo {}, pLevel {};
    juce::AudioProcessorValueTreeState* state = nullptr;
    juce::AudioFormatManager formats;
    std::array<juce::AudioBuffer<float>, kSlots> sources;
    std::array<double, kSlots> sourceRates {};
    std::array<juce::String, kSlots> names, paths;
    std::array<dsp::Handoff<DrumSample>, kSlots> slots;
    std::array<dsp::DelayLine, 2> delay;
    std::array<Voice, kSlots * kVoices> voices {};
    int spikeHold = 0;
    int nextVoice = 0, look = 240, hold = 0, pendingCount = -1, led = 0;
    float fast = 0.0f, slow = 0.0f, pendingPeak = 0.0f, refPeak = 0.05f;
};
}

ModuleInfo makeDrumReplacer()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 16; m.key = "m16"; m.name = "Drum Replacer";
    m.plate = "16-Drum-Replacer-Original-Faceplate.png";
    m.params = {
        f ("sensitivity", "Sensitivity", 0.0f, 100.0f, 50.0f, U::percent),
        f ("retrigger", "Retrigger", 10.0f, 500.0f, 60.0f, U::ms, 80.0f),
        f ("velocity", "Velocity Match", 0.0f, 100.0f, 70.0f, U::percent),
        f ("blend", "Blend", 0.0f, 100.0f, 50.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db) };
    static const char* ids[4][3] = { { "s1_enable", "s1_solo", "s1_level" }, { "s2_enable", "s2_solo", "s2_level" },
                                     { "s3_enable", "s3_solo", "s3_level" }, { "s4_enable", "s4_solo", "s4_level" } };
    for (int s = 0; s < 4; ++s)
    {
        const juce::String n = "Sample " + juce::String (s + 1) + " ";
        m.params.push_back (b_ (ids[s][0], n + "Enable", s == 0));
        m.params.push_back (b_ (ids[s][1], n + "Solo", false));
        m.params.push_back (f (ids[s][2], n + "Level", -24.0f, 12.0f, 0.0f, U::db));
    }
    m.params.push_back (b_ ("bypass", "Bypass", false));

    const int loadX[4] = { 63, 470, 867, 1266 }, loadW[4] = { 184, 175, 176, 175 };
    const int enX[4] = { 62, 469, 867, 1265 }, enW[4] = { 89, 84, 83, 84 };
    const int soX[4] = { 161, 563, 960, 1358 }, soW[4] = { 86, 83, 84, 84 };
    const int kx[4] = { 340, 739, 1137, 1536 }, ky[4] = { 504, 506, 504, 505 };
    const int bx[4] = { 281, 680, 1077, 1476 };
    const auto green = juce::Colour (0xff3bff8a), gold = juce::Colour (0xfff5c44a);
    for (int s = 0; s < 4; ++s)
    {
        m.controls.push_back (ctl::action (ControlSpec::openFileSlot (s), { loadX[s], 442, loadW[s], 54 }));
        m.controls.push_back (ctl::readout (s, "mtext", { loadX[s] + 2, 511, loadW[s] - 4, 43 }));
        m.controls.push_back (ctl::toggle (ids[s][0], { enX[s], 566, enW[s], 50 }, green));
        m.controls.push_back (ctl::toggle (ids[s][1], { soX[s], 566, soW[s], 50 }, gold));
        m.controls.push_back (ctl::knob (ids[s][2], kx[s], ky[s], 58, { bx[s], 581, 119, 36 }));
    }
    auto detect = ctl::display (C::Display::detectHistory, { 313, 193, 1077, 150 });
    detect.text = "INPUT LEVEL|TRIGGERS";
    for (auto&& c : std::initializer_list<ControlSpec> {
             ctl::knob ("sensitivity", 433, 770, 68, { 360, 837, 140, 39 }),
             ctl::knob ("retrigger",   649, 768, 68, { 582, 837, 139, 39 }),
             ctl::knob ("velocity",    870, 772, 68, { 802, 837, 140, 39 }),
             ctl::knob ("blend",      1091, 767, 68, { 1023, 837, 140, 39 }),
             ctl::knob ("output",     1313, 771, 68, { 1244, 837, 140, 39 }),
             ctl::led (2, 1529, 745, 21, juce::Colour (0xffff8a1e)),
             ctl::toggle ("bypass", { 1458, 805, 147, 55 }, juce::Colour (0xffff3b3b)),
             detect,
             ctl::meter (C::MeterSource::inL,  { 100, 133, 29, 214 }),
             ctl::meter (C::MeterSource::inR,  { 162, 133, 29, 214 }),
             ctl::meter (C::MeterSource::outL, { 1481, 133, 30, 214 }),
             ctl::meter (C::MeterSource::outR, { 1542, 133, 29, 214 }) })
        m.controls.push_back (c);
    m.create = [] { return std::unique_ptr<ModuleBase> (new DrumReplacer()); };
    return m;
}
} // namespace hem
