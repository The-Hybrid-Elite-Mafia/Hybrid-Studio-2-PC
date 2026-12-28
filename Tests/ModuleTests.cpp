#include "Engine/HybridEngine.h"
#include "IO/PresetManager.h"
#include "IO/ChainPresets.h"
#include "Engine/Modules/ModuleMakers.h"
#include "Engine/Modules/Convolver.h"
#include "Engine/Modules/Vocoder.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>

namespace hemtest { void beginTracking(); int endTracking(); }

using namespace hem;

namespace
{
constexpr double kFs = 48000.0;
constexpr int kBlock = 512;

void setP (HybridEngine& e, const juce::String& id, float plain)
{
    auto* p = e.getAPVTS().getParameter (id);
    jassert (p != nullptr);
    if (p != nullptr) p->setValueNotifyingHost (p->convertTo0to1 (plain));
}

/** Goertzel magnitude (linear, amplitude-normalised) of x at freq over the last `len` samples. */
double tone (const std::vector<float>& x, double freq, size_t len)
{
    const size_t start = x.size() - len;
    const double w = 2.0 * juce::MathConstants<double>::pi * freq / kFs, c = 2.0 * std::cos (w);
    double s1 = 0, s2 = 0;
    for (size_t i = start; i < x.size(); ++i)
    {
        const double hann = 0.5 - 0.5 * std::cos (2.0 * juce::MathConstants<double>::pi * (double) (i - start) / (double) len);
        const double s0 = x[i] * hann + c * s1 - s2;
        s2 = s1; s1 = s0;
    }
    return 4.0 * std::sqrt (std::max (0.0, s1 * s1 + s2 * s2 - c * s1 * s2)) / (double) len;   // Hann coherent gain 0.5
}

double db (double lin) { return 20.0 * std::log10 (std::max (1.0e-12, lin)); }

using Gen = std::function<void (size_t i, float& l, float& r)>;

/** Runs a module standalone (prepared through the engine) and returns its output. */
std::pair<std::vector<float>, std::vector<float>> runModule (ModuleBase& m, size_t total, const Gen& gen)
{
    std::vector<float> L (total), R (total);
    for (size_t i = 0; i < total; ++i) gen (i, L[i], R[i]);
    for (size_t off = 0; off < total; off += kBlock)
    {
        const int n = (int) std::min ((size_t) kBlock, total - off);
        m.run (L.data() + off, R.data() + off, n);
    }
    return { L, R };
}

float sine (size_t i, double f, double a = 1.0) { return (float) (a * std::sin (2.0 * juce::MathConstants<double>::pi * f * (double) i / kFs)); }

bool waitFor (const std::function<bool()>& cond, int timeoutMs)
{
    const auto end = juce::Time::getMillisecondCounter() + (juce::uint32) timeoutMs;
    while (! cond())
    {
        if (juce::Time::getMillisecondCounter() > end) return false;
        juce::Thread::sleep (10);
    }
    return true;
}

/** Writes a 24-bit stereo WAV; gen fills one frame. */
bool writeWav (const juce::File& f, int frames, const Gen& gen)
{
    juce::AudioBuffer<float> b (2, frames);
    for (int i = 0; i < frames; ++i)
    {
        float l, r;
        gen ((size_t) i, l, r);
        b.setSample (0, i, l); b.setSample (1, i, r);
    }
    f.deleteFile();
    std::unique_ptr<juce::OutputStream> os = f.createOutputStream();
    if (os == nullptr) return false;
    juce::WavAudioFormat wav;
    auto writer = wav.createWriterFor (os, juce::AudioFormatWriterOptions().withSampleRate (kFs).withNumChannels (2).withBitsPerSample (24));
    return writer != nullptr && writer->writeFromAudioSampleBuffer (b, 0, frames);
}

double rms (const std::vector<float>& x, size_t from)
{
    double s = 0; for (size_t i = from; i < x.size(); ++i) s += (double) x[i] * x[i];
    return std::sqrt (s / (double) (x.size() - from));
}

struct Rig
{
    Rig() { e.prepareToPlay (kFs, kBlock); }
    ModuleBase& mod (int idx) { return *e.getRack().getModule (idx); }
    void set (int idx, const char* local, float v) { setP (e, moduleInfo (idx)->paramId (local), v); }
    void prepareModule (int idx) { mod (idx).prepareBase (kFs, kBlock); }
    HybridEngine e;
};
}

//==============================================================================
class ModuleSpecTests final : public juce::UnitTest
{
public:
    ModuleSpecTests() : juce::UnitTest ("Module Specs", "HEM") {}

    void runTest() override
    {
        beginTest ("Registry: 31 stable entries, plates on disk");
        const auto& reg = moduleRegistry();
        expectEquals ((int) reg.size(), kNumModuleTypes);
        juce::StringArray keys;
        int built = 0;
        const juce::File faceplates = juce::File (HEM_SOURCE_DIR).getChildFile ("Assets/Faceplates");
        for (int i = 0; i < (int) reg.size(); ++i)
        {
            const auto& m = reg[(size_t) i];
            expectEquals (m.index, i + 1);
            expect (! keys.contains (m.key), "duplicate key");
            keys.add (m.key);
            expect (faceplates.getChildFile (m.plate).existsAsFile(), juce::String ("missing plate ") + m.plate);
            if (m.create) ++built;
        }
        expectEquals (built, 31);
        expectEquals (rackSlotChoices().size(), kNumModuleTypes + 1);

        beginTest ("Every control references a declared parameter of the right type");
        for (const auto& m : reg)
        {
            if (! m.create) continue;
            juce::StringArray ids, used;
            for (const auto& p : m.params)
            {
                expect (! ids.contains (p.id), juce::String (m.key) + ": duplicate param " + p.id);
                ids.add (p.id);
            }
            for (const auto& c : m.controls)
            {
                expect (juce::Rectangle<int> (0, 0, 1673, 941).contains (c.area), juce::String (m.key) + ": control outside plate");
                if (! c.valueBox.isEmpty())
                    expect (juce::Rectangle<int> (0, 0, 1673, 941).contains (c.valueBox), juce::String (m.key) + ": value box outside plate");

                using K = ControlSpec::Kind;
                if (c.kind != K::knob && c.kind != K::toggle && c.kind != K::radio && c.kind != K::combo && c.kind != K::stepper
                    && c.kind != K::panelToggle && c.kind != K::fader)
                    continue;
                juce::StringArray locals;   // a band-selected control binds to one param per selectable band
                if (juce::String (c.selector).isNotEmpty())
                {
                    const auto sel = std::find_if (m.params.begin(), m.params.end(), [&] (const ParamSpec& p) { return juce::String (p.id) == c.selector; });
                    expect (sel != m.params.end() && sel->type == ParamSpec::Type::choice, juce::String (m.key) + ": bad selector " + c.selector);
                    if (sel != m.params.end())
                        for (int k = 0; k < sel->choices.size(); ++k) locals.add (c.paramFor (k));
                }
                else locals.add (c.param);
                for (const auto& local : locals)
                {
                    const auto it = std::find_if (m.params.begin(), m.params.end(), [&] (const ParamSpec& p) { return juce::String (p.id) == local; });
                    expect (it != m.params.end(), juce::String (m.key) + ": control bound to unknown param " + local);
                    if (it == m.params.end()) continue;
                    used.addIfNotAlreadyThere (local);
                    using T = ParamSpec::Type;
                    if (c.kind == K::knob || c.kind == K::stepper || c.kind == K::fader) expect (it->type == T::floating, juce::String (m.key) + " " + local + ": knob on non-float");
                    if (c.kind == K::toggle || c.kind == K::panelToggle) expect (it->type == T::boolean, juce::String (m.key) + " " + local + ": toggle on non-bool");
                    if (c.kind == K::radio)  expect (it->type == T::choice && c.option < it->choices.size(), juce::String (m.key) + " " + local + ": bad radio");
                    if (c.kind == K::combo)  expect (it->type == T::choice, juce::String (m.key) + " " + local + ": combo on non-choice");
                }
            }
            for (const auto& p : m.params)
            {
                if (p.hidden)   // state parameters (e.g. a stored match curve) must not also be on the plate
                    expect (! used.contains (p.id), juce::String (m.key) + ": hidden param has a control: " + p.id);
                else if (juce::String (p.id) != "bypass")
                    expect (used.contains (p.id), juce::String (m.key) + ": param without a control: " + p.id);
            }
            for (const auto& c : m.controls)
                if (c.kind == ControlSpec::Kind::action || c.kind == ControlSpec::Kind::panelAction)
                    expect (c.option != 0, juce::String (m.key) + ": action without an id");
        }

        beginTest ("Parts drawn into empty plate space never overlap painted sockets");
        for (const auto& m : reg)
        {
            if (! m.create) continue;
            using K = ControlSpec::Kind;
            auto isDrawn = [] (const ControlSpec& c)
            {
                return c.kind == K::label || c.kind == K::panelToggle || c.kind == K::presetName || c.kind == K::panelAction
                    || (c.kind == K::readout && juce::String (c.format) == "text") || c.drawnBox;
            };
            for (const auto& a : m.controls)
            {
                if (! isDrawn (a)) continue;
                for (const auto& b : m.controls)
                {
                    if (&a == &b || isDrawn (b)) continue;
                    expect (! a.area.intersects (b.area), juce::String (m.key) + ": drawn part overlaps " + b.param);
                    if (! a.valueBox.isEmpty()) expect (! a.valueBox.intersects (b.area), juce::String (m.key) + ": drawn box overlaps " + b.param);
                }
            }
        }

        beginTest ("Engine binds every module parameter");
        HybridEngine e;
        expect (e.getRack().isAllBound());
        for (int s = 0; s < kRackSlots; ++s)
            expect (e.getAPVTS().getParameter (rackSlotParamId (s)) != nullptr);
    }
};

//==============================================================================
class ModuleDspTests final : public juce::UnitTest
{
public:
    ModuleDspTests() : juce::UnitTest ("Module DSP", "HEM") {}

    void runTest() override
    {
        const size_t N = 48000;

        beginTest ("01 Transient Architect: neutral is bit-transparent, +attack lifts onsets");
        {
            Rig r;
            auto burst = [] (size_t i, float& l, float& rr)
            {
                const size_t ph = i % 12000;
                const float env = ph < 6000 ? std::exp (-(float) ph / 1500.0f) : 0.0f;
                l = rr = env * sine (i, 220.0, 0.5);
            };
            std::vector<float> ref (N), dummy (N);
            for (size_t i = 0; i < N; ++i) burst (i, ref[i], dummy[i]);
            auto [l0, r0] = runModule (r.mod (1), N, burst);
            double maxDiff = 0; for (size_t i = 0; i < N; ++i) maxDiff = std::max (maxDiff, (double) std::abs (l0[i] - ref[i]));
            expectWithinAbsoluteError (maxDiff, 0.0, 1.0e-6);

            r.set (1, "attack", 100.0f);
            r.prepareModule (1);
            auto [l1, r1] = runModule (r.mod (1), N, burst);
            auto peakIn = [&] (const std::vector<float>& x, size_t a, size_t b) { float p = 0; for (size_t i = a; i < b; ++i) p = std::max (p, std::abs (x[i])); return p; };
            const double onsetGain = db (peakIn (l1, 24000, 24300) / peakIn (ref, 24000, 24300));
            const double tailGain  = db (peakIn (l1, 27000, 29000) / peakIn (ref, 27000, 29000));
            logMessage ("    onset " + juce::String (onsetGain, 2) + " dB, tail " + juce::String (tailGain, 2) + " dB");
            expectGreaterThan (onsetGain - tailGain, 3.0);
        }

        beginTest ("04 Multiband: flat when idle, compresses only the loud band");
        {
            Rig r;
            for (int b = 1; b <= 4; ++b) r.set (4, (juce::String ("b") + juce::String (b) + "_thresh").toRawUTF8(), 0.0f);
            r.prepareModule (4);
            for (double f : { 60.0, 700.0, 3000.0, 12000.0 })
            {
                auto [l, rr] = runModule (r.mod (4), N, [f] (size_t i, float& a, float& b) { a = b = sine (i, f, 0.1); });
                expectWithinAbsoluteError (db (tone (l, f, 16384) / 0.1), 0.0, 0.1);
            }
            r.set (4, "b1_thresh", -30.0f);
            r.set (4, "b1_ratio", 10.0f);
            r.prepareModule (4);
            auto [lo, ro] = runModule (r.mod (4), N, [] (size_t i, float& a, float& b) { a = b = sine (i, 60.0, 0.5) + sine (i, 6000.0, 0.05); });
            const double lowDb = db (tone (lo, 60.0, 16384) / 0.5), highDb = db (tone (lo, 6000.0, 16384) / 0.05);
            logMessage ("    60 Hz " + juce::String (lowDb, 2) + " dB, 6 kHz " + juce::String (highDb, 2) + " dB");
            expectLessThan (lowDb, -10.0);
            expectWithinAbsoluteError (highDb, 0.0, 0.3);
            expectGreaterThan (r.mod (4).telemetry.state[0].load(), 10.0f);
        }

        beginTest ("08 Smart Gate: closes quiet signal by Range, passes loud, lookahead = latency");
        {
            Rig r;
            r.set (8, "threshold", -30.0f);
            r.set (8, "range", -60.0f);
            r.prepareModule (8);
            auto [q, qr] = runModule (r.mod (8), N, [] (size_t i, float& a, float& b) { a = b = sine (i, 1000.0, 0.001); });
            expectLessThan (db (tone (q, 1000.0, 16384) / 0.001), -55.0);
            auto [ld, lr] = runModule (r.mod (8), N, [] (size_t i, float& a, float& b) { a = b = sine (i, 1000.0, 0.5); });
            expectWithinAbsoluteError (db (tone (ld, 1000.0, 16384) / 0.5), 0.0, 0.1);

            r.set (8, "mode", 1.0f);  // expander, ratio 2: 10 dB under threshold -> ~10 dB more down
            r.set (8, "ratio", 2.0f);
            r.prepareModule (8);
            const float a10 = std::pow (10.0f, -40.0f / 20.0f) * 1.41421356f;   // -40 dBFS RMS = -36.99 dBFS peak (detector is peak)
            auto [ex, exr] = runModule (r.mod (8), N, [a10] (size_t i, float& a, float& b) { a = b = sine (i, 1000.0, a10); });
            const double expDb = db (tone (ex, 1000.0, 16384) / a10);
            logMessage ("    expander gain @ peak -37 dBFS: " + juce::String (expDb, 2) + " dB");
            expectWithinAbsoluteError (expDb, (-36.99 - -30.0) * (2.0 - 1.0), 1.5);   // (level - threshold) * (ratio - 1)

            r.set (8, "lookahead", 5.0f);
            expectEquals (r.mod (8).getLatency(), 240);
        }

        beginTest ("08 Smart Gate sidechain: HPF stops low-end bleed opening the gate; Key Listen = filtered key");
        {
            Rig r;
            auto* hp = r.e.getAPVTS().getParameter (moduleInfo (8)->paramId ("scHpf"));
            auto* lpf = r.e.getAPVTS().getParameter (moduleInfo (8)->paramId ("scLpf"));
            expectEquals (hp->getCurrentValueAsText(), juce::String ("OFF"));
            expectEquals (lpf->getCurrentValueAsText(), juce::String ("OFF"));
            r.set (8, "threshold", -20.0f);
            r.set (8, "range", -60.0f);
            // loud 60 Hz "kick bleed" + quiet 3 kHz content that should stay gated
            auto gen = [] (size_t i, float& a, float& b) { a = b = sine (i, 60.0, 0.5) + sine (i, 3000.0, 0.01); };
            r.prepareModule (8);
            auto [open1, o1r] = runModule (r.mod (8), N, gen);
            expectWithinAbsoluteError (db (tone (open1, 3000.0, 16384) / 0.01), 0.0, 0.5);       // bleed opens the gate

            r.set (8, "scHpf", 800.0f);
            r.prepareModule (8);
            auto [closed, cr] = runModule (r.mod (8), N, gen);
            const double gated = db (tone (closed, 3000.0, 16384) / 0.01);
            logMessage ("    3 kHz with SC HPF 800 Hz: " + juce::String (gated, 1) + " dB (gate held closed)");
            expectLessThan (gated, -50.0);

            r.set (8, "keyListen", 1.0f);
            r.prepareModule (8);
            auto [key, kr] = runModule (r.mod (8), N, gen);
            const double k60 = db (tone (key, 60.0, 16384) / 0.5), k3k = db (tone (key, 3000.0, 16384) / 0.01);
            logMessage ("    Key Listen: 60 Hz " + juce::String (k60, 1) + " dB, 3 kHz " + juce::String (k3k, 1) + " dB");
            expectLessThan (k60, -40.0);                        // 12 dB/oct @ 800 Hz removes the bleed from the key
            expectWithinAbsoluteError (k3k, 0.0, 0.5);          // key passes the band the detector listens to

            r.set (8, "keyListen", 0.0f); r.set (8, "scHpf", 20.0f); r.set (8, "scLpf", 500.0f);
            r.prepareModule (8);
            auto [lp, lpr] = runModule (r.mod (8), N, [] (size_t i, float& a, float& b) { a = b = sine (i, 6000.0, 0.3); });
            expectLessThan (db (tone (lp, 6000.0, 16384) / 0.3), -50.0);   // SC LPF hides 6 kHz from the detector -> stays closed
        }

        beginTest ("10 Hum & Buzz: removes 60 Hz series, keeps 1 kHz");
        {
            Rig r;
            r.set (10, "attenuation", 40.0f);
            r.set (10, "sensitivity", 100.0f);
            r.prepareModule (10);
            auto gen = [] (size_t i, float& a, float& b)
            {
                float hum = 0.0f;
                for (int k = 1; k <= 5; ++k) hum += sine (i, 60.0 * k, 0.05 / k);
                a = b = hum + sine (i, 1000.0, 0.1);
            };
            auto [l, rr] = runModule (r.mod (10), N * 2, gen);
            const double hum60 = db (tone (l, 60.0, 32768) / 0.05), hum180 = db (tone (l, 180.0, 32768) / (0.05 / 3));
            const double keep = db (tone (l, 1000.0, 32768) / 0.1);
            logMessage ("    60 Hz " + juce::String (hum60, 1) + " dB, 180 Hz " + juce::String (hum180, 1) + " dB, 1 kHz " + juce::String (keep, 2) + " dB");
            expectLessThan (hum60, -25.0);
            expectLessThan (hum180, -25.0);
            expectWithinAbsoluteError (keep, 0.0, 0.5);
            expectGreaterThan (r.mod (10).telemetry.state[0].load(), 0.5f);
        }

        beginTest ("11 DC / Subsonic: removes DC and subsonics, keeps audio band, reports offsets");
        {
            Rig r;
            r.set (11, "cutoff", 40.0f);
            r.prepareModule (11);
            auto [l, rr] = runModule (r.mod (11), N * 3, [] (size_t i, float& a, float& b) { a = b = 0.3f + sine (i, 1000.0, 0.2) + sine (i, 10.0, 0.2); });
            double mean = 0; for (size_t i = l.size() - 48000; i < l.size(); ++i) mean += l[i];
            mean /= 48000.0;
            expectWithinAbsoluteError (mean, 0.0, 2.0e-3);
            expectWithinAbsoluteError (db (tone (l, 1000.0, 32768) / 0.2), 0.0, 0.1);
            expectLessThan (db (tone (l, 10.0, 32768) / 0.2), -30.0);
            expectWithinAbsoluteError (r.mod (11).telemetry.state[0].load(), 0.3f, 0.02f);
        }

        beginTest ("12 Stereo Phase Lab: width 0 = mono, swap, invert, mono bass, balance");
        {
            Rig r;
            auto stereo = [] (size_t i, float& a, float& b) { a = sine (i, 300.0, 0.4); b = sine (i, 700.0, 0.3); };
            r.set (12, "width", 0.0f); r.prepareModule (12);
            auto [l0, r0] = runModule (r.mod (12), N, stereo);
            double d = 0; for (size_t i = 0; i < N; ++i) d = std::max (d, (double) std::abs (l0[i] - r0[i]));
            expectWithinAbsoluteError (d, 0.0, 1.0e-6);

            r.set (12, "width", 100.0f); r.set (12, "swap", 1.0f); r.prepareModule (12);
            auto [l1, r1] = runModule (r.mod (12), N, stereo);
            expectWithinAbsoluteError ((double) l1[1000], (double) sine (1000, 700.0, 0.3), 1.0e-5);
            expectWithinAbsoluteError ((double) r1[1000], (double) sine (1000, 300.0, 0.4), 1.0e-5);

            r.set (12, "swap", 0.0f); r.set (12, "invertL", 1.0f); r.prepareModule (12);
            auto [l2, r2] = runModule (r.mod (12), N, stereo);
            expectWithinAbsoluteError ((double) l2[1000], -(double) sine (1000, 300.0, 0.4), 1.0e-5);

            r.set (12, "invertL", 0.0f); r.set (12, "monoBassOn", 1.0f); r.set (12, "monoBassFreq", 150.0f); r.prepareModule (12);
            auto [l3, r3] = runModule (r.mod (12), N, [] (size_t i, float& a, float& b)
                                       { const float s = sine (i, 50.0, 0.3) + sine (i, 3000.0, 0.3); a = s; b = -s; });   // pure side
            std::vector<float> side (N);
            for (size_t i = 0; i < N; ++i) side[i] = 0.5f * (l3[i] - r3[i]);
            expectLessThan (db (tone (side, 50.0, 16384) / 0.3), -20.0);
            expectWithinAbsoluteError (db (tone (side, 3000.0, 16384) / 0.3), 0.0, 0.2);

            r.set (12, "monoBassOn", 0.0f); r.set (12, "balance", 100.0f); r.prepareModule (12);
            auto [l4, r4] = runModule (r.mod (12), N, stereo);
            expectLessThan ((double) std::abs (l4[N - 10]), 1.0e-6);
        }

        beginTest ("13 Mid/Side EQ: mid band moves mid only; curve matches");
        {
            Rig r;
            r.set (13, "m3_gain", 12.0f); r.set (13, "m3_freq", 1000.0f); r.set (13, "m3_q", 1.0f);
            r.prepareModule (13);
            auto [lm, rm] = runModule (r.mod (13), N, [] (size_t i, float& a, float& b) { a = b = sine (i, 1000.0, 0.05); });
            expectWithinAbsoluteError (db (tone (lm, 1000.0, 16384) / 0.05), 12.0, 0.3);
            auto [ls, rs] = runModule (r.mod (13), N, [] (size_t i, float& a, float& b) { a = sine (i, 1000.0, 0.05); b = -a; });
            expectWithinAbsoluteError (db (tone (ls, 1000.0, 16384) / 0.05), 0.0, 0.2);
            expectWithinAbsoluteError (r.mod (13).curveDb (0, 1000.0), 12.0, 0.3);
            expectWithinAbsoluteError (r.mod (13).curveDb (1, 1000.0), 0.0, 0.05);
        }

        beginTest ("27 Exciter: transparent at zero amount, adds harmonics when driven");
        {
            Rig r;
            r.prepareModule (27);
            for (double f : { 100.0, 1000.0, 8000.0 })
            {
                auto [l, rr] = runModule (r.mod (27), N, [f] (size_t i, float& a, float& b) { a = b = sine (i, f, 0.2); });
                expectWithinAbsoluteError (db (tone (l, f, 16384) / 0.2), 0.0, 0.1);
            }
            r.set (27, "high_amount", 80.0f); r.set (27, "high_mix", 100.0f); r.prepareModule (27);
            auto [lh, rh] = runModule (r.mod (27), N, [] (size_t i, float& a, float& b) { a = b = sine (i, 5000.0, 0.3); });
            const double h2 = db (tone (lh, 10000.0, 16384) / 0.3), h3 = db (tone (lh, 15000.0, 16384) / 0.3);
            logMessage ("    5 kHz driven: H2 " + juce::String (h2, 1) + " dB, H3 " + juce::String (h3, 1) + " dB");
            expectGreaterThan (h2, -40.0);   // even harmonic present
            expectGreaterThan (h3, -40.0);   // odd harmonic present
            expectGreaterThan (r.mod (27).telemetry.state[2].load(), 0.0f);
        }

        beginTest ("14 Multiband Imager: flat allpass at defaults; width 0 = mono per band; band width; solo; aux scopes");
        {
            Rig r;
            r.prepareModule (14);
            for (double f : { 60.0, 400.0, 3000.0, 12000.0 })
            {
                auto [l, rr] = runModule (r.mod (14), N, [f] (size_t i, float& a, float& b) { a = sine (i, f, 0.3); b = sine (i, f * 1.01, 0.2); });
                expectWithinAbsoluteError (db (tone (l, f, 16384) / 0.3), 0.0, 0.05);
                expectWithinAbsoluteError (db (tone (rr, f * 1.01, 16384) / 0.2), 0.0, 0.05);
            }

            for (int b = 1; b <= 4; ++b) r.set (14, (juce::String ("b") + juce::String (b) + "_width").toRawUTF8(), 0.0f);
            r.prepareModule (14);
            auto [lm, rm] = runModule (r.mod (14), N, [] (size_t i, float& a, float& b) { a = sine (i, 300.0, 0.4) + sine (i, 5000.0, 0.2); b = sine (i, 700.0, 0.3); });
            double d = 0; for (size_t i = 4800; i < N; ++i) d = std::max (d, (double) std::abs (lm[i] - rm[i]));
            expectLessThan (d, 1.0e-4);

            // width 200 % on the high band only: high side +6 dB, low side untouched
            for (int b = 1; b <= 4; ++b) r.set (14, (juce::String ("b") + juce::String (b) + "_width").toRawUTF8(), 100.0f);
            r.set (14, "b4_width", 200.0f);
            r.prepareModule (14);
            auto [ls, rs] = runModule (r.mod (14), N, [] (size_t i, float& a, float& b) { a = sine (i, 60.0, 0.2) + sine (i, 12000.0, 0.2); b = -a; });
            std::vector<float> side (N);
            for (size_t i = 0; i < N; ++i) side[i] = 0.5f * (ls[i] - rs[i]);
            expectWithinAbsoluteError (db (tone (side, 12000.0, 16384) / 0.2), 6.02, 0.15);
            expectWithinAbsoluteError (db (tone (side, 60.0, 16384) / 0.2), 0.0, 0.15);

            // solo low band: 60 Hz passes, 5 kHz is gone
            r.set (14, "b4_width", 100.0f); r.set (14, "b1_solo", 1.0f);
            r.prepareModule (14);
            auto [lo, ro] = runModule (r.mod (14), N, [] (size_t i, float& a, float& b) { a = b = sine (i, 60.0, 0.3) + sine (i, 5000.0, 0.3); });
            expectWithinAbsoluteError (db (tone (lo, 60.0, 16384) / 0.3), 0.0, 0.3);
            expectLessThan (db (tone (lo, 5000.0, 16384) / 0.3), -40.0);

            // band output gain + band off
            // (crossovers spread apart so neighbouring LR4 skirts don't add back into the test tone)
            r.set (14, "b1_solo", 0.0f); r.set (14, "b3_output", -12.0f);
            r.set (14, "xover1", 60.0f); r.set (14, "xover2", 200.0f); r.set (14, "xover3", 16000.0f);
            r.prepareModule (14);
            auto [lg, rg] = runModule (r.mod (14), N, [] (size_t i, float& a, float& b) { a = b = sine (i, 1800.0, 0.3); });
            expectWithinAbsoluteError (db (tone (lg, 1800.0, 16384) / 0.3), -12.0, 0.2);
            r.set (14, "b3_on", 0.0f);
            r.prepareModule (14);
            auto [lf, rf] = runModule (r.mod (14), N, [] (size_t i, float& a, float& b) { a = b = sine (i, 1800.0, 0.3); });
            expectWithinAbsoluteError (db (tone (lf, 1800.0, 16384) / 0.3), 0.0, 0.05);

            // aux: 8 channels, only while an editor listens; band sum of aux == output
            auto& m = r.mod (14);
            expectEquals (m.getAuxChannels(), 8);
            r.set (14, "b3_on", 1.0f); r.set (14, "b3_output", 0.0f);
            r.prepareModule (14);
            std::vector<std::vector<float>> aux (8, std::vector<float> ((size_t) ModuleBase::kFifoSize));
            std::vector<float*> ptrs; for (auto& v : aux) ptrs.push_back (v.data());
            runModule (m, 4096, [] (size_t i, float& a, float& b) { a = b = sine (i, 1000.0, 0.3); });
            expectEquals (m.readAux (ptrs.data(), ModuleBase::kFifoSize), 0);
            m.uiListening.store (true);
            auto [la, ra] = runModule (m, 2048, [] (size_t i, float& a, float& b) { a = sine (i, 1000.0, 0.3); b = sine (i, 200.0, 0.3); });
            expectEquals (m.readAux (ptrs.data(), ModuleBase::kFifoSize), 2048);
            double err = 0;
            for (size_t i = 0; i < 2048; ++i)
            {
                const float sl = aux[0][i] + aux[2][i] + aux[4][i] + aux[6][i], sr = aux[1][i] + aux[3][i] + aux[5][i] + aux[7][i];
                err = std::max (err, (double) std::max (std::abs (sl - la[i]), std::abs (sr - ra[i])));
            }
            expectLessThan (err, 1.0e-5);
            m.uiListening.store (false);
        }

        beginTest ("15 Reference Match: neutral is bit-transparent; stored curve is applied accurately; Amount scales it");
        {
            Rig r;
            auto& m = r.mod (15);
            r.prepareModule (15);
            auto [l0, r0] = runModule (m, N, [] (size_t i, float& a, float& b) { a = sine (i, 997.0, 0.3); b = sine (i, 211.0, 0.3); });
            double d = 0; for (size_t i = 0; i < N; ++i) d = std::max (d, (double) std::abs (l0[i] - sine (i, 997.0, 0.3)));
            expectLessThan (d, 1.0e-7);

            r.set (15, "smoothing", 0.0f);
            for (int i = 0; i < 31; ++i)
                r.set (15, ("c" + juce::String (i).paddedLeft ('0', 2)).toRawUTF8(), (float) (6.0 * std::exp (-0.5 * std::pow ((i - 17) / 2.0, 2.0))));
            r.prepareModule (15);
            const std::pair<double, double> pts[] = { { 1000.0, 6.0 }, { 630.0, 6.0 * std::exp (-0.5) }, { 2000.0, 6.0 * std::exp (-1.125) }, { 2500.0, 6.0 * std::exp (-2.0) }, { 100.0, 0.0 } };
            for (auto [f, want] : pts)
            {
                auto [l, rr] = runModule (m, N, [f] (size_t i, float& a, float& b) { a = b = sine (i, f, 0.1); });
                const double got = db (tone (l, f, 16384) / 0.1);
                logMessage ("    " + juce::String (f, 0) + " Hz: target " + juce::String (want, 2) + " dB, measured " + juce::String (got, 2) + " dB");
                expectWithinAbsoluteError (got, want, 0.5);
                expectWithinAbsoluteError (m.curveDb (0, f), want, 0.05);
            }
            r.set (15, "amount", 50.0f);
            r.prepareModule (15);
            auto [lh, rh] = runModule (m, N, [] (size_t i, float& a, float& b) { a = b = sine (i, 1000.0, 0.1); });
            expectWithinAbsoluteError (db (tone (lh, 1000.0, 16384) / 0.1), 3.0, 0.4);
        }
    }
};

//==============================================================================
class ReferenceMatchFlowTests final : public juce::UnitTest
{
public:
    ReferenceMatchFlowTests() : juce::UnitTest ("Reference Match flow", "HEM") {}

    void runTest() override
    {
        const size_t N = 48000;
        auto status = [] (const ModuleBase& mod, int code) { return (int) std::lround (mod.telemetry.state[0].load()) == code; };
        beginTest ("LOAD + CAPTURE + MATCH: curve = reference minus source tonal balance; REVERT; A/B level match; offline");
        Rig r;
        auto& m = r.mod (15);
        r.set (15, "smoothing", 0.0f);
        r.prepareModule (15);

        // reference: white noise. source: the same kind of noise through a 1.5 kHz one-pole low-pass.
        const auto ref = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("hem_ref_test", ".wav");
        juce::Random rngRef (11);
        expect (writeWav (ref, (int) kFs * 4, [&] (size_t, float& a, float& b) { a = b = (rngRef.nextFloat() * 2.0f - 1.0f) * 0.25f; }));
        m.loadFile (ref);
        expect (waitFor ([&] { return status (m, 2); }, 15000), "reference never loaded");
        expect (m.getText (0).startsWith ("hem_ref_test"), m.getText (0));

        juce::Random rng (5);
        const double a = 1.0 - std::exp (-2.0 * juce::MathConstants<double>::pi * 1500.0 / kFs);
        double y = 0.0;
        Gen source = [&] (size_t, float& l, float& rr) { y += a * ((rng.nextFloat() * 2.0f - 1.0f) * 0.5 - y); l = rr = (float) y; };

        r.set (15, "capture", 1.0f);
        for (int chunk = 0; chunk < 10; ++chunk)
        {
            runModule (m, (size_t) kFs / 2, source);
            juce::Thread::sleep (80);
        }
        r.set (15, "capture", 0.0f);
        runModule (m, kBlock, source);
        expect (waitFor ([&] { return status (m, 4); }, 10000), "capture never completed: " + m.getText (1));

        m.performAction (1);
        expect (waitFor ([&] { return status (m, 5); }, 10000), "match never completed: " + m.getText (1));
        if (auto* au = dynamic_cast<juce::AsyncUpdater*> (&m)) au->handleUpdateNowIfNeeded();
        else expect (false, "Reference Match must deliver curves through an AsyncUpdater");

        auto curve = [&] (int i) { return r.e.getAPVTS().getParameter (moduleInfo (15)->paramId (("c" + juce::String (i).paddedLeft ('0', 2)).toRawUTF8()))
                                       ->convertFrom0to1 (r.e.getAPVTS().getParameter (moduleInfo (15)->paramId (("c" + juce::String (i).paddedLeft ('0', 2)).toRawUTF8()))->getValue()); };
        auto lpDb = [&] (double f) { return 10.0 * std::log10 (1.0 + std::pow (f / 1500.0, 2.0)); };
        const int bands[] = { 5, 11, 17, 21, 25 };   // 63, 250, 1k, 2.5k, 6.3k (centres 20 * 2^(i/3))
        for (int b : bands)
        {
            const double f = 20.0 * std::pow (2.0, b / 3.0);
            const double want = lpDb (f) - lpDb (63.0), got = curve (b) - curve (5);
            logMessage ("    band " + juce::String (f, 0) + " Hz: expected +" + juce::String (want, 2) + " dB rel. 63 Hz, matched " + juce::String (got, 2));
            expectWithinAbsoluteError ((double) got, want, 1.5);
        }

        // the applied EQ realises the curve
        auto [l1, r1] = runModule (m, N, [] (size_t i, float& l, float& rr) { l = rr = sine (i, 6300.0, 0.05) + sine (i, 63.0, 0.05); });
        const double gainDiff = db (tone (l1, 6300.0, 16384)) - db (tone (l1, 63.0, 16384));
        expectWithinAbsoluteError (gainDiff, (double) (curve (25) - curve (5)), 1.0);

        // A/B: REFERENCE plays the reference level-matched to the captured source
        std::vector<float> srcTake ((size_t) kFs);
        for (auto& v : srcTake) { float rr; source (0, v, rr); }
        const double srcRms = rms (srcTake, 0);
        r.set (15, "listen", 1.0f);
        auto [la, ra] = runModule (m, (size_t) kFs, source);
        expectWithinAbsoluteError (db (rms (la, 4800) / srcRms), 0.0, 1.0);

        // offline render never plays the reference
        m.setOfflineRender (true);
        r.prepareModule (15);
        auto [lo, ro] = runModule (m, N, [] (size_t i, float& l, float& rr) { l = rr = sine (i, 63.0, 0.05); });
        expectWithinAbsoluteError (db (tone (lo, 63.0, 16384) / 0.05), (double) curve (5), 0.6);
        m.setOfflineRender (false);
        r.set (15, "listen", 0.0f);

        // REVERT flattens on the message thread immediately
        m.performAction (2);
        for (int i = 0; i < 31; ++i) expectWithinAbsoluteError ((double) curve (i), 0.0, 1.0e-3);

        // project restore reloads the reference from the state tree
        Rig r2;
        r2.e.restoreStateTree (r.e.createStateTree());
        auto& m2 = r2.mod (15);
        expect (waitFor ([&] { return m2.getText (0).startsWith ("hem_ref_test"); }, 15000), "reference not restored: " + m2.getText (0));

        ref.deleteFile();
    }
};

//==============================================================================
class RackTests final : public juce::UnitTest
{
public:
    RackTests() : juce::UnitTest ("Master Rack", "HEM") {}

    void runTest() override
    {
        beginTest ("Slots route through modules; duplicates and unbuilt types act as empty");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            setP (e, rackSlotParamId (0), 8.0f);
            setP (e, rackSlotParamId (1), 8.0f);    // duplicate
            int unbuilt = 0;                         // first type that is not built yet (if any)
            for (const auto& m : moduleRegistry()) if (! m.create && unbuilt == 0) unbuilt = m.index;
            if (unbuilt > 0) setP (e, rackSlotParamId (2), (float) unbuilt);
            expectEquals (e.getRack().getSlotModule (0), 8);
            expectEquals (e.getRack().getSlotModule (1), 0);
            expectEquals (e.getRack().getSlotModule (2), 0);

            setP (e, moduleInfo (8)->paramId ("lookahead"), 4.0f);
            expectEquals (e.getRack().getLatency(), (int) std::lround (4.0 * 48.0));
            expectEquals (e.getTotalLatency(), e.getLimiterLatency() + 192);
        }

        beginTest ("Full rack: zero heap allocations while swapping, bypassing and tweaking");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            const int order[] = { 11, 10, 8, 1, 4, 13, 27, 12 };
            for (int s = 0; s < kRackSlots; ++s) setP (e, rackSlotParamId (s), (float) order[s]);
            e.setLaneSample (0, [] {
                juce::AudioBuffer<float> b (2, 6000);
                for (int i = 0; i < 6000; ++i) { b.setSample (0, i, std::sin ((float) i * 0.05f) * 0.5f); b.setSample (1, i, std::sin ((float) i * 0.07f) * 0.5f); }
                return SampleData::Ptr (new SampleData (std::move (b), kFs, {}));
            }());
            e.setLanePattern (0, 0x11111111u);
            setP (e, pid::play, 1.0f);
            for (int idx : order) if (auto* m = e.getRack().getModule (idx)) m->uiListening.store (true);

            juce::AudioBuffer<float> buf (2, kBlock);
            juce::MidiBuffer midi;
            e.processBlock (buf, midi);

            int allocations = 0;
            for (int i = 0; i < 300; ++i)
            {
                if (i == 40)  setP (e, rackSlotParamId (3), 0.0f);                      // remove a module
                if (i == 60)  setP (e, rackSlotParamId (3), 1.0f);                      // put it back
                if (i == 80)  { setP (e, rackSlotParamId (0), 27.0f); setP (e, rackSlotParamId (6), 11.0f); }   // swap two
                if (i == 100) setP (e, moduleInfo (4)->paramId ("bypass"), 1.0f);
                if (i == 120) setP (e, moduleInfo (4)->paramId ("bypass"), 0.0f);
                if (i == 140) setP (e, moduleInfo (8)->paramId ("lookahead"), 7.0f);
                if (i == 160) setP (e, moduleInfo (13)->paramId ("m2_type"), 3.0f);
                if (i == 180) setP (e, moduleInfo (4)->paramId ("xover2"), 2500.0f);
                if (i == 200) setP (e, moduleInfo (10)->paramId ("harmonics"), 16.0f);

                hemtest::beginTracking();
                e.processBlock (buf, midi);
                allocations += hemtest::endTracking();

                // drain FIFOs like the editors would (message-thread side, untracked)
                float a[kBlock], b[kBlock], c[kBlock], d[kBlock];
                for (int idx : order) e.getRack().getModule (idx)->readFifo (a, b, c, d, kBlock);
            }
            expectEquals (allocations, 0, "rack allocated on the audio thread");

            bool finite = true;
            for (int i = 0; i < kBlock; ++i) finite = finite && std::isfinite (buf.getSample (0, i));
            expect (finite);
        }

        beginTest ("Imager + Reference Match in the rack: zero allocations with scopes, capture, reference pickup and A/B");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            setP (e, rackSlotParamId (0), 14.0f);
            setP (e, rackSlotParamId (1), 15.0f);
            auto& im = *e.getRack().getModule (14);
            auto& rm = *e.getRack().getModule (15);
            im.uiListening.store (true);
            rm.uiListening.store (true);
            const auto ref = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("hem_ref_alloc", ".wav");
            juce::Random rng (3);
            expect (writeWav (ref, (int) kFs, [&] (size_t, float& a, float& b) { a = b = rng.nextFloat() * 0.2f - 0.1f; }));
            setP (e, moduleInfo (15)->paramId ("capture"), 1.0f);
            setP (e, moduleInfo (15)->paramId ("listen"), 1.0f);

            juce::AudioBuffer<float> buf (2, kBlock);
            juce::MidiBuffer midi;
            e.processBlock (buf, midi);
            rm.loadFile (ref);

            std::vector<std::vector<float>> aux (8, std::vector<float> ((size_t) ModuleBase::kFifoSize));
            std::vector<float*> ptrs; for (auto& v : aux) ptrs.push_back (v.data());
            int allocations = 0;
            for (int i = 0; i < 300; ++i)
            {
                for (int s = 0; s < kBlock; ++s) { buf.setSample (0, s, (float) std::sin (0.03 * (i * kBlock + s)) * 0.3f); buf.setSample (1, s, (float) std::sin (0.05 * (i * kBlock + s)) * 0.3f); }
                if (i == 50)  setP (e, moduleInfo (14)->paramId ("xover2"), 2500.0f);
                if (i == 70)  setP (e, moduleInfo (14)->paramId ("b2_solo"), 1.0f);
                if (i == 90)  setP (e, moduleInfo (15)->paramId ("c17"), 5.0f);
                if (i == 110) setP (e, moduleInfo (15)->paramId ("smoothing"), 80.0f);
                if (i == 130) setP (e, moduleInfo (15)->paramId ("bypass"), 1.0f);
                if (i == 150) setP (e, moduleInfo (15)->paramId ("bypass"), 0.0f);

                hemtest::beginTracking();
                e.processBlock (buf, midi);
                allocations += hemtest::endTracking();

                float a[kBlock], b[kBlock], c[kBlock], d[kBlock];
                im.readFifo (a, b, c, d, kBlock); rm.readFifo (a, b, c, d, kBlock);
                im.readAux (ptrs.data(), ModuleBase::kFifoSize);
                juce::Thread::sleep (3);
            }
            expectEquals (allocations, 0, "imager / reference match allocated on the audio thread");
            expect (rm.getText (0).startsWith ("hem_ref_alloc"), "reference was not loaded during the run");
            bool finite = true;
            for (int i = 0; i < kBlock; ++i) finite = finite && std::isfinite (buf.getSample (0, i));
            expect (finite);
            setP (e, moduleInfo (15)->paramId ("capture"), 0.0f);
            ref.deleteFile();
        }

        beginTest ("Module bypass outputs the latency-compensated dry signal");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            setP (e, moduleInfo (8)->paramId ("lookahead"), 2.0f);
            setP (e, moduleInfo (8)->paramId ("bypass"), 1.0f);
            auto& m = *e.getRack().getModule (8);
            m.prepareBase (kFs, kBlock);
            std::vector<float> l (kBlock, 0.0f), r (kBlock, 0.0f);
            l[10] = 1.0f;
            m.run (l.data(), r.data(), kBlock);
            expectWithinAbsoluteError (l[(size_t) (10 + 96)], 1.0f, 1.0e-6f);
        }
    }
};

//==============================================================================
class PresetTests final : public juce::UnitTest
{
public:
    PresetTests() : juce::UnitTest ("Presets", "HEM") {}

    void runTest() override
    {
        const auto root = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("hem_presets_" + juce::String (juce::Random::getSystemRandom().nextInt64()));
        HybridEngine e;
        const auto& info = *moduleInfo (4);
        auto& apvts = e.getAPVTS();
        auto plain = [&] (const char* local) { auto* p = dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (info.paramId (local))); return p->convertFrom0to1 (p->getValue()); };

        beginTest ("Fresh module reads as Init, unmodified");
        PresetManager pm (apvts, info, root);
        expectEquals (pm.getCurrentName(), juce::String ("Init"));
        expect (! pm.isModified());

        beginTest ("Factory preset applies values and resets unlisted ones");
        setP (e, info.paramId ("mix"), 33.0f);
        const auto& fps = pm.getFactoryPresets();
        expect (fps.size() >= 5);
        int tight = -1;
        for (int i = 0; i < (int) fps.size(); ++i) if (fps[(size_t) i].name == "Tight Low End") tight = i;
        expect (tight >= 0);
        pm.loadFactory (tight);
        expectWithinAbsoluteError (plain ("b1_thresh"), -24.0f, 0.01f);
        expectWithinAbsoluteError (plain ("xover1"), 100.0f, 0.5f);
        expectWithinAbsoluteError (plain ("mix"), 100.0f, 0.01f);           // unlisted -> default
        expectEquals (pm.getCurrentName(), juce::String ("Tight Low End"));
        expect (! pm.isModified());

        beginTest ("Edit marks modified; save/load round-trips exactly; bypass is not stored");
        setP (e, info.paramId ("b2_ratio"), 7.5f);
        setP (e, info.paramId ("xover3"), 7300.0f);
        setP (e, info.paramId ("b4_on"), 0.0f);
        setP (e, info.paramId ("bypass"), 1.0f);
        expect (pm.isModified());
        juce::String err;
        expect (pm.savePreset ("My Bus: v1/2", err), err);                   // illegal chars are sanitised
        expect (pm.getCurrentUserFile().existsAsFile());
        expect (! pm.isModified());
        expectEquals (pm.getUserPresets().size(), 1);

        pm.resetToDefaults();
        expectWithinAbsoluteError (plain ("b2_ratio"), 2.0f, 0.01f);
        expectEquals (pm.getCurrentName(), juce::String ("Init"));

        setP (e, info.paramId ("bypass"), 0.0f);
        expect (pm.loadPreset (pm.getUserPresets()[0], err), err);
        expectWithinAbsoluteError (plain ("b2_ratio"), 7.5f, 0.01f);
        expectWithinAbsoluteError (plain ("xover3"), 7300.0f, 1.0f);
        expectWithinAbsoluteError (plain ("b4_on"), 0.0f, 0.01f);
        expectWithinAbsoluteError (plain ("bypass"), 0.0f, 0.01f);           // preset never flips bypass
        expectEquals (pm.getCurrentName(), juce::String ("My Bus: v1/2"));

        beginTest ("Current preset name persists with the project state and in a new manager");
        PresetManager pm2 (apvts, info, root);
        expectEquals (pm2.getCurrentName(), juce::String ("My Bus: v1/2"));
        expect (! pm2.isModified());
        setP (e, info.paramId ("b1_makeup"), 5.0f);
        expect (pm2.isModified());

        beginTest ("Rejects foreign / corrupt files; delete only inside the preset folder");
        auto foreign = root.getChildFile ("foreign.hempreset");
        foreign.replaceWithText ("<HEMPRESET module=\"m27\" moduleName=\"Exciter\" name=\"x\"/>");
        expect (! pm.loadPreset (foreign, err));
        auto junk = root.getChildFile ("junk.hempreset");
        junk.replaceWithText ("not xml");
        expect (! pm.loadPreset (junk, err));
        expect (! pm.deletePreset (foreign));                                  // outside the module folder
        expect (pm.deletePreset (pm.getUserPresets()[0]));
        expectEquals (pm.getUserPresets().size(), 0);

        root.deleteRecursively();
    }
};


//==============================================================================
/** Batch 1 of the new modules: 21 Multitap Delay, 22 Tape Delay, 23 Chorus / Flanger / Phaser,
    24 Rotary / Tremolo / Autopan. */
class TimeModuleTests final : public juce::UnitTest
{
public:
    TimeModuleTests() : juce::UnitTest ("Delay & Modulation Modules", "HEM") {}

    static std::vector<int> peaks (const std::vector<float>& x, float threshold, size_t minGap = 200)
    {
        std::vector<int> p;
        for (size_t i = 1; i + 1 < x.size(); ++i)
            if (std::abs (x[i]) > threshold && std::abs (x[i]) >= std::abs (x[i - 1]) && std::abs (x[i]) >= std::abs (x[i + 1])
                && (p.empty() || i - (size_t) p.back() > minGap))
                p.push_back ((int) i);
        return p;
    }

    void runTest() override
    {
        auto impulse = [] (size_t i, float& l, float& r) { l = r = (i == 100 ? 0.5f : 0.0f); };

        beginTest ("22 Tape Delay: echo lands at Delay Time, feedback repeats, tempo sync, mix 0 is dry");
        {
            Rig r;
            for (auto [id, v] : std::initializer_list<std::pair<const char*, float>> {
                     { "wow", 0.0f }, { "flutter", 0.0f }, { "drive", 0.0f }, { "lowCutOn", 0.0f }, { "highCutOn", 0.0f },
                     { "mix", 100.0f }, { "feedback", 0.0f }, { "time", 250.0f } })
                r.set (22, id, v);
            r.prepareModule (22);
            auto [l, rr] = runModule (r.mod (22), 48000, impulse);
            auto p = peaks (l, 0.1f);
            expectEquals ((int) p.size(), 1);
            if (! p.empty()) expectWithinAbsoluteError (p[0] - 100, 12000, 2);       // 250 ms at 48 kHz
            if (! p.empty()) expectWithinAbsoluteError ((double) l[(size_t) p[0]], std::tanh (0.5), 0.02);

            r.set (22, "feedback", 50.0f);
            r.prepareModule (22);
            auto [l2, r2] = runModule (r.mod (22), 48000, impulse);
            auto p2 = peaks (l2, 0.05f);
            expectGreaterOrEqual ((int) p2.size(), 3);
            if (p2.size() >= 2)
            {
                expectWithinAbsoluteError (p2[1] - p2[0], 12000, 2);
                expectWithinAbsoluteError ((double) (l2[(size_t) p2[1]] / l2[(size_t) p2[0]]), 0.5, 0.06);
            }

            r.set (22, "feedback", 0.0f);
            r.set (22, "sync", 1.0f);
            r.set (22, "tempo", 120.0f);
            const float eighth = 0.0f;   // position of "1/8" on the knob
            juce::ignoreUnused (eighth);
            // find the knob value that selects 1/8 (0.25 s at 120 BPM): scan the range
            float pick = -1.0f;
            for (float t = 1.0f; t <= 2000.0f && pick < 0.0f; t += 1.0f)
                if (juce::String (dsp::kSyncDivisions[dsp::syncIndex (dsp::toNormalised (t, 1.0f, 2000.0f, 300.0f))].name) == "1/8") pick = t;
            expectGreaterThan (pick, 0.0f);
            r.set (22, "time", pick);
            r.prepareModule (22);
            expectEquals (r.mod (22).getText (0), juce::String ("1/8"));
            auto [l3, r3] = runModule (r.mod (22), 48000, impulse);
            auto p3 = peaks (l3, 0.1f);
            if (! p3.empty()) expectWithinAbsoluteError (p3[0] - 100, 12000, 2);

            r.set (22, "mix", 0.0f);
            r.set (22, "sync", 0.0f);
            r.prepareModule (22);
            auto [l4, r4] = runModule (r.mod (22), 4800, [] (size_t i, float& a, float& b) { a = b = sine (i, 440.0, 0.3); });
            double md = 0; for (size_t i = 0; i < l4.size(); ++i) md = std::max (md, (double) std::abs (l4[i] - sine (i, 440.0, 0.3)));
            expectWithinAbsoluteError (md, 0.0, 1.0e-6);
        }

        beginTest ("21 Multitap: taps at their times and levels; mute and solo; filters");
        {
            Rig r;
            r.set (21, "mix", 100.0f);
            for (int k = 1; k <= 4; ++k)
            {
                const juce::String t = "t" + juce::String (k) + "_";
                r.set (21, (t + "time").toRawUTF8(), 100.0f * (float) k);
                r.set (21, (t + "pan").toRawUTF8(), 0.0f);
                r.set (21, (t + "level").toRawUTF8(), 100.0f);
            }
            r.prepareModule (21);
            auto [l, rr] = runModule (r.mod (21), 24000, impulse);
            auto p = peaks (l, 0.05f);
            expectEquals ((int) p.size(), 4);
            for (size_t k = 0; k < std::min ((size_t) 4, p.size()); ++k)
                expectWithinAbsoluteError (p[k] - 100, (int) (4800 * (k + 1)), 2);
            if (! p.empty())   // mono input 0.5, centre pan (cos 45 = 0.707), level 100 %
                expectWithinAbsoluteError ((double) l[(size_t) p[0]], 0.5 * 0.70710678, 0.01);

            r.set (21, "t2_mute", 1.0f);
            r.prepareModule (21);
            auto [lm, rm] = runModule (r.mod (21), 24000, impulse);
            expectEquals ((int) peaks (lm, 0.05f).size(), 3);

            r.set (21, "t2_mute", 0.0f);
            r.set (21, "t3_solo", 1.0f);
            r.prepareModule (21);
            auto [ls, rs] = runModule (r.mod (21), 24000, impulse);
            auto ps = peaks (ls, 0.05f);
            expectEquals ((int) ps.size(), 1);
            if (! ps.empty()) expectWithinAbsoluteError (ps[0] - 100, 14400, 2);
            float tl = 0.0f, tr = 0.0f;
            multitapInfo (r.mod (21), 2, tl, tr);
            expectWithinAbsoluteError (tl, 300.0f, 0.01f);
            multitapInfo (r.mod (21), 0, tl, tr);
            expectEquals (tr, 0.0f);   // tap 1 is not audible while tap 3 is soloed

            r.set (21, "t3_solo", 0.0f);
            r.set (21, "highCutOn", 1.0f);
            r.set (21, "highCut", 1000.0f);
            r.prepareModule (21);
            auto [lf, rf] = runModule (r.mod (21), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 8000.0, 0.2); });
            expectLessThan (db (tone (lf, 8000.0, 16384) / 0.2), -25.0);
        }

        beginTest ("23 Chorus / Flanger / Phaser: dry at mix 0; flanger comb notch; phaser notch moves with Center");
        {
            Rig r;
            r.set (23, "mix", 0.0f);
            r.prepareModule (23);
            auto [l0, r0] = runModule (r.mod (23), 4800, [] (size_t i, float& a, float& b) { a = b = sine (i, 300.0, 0.4); });
            double md = 0; for (size_t i = 0; i < l0.size(); ++i) md = std::max (md, (double) std::abs (l0[i] - sine (i, 300.0, 0.4)));
            expectWithinAbsoluteError (md, 0.0, 1.0e-6);

            // flanger frozen (depth 0), 1 ms delay, 50 % mix: comb with a notch at 500 Hz, peak at 1 kHz
            r.set (23, "mode", 1.0f); r.set (23, "depth", 0.0f); r.set (23, "delay", 1.0f); r.set (23, "mix", 50.0f); r.set (23, "feedback", 0.0f);
            r.prepareModule (23);
            auto [ln, rn] = runModule (r.mod (23), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 500.0, 0.4); });
            auto [lp, rp] = runModule (r.mod (23), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 1000.0, 0.4); });
            const double notch = db (tone (ln, 500.0, 16384) / 0.4), peak = db (tone (lp, 1000.0, 16384) / 0.4);
            logMessage ("    flanger 500 Hz " + juce::String (notch, 1) + " dB, 1 kHz " + juce::String (peak, 1) + " dB");
            expectLessThan (notch, -25.0);
            expectWithinAbsoluteError (peak, 0.0, 0.3);

            // phaser frozen at 1 kHz, 2 stages, 50 %: each stage is -90 degrees at Center, so 2 stages = 180 -> notch there
            r.set (23, "mode", 2.0f); r.set (23, "center", 1000.0f); r.set (23, "stages", 0.0f);
            r.prepareModule (23);
            auto [lq, rq] = runModule (r.mod (23), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 1000.0, 0.4); });
            auto [lw, rw] = runModule (r.mod (23), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 100.0, 0.4); });
            const double pn = db (tone (lq, 1000.0, 16384) / 0.4), pw = db (tone (lw, 100.0, 16384) / 0.4);
            logMessage ("    phaser 1 kHz " + juce::String (pn, 1) + " dB, 100 Hz " + juce::String (pw, 1) + " dB");
            expectLessThan (pn, -30.0);
            expectGreaterThan (pw, -3.0);

            // modulated chorus (100 % wet = the delayed signal alone) stays finite and keeps its level for every shape
            r.set (23, "mode", 0.0f); r.set (23, "depth", 100.0f); r.set (23, "delay", 10.0f); r.set (23, "rate", 3.0f); r.set (23, "mix", 100.0f);
            for (float sh = 0.0f; sh <= 5.0f; sh += 1.0f)
            {
                r.set (23, "shape", sh);
                r.prepareModule (23);
                auto [lc, rc] = runModule (r.mod (23), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 440.0, 0.4); });
                bool finite = true; for (float v : lc) finite = finite && std::isfinite (v);
                expect (finite);
                expectWithinAbsoluteError (db (rms (lc, 4800) / (0.4 * 0.70710678)), 0.0, 0.5);
            }
        }

        beginTest ("24 Rotary / Tremolo / Autopan: tremolo depth, autopan alternates, rotary brake stops the rotors");
        {
            Rig r;
            r.set (24, "mode", 1.0f); r.set (24, "depth", 100.0f); r.set (24, "width", 0.0f); r.set (24, "speed", 4.0f); r.set (24, "mix", 100.0f);
            r.prepareModule (24);
            auto [l, rr] = runModule (r.mod (24), 48000, [] (size_t, float& a, float& b) { a = b = 0.5f; });
            const auto mm = std::minmax_element (l.begin() + 1000, l.end());
            expectWithinAbsoluteError ((double) *mm.first, 0.0, 0.01);
            expectWithinAbsoluteError ((double) *mm.second, 0.5, 0.01);
            double diff = 0; for (size_t i = 0; i < l.size(); ++i) diff = std::max (diff, (double) std::abs (l[i] - rr[i]));
            expectLessThan (diff, 1.0e-6);   // width 0: both sides move together

            r.set (24, "mode", 2.0f);
            r.prepareModule (24);
            auto [la, ra] = runModule (r.mod (24), 48000, [] (size_t, float& a, float& b) { a = b = 0.5f; });
            // equal power: L^2 + R^2 constant; sides alternate
            double maxErr = 0; float maxL = 0, maxR = 0, minL = 1, minR = 1;
            for (size_t i = 0; i < la.size(); ++i)
            {
                maxErr = std::max (maxErr, std::abs ((double) la[i] * la[i] + (double) ra[i] * ra[i] - 0.5));
                maxL = std::max (maxL, la[i]); maxR = std::max (maxR, ra[i]); minL = std::min (minL, la[i]); minR = std::min (minR, ra[i]);
            }
            expectLessThan (maxErr, 0.01);
            expectGreaterThan (maxL, 0.69f); expectGreaterThan (maxR, 0.69f);
            expectLessThan (minL, 0.02f); expectLessThan (minR, 0.02f);

            r.set (24, "mode", 0.0f); r.set (24, "rotor", 1.0f); r.set (24, "ramp", 0.2f); r.set (24, "depth", 80.0f);
            r.prepareModule (24);
            auto [lr, rr2] = runModule (r.mod (24), 96000, [] (size_t i, float& a, float& b) { a = b = sine (i, 2000.0, 0.3); });
            bool finite = true; for (float v : lr) finite = finite && std::isfinite (v);
            expect (finite);
            expectGreaterThan (rms (lr, 48000), 0.05);
            r.set (24, "rotor", 2.0f);   // brake
            auto [lb, rb] = runModule (r.mod (24), 96000, [] (size_t i, float& a, float& b) { a = b = sine (i, 2000.0, 0.3); });
            // braked: the last 100 ms has a steady level (rotor stopped -> no amplitude modulation)
            double lo = 1e9, hi = 0;
            for (size_t blk = 0; blk < 10; ++blk)
            {
                double s = 0; for (size_t i = 0; i < 480; ++i) { const double v = lb[96000 - 4800 + blk * 480 + i]; s += v * v; }
                lo = std::min (lo, s); hi = std::max (hi, s);
            }
            expectLessThan (db (std::sqrt (hi / std::max (lo, 1e-20))), 0.5);
        }

        beginTest ("21-24 in the rack: zero allocations while tweaking, syncing and switching modes");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            const int order[] = { 21, 22, 23, 24 };
            for (int s = 0; s < 4; ++s) setP (e, rackSlotParamId (s), (float) order[s]);
            for (int idx : order) e.getRack().getModule (idx)->uiListening.store (true);
            e.setLaneSample (0, [] {
                juce::AudioBuffer<float> b (2, 6000);
                for (int i = 0; i < 6000; ++i) { b.setSample (0, i, std::sin ((float) i * 0.05f) * 0.5f); b.setSample (1, i, std::sin ((float) i * 0.07f) * 0.5f); }
                return SampleData::Ptr (new SampleData (std::move (b), kFs, {}));
            }());
            e.setLanePattern (0, 0x11111111u);
            setP (e, pid::play, 1.0f);
            juce::AudioBuffer<float> buf (2, kBlock);
            juce::MidiBuffer midi;
            e.processBlock (buf, midi);
            int allocations = 0;
            for (int i = 0; i < 300; ++i)
            {
                if (i == 30)  setP (e, moduleInfo (22)->paramId ("sync"), 1.0f);
                if (i == 50)  setP (e, moduleInfo (21)->paramId ("t5_on"), 1.0f);
                if (i == 70)  setP (e, moduleInfo (23)->paramId ("mode"), 2.0f);
                if (i == 90)  setP (e, moduleInfo (23)->paramId ("shape"), 5.0f);
                if (i == 110) setP (e, moduleInfo (24)->paramId ("mode"), 0.0f);
                if (i == 130) setP (e, moduleInfo (24)->paramId ("rotor"), 1.0f);
                if (i == 150) setP (e, moduleInfo (22)->paramId ("time"), 1500.0f);
                if (i == 170) setP (e, moduleInfo (21)->paramId ("t1_solo"), 1.0f);
                hemtest::beginTracking();
                e.processBlock (buf, midi);
                allocations += hemtest::endTracking();
                float a[kBlock], b[kBlock], c[kBlock], d[kBlock];
                for (int idx : order) e.getRack().getModule (idx)->readFifo (a, b, c, d, kBlock);
            }
            expectEquals (allocations, 0, "audio thread allocated");
            bool finite = true;
            for (int i = 0; i < kBlock; ++i) finite = finite && std::isfinite (buf.getSample (0, i));
            expect (finite);
        }
    }
};
static TimeModuleTests timeModuleTests;


//==============================================================================
/** Batch 2: 20 Algorithmic Reverb, 26 Parallel Distortion, 28 Tape Machine. */
class ColourModuleTests final : public juce::UnitTest
{
public:
    ColourModuleTests() : juce::UnitTest ("Reverb & Saturation Modules", "HEM") {}

    void runTest() override
    {
        beginTest ("26 Parallel Distortion: blend 0 = latency-aligned dry; drive adds harmonics; 4x oversampling cuts aliasing");
        {
            Rig r;
            r.set (26, "blend", 0.0f);
            r.prepareModule (26);
            const int lat = r.mod (26).getLatency();
            logMessage ("    2x latency " + juce::String (lat) + " samples");
            expect (lat >= 0 && lat <= 64);
            auto [l0, r0] = runModule (r.mod (26), 9600, [] (size_t i, float& a, float& b) { a = b = sine (i, 440.0, 0.4); });
            double md = 0; for (size_t i = 200; i < l0.size(); ++i) md = std::max (md, (double) std::abs (l0[i] - sine (i - (size_t) lat, 440.0, 0.4)));
            expectWithinAbsoluteError (md, 0.0, 1.0e-6);

            r.set (26, "blend", 100.0f); r.set (26, "drive", 60.0f); r.set (26, "type", 0.0f);
            r.prepareModule (26);
            auto [l1, r1] = runModule (r.mod (26), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 500.0, 0.5); });
            const double h3 = db (tone (l1, 1500.0, 16384) / tone (l1, 500.0, 16384));
            logMessage ("    soft clip 3rd harmonic " + juce::String (h3, 1) + " dB re fundamental");
            expectGreaterThan (h3, -30.0);

            auto alias = [&] (float osChoice)
            {
                r.set (26, "type", 1.0f); r.set (26, "drive", 100.0f); r.set (26, "oversampling", osChoice);
                r.prepareModule (26);
                auto [la, ra] = runModule (r.mod (26), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 7000.0, 0.5); });
                return db (tone (la, 1000.0, 16384));   // 7th harmonic (49 kHz) folds to 1 kHz at 48 kHz
            };
            const double a1 = alias (0.0f), a4 = alias (2.0f);
            logMessage ("    alias at 1 kHz: 1x " + juce::String (a1, 1) + " dB, 4x " + juce::String (a4, 1) + " dB");
            expectGreaterThan (a1 - a4, 10.0);

            for (float t = 0.0f; t <= 5.0f; t += 1.0f)
            {
                r.set (26, "type", t); r.set (26, "oversampling", 1.0f);
                r.prepareModule (26);
                auto [lt, rt] = runModule (r.mod (26), 9600, [] (size_t i, float& a, float& b) { a = b = sine (i, 220.0, 0.6); });
                bool finite = true; float pk = 0.0f;
                for (float v : lt) { finite = finite && std::isfinite (v); pk = std::max (pk, std::abs (v)); }
                expect (finite && pk < 2.0f, "type " + juce::String ((int) t));
            }
        }

        beginTest ("28 Tape Machine: unity at low level; head bump lifts 80 Hz; HF loss rolls off highs; mix 0 dry");
        {
            Rig r;
            r.set (28, "drive", 0.0f); r.set (28, "headBump", 0.0f); r.set (28, "hfLoss", 0.0f); r.set (28, "oversampling", 2.0f);
            r.prepareModule (28);
            auto [l0, r0] = runModule (r.mod (28), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 1000.0, 0.01); });
            expectWithinAbsoluteError (db (tone (l0, 1000.0, 16384) / 0.01), 0.0, 0.3);

            r.set (28, "headBump", 100.0f);
            r.prepareModule (28);
            auto [lb, rb] = runModule (r.mod (28), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 80.0, 0.01); });
            const double bump = db (tone (lb, 80.0, 16384) / 0.01);
            logMessage ("    head bump 80 Hz " + juce::String (bump, 2) + " dB");
            expectWithinAbsoluteError (bump, 6.0, 1.0);

            r.set (28, "headBump", 0.0f); r.set (28, "hfLoss", 100.0f);
            r.prepareModule (28);
            auto [lh, rh] = runModule (r.mod (28), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 12000.0, 0.01); });
            const double hf = db (tone (lh, 12000.0, 16384) / 0.01);
            logMessage ("    HF loss 12 kHz " + juce::String (hf, 2) + " dB");
            expectLessThan (hf, -6.0);

            r.set (28, "drive", 100.0f); r.set (28, "hfLoss", 0.0f);
            r.prepareModule (28);
            auto [ld, rd] = runModule (r.mod (28), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 500.0, 0.5); });
            expectGreaterThan (db (tone (ld, 1000.0, 16384) / tone (ld, 500.0, 16384)), -50.0);   // bias -> even harmonics
            expectGreaterThan (db (tone (ld, 1500.0, 16384) / tone (ld, 500.0, 16384)), -40.0);   // odd harmonics

            r.set (28, "mix", 0.0f);
            r.prepareModule (28);
            const int lat = r.mod (28).getLatency();
            auto [lm, rm] = runModule (r.mod (28), 9600, [] (size_t i, float& a, float& b) { a = b = sine (i, 440.0, 0.4); });
            double md = 0; for (size_t i = 200; i < lm.size(); ++i) md = std::max (md, (double) std::abs (lm[i] - sine (i - (size_t) lat, 440.0, 0.4)));
            expectWithinAbsoluteError (md, 0.0, 1.0e-6);
        }

        beginTest ("20 Algorithmic Reverb: RT60 follows Decay for each algorithm; predelay; mix 0 dry; stable at max decay");
        {
            Rig r;
            r.set (20, "mix", 100.0f); r.set (20, "damping", 0.0f); r.set (20, "modDepth", 0.0f); r.set (20, "predelay", 0.0f);
            for (int algo = 0; algo < 3; ++algo)
                for (float rt : { 1.0f, 3.0f })
                {
                    r.set (20, "algorithm", (float) algo); r.set (20, "decay", rt);
                    r.prepareModule (20);
                    const size_t len = (size_t) (kFs * (rt + 1.5));
                    auto [l, rr] = runModule (r.mod (20), len, [] (size_t i, float& a, float& b) { a = b = (i < 48 ? 0.5f : 0.0f); });
                    // energy in 50 ms windows; slope between -5 dB and -35 dB of the peak window -> RT60
                    std::vector<double> e;
                    for (size_t w = 0; w + 2400 <= l.size(); w += 2400)
                    {
                        double s = 0; for (size_t i = w; i < w + 2400; ++i) s += (double) l[i] * l[i] + (double) rr[i] * rr[i];
                        e.push_back (10.0 * std::log10 (s + 1e-30));
                    }
                    const double top = *std::max_element (e.begin(), e.end());
                    double t5 = -1, t35 = -1;
                    for (size_t k = 0; k < e.size(); ++k)
                    {
                        if (t5 < 0 && e[k] < top - 5.0) t5 = (double) k * 0.05;
                        if (t35 < 0 && e[k] < top - 35.0) t35 = (double) k * 0.05;
                    }
                    const double measured = t35 > 0 && t5 >= 0 ? 2.0 * (t35 - t5) : -1.0;
                    logMessage ("    algo " + juce::String (algo) + " decay " + juce::String (rt, 1) + " s -> measured RT60 " + juce::String (measured, 2) + " s");
                    expectWithinAbsoluteError (measured, (double) rt, (double) rt * 0.3 + 0.15);
                }

            r.set (20, "algorithm", 2.0f); r.set (20, "decay", 1.0f); r.set (20, "predelay", 100.0f); r.set (20, "soloWet", 1.0f);
            r.prepareModule (20);
            auto [lp, rp] = runModule (r.mod (20), 24000, [] (size_t i, float& a, float& b) { a = b = (i == 0 ? 0.5f : 0.0f); });
            float before = 0.0f; for (size_t i = 0; i < 4700; ++i) before = std::max (before, std::abs (lp[i]));
            float after = 0.0f;  for (size_t i = 4800; i < 9600; ++i) after = std::max (after, std::abs (lp[i]));
            expectLessThan (before, 1.0e-6f);    // nothing (not even dry) before the 100 ms predelay with Solo Wet
            expectGreaterThan (after, 1.0e-3f);

            r.set (20, "soloWet", 0.0f); r.set (20, "mix", 0.0f);
            r.prepareModule (20);
            auto [ld, rd] = runModule (r.mod (20), 4800, [] (size_t i, float& a, float& b) { a = b = sine (i, 300.0, 0.4); });
            double md = 0; for (size_t i = 0; i < ld.size(); ++i) md = std::max (md, (double) std::abs (ld[i] - sine (i, 300.0, 0.4)));
            expectWithinAbsoluteError (md, 0.0, 1.0e-6);

            r.set (20, "mix", 100.0f); r.set (20, "decay", 20.0f); r.set (20, "modDepth", 100.0f); r.set (20, "modRate", 5.0f);
            r.set (20, "diffusion", 100.0f); r.set (20, "size", 100.0f);
            r.prepareModule (20);
            juce::Random rng (5);
            auto [ln, rn] = runModule (r.mod (20), 480000, [&rng] (size_t, float& a, float& b) { a = (rng.nextFloat() - 0.5f) * 0.5f; b = (rng.nextFloat() - 0.5f) * 0.5f; });
            bool finite = true; for (float v : ln) finite = finite && std::isfinite (v);
            expect (finite);
            expectLessThan (rms (ln, 432000), 4.0);   // 10 s of noise into a 20 s tail stays bounded
        }

        beginTest ("20 / 26 / 28 in the rack: zero allocations while switching algorithms, types and oversampling");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            const int order[] = { 20, 26, 28 };
            for (int s = 0; s < 3; ++s) setP (e, rackSlotParamId (s), (float) order[s]);
            for (int idx : order) e.getRack().getModule (idx)->uiListening.store (true);
            e.setLaneSample (0, [] {
                juce::AudioBuffer<float> b (2, 6000);
                for (int i = 0; i < 6000; ++i) { b.setSample (0, i, std::sin ((float) i * 0.05f) * 0.5f); b.setSample (1, i, std::sin ((float) i * 0.07f) * 0.5f); }
                return SampleData::Ptr (new SampleData (std::move (b), kFs, {}));
            }());
            e.setLanePattern (0, 0x11111111u);
            setP (e, pid::play, 1.0f);
            juce::AudioBuffer<float> buf (2, kBlock);
            juce::MidiBuffer midi;
            e.processBlock (buf, midi);
            int allocations = 0;
            for (int i = 0; i < 300; ++i)
            {
                if (i == 30)  setP (e, moduleInfo (26)->paramId ("oversampling"), 2.0f);
                if (i == 50)  setP (e, moduleInfo (26)->paramId ("oversampling"), 0.0f);
                if (i == 70)  setP (e, moduleInfo (28)->paramId ("oversampling"), 2.0f);
                if (i == 90)  setP (e, moduleInfo (20)->paramId ("algorithm"), 1.0f);
                if (i == 110) setP (e, moduleInfo (20)->paramId ("size"), 100.0f);
                if (i == 130) setP (e, moduleInfo (26)->paramId ("type"), 5.0f);
                if (i == 150) setP (e, moduleInfo (28)->paramId ("headBump"), 90.0f);
                hemtest::beginTracking();
                e.processBlock (buf, midi);
                allocations += hemtest::endTracking();
                float a[kBlock], b[kBlock], c[kBlock], d[kBlock];
                for (int idx : order) e.getRack().getModule (idx)->readFifo (a, b, c, d, kBlock);
            }
            expectEquals (allocations, 0, "audio thread allocated");
            bool finite = true;
            for (int i = 0; i < kBlock; ++i) finite = finite && std::isfinite (buf.getSample (0, i));
            expect (finite);
        }
    }
};
static ColourModuleTests colourModuleTests;

//==============================================================================
class AnalysisModuleTests final : public juce::UnitTest
{
public:
    AnalysisModuleTests() : juce::UnitTest ("Metering & Delta Modules", "HEM") {}

    static float cell (ModuleBase& m, int c) { return m.telemetry.state[(size_t) c].load(); }

    /** Feeds `seconds` of a stereo sine (same in both channels) at `dbfs` through m in 512 blocks. */
    static void feedSine (ModuleBase& m, double fs, double freq, double dbfs, double seconds, size_t& phase, double ph0 = 0.0)
    {
        const double a = std::pow (10.0, dbfs / 20.0);
        const size_t total = (size_t) std::llround (seconds * fs);
        float L[kBlock], R[kBlock];
        for (size_t off = 0; off < total; off += kBlock)
        {
            const int n = (int) std::min ((size_t) kBlock, total - off);
            for (int i = 0; i < n; ++i)
                L[i] = R[i] = (float) (a * std::sin (2.0 * juce::MathConstants<double>::pi * freq * (double) (phase + (size_t) i) / fs + ph0));
            phase += (size_t) n;
            m.run (L, R, n);
        }
    }

    void runTest() override
    {
        beginTest ("29 Loudness: -23 dBFS 997 Hz stereo sine reads -23.0 LUFS M/S/I (48 k and 44.1 k); crest 3 dB; LRA 0");
        {
            Rig r;
            for (double fs : { 48000.0, 44100.0 })
            {
                auto& m = r.mod (29);
                m.prepareBase (fs, kBlock);
                size_t ph = 0;
                feedSine (m, fs, 997.0, -23.0, 12.0, ph);
                logMessage ("    fs " + juce::String (fs) + ": M " + juce::String (cell (m, 0), 3) + "  S " + juce::String (cell (m, 1), 3)
                            + "  I " + juce::String (cell (m, 2), 3) + "  LRA " + juce::String (cell (m, 3), 2)
                            + "  TP " + juce::String (cell (m, 4), 2) + "  crest " + juce::String (cell (m, 5), 2));
                expectWithinAbsoluteError (cell (m, 0), -23.0f, 0.1f);
                expectWithinAbsoluteError (cell (m, 1), -23.0f, 0.1f);
                expectWithinAbsoluteError (cell (m, 2), -23.0f, 0.1f);
                expectWithinAbsoluteError (cell (m, 3), 0.0f, 0.1f);
                expectWithinAbsoluteError (cell (m, 4), -23.0f, 0.2f);
                expectWithinAbsoluteError (cell (m, 5), 3.01f, 0.1f);
            }
        }

        beginTest ("29 Loudness: relative gate (-36 / -23 / -36 dBFS = -23.0 LUFS integrated); LRA of a 10 dB step = 10 LU");
        {
            Rig r;
            auto& m = r.mod (29);
            m.prepareBase (kFs, kBlock);
            size_t ph = 0;
            feedSine (m, kFs, 997.0, -36.0, 10.0, ph);
            feedSine (m, kFs, 997.0, -23.0, 60.0, ph);
            feedSine (m, kFs, 997.0, -36.0, 10.0, ph);
            logMessage ("    gated integrated " + juce::String (cell (m, 2), 3) + " LUFS");
            expectWithinAbsoluteError (cell (m, 2), -23.0f, 0.1f);

            m.performAction (1);   // RESET (applied by the next audio block)
            ph = 0;
            feedSine (m, kFs, 997.0, -20.0, 20.0, ph);
            feedSine (m, kFs, 997.0, -30.0, 20.0, ph);
            const float resets = cell (m, 15);
            logMessage ("    LRA " + juce::String (cell (m, 3), 2) + " LU");
            expectWithinAbsoluteError (cell (m, 3), 10.0f, 0.2f);
            expectGreaterOrEqual (resets, 1.0f);
        }

        beginTest ("29 Loudness: true peak finds the inter-sample peak; PAUSE freezes; RESET clears");
        {
            Rig r;
            auto& m = r.mod (29);
            m.prepareBase (kFs, kBlock);
            size_t ph = 0;
            // 12 kHz at fs/4 with a 45 degree phase: samples peak at -9.03 dBFS, the waveform at -6.02 dBFS
            feedSine (m, kFs, 12000.0, -6.0206, 1.0, ph, juce::MathConstants<double>::pi * 0.25);
            logMessage ("    true peak " + juce::String (cell (m, 4), 2) + " dBTP (sample peak -9.03 dBFS)");
            expectWithinAbsoluteError (cell (m, 4), -6.02f, 0.3f);

            m.performAction (1);
            ph = 0;
            feedSine (m, kFs, 997.0, -23.0, 5.0, ph);
            const float before = cell (m, 2);
            r.set (29, "pause", 1.0f);
            feedSine (m, kFs, 997.0, -10.0, 5.0, ph);
            expectEquals (cell (m, 2), before);
            expectEquals (cell (m, 14), 1.0f);
            r.set (29, "pause", 0.0f);
            const float resetsBefore = cell (m, 15);
            m.performAction (1);
            feedSine (m, kFs, 997.0, -23.0, 0.05, ph);   // reset happens on the audio thread
            expectEquals (cell (m, 15), resetsBefore + 1.0f);
            expectEquals (cell (m, 2), -100.0f);
            expectLessThan (cell (m, 4), -22.0f);
        }

        beginTest ("29 Loudness: meter views (sine): PEAK = amplitude, RMS and VU = amplitude / sqrt 2; audio untouched");
        {
            Rig r;
            const float amp = 0.5f;
            for (int view = 0; view < 3; ++view)
            {
                r.set (29, "meterView", (float) view);
                auto& m = r.mod (29);
                m.prepareBase (kFs, kBlock);
                auto [l, rr] = runModule (m, 96000, [amp] (size_t i, float& a, float& b) { a = b = sine (i, 1000.0, amp); });
                const float expected = view == 0 ? amp : amp / std::sqrt (2.0f);
                logMessage ("    view " + juce::String (view) + ": " + juce::String (cell (m, 6), 4) + " (expected " + juce::String (expected, 4) + ")");
                expectWithinAbsoluteError (cell (m, 6), expected, expected * 0.03f);
                double md = 0; for (size_t i = 0; i < l.size(); ++i) md = std::max (md, (double) std::abs (l[i] - sine (i, 1000.0, amp)));
                expectEquals (md, 0.0);
            }
        }

        beginTest ("30 Spectrum: audio passes untouched; RESET bumps the display counter");
        {
            Rig r;
            auto& m = r.mod (30);
            m.prepareBase (kFs, kBlock);
            auto [l, rr] = runModule (m, 9600, [] (size_t i, float& a, float& b) { a = sine (i, 300.0, 0.4); b = sine (i, 500.0, 0.3); });
            double md = 0;
            for (size_t i = 0; i < l.size(); ++i) md = std::max ({ md, (double) std::abs (l[i] - sine (i, 300.0, 0.4)), (double) std::abs (rr[i] - sine (i, 500.0, 0.3)) });
            expectEquals (md, 0.0);
            const int before = m.displayResetCount.load();
            m.performAction (1);
            expectEquals (m.displayResetCount.load(), before + 1);
        }

        beginTest ("31 Delta Monitor in the rack: auto align nulls a latency-only chain; solo modes; gain; offline passes through");
        {
            HybridEngine e;
            setP (e, rackSlotParamId (0), 26.0f);    // Parallel Distortion, blend 0 = pure latency
            setP (e, rackSlotParamId (1), 31.0f);
            setP (e, moduleInfo (26)->paramId ("blend"), 0.0f);
            setP (e, moduleInfo (26)->paramId ("oversampling"), 2.0f);
            e.prepareToPlay (kFs, kBlock);
            auto& rack = e.getRack();
            const int lat = rack.getModule (26)->getLatency();
            logMessage ("    chain latency " + juce::String (lat) + " samples");
            expectGreaterThan (lat, 0);

            auto runRack = [&] (size_t total)
            {
                std::vector<float> L (total), R (total);
                for (size_t i = 0; i < total; ++i) { L[i] = sine (i, 440.0, 0.4); R[i] = sine (i, 660.0, 0.3); }
                for (size_t off = 0; off < total; off += kBlock)
                    rack.process (L.data() + off, R.data() + off, (int) std::min ((size_t) kBlock, total - off));
                return std::make_pair (L, R);
            };
            auto maxFrom = [] (const std::vector<float>& x, size_t from) { float m = 0; for (size_t i = from; i < x.size(); ++i) m = std::max (m, std::abs (x[i])); return m; };
            auto maxErr = [] (const std::vector<float>& x, size_t from, int delay, double f, double a)
            {
                double m = 0; for (size_t i = from; i < x.size(); ++i) m = std::max (m, std::abs ((double) x[i] - sine (i - (size_t) delay, f, a))); return m;
            };

            auto [lp, rp] = runRack (24000);                               // solo processed, this slot's input
            expectWithinAbsoluteError (maxErr (lp, 4000, lat, 440.0, 0.4), 0.0, 1.0e-5);

            setP (e, moduleInfo (31)->paramId ("solo"), 2.0f);           // delta, dry = rack input, auto align on
            auto [ld, rd] = runRack (24000);
            logMessage ("    aligned delta peak " + juce::String (maxFrom (ld, 8000), 8));
            expectLessThan (maxFrom (ld, 8000), 1.0e-5f);
            expectGreaterOrEqual (cell (*rack.getModule (31), 3), 0.999f);   // dry vs processed correlation
            expectEquals ((int) std::lround (cell (*rack.getModule (31), 5)), lat);

            setP (e, moduleInfo (31)->paramId ("autoAlign"), 0.0f);      // misaligned -> audible delta
            auto [lm, rm] = runRack (24000);
            expectGreaterThan (maxFrom (lm, 8000), 0.01f);

            setP (e, moduleInfo (31)->paramId ("autoAlign"), 1.0f);
            setP (e, moduleInfo (31)->paramId ("solo"), 1.0f);           // dry, +6.02 dB monitor gain
            setP (e, moduleInfo (31)->paramId ("monitorGain"), 6.0206f);
            auto [ly, ry] = runRack (48000);                               // alignment glides back over ~50 ms
            expectWithinAbsoluteError (maxErr (ly, 30000, lat, 440.0, 0.8), 0.0, 1.0e-4);

            setP (e, moduleInfo (31)->paramId ("solo"), 2.0f);
            rack.getModule (31)->setOfflineRender (true);                  // export: pass-through, never the delta
            auto [lo, ro] = runRack (24000);
            expectWithinAbsoluteError (maxErr (lo, 4000, lat, 440.0, 0.4), 0.0, 1.0e-5);
            rack.getModule (31)->setOfflineRender (false);
        }

        beginTest ("29 / 30 / 31 in the rack: zero allocations while switching views, sources and solo modes");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            const int order[] = { 28, 29, 30, 31 };
            for (int s = 0; s < 4; ++s) setP (e, rackSlotParamId (s), (float) order[s]);
            for (int idx : order) e.getRack().getModule (idx)->uiListening.store (true);
            e.setLaneSample (0, [] {
                juce::AudioBuffer<float> b (2, 6000);
                for (int i = 0; i < 6000; ++i) { b.setSample (0, i, std::sin ((float) i * 0.05f) * 0.5f); b.setSample (1, i, std::sin ((float) i * 0.07f) * 0.5f); }
                return SampleData::Ptr (new SampleData (std::move (b), kFs, {}));
            }());
            e.setLanePattern (0, 0x11111111u);
            setP (e, pid::play, 1.0f);
            juce::AudioBuffer<float> buf (2, kBlock);
            juce::MidiBuffer midi;
            e.processBlock (buf, midi);
            int allocations = 0;
            for (int i = 0; i < 400; ++i)
            {
                if (i == 30)  setP (e, moduleInfo (29)->paramId ("meterView"), 2.0f);
                if (i == 50)  setP (e, moduleInfo (29)->paramId ("peakHold"), 1.0f);
                if (i == 70)  e.getRack().getModule (29)->performAction (1);
                if (i == 90)  setP (e, moduleInfo (29)->paramId ("pause"), 1.0f);
                if (i == 110) setP (e, moduleInfo (31)->paramId ("drySource"), 1.0f);
                if (i == 130) setP (e, moduleInfo (31)->paramId ("solo"), 2.0f);
                if (i == 150) setP (e, moduleInfo (31)->paramId ("delayTrim"), -4.0f);
                if (i == 170) setP (e, moduleInfo (31)->paramId ("processedSource"), 2.0f);
                if (i == 190) setP (e, moduleInfo (30)->paramId ("fftSize"), 4.0f);
                hemtest::beginTracking();
                e.processBlock (buf, midi);
                allocations += hemtest::endTracking();
                float a[kBlock], b[kBlock], c[kBlock], d[kBlock];
                for (int idx : order) e.getRack().getModule (idx)->readFifo (a, b, c, d, kBlock);
            }
            expectEquals (allocations, 0, "audio thread allocated");
            bool finite = true;
            for (int i = 0; i < kBlock; ++i) finite = finite && std::isfinite (buf.getSample (0, i));
            expect (finite);
        }
    }
};
static AnalysisModuleTests analysisModuleTests;

//==============================================================================
class VoiceRepairModuleTests final : public juce::UnitTest
{
public:
    VoiceRepairModuleTests() : juce::UnitTest ("Voice & Repair Modules", "HEM") {}

    static double maxDiffDelayed (const std::vector<float>& out, const std::vector<float>& in, int delay, size_t from)
    {
        double m = 0;
        for (size_t i = from; i < out.size(); ++i) m = std::max (m, std::abs ((double) out[i] - (double) in[i - (size_t) delay]));
        return m;
    }

    void runTest() override
    {
        beginTest ("07 Plosive Control: flat when nothing to catch; a low-frequency pop is pulled down; voice-like balance untouched");
        {
            Rig r;
            r.set (7, "reduction", 0.0f);
            r.prepareModule (7);
            auto [l0, r0] = runModule (r.mod (7), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 100.0, 0.3) + sine (i, 3000.0, 0.01); });
            expectWithinAbsoluteError (db (tone (l0, 100.0, 16384) / 0.3), 0.0, 0.1);
            expectWithinAbsoluteError (db (tone (l0, 3000.0, 16384) / 0.01), 0.0, 0.1);

            r.set (7, "reduction", 12.0f);
            r.prepareModule (7);
            auto [l1, r1] = runModule (r.mod (7), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 80.0, 0.5) + sine (i, 3000.0, 0.01); });
            const double pop = db (tone (l1, 80.0, 16384) / 0.5);
            logMessage ("    pop band " + juce::String (pop, 2) + " dB (max reduction 12 dB)");
            expectLessThan (pop, -9.0);   // the part of 80 Hz above the FOCUS crossover is (correctly) untouched
            expectWithinAbsoluteError (db (tone (l1, 3000.0, 16384) / 0.01), 0.0, 0.3);

            r.prepareModule (7);
            auto [l2, r2] = runModule (r.mod (7), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 120.0, 0.05) + sine (i, 2500.0, 0.2); });
            expectWithinAbsoluteError (db (tone (l2, 120.0, 16384) / 0.05), 0.0, 0.3);
        }

        beginTest ("05 Vocal Rider: rides towards Target within Max Boost; holds below Sensitivity; fader adds on top");
        {
            Rig r;
            const float amp = (float) (std::sqrt (2.0) * std::pow (10.0, -30.0 / 20.0));   // -30 dBFS RMS
            auto run = [&] (float a)
            {
                r.prepareModule (5);
                return runModule (r.mod (5), 48000 * 4, [a] (size_t i, float& x, float& y) { x = y = sine (i, 300.0, a); }).first;
            };
            r.set (5, "target", -18.0f); r.set (5, "maxBoost", 6.0f);
            expectWithinAbsoluteError (db (rms (run (amp), 48000 * 3)), -24.0, 0.5);
            r.set (5, "maxBoost", 12.0f);
            expectWithinAbsoluteError (db (rms (run (amp), 48000 * 3)), -18.0, 0.5);
            r.set (5, "rider", 6.0f);
            expectWithinAbsoluteError (db (rms (run (amp), 48000 * 3)), -12.0, 0.5);
            r.set (5, "rider", 0.0f); r.set (5, "sensitivity", -20.0f);   // signal below the floor: no riding
            expectWithinAbsoluteError (db (rms (run (amp), 48000 * 3)), -30.0, 0.3);
        }

        beginTest ("09 Clip Repair: clean audio passes untouched (latency only); clipped peaks are rebuilt (both algorithms)");
        {
            Rig r;
            r.set (9, "outputGain", 0.0f); r.set (9, "threshold", -1.0f);
            r.prepareModule (9);
            const int lat = r.mod (9).getLatency();
            expectEquals (lat, 264);
            std::vector<float> clean (48000);
            for (size_t i = 0; i < clean.size(); ++i) clean[i] = sine (i, 200.0, 0.8);
            auto [lc, rc] = runModule (r.mod (9), clean.size(), [&] (size_t i, float& a, float& b) { a = b = clean[i]; });
            expectEquals (maxDiffDelayed (lc, clean, lat, (size_t) lat), 0.0);

            std::vector<float> truth (48000), clipped (48000);
            for (size_t i = 0; i < truth.size(); ++i) { truth[i] = sine (i, 200.0, 1.2); clipped[i] = juce::jlimit (-0.9f, 0.9f, truth[i]); }
            auto err = [&] (const std::vector<float>& y, int delay)
            {
                double e = 0; for (size_t i = 2000; i < y.size(); ++i) { const double d = (double) y[i] - truth[i - (size_t) delay]; e += d * d; }
                return std::sqrt (e / (double) (y.size() - 2000));
            };
            std::vector<float> asIs (clipped.size(), 0.0f);
            for (size_t i = (size_t) lat; i < asIs.size(); ++i) asIs[i] = clipped[i - (size_t) lat];
            const double before = err (asIs, lat);
            for (float algo : { 0.0f, 1.0f })
            {
                r.set (9, "algorithm", algo);
                r.prepareModule (9);
                auto [lr, rr] = runModule (r.mod (9), clipped.size(), [&] (size_t i, float& a, float& b) { a = b = clipped[i]; });
                const double after = err (lr, lat);
                logMessage ("    " + juce::String (algo > 0.5f ? "precise" : "fast") + ": RMS error " + juce::String (before, 4) + " -> " + juce::String (after, 4));
                expectLessThan (after, before * 0.5);
                expectGreaterThan (r.mod (9).telemetry.state[0].load(), 100.0f);   // ~2 clip events per cycle
            }
        }

        beginTest ("06 Breath / Mouth: transparent at zero reduction; quiet breath noise is turned down; clicks are turned down");
        {
            Rig r;
            r.set (6, "breathReduce", 0.0f); r.set (6, "mouthReduce", 0.0f);
            r.prepareModule (6);
            const int lat = r.mod (6).getLatency();
            juce::Random rng (3);
            std::vector<float> x (48000 * 3);
            float hp = 0, prev = 0;
            for (size_t i = 0; i < x.size(); ++i)
            {
                const float wn = rng.nextFloat() * 2.0f - 1.0f;
                hp = 0.9f * (hp + wn - prev); prev = wn;                                   // high-passed noise
                const bool voice = (i / 48000) % 2 == 0;                                 // 1 s voice, 1 s breath
                x[i] = voice ? sine (i, 200.0, 0.35) + sine (i, 400.0, 0.1) : 0.01f * hp;
            }
            auto [l0, r0] = runModule (r.mod (6), x.size(), [&] (size_t i, float& a, float& b) { a = b = x[i]; });
            expectLessThan (maxDiffDelayed (l0, x, lat, (size_t) lat), 1.0e-5);

            r.set (6, "breathReduce", 10.0f);
            r.prepareModule (6);
            auto [l1, r1] = runModule (r.mod (6), x.size(), [&] (size_t i, float& a, float& b) { a = b = x[i]; });
            auto seg = [&] (const std::vector<float>& y, size_t a, size_t b, int d)
            { double e = 0; for (size_t i = a; i < b; ++i) e += (double) y[i + (size_t) d] * y[i + (size_t) d]; return std::sqrt (e / (double) (b - a)); };
            const double breathIn = seg (x, 48000 + 9600, 2 * 48000 - 9600, 0), breathOut = seg (l1, 48000 + 9600, 2 * 48000 - 9600, lat);
            const double voiceIn = seg (x, 9600, 48000 - 9600, 0), voiceOut = seg (l1, 9600, 48000 - 9600, lat);
            logMessage ("    breath " + juce::String (db (breathOut / breathIn), 2) + " dB, voice " + juce::String (db (voiceOut / voiceIn), 2) + " dB");
            expectWithinAbsoluteError (db (breathOut / breathIn), -10.0, 1.0);
            expectWithinAbsoluteError (db (voiceOut / voiceIn), 0.0, 0.3);

            r.set (6, "breathReduce", 0.0f); r.set (6, "mouthReduce", 12.0f);
            r.prepareModule (6);
            std::vector<float> c (48000);
            for (size_t i = 0; i < c.size(); ++i) c[i] = sine (i, 300.0, 0.1) + ((i % 4800) == 2400 ? 0.4f : 0.0f);
            auto [l2, r2] = runModule (r.mod (6), c.size(), [&] (size_t i, float& a, float& b) { a = b = c[i]; });
            double inPk = 0, outPk = 0;   // high-passed (first difference) peak around the clicks
            for (size_t i = 4800; i + 1 < c.size() - (size_t) lat; ++i)
            {
                inPk = std::max (inPk, (double) std::abs (c[i + 1] - c[i]));
                outPk = std::max (outPk, (double) std::abs (l2[i + 1 + (size_t) lat] - l2[i + (size_t) lat]));
            }
            logMessage ("    click edge " + juce::String (db (outPk / inPk), 2) + " dB");
            expectLessThan (db (outPk / inPk), -6.0);
        }

        beginTest ("02 Resonance Suppressor: transparent at zero reduction (2047 samples latency); a ringing peak is pulled down, the rest is not");
        {
            Rig r;
            r.set (2, "maxReduction", 0.0f);
            r.prepareModule (2);
            const int lat = r.mod (2).getLatency();
            expectEquals (lat, 2047);
            juce::Random rng (11);
            std::vector<float> x (48000 * 3);
            for (size_t i = 0; i < x.size(); ++i) x[i] = 0.05f * (rng.nextFloat() * 2.0f - 1.0f) + sine (i, 2000.0, 0.3);
            auto [l0, r0] = runModule (r.mod (2), x.size(), [&] (size_t i, float& a, float& b) { a = b = x[i]; });
            const double tr = maxDiffDelayed (l0, x, lat, 4096);
            logMessage ("    transparency error " + juce::String (tr, 7));
            expectLessThan (tr, 1.0e-4);

            r.set (2, "maxReduction", 12.0f); r.set (2, "sensitivity", 60.0f);
            r.prepareModule (2);
            auto [l1, r1] = runModule (r.mod (2), x.size(), [&] (size_t i, float& a, float& b) { a = b = x[i]; });
            const double peakChange = db (tone (l1, 2000.0, 32768) / tone (x, 2000.0, 32768));
            double nIn = 0, nOut = 0;   // noise power averaged over 300..800 Hz (41 Goertzel points)
            for (double f = 300.0; f <= 800.0; f += 12.5) { nIn += std::pow (tone (x, f, 65536), 2.0); nOut += std::pow (tone (l1, f, 65536), 2.0); }
            const double noiseChange = 10.0 * std::log10 (nOut / nIn);
            logMessage ("    2 kHz resonance " + juce::String (peakChange, 2) + " dB, 300-800 Hz noise " + juce::String (noiseChange, 2) + " dB");
            expectLessThan (peakChange, -3.0);
            expectWithinAbsoluteError (noiseChange, 0.0, 1.5);
        }

        beginTest ("03 Dynamic EQ Eight: flat at defaults; static bell; dynamic Down / Up moves the band only when loud");
        {
            Rig r;
            r.prepareModule (3);
            auto [l0, r0] = runModule (r.mod (3), 9600, [] (size_t i, float& a, float& b) { a = sine (i, 1000.0, 0.3); b = sine (i, 70.0, 0.3); });
            double md = 0; for (size_t i = 0; i < l0.size(); ++i) md = std::max ({ md, std::abs ((double) l0[i] - sine (i, 1000.0, 0.3)), std::abs ((double) r0[i] - sine (i, 70.0, 0.3)) });
            expectLessThan (md, 1.0e-5);

            r.set (3, "b4_gain", 6.0f);
            r.prepareModule (3);
            auto [l1, r1] = runModule (r.mod (3), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 1000.0, 0.1); });
            expectWithinAbsoluteError (db (tone (l1, 1000.0, 16384) / 0.1), 6.0, 0.2);
            expectWithinAbsoluteError (r.mod (3).curveDb (0, 1000.0), 6.0, 0.2);

            r.set (3, "b4_gain", 0.0f); r.set (3, "b4_dyn", 1.0f); r.set (3, "b4_thr", -30.0f); r.set (3, "b4_range", 6.0f); r.set (3, "b4_q", 1.0f);
            auto level = [&] (double amp)
            {
                r.prepareModule (3);
                auto [l, rr] = runModule (r.mod (3), 48000, [amp] (size_t i, float& a, float& b) { a = b = sine (i, 1000.0, amp); });
                return db (tone (l, 1000.0, 16384) / amp);
            };
            const double loud = level (0.3), quiet = level (0.003);
            logMessage ("    Down: loud " + juce::String (loud, 2) + " dB, quiet " + juce::String (quiet, 2) + " dB");
            expectWithinAbsoluteError (loud, -6.0, 0.5);
            expectWithinAbsoluteError (quiet, 0.0, 0.3);
            r.set (3, "b4_mode", 1.0f);
            const double up = level (0.3);
            logMessage ("    Up: loud " + juce::String (up, 2) + " dB");
            expectWithinAbsoluteError (up, 6.0, 0.5);
        }

        beginTest ("02 / 03 / 05 / 06 / 07 / 09 in the rack: zero allocations while tweaking, listening and switching");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            const int order[] = { 2, 3, 5, 6, 7, 9 };
            for (int s = 0; s < 6; ++s) setP (e, rackSlotParamId (s), (float) order[s]);
            for (int idx : order) e.getRack().getModule (idx)->uiListening.store (true);
            e.setLaneSample (0, [] {
                juce::AudioBuffer<float> b (2, 6000);
                for (int i = 0; i < 6000; ++i) { b.setSample (0, i, std::sin ((float) i * 0.05f) * 0.9f); b.setSample (1, i, std::sin ((float) i * 0.07f) * 0.9f); }
                return SampleData::Ptr (new SampleData (std::move (b), kFs, {}));
            }());
            e.setLanePattern (0, 0x11111111u);
            setP (e, pid::play, 1.0f);
            juce::AudioBuffer<float> buf (2, kBlock);
            juce::MidiBuffer midi;
            e.processBlock (buf, midi);
            int allocations = 0;
            for (int i = 0; i < 400; ++i)
            {
                if (i == 30)  setP (e, moduleInfo (2)->paramId ("mode"), 1.0f);
                if (i == 50)  setP (e, moduleInfo (2)->paramId ("soloDelta"), 1.0f);
                if (i == 70)  setP (e, moduleInfo (3)->paramId ("b2_dyn"), 1.0f);
                if (i == 90)  setP (e, moduleInfo (3)->paramId ("b2_type"), 5.0f);
                if (i == 110) setP (e, moduleInfo (5)->paramId ("speed"), 1.0f);
                if (i == 130) setP (e, moduleInfo (6)->paramId ("mouthListen"), 1.0f);
                if (i == 150) setP (e, moduleInfo (7)->paramId ("focus"), 250.0f);
                if (i == 170) setP (e, moduleInfo (9)->paramId ("algorithm"), 0.0f);
                if (i == 190) setP (e, moduleInfo (9)->paramId ("listen"), 1.0f);
                hemtest::beginTracking();
                e.processBlock (buf, midi);
                allocations += hemtest::endTracking();
                float a[kBlock], b[kBlock], c[kBlock], d[kBlock];
                for (int idx : order) e.getRack().getModule (idx)->readFifo (a, b, c, d, kBlock);
            }
            expectEquals (allocations, 0, "audio thread allocated");
            bool finite = true;
            for (int i = 0; i < kBlock; ++i) finite = finite && std::isfinite (buf.getSample (0, i));
            expect (finite);
        }
    }
};
static VoiceRepairModuleTests voiceRepairModuleTests;

//==============================================================================
class StudioToolModuleTests final : public juce::UnitTest
{
public:
    StudioToolModuleTests() : juce::UnitTest ("Reverb, Amp, Drum & Pitch Tools", "HEM") {}

    static double maxDiffDelayed (const std::vector<float>& out, const std::vector<float>& in, int delay, size_t from)
    {
        double m = 0;
        for (size_t i = from; i < out.size(); ++i) m = std::max (m, std::abs ((double) out[i] - (double) in[i - (size_t) delay]));
        return m;
    }

    /** Strongest frequency (Goertzel scan, 1 Hz steps) between lo and hi. */
    static double peakFreq (const std::vector<float>& x, double lo, double hi, size_t len)
    {
        double best = lo, bestV = 0;
        for (double f = lo; f <= hi; f += 1.0) { const double v = tone (x, f, len); if (v > bestV) { bestV = v; best = f; } }
        return best;
    }

    void runTest() override
    {
        beginTest ("Partitioned convolver: identity IR = 512-sample delay; random IR matches direct convolution");
        {
            juce::AudioBuffer<float> one (1, 1); one.setSample (0, 0, 1.0f);
            auto ir = dsp::ConvIr::build (one, kFs, kFs, 1.0, "id", false);
            dsp::Convolver cv; cv.prepare (8); cv.setLength (*ir, 1.0f, 0.0f);
            std::vector<float> x (6000), l (6000), r (6000);
            juce::Random rng (2);
            for (auto& v : x) v = rng.nextFloat() - 0.5f;
            cv.process (x.data(), x.data(), l.data(), r.data(), (int) x.size(), ir.get());
            expectLessThan (maxDiffDelayed (l, x, 512, 512), 1.0e-5);

            juce::AudioBuffer<float> h (1, 1500);
            for (int i = 0; i < 1500; ++i) h.setSample (0, i, (rng.nextFloat() - 0.5f) * std::exp (-i / 300.0f));
            auto ir2 = dsp::ConvIr::build (h, kFs, kFs, 1.0, "rnd", false);
            dsp::Convolver cv2; cv2.prepare (8); cv2.setLength (*ir2, 1.0f, 0.0f);
            cv2.process (x.data(), x.data(), l.data(), r.data(), (int) x.size(), ir2.get());
            double md = 0;
            for (size_t n = 3000; n < x.size(); ++n)
            {
                double y = 0; for (int k = 0; k < 1500; ++k) y += (double) h.getSample (0, k) * x[n - 512 - (size_t) k];
                md = std::max (md, std::abs (y - l[n]));
            }
            logMessage ("    max error vs direct convolution " + juce::String (md, 8));
            expectLessThan (md, 1.0e-4);
        }

        beginTest ("19 Convolution Reverb: mix 0 = latency-aligned dry; built-in IR gives a tail; IR SIZE shortens it");
        {
            Rig r;
            r.set (19, "mix", 0.0f);
            r.prepareModule (19);
            expectEquals (r.mod (19).getLatency(), 512);
            std::vector<float> x (24000);
            for (size_t i = 0; i < x.size(); ++i) x[i] = sine (i, 300.0, 0.4);
            auto [l0, r0] = runModule (r.mod (19), x.size(), [&] (size_t i, float& a, float& b) { a = b = x[i]; });
            expectLessThan (maxDiffDelayed (l0, x, 512, 512), 1.0e-6);

            auto tail = [&] (float size)
            {
                r.set (19, "mix", 100.0f); r.set (19, "irSize", size); r.set (19, "lowCutOn", 0.0f);
                r.prepareModule (19);
                auto [l, rr] = runModule (r.mod (19), (size_t) (kFs * 2.5), [] (size_t i, float& a, float& b) { a = b = (i < 48 ? 0.5f : 0.0f); });
                double e = 0; for (size_t i = (size_t) (kFs * 0.9); i < (size_t) (kFs * 1.5); ++i) e += (double) l[i] * l[i];
                return e;
            };
            const double full = tail (100.0f), half = tail (30.0f);
            logMessage ("    tail energy 0.9-1.5 s: 100 % " + juce::String (db (std::sqrt (full)), 1) + " dB, 30 % " + juce::String (db (std::sqrt (half + 1e-30)), 1) + " dB");
            expectGreaterThan (full, 1.0e-6);
            expectLessThan (half, full * 0.01);
        }

        beginTest ("25 Amp & Cabinet: all sections off = delayed input; amp adds harmonics; cabinet rolls off highs");
        {
            Rig r;
            r.set (25, "ampEnable", 0.0f); r.set (25, "cabEnable", 0.0f); r.set (25, "micEnable", 0.0f);
            r.prepareModule (25);
            const int lat = r.mod (25).getLatency();
            std::vector<float> x (24000);
            for (size_t i = 0; i < x.size(); ++i) x[i] = sine (i, 220.0, 0.3);
            auto [l0, r0] = runModule (r.mod (25), x.size(), [&] (size_t i, float& a, float& b) { a = b = x[i]; });
            expectLessThan (maxDiffDelayed (l0, x, lat, 1000), 1.0e-6);

            r.set (25, "ampEnable", 1.0f); r.set (25, "gain", 8.0f);
            r.prepareModule (25);
            auto [l1, r1] = runModule (r.mod (25), 48000, [] (size_t i, float& a, float& b) { a = b = sine (i, 220.0, 0.3); });
            const double h3 = db (tone (l1, 660.0, 16384) / tone (l1, 220.0, 16384));
            logMessage ("    amp 3rd harmonic " + juce::String (h3, 1) + " dB");
            expectGreaterThan (h3, -30.0);

            r.set (25, "ampEnable", 0.0f); r.set (25, "cabEnable", 1.0f); r.set (25, "cabModel", 2.0f);
            r.prepareModule (25);
            auto level = [&] (double f)
            {
                r.prepareModule (25);
                auto [l, rr] = runModule (r.mod (25), 48000, [f] (size_t i, float& a, float& b) { a = b = sine (i, f, 0.1); });
                return db (tone (l, f, 16384) / 0.1);
            };
            const double lo = level (1000.0), hi = level (12000.0);
            logMessage ("    4x12 cabinet: 1 kHz " + juce::String (lo, 1) + " dB, 12 kHz " + juce::String (hi, 1) + " dB; curve 12 kHz " + juce::String (r.mod (25).curveDb (0, 12000.0), 1));
            expectLessThan (hi, lo - 15.0);
            expectWithinAbsoluteError (r.mod (25).curveDb (0, 12000.0), hi, 1.0);
        }

        beginTest ("16 Drum Replacer: blend 0 = delayed input; hits trigger the sample; velocity follows the hit");
        {
            Rig r;
            r.set (16, "blend", 0.0f);
            r.prepareModule (16);
            const int lat = r.mod (16).getLatency();
            std::vector<float> x (48000 * 3, 0.0f);
            for (int hit = 0; hit < 6; ++hit)
            {
                const float amp = hit % 2 == 0 ? 0.8f : 0.2f;   // loud, soft, loud, ...
                const size_t start = (size_t) (hit * 24000 + 2000);
                for (size_t i = 0; i < 2400; ++i) x[start + i] = amp * (float) std::exp (-(double) i / 300.0) * sine (i, 180.0);
            }
            auto [l0, r0] = runModule (r.mod (16), x.size(), [&] (size_t i, float& a, float& b) { a = b = x[i]; });
            expectLessThan (maxDiffDelayed (l0, x, lat, (size_t) lat), 1.0e-6);

            r.set (16, "blend", 100.0f); r.set (16, "velocity", 100.0f);
            r.prepareModule (16);
            auto [l1, r1] = runModule (r.mod (16), x.size(), [&] (size_t i, float& a, float& b) { a = b = x[i]; });
            std::vector<float> peaks;
            for (int hit = 0; hit < 6; ++hit)
            {
                float pk = 0; for (size_t i = (size_t) (hit * 24000 + 2000); i < (size_t) (hit * 24000 + 12000); ++i) pk = std::max (pk, std::abs (l1[i]));
                peaks.push_back (pk);
            }
            logMessage ("    replaced hit peaks: " + juce::String (peaks[2], 3) + " (loud), " + juce::String (peaks[3], 3) + " (soft)");
            for (auto p : peaks) expectGreaterThan (p, 0.05f);
            expectGreaterThan (peaks[2], peaks[3] * 2.0f);
            // the sample starts on the hit (within 1 ms of the delayed original onset)
            size_t onset = 0; for (size_t i = 48000 + 2000; i < 60000; ++i) if (std::abs (l1[i]) > 0.01f) { onset = i; break; }
            expectWithinAbsoluteError ((double) onset, (double) (48000 + 2000 + lat), 48.0);
        }

        beginTest ("17 Pitch / Formant: neutral passes unchanged (latency 2047); +12 st doubles the pitch; tracking and correction");
        {
            Rig r;
            r.prepareModule (17);
            const int lat = r.mod (17).getLatency();
            expectEquals (lat, 2047);
            std::vector<float> x (48000 * 2);
            for (size_t i = 0; i < x.size(); ++i) x[i] = sine (i, 220.0, 0.3) + sine (i, 440.0, 0.1);
            auto [l0, r0] = runModule (r.mod (17), x.size(), [&] (size_t i, float& a, float& b) { a = b = x[i]; });
            const double tr = maxDiffDelayed (l0, x, lat, 8192);
            logMessage ("    neutral error " + juce::String (tr, 7) + ", tracked " + juce::String (r.mod (17).telemetry.state[0].load(), 2) + " (A3 = 57)");
            expectLessThan (tr, 1.0e-4);
            expectWithinAbsoluteError (r.mod (17).telemetry.state[0].load(), 57.0f, 0.1f);

            r.set (17, "pitch", 12.0f);
            r.prepareModule (17);
            auto [l1, r1] = runModule (r.mod (17), 48000 * 2, [] (size_t i, float& a, float& b) { a = b = sine (i, 220.0, 0.3); });
            const double f1 = peakFreq (l1, 100.0, 1000.0, 32768);
            logMessage ("    +12 st: strongest " + juce::String (f1, 1) + " Hz");
            expectWithinAbsoluteError (f1, 440.0, 3.0);

            r.set (17, "pitch", 0.0f); r.set (17, "correction", 1.0f); r.set (17, "speed", 0.0f); r.set (17, "amount", 100.0f);
            r.prepareModule (17);
            auto [l2, r2] = runModule (r.mod (17), 48000 * 2, [] (size_t i, float& a, float& b) { a = b = sine (i, 226.0, 0.3); });   // A3 + 47 cents
            const double f2 = peakFreq (l2, 200.0, 250.0, 32768);
            logMessage ("    correction: 226 Hz in -> " + juce::String (f2, 1) + " Hz out (A3 = 220)");
            expectWithinAbsoluteError (f2, 220.0, 2.0);
        }

        beginTest ("18 Time / Pitch Stretch: renderer doubles length at 200 %, keeps pitch; +12 st doubles pitch at the same length");
        {
            juce::AudioBuffer<float> in (1, 48000);
            for (int i = 0; i < 48000; ++i) in.setSample (0, i, sine ((size_t) i, 440.0, 0.4));
            auto out = dsp::renderStretch (in, kFs, 2.0, 1.0, true, 11, false, {});
            expectWithinAbsoluteError (out.getNumSamples(), 96000, 64);
            std::vector<float> v (out.getReadPointer (0), out.getReadPointer (0) + out.getNumSamples());
            expectWithinAbsoluteError (peakFreq (v, 300.0, 1000.0, 32768), 440.0, 2.0);
            auto up = dsp::renderStretch (in, kFs, 1.0, 2.0, false, 11, false, {});
            std::vector<float> u (up.getReadPointer (0), up.getReadPointer (0) + up.getNumSamples());
            expectWithinAbsoluteError (up.getNumSamples(), 48000, 64);
            expectWithinAbsoluteError (peakFreq (u, 300.0, 1200.0, 32768), 880.0, 3.0);
        }

        beginTest ("18 Time / Pitch Stretch module: LOAD -> background render -> PREVIEW plays it -> APPLY writes a WAV");
        {
            Rig r;
            const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("hem_stretch_test");
            dir.deleteRecursively(); dir.createDirectory();
            const auto clip = dir.getChildFile ("clip.wav");
            expect (writeWav (clip, 24000, [] (size_t i, float& a, float& b) { a = b = sine (i, 330.0, 0.4); }));
            r.set (18, "stretch", 150.0f);
            r.prepareModule (18);
            r.mod (18).loadFile (clip);
            const bool rendered = waitFor ([&] { return r.mod (18).curveDb (12, 0.0) > 1.4 && r.mod (18).getText (3).startsWith ("Ready"); }, 20000);
            expect (rendered, "render finished");
            r.set (18, "preview", 1.0f);
            auto [lp, rp] = runModule (r.mod (18), 9600, [] (size_t, float& a, float& b) { a = b = 0.0f; });
            expectGreaterThan (rms (lp, 0), 0.05);
            r.mod (18).performAction (1);
            expect (dir.getChildFile ("clip stretched.wav").existsAsFile(), r.mod (18).getText (3));
            r.mod (18).setOfflineRender (true);   // an export never hears the preview
            auto [lo, ro] = runModule (r.mod (18), 4800, [] (size_t i, float& a, float& b) { a = b = sine (i, 100.0, 0.2); });
            double md = 0; for (size_t i = 0; i < lo.size(); ++i) md = std::max (md, std::abs ((double) lo[i] - sine (i, 100.0, 0.2)));
            expectLessThan (md, 1.0e-6);
            r.mod (18).setOfflineRender (false);
            r.set (18, "preview", 0.0f);
            dir.deleteRecursively();
        }

        beginTest ("16 / 17 / 19 / 25 in the rack: zero allocations while tweaking and switching models");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            const int order[] = { 16, 17, 19, 25 };
            for (int s = 0; s < 4; ++s) setP (e, rackSlotParamId (s), (float) order[s]);
            for (int idx : order) e.getRack().getModule (idx)->uiListening.store (true);
            e.setLaneSample (0, [] {
                juce::AudioBuffer<float> b (2, 6000);
                for (int i = 0; i < 6000; ++i) { const float env = std::exp (-(float) i / 800.0f); b.setSample (0, i, std::sin ((float) i * 0.05f) * env); b.setSample (1, i, std::sin ((float) i * 0.07f) * env); }
                return SampleData::Ptr (new SampleData (std::move (b), kFs, {}));
            }());
            e.setLanePattern (0, 0x11111111u);
            setP (e, pid::play, 1.0f);
            juce::AudioBuffer<float> buf (2, kBlock);
            juce::MidiBuffer midi;
            e.processBlock (buf, midi);
            int allocations = 0;
            for (int i = 0; i < 400; ++i)
            {
                if (i == 30)  setP (e, moduleInfo (16)->paramId ("s2_enable"), 1.0f);
                if (i == 50)  setP (e, moduleInfo (16)->paramId ("s3_solo"), 1.0f);
                if (i == 70)  setP (e, moduleInfo (17)->paramId ("pitch"), 5.0f);
                if (i == 90)  setP (e, moduleInfo (17)->paramId ("correction"), 1.0f);
                if (i == 110) setP (e, moduleInfo (19)->paramId ("irSize"), 40.0f);
                if (i == 130) setP (e, moduleInfo (19)->paramId ("soloWet"), 1.0f);
                if (i == 150) setP (e, moduleInfo (25)->paramId ("cabModel"), 4.0f);
                if (i == 170) setP (e, moduleInfo (25)->paramId ("ampModel"), 3.0f);
                if (i == 190) setP (e, moduleInfo (25)->paramId ("micModel"), 2.0f);
                if (i == 210) setP (e, moduleInfo (25)->paramId ("cabModel"), 5.0f);   // custom IR path (none loaded: flat)
                hemtest::beginTracking();
                e.processBlock (buf, midi);
                allocations += hemtest::endTracking();
                float a[kBlock], b[kBlock], c[kBlock], d[kBlock];
                for (int idx : order) e.getRack().getModule (idx)->readFifo (a, b, c, d, kBlock);
            }
            expectEquals (allocations, 0, "audio thread allocated");
            bool finite = true;
            for (int i = 0; i < kBlock; ++i) finite = finite && std::isfinite (buf.getSample (0, i));
            expect (finite);
        }
    }
};
static StudioToolModuleTests studioToolModuleTests;

//==============================================================================
class ChainPresetTests final : public juce::UnitTest
{
public:
    ChainPresetTests() : juce::UnitTest ("Chain Presets (Suno repair)", "HEM") {}

    /** True if `value` is a legal plain value for the parameter. */
    static bool legal (const ParamSpec& p, float v)
    {
        switch (p.type)
        {
            case ParamSpec::Type::boolean: return v == 0.0f || v == 1.0f;
            case ParamSpec::Type::choice:  return v >= 0.0f && v <= (float) (p.choices.size() - 1) && v == std::round (v);
            case ParamSpec::Type::floating: break;
        }
        return v >= p.min - 1.0e-4f && v <= p.max + 1.0e-4f;
    }
    static const ParamSpec* find (const ModuleInfo& m, const juce::String& id)
    {
        for (const auto& p : m.params) if (id == p.id) return &p;
        return nullptr;
    }

    void runTest() override
    {
        const auto& list = chainPresets();

        beginTest ("Library: size, unique names, at most 8 slots, built plugins, no duplicates, every value legal");
        {
            expect (list.size() >= 80, "library has " + juce::String ((int) list.size()) + " chains");
            juce::StringArray names;
            for (const auto& c : list)
            {
                const juce::String where = c.category + " / " + c.name;
                expect (c.name.isNotEmpty() && c.info.isNotEmpty() && c.category.isNotEmpty(), where);
                expect (! names.contains (c.category + "|" + c.name), "duplicate name " + where);
                names.add (c.category + "|" + c.name);
                expect (! c.slots.empty() && (int) c.slots.size() <= kRackSlots, where + ": slot count " + juce::String ((int) c.slots.size()));
                juce::Array<int> used;
                for (const auto& s : c.slots)
                {
                    const auto* info = moduleInfo (s.module);
                    expect (info != nullptr && (bool) info->create, where + ": module " + juce::String (s.module) + " not built");
                    if (info == nullptr) continue;
                    expect (! used.contains (s.module), where + ": module used twice " + juce::String (s.module));
                    used.add (s.module);
                    juce::StringArray keys;
                    for (const auto& [id, v] : s.values)
                    {
                        expect (! keys.contains (id), where + ": key twice " + id);
                        keys.add (id);
                        expect (id != "bypass", where + ": stores bypass");
                        const auto* ps = find (*info, id);
                        expect (ps != nullptr, where + ": unknown param " + juce::String (info->key) + "_" + id);
                        if (ps != nullptr) expect (legal (*ps, v), where + ": " + id + " = " + juce::String (v) + " out of range");
                    }
                }
            }
            expect (chainPresetCategories().size() >= 12);
        }

        beginTest ("Every plugin factory preset (including the Suno ones) names real parameters with legal values");
        {
            int suno = 0;
            for (const auto& m : moduleRegistry())
                for (const auto& fp : m.factoryPresets)
                {
                    if (fp.name.startsWith ("Suno:")) ++suno;
                    for (const auto& [id, v] : fp.values)
                    {
                        const auto* ps = find (m, id);
                        expect (ps != nullptr, juce::String (m.name) + " / " + fp.name + ": unknown param " + id);
                        if (ps != nullptr) expect (legal (*ps, v), juce::String (m.name) + " / " + fp.name + ": " + id + " out of range");
                    }
                }
            expect (suno >= 25, "Suno plugin presets: " + juce::String (suno));
        }

        beginTest ("Applying a chain sets the slots, the listed values, defaults for the rest, bypass off");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            auto& apvts = e.getAPVTS();
            auto plain = [&] (const juce::String& id) { auto* p = dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (id)); return p->convertFrom0to1 (p->getValue()); };
            for (const auto& c : list)
            {
                // dirty every used plugin first so "defaults for the rest" is really checked
                for (const auto& s : c.slots)
                {
                    const auto* info = moduleInfo (s.module);
                    setP (e, info->paramId ("bypass"), 1.0f);
                    for (const auto& p : info->params)
                        if (p.type == ParamSpec::Type::floating && juce::String (p.id) != "bypass")
                            setP (e, info->paramId (p.id), p.min + 0.37f * (p.max - p.min));
                }
                applyChainPreset (apvts, c);
                for (int s = 0; s < kRackSlots; ++s)
                    expectEquals (e.getRack().getSlotModule (s), s < (int) c.slots.size() ? c.slots[(size_t) s].module : 0, c.name);
                for (const auto& s : c.slots)
                {
                    const auto* info = moduleInfo (s.module);
                    expectEquals (plain (info->paramId ("bypass")), 0.0f, c.name);
                    for (const auto& p : info->params)
                    {
                        if (juce::String (p.id) == "bypass") continue;
                        float want = p.def;
                        for (const auto& [id, v] : s.values) if (id == p.id) want = v;
                        const float tol = juce::jmax (0.02f, 0.002f * (p.max - p.min));
                        expectWithinAbsoluteError (plain (info->paramId (p.id)), want, tol, c.name + ": " + info->paramId (p.id));
                    }
                }
            }
            clearRack (apvts);
            for (int s = 0; s < kRackSlots; ++s) expectEquals (e.getRack().getSlotModule (s), 0);
        }

        beginTest ("Every chain processes music-like audio: finite, sane level, zero audio-thread allocations");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            const int total = (int) (2.5 * kFs);
            std::vector<float> inL ((size_t) total), inR ((size_t) total);
            juce::Random rnd (1234);
            float bl = 0.0f, br = 0.0f;
            for (int i = 0; i < total; ++i)
            {
                // bright noise (cymbal-like) + bass + mid tone, with a 4 Hz pulse so dynamics and transients have work to do
                const float pulse = 0.55f + 0.45f * (float) std::sin (2.0 * juce::MathConstants<double>::pi * 4.0 * i / kFs);
                bl = 0.7f * bl + 0.3f * (rnd.nextFloat() * 2.0f - 1.0f);
                br = 0.7f * br + 0.3f * (rnd.nextFloat() * 2.0f - 1.0f);
                const float nl = (rnd.nextFloat() * 2.0f - 1.0f) - bl, nr = (rnd.nextFloat() * 2.0f - 1.0f) - br;
                const float tones = sine ((size_t) i, 80.0, 0.25) + sine ((size_t) i, 1500.0, 0.08);
                inL[(size_t) i] = pulse * (0.08f * nl + tones);
                inR[(size_t) i] = pulse * (0.08f * nr + tones);
            }
            const double inRms = 0.5 * (rms (inL, (size_t) total / 2) + rms (inR, (size_t) total / 2));

            for (const auto& c : list)
            {
                applyChainPreset (e.getAPVTS(), c);
                for (const auto& s : c.slots) e.getRack().getModule (s.module)->resetBase();
                std::vector<float> L = inL, R = inR;
                int allocations = 0;
                for (int off = 0; off < total; off += kBlock)
                {
                    const int n = std::min (kBlock, total - off);
                    if (off > 4 * kBlock) hemtest::beginTracking();
                    e.getRack().process (L.data() + off, R.data() + off, n);
                    if (off > 4 * kBlock) allocations += hemtest::endTracking();
                }
                bool finite = true;
                for (int i = 0; i < total; ++i) finite = finite && std::isfinite (L[(size_t) i]) && std::isfinite (R[(size_t) i]);
                expect (finite, c.name + ": non-finite output");
                expectEquals (allocations, 0, c.name + ": audio thread allocated");
                const double outRms = 0.5 * (rms (L, (size_t) total / 2) + rms (R, (size_t) total / 2));
                const double change = db (outRms / inRms);
                expect (change > -15.0 && change < 6.0, c.name + ": level change " + juce::String (change, 1) + " dB");
                logMessage ("  chain level  " + juce::String (change, 1).paddedLeft (' ', 6) + " dB   " + c.category + " / " + c.name);
            }
        }
    }
};
static ChainPresetTests chainPresetTests;

static PresetTests presetTests;
static ModuleSpecTests moduleSpecTests;
static ModuleDspTests moduleDspTests;
static RackTests rackTests;
static ReferenceMatchFlowTests referenceMatchFlowTests;

//==============================================================================
/** Not part of the HEM suite: `HEMTests DUMP` writes control rectangles as JSON
    (path in HEM_DUMP_PATH) so faceplate overlays can be rendered for visual review. */
class SpecDump final : public juce::UnitTest
{
public:
    SpecDump() : juce::UnitTest ("Spec Dump", "DUMP") {}
    void runTest() override
    {
        beginTest ("dump");
        juce::Array<juce::var> mods;
        for (const auto& m : moduleRegistry())
        {
            if (! m.create) continue;
            juce::Array<juce::var> ctrls;
            for (const auto& c : m.controls)
            {
                auto* o = new juce::DynamicObject();
                o->setProperty ("kind", (int) c.kind);
                o->setProperty ("param", juce::String (c.param));
                o->setProperty ("area", juce::Array<juce::var> { c.area.getX(), c.area.getY(), c.area.getWidth(), c.area.getHeight() });
                o->setProperty ("box", juce::Array<juce::var> { c.valueBox.getX(), c.valueBox.getY(), c.valueBox.getWidth(), c.valueBox.getHeight() });
                ctrls.add (juce::var (o));
            }
            auto* mo = new juce::DynamicObject();
            mo->setProperty ("plate", juce::String (m.plate));
            mo->setProperty ("controls", ctrls);
            mods.add (juce::var (mo));
        }
        const auto path = juce::SystemStats::getEnvironmentVariable ("HEM_DUMP_PATH", "spec_dump.json");
        expect (juce::File (path).replaceWithText (juce::JSON::toString (juce::var (mods))));
    }
};
static SpecDump specDump;

/** Writes the chain preset library as JSON (category DUMP, used to generate the manual's preset tables). */
class ChainDump final : public juce::UnitTest
{
public:
    ChainDump() : juce::UnitTest ("Chain Dump", "DUMP") {}
    void runTest() override
    {
        beginTest ("dump chains");
        juce::Array<juce::var> out;
        for (const auto& c : chainPresets())
        {
            juce::Array<juce::var> mods;
            for (const auto& s : c.slots) mods.add (juce::String (moduleInfo (s.module)->name));
            auto* o = new juce::DynamicObject();
            o->setProperty ("category", c.category);
            o->setProperty ("name", c.name);
            o->setProperty ("info", c.info);
            o->setProperty ("plugins", mods);
            out.add (juce::var (o));
        }
        juce::Array<juce::var> plug;
        for (const auto& m : moduleRegistry())
            for (const auto& fp : m.factoryPresets)
                if (fp.name.startsWith ("Suno:"))
                {
                    auto* o = new juce::DynamicObject();
                    o->setProperty ("plugin", juce::String (m.name));
                    o->setProperty ("name", fp.name);
                    plug.add (juce::var (o));
                }
        auto* root = new juce::DynamicObject();
        root->setProperty ("chains", out);
        root->setProperty ("pluginPresets", plug);
        const auto path = juce::SystemStats::getEnvironmentVariable ("HEM_DUMP_PATH", "chain_dump.json");
        expect (juce::File (path).replaceWithText (juce::JSON::toString (juce::var (root))));
    }
};
static ChainDump chainDump;

//==============================================================================
// Plugin faults found by the 2,375-control audit (docs/audit).
class AuditModuleTests final : public juce::UnitTest
{
public:
    AuditModuleTests() : juce::UnitTest ("Audit fixes: plugins", "HEM") {}

    void runTest() override
    {
        beginTest ("10 Hum: a bass line is not hum, hum under music is");
        {
            auto confidence = [this] (bool hum)
            {
                Rig r;
                r.prepareModule (10);
                const float notes[] = { 55.0f, 61.7f, 49.0f, 65.4f };
                double ph = 0.0;
                float worst = 0.0f, last = 0.0f;
                for (int part = 0; part < 12; ++part)
                {
                    runModule (r.mod (10), 24000, [&] (size_t i, float& l, float& rr)
                    {
                        ph += 2.0 * juce::MathConstants<double>::pi * notes[part % 4] / kFs;
                        const float env = std::exp (-(float) i / 9000.0f);
                        l = rr = 0.4f * env * (float) (std::sin (ph) + 0.4 * std::sin (2.0 * ph));
                        if (hum)
                        {
                            const double t = (double) (part * 24000 + (int) i) / kFs, w = 2.0 * juce::MathConstants<double>::pi * 60.0 * t;
                            l = rr = l + 0.08f * (float) (std::sin (w) + 0.6 * std::sin (2.0 * w) + 0.5 * std::sin (3.0 * w));
                        }
                    });
                    last = r.mod (10).telemetry.state[0].load();
                    worst = juce::jmax (worst, last);
                }
                logMessage (juce::String (hum ? "with hum " : "bass only ") + juce::String (hum ? last : worst, 2));
                return hum ? last : worst;
            };
            expectLessThan (confidence (false), 0.5f);
            expectGreaterThan (confidence (true), 0.8f);
        }

        beginTest ("07 Plosive: pops are caught at every RELEASE, and RELEASE sets how slowly the lows come back");
        {
            auto run = [] (float releaseMs)
            {
                Rig r;
                r.set (7, "release", releaseMs); r.set (7, "reduction", 18.0f); r.set (7, "sensitivity", 60.0f);
                r.prepareModule (7);
                // a bright word, a 60 ms gap, a pop, then quiet lows under a bright word
                auto pop = [] (size_t i) { return i >= 48000 && i < 50400 ? 0.5f * (float) std::sin (2.0 * juce::MathConstants<double>::pi * 70.0 * (double) (i - 48000) / kFs) : 0.0f; };
                auto [l, rr] = runModule (r.mod (7), 72000, [&] (size_t i, float& a, float& b)
                {
                    const double w = 2.0 * juce::MathConstants<double>::pi * (double) i / kFs;
                    const float word = i < 45000 ? 0.5f : (i < 51000 ? 0.0f : 0.2f);
                    a = b = word * (float) std::sin (w * 3000.0) + 0.04f * (float) std::sin (w * 100.0) + pop (i);
                });
                double in = 0, out = 0, re = 0, im = 0;
                for (size_t i = 48960; i < 50400; ++i) { in += pop (i) * pop (i); out += l[i] * l[i]; }
                for (size_t i = 52800; i < 57600; ++i)       // 50 to 150 ms after the pop: the 100 Hz part
                { const double w = 2.0 * juce::MathConstants<double>::pi * 100.0 * (double) i / kFs; re += l[i] * std::cos (w); im += l[i] * std::sin (w); }
                return std::pair<double, double> { 10.0 * std::log10 (out / in), db (2.0 * std::sqrt (re * re + im * im) / 4800.0 / 0.04) };
            };
            const auto fast = run (10.0f), slow = run (500.0f);
            logMessage ("pop " + juce::String (fast.first, 1) + " / " + juce::String (slow.first, 1) + " dB, lows just after "
                        + juce::String (fast.second, 1) + " / " + juce::String (slow.second, 1) + " dB (RELEASE 10 / 500 ms)");
            expectLessThan (fast.first, -6.0);
            expectLessThan (slow.first, -6.0);
            expectGreaterThan (fast.second, slow.second + 3.0);
        }

        beginTest ("20 Reverb: PLATE is not the dark one any more");
        {
            auto bright = [] (float algorithm)
            {
                Rig r;
                r.set (20, "algorithm", algorithm); r.set (20, "soloWet", 1.0f);
                r.prepareModule (20);
                juce::Random rng (4);
                auto [l, rr] = runModule (r.mod (20), 192000, [&] (size_t, float& a, float& b) { a = b = 0.1f * (rng.nextFloat() - 0.5f); });
                double hi = 0, lo = 0; float z = 0.0f, h1 = 0.0f, h2 = 0.0f;   // above 7 kHz against below 2 kHz
                for (size_t i = 48000; i < l.size(); ++i)
                {
                    const float x = l[i];
                    z += 0.23f * (x - z); h1 += 0.60f * (x - h1); h2 += 0.60f * ((x - h1) - h2);
                    lo += z * z; hi += (x - h1 - h2) * (x - h1 - h2);
                }
                return 10.0 * std::log10 (hi / lo);
            };
            const double hall = bright (0.0f), room = bright (1.0f), plate = bright (2.0f);
            logMessage ("highs: hall " + juce::String (hall, 1) + ", room " + juce::String (room, 1) + ", plate " + juce::String (plate, 1) + " dB");
            expectGreaterThan (plate, juce::jmax (hall, room) - 0.5);   // it was 7 dB darker
        }
    }
};
static AuditModuleTests auditModuleTests;
