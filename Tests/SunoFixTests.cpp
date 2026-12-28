// SUNO FIX tests: FFT, perfect reconstruction, constant latency, zero audio-thread allocation,
// each repair stage on synthetic material, BLEED's mix guard, engagement, analysis suggestions.

#include "Engine/HybridEngine.h"
#include "Engine/SunoFix/SunoFixAnalysis.h"
#include "TestSignals.h"
#include <juce_core/juce_core.h>
#include <cmath>
#include <numbers>

namespace hemtest { void beginTracking(); int endTracking(); }

namespace
{
using namespace hem;
using namespace hem::sunofix;

constexpr double kRate = 48000.0;
constexpr int kBlock = 512;

/** Engine-only harness: 13 stereo lanes, parameters in a minimal processor. */
struct Rig
{
    struct Proc final : juce::AudioProcessor
    {
        Proc() : juce::AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo(), true)),
                 apvts (*this, nullptr, "T", layout()) {}
        static juce::AudioProcessorValueTreeState::ParameterLayout layout()
        {
            juce::AudioProcessorValueTreeState::ParameterLayout l;
            addParameters (l, 1);
            return l;
        }
        const juce::String getName() const override { return "t"; }
        void prepareToPlay (double, int) override {}
        void releaseResources() override {}
        void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
        double getTailLengthSeconds() const override { return 0; }
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}
        juce::AudioProcessorValueTreeState apvts;
    };

    Proc proc;
    SunoFixEngine engine;
    juce::AudioBuffer<float> bus { 2 * kNumLanes, kBlock };
    std::array<float*, 2 * kNumLanes> ptrs {};

    Rig() { engine.bind (proc.apvts); }

    void set (const juce::String& pid, float plain)
    {
        auto* p = proc.apvts.getParameter (pid);
        p->setValueNotifyingHost (p->convertTo0to1 (plain));
    }
    void prepare() { engine.prepare (kRate, kBlock); }

    /** Runs `len` samples. in(lane, ch, n) supplies input, out receives lane outputs. */
    template <class In, class Out>
    void run (int len, In&& in, Out&& out, bool track = false, int* allocs = nullptr)
    {
        for (int pos = 0; pos < len; pos += kBlock)
        {
            const int n = juce::jmin (kBlock, len - pos);
            for (int ch = 0; ch < 2 * kNumLanes; ++ch)
            {
                ptrs[(size_t) ch] = bus.getWritePointer (ch);
                for (int i = 0; i < n; ++i)
                    bus.setSample (ch, i, in (ch / 2, ch % 2, pos + i));
            }
            if (track) hemtest::beginTracking();
            engine.process (ptrs.data(), n);
            if (track && allocs != nullptr) *allocs += hemtest::endTracking();
            for (int ch = 0; ch < 2 * kNumLanes; ++ch)
                for (int i = 0; i < n; ++i)
                    out (ch / 2, ch % 2, pos + i, bus.getSample (ch, i));
        }
    }
};

float sine (double f, int n, float a = 0.5f) { return a * (float) std::sin (2.0 * std::numbers::pi * f * n / kRate); }

double bandEnergy (const std::vector<float>& x, double f, int start)
{
    // single-bin Goertzel-style correlation (Hann-weighted) at frequency f over x[start..]
    double re = 0, im = 0;
    const int len = (int) x.size() - start;
    for (int i = 0; i < len; ++i)
    {
        const double w = 0.5 - 0.5 * std::cos (2.0 * std::numbers::pi * i / len);
        const double ph = 2.0 * std::numbers::pi * f * (start + i) / kRate;
        re += w * x[(size_t) (start + i)] * std::cos (ph);
        im += w * x[(size_t) (start + i)] * std::sin (ph);
    }
    return re * re + im * im;
}

class SunoFixTests final : public juce::UnitTest
{
public:
    SunoFixTests() : juce::UnitTest ("Suno Fix", "HEM") {}

    void runTest() override
    {
        beginTest ("FFT matches a direct DFT and inverts exactly");
        {
            Fft fft; fft.prepare (6);
            std::vector<Fft::Cpx> x (64), y;
            juce::Random rng (7);
            for (auto& v : x) v = Fft::Cpx (rng.nextFloat() - 0.5f, rng.nextFloat() - 0.5f);
            y = x;
            fft.forward (y.data());
            double err = 0.0;
            for (int k = 0; k < 64; ++k)
            {
                std::complex<double> s;
                for (int n = 0; n < 64; ++n)
                    s += std::complex<double> (x[(size_t) n]) * std::polar (1.0, -2.0 * std::numbers::pi * k * n / 64.0);
                err = juce::jmax (err, std::abs (s - std::complex<double> (y[(size_t) k])));
            }
            expectLessThan (err, 1.0e-4);
            fft.inverse (y.data());
            double back = 0.0;
            for (int n = 0; n < 64; ++n) back = juce::jmax (back, (double) std::abs (y[(size_t) n] - x[(size_t) n]));
            expectLessThan (back, 1.0e-5);
        }

        beginTest ("Median of five");
        {
            expectEquals (median5Exact (5, 1, 4, 2, 3), 3.0f);
            expectEquals (median5Exact (1, 1, 9, 9, 2), 2.0f);
        }

        beginTest ("All knobs at 0: stage skipped, lanes untouched, no latency");
        {
            Rig rig; rig.prepare();
            expect (! rig.engine.engagedByParameters());
            expectEquals (rig.engine.getActiveLatency(), 0);
            double maxErr = 0.0;
            rig.run (8000, [] (int lane, int ch, int n) { return sine (220.0 + 50 * lane + ch, n); },
                     [&] (int lane, int ch, int n, float y) { maxErr = juce::jmax (maxErr, (double) std::abs (y - sine (220.0 + 50 * lane + ch, n))); });
            expectEquals (maxErr, 0.0);
        }

        beginTest ("Constant latency: processed, bypassed and untouched lanes stay sample-aligned");
        {
            Rig rig;
            rig.set (id::amount (0, mud), 50.0f);       // lane 1: spectral path
            rig.set (id::amount (1, clip), 50.0f);      // lane 2: time-domain only (an impulse is not a clip)
            rig.set (id::laneBypass (2), 1.0f);         // lane 3: bypassed
            rig.prepare();                              // lane 4..13: no knobs
            const int L = rig.engine.getLatencySamples();
            expectEquals (L, TdRepair::kDelay + 2048);
            expectEquals (rig.engine.getActiveLatency(), L);
            std::array<int, kNumLanes> peakAt {}; std::array<float, kNumLanes> peak {};
            const int imp = 3000;
            rig.run (imp + L + 4000, [imp] (int, int, int n) { return n == imp ? 0.5f : 0.0f; },
                     [&] (int lane, int ch, int n, float y) { if (ch == 0 && std::abs (y) > peak[(size_t) lane]) { peak[(size_t) lane] = std::abs (y); peakAt[(size_t) lane] = n; } });
            for (int lane = 0; lane < kNumLanes; ++lane)
                expectEquals (peakAt[(size_t) lane], imp + L, "lane " + juce::String (lane + 1));
        }

        beginTest ("Spectral path reconstructs the input when nothing needs fixing");
        {
            Rig rig;
            rig.set (id::amount (0, mud), 100.0f);   // MUD acts only around 150-500 Hz and below 35 Hz
            rig.prepare();
            const int L = rig.engine.getLatencySamples();
            std::vector<float> out (48000);
            auto src = [] (int n) { return sine (1000.0, n, 0.3f) + sine (3100.0, n, 0.2f); };
            rig.run (48000, [&] (int lane, int, int n) { return lane == 0 ? src (n) : 0.0f; },
                     [&] (int lane, int ch, int n, float y) { if (lane == 0 && ch == 0) out[(size_t) n] = y; });
            double err = 0.0, ref = 0.0;
            for (int n = 20000; n < 48000; ++n)
            {
                const double d = out[(size_t) n] - src (n - L);
                err += d * d; ref += (double) src (n - L) * src (n - L);
            }
            const double snr = 10.0 * std::log10 (ref / juce::jmax (1.0e-30, err));
            logMessage ("reconstruction SNR " + juce::String (snr, 1) + " dB");
            expectGreaterThan (snr, 60.0);
        }

        beginTest ("Zero allocations on the audio thread (all stages, all lanes, switches flipping)");
        {
            Rig rig;
            for (int lane = 0; lane < kNumLanes; ++lane)
                for (int s = 0; s < kNumStages; ++s)
                    rig.set (id::amount (lane, s), 60.0f);
            rig.prepare();
            juce::Random rng (3);
            int allocs = 0;
            for (int round = 0; round < 6; ++round)
            {
                rig.set (id::listen, (float) (round & 1));
                rig.set (id::compare, (float) ((round >> 1) & 1));
                rig.set (id::capture, round == 2 ? 1.0f : 0.0f);
                rig.set (id::laneBypass (round), 1.0f);
                rig.set (id::amount (5, shimmer), round == 3 ? 0.0f : 60.0f);
                if (round == 4) rig.engine.requestProfileClear (2);
                rig.run (12000, [&] (int lane, int ch, int n) { return sine (100.0 + 37 * lane, n, 0.3f) + (rng.nextFloat() - 0.5f) * 0.05f + (n % 4000 == 0 && ch == 0 ? 0.6f : 0.0f); },
                         [] (int, int, int, float) {}, true, &allocs);
            }
            // switch everything off (fade out, stage skipped) and on again (cold start)
            for (int lane = 0; lane < kNumLanes; ++lane)
                for (int s = 0; s < kNumStages; ++s)
                    rig.set (id::amount (lane, s), 0.0f);
            rig.run (4000, [] (int, int, int n) { return sine (300.0, n); }, [] (int, int, int, float) {}, true, &allocs);
            rig.set (id::amount (4, reverb), 40.0f);
            rig.run (8000, [] (int, int, int n) { return sine (300.0, n); }, [] (int, int, int, float) {}, true, &allocs);
            expectEquals (allocs, 0);
        }

        beginTest ("CPU load: 13 lanes, every stage on (logged, not asserted)");
        {
            Rig rig;
            for (int lane = 0; lane < kNumLanes; ++lane)
                for (int s = 0; s < kNumStages; ++s)
                    rig.set (id::amount (lane, s), 50.0f);
            rig.prepare();
            juce::Random rng (1);
            juce::AudioBuffer<float> src (2 * kNumLanes, 48000);
            for (int ch = 0; ch < src.getNumChannels(); ++ch)
                for (int n = 0; n < 48000; ++n)
                    src.setSample (ch, n, sine (60.0 + 40 * (ch / 2), n, 0.2f) + (rng.nextFloat() - 0.5f) * 0.01f);
            double ms = 0.0;
            for (int pos = 0; pos < 48000 * 10; pos += kBlock)
            {
                for (int ch = 0; ch < 2 * kNumLanes; ++ch)
                {
                    juce::FloatVectorOperations::copy (rig.bus.getWritePointer (ch), src.getReadPointer (ch, pos % 47616), kBlock);
                    rig.ptrs[(size_t) ch] = rig.bus.getWritePointer (ch);
                }
                const auto t0 = juce::Time::getMillisecondCounterHiRes();
                rig.engine.process (rig.ptrs.data(), kBlock);
                ms += juce::Time::getMillisecondCounterHiRes() - t0;
            }
            logMessage ("10 s of audio, 13 lanes x every stage: " + juce::String (ms, 0) + " ms = "
                        + juce::String (100.0 * ms / 10000.0, 1) + " % of one core (this machine)");
            expect (true);
        }

        beginTest ("CLIP rebuilds flat-topped peaks");
        {
            Rig rig;
            rig.set (id::amount (0, clip), 50.0f);
            rig.prepare();
            const int L = rig.engine.getLatencySamples();
            float maxOut = 0.0f;
            rig.run (24000, [] (int, int, int n) { return juce::jlimit (-1.0f, 1.0f, sine (100.0, n, 1.6f)); },
                     [&] (int lane, int, int n, float y) { if (lane == 0 && n > L + 2000) maxOut = juce::jmax (maxOut, std::abs (y)); });
            logMessage ("rebuilt peak " + juce::String (maxOut, 3));
            expectGreaterThan (maxOut, 1.2f);
            expectGreaterThan (rig.engine.telemetry[0].clips.load(), 10);
        }

        beginTest ("CLICKS removes single-sample spikes and leaves a clean sine alone");
        {
            Rig rig;
            rig.set (id::amount (0, clicks), 60.0f);
            rig.set (id::amount (1, clicks), 60.0f);
            rig.prepare();
            const int L = rig.engine.getLatencySamples();
            double errClicky = 0.0, errClean = 0.0;
            auto clean = [] (int n) { return sine (440.0, n, 0.3f); };
            rig.run (48000, [&] (int lane, int, int n) { return clean (n) + (lane == 0 && n % 4801 == 2400 ? 0.5f : 0.0f); },
                     [&] (int lane, int, int n, float y)
                     {
                         if (n < L + 1000) return;
                         const double d = std::abs (y - clean (n - L));
                         if (lane == 0) errClicky = juce::jmax (errClicky, d);
                         if (lane == 1) errClean = juce::jmax (errClean, d);
                     });
            logMessage ("max error clicky " + juce::String (errClicky, 4) + " clean " + juce::String (errClean, 6));
            expectLessThan (errClicky, 0.05);
            expectLessThan (errClean, 1.0e-6);
            expectGreaterOrEqual (rig.engine.telemetry[0].clicks.load(), 8);
            expectEquals (rig.engine.telemetry[1].clicks.load(), 0);
        }

        beginTest ("CLICKS leaves drum hits, voices, consonants, plucks, 808s and low saw basses alone");
        {
            // 2.0.8 repaired hundreds of these per minute (attacks and glottal pulses were taken for clicks)
            namespace sg = hemtest::sig;
            const double secs = 20.0;
            struct M { const char* name; sg::Buf b; } mats[] = { { "drums", sg::drums (secs) }, { "voice", sg::vocal (secs) },
                                                                  { "plucks", sg::plucks (secs) }, { "808", sg::bass808 (secs) },
                                                                  { "saw bass", sg::sawBass (secs) } };
            for (auto& m : mats)
            {
                sg::addNoise (m.b, 0.0003f, 3);
                for (float amt : { 0.5f, 0.7f })
                {
                    TdRepair td; td.prepare (kRate);
                    long long fixes = 0;
                    double changed = 0.0;
                    std::vector<float> out (m.b.size());
                    for (size_t i = 0; i < m.b.size(); ++i)
                    {
                        float l = m.b[i], r = m.b[i];
                        td.process (l, r, amt, 0.0f);
                        out[i] = l;
                        fixes += td.clicksFixed; td.clicksFixed = 0;
                        if (i >= (size_t) TdRepair::kDelay)
                            changed = juce::jmax (changed, (double) std::abs (l - m.b[i - (size_t) TdRepair::kDelay]));
                    }
                    const double perMin = (double) fixes / (secs / 60.0);
                    logMessage (juce::String (m.name) + " at " + juce::String (juce::roundToInt (amt * 100)) + " %: "
                                + juce::String (perMin, 1) + " repairs/min, largest change " + juce::String (changed, 4));
                    expectLessOrEqual (perMin, 3.0, m.name);
                    if (juce::String (m.name) != "808")   // 808 note changes may get a sub -50 dB corner smoothed
                        expectLessThan (changed, 1.0e-6, m.name);
                }
            }
        }

        beginTest ("CLICKS still finds real clicks on smooth material");
        {
            namespace sg = hemtest::sig;
            auto b = sg::bass808 (20.0);
            sg::addNoise (b, 0.0003f, 3);
            std::vector<int> at;
            for (int k = 0; k < 30; ++k)
            {
                const int p = (int) ((k + 0.37) * (double) b.size() / 30.0);
                at.push_back (p);
                if (k % 2 == 0) b[(size_t) p] += 0.3f;                              // single-sample spike
                else { b[(size_t) p] += 0.2f; b[(size_t) p + 1] -= 0.25f; }         // bipolar 2-sample glitch
            }
            TdRepair td; td.prepare (kRate);
            std::vector<float> out (b.size() + (size_t) TdRepair::kDelay);
            for (size_t i = 0; i < out.size(); ++i)
            {
                float l = i < b.size() ? b[i] : 0.0f, r = l;
                td.process (l, r, 0.5f, 0.0f);
                out[i] = l;
            }
            int found = 0;
            for (int p : at)
                if (std::abs (out[(size_t) (p + TdRepair::kDelay)] - b[(size_t) p]) > 0.1f) ++found;
            logMessage ("found " + juce::String (found) + " / 30 injected clicks");
            expectGreaterOrEqual (found, 18);   // 21 on the reference build; the misses sit on 808 note onsets
        }

        beginTest ("BLEED removes another lane's leak and keeps the lane's own part");
        {
            Rig rig;
            rig.set (id::amount (1, bleed), 80.0f);
            rig.prepare();
            std::vector<float> out (96000);
            rig.run (96000, [] (int lane, int, int n)
                     {
                         if (lane == 0) return sine (440.0, n, 0.5f);                                // "drums"
                         if (lane == 1) return sine (2000.0, n, 0.3f) + sine (440.0, n, 0.5f * 0.02f); // "vocal" + leak at -34 dB
                         return 0.0f;
                     },
                     [&] (int lane, int ch, int n, float y) { if (lane == 1 && ch == 0) out[(size_t) n] = y; });
            const double leak = 10.0 * std::log10 (bandEnergy (out, 440.0, 48000) / juce::jmax (1.0e-30, std::pow (0.5 * 0.02, 2) * 48000.0 * 48000.0 / 16.0));
            const double keep = 10.0 * std::log10 (bandEnergy (out, 2000.0, 48000) / (std::pow (0.3, 2) * 48000.0 * 48000.0 / 16.0));
            logMessage ("leak change " + juce::String (leak, 1) + " dB, own part change " + juce::String (keep, 2) + " dB");
            expectLessThan (leak, -10.0);
            expectGreaterThan (keep, -1.0);
        }

        beginTest ("BLEED ignores a full mix that contains the lane");
        {
            Rig rig;
            rig.set (id::amount (1, bleed), 100.0f);
            rig.prepare();
            std::vector<float> out (96000);
            rig.run (96000, [] (int lane, int, int n)
                     {
                         const float vocal = sine (2000.0, n, 0.1f), drums = sine (440.0, n, 0.5f);
                         if (lane == 0) return vocal + drums;   // full mix
                         if (lane == 1) return vocal;           // vocal stem, quieter than the mix everywhere
                         return 0.0f;
                     },
                     [&] (int lane, int ch, int n, float y) { if (lane == 1 && ch == 0) out[(size_t) n] = y; });
            const double keep = 10.0 * std::log10 (bandEnergy (out, 2000.0, 48000) / (std::pow (0.1, 2) * 48000.0 * 48000.0 / 16.0));
            logMessage ("vocal change next to a full mix " + juce::String (keep, 2) + " dB");
            expectGreaterThan (keep, -1.0);
        }

        beginTest ("BLEED works in the gaps, where only the leak is left");
        {
            Rig rig;
            rig.set (id::amount (1, bleed), 100.0f);
            rig.prepare();
            const int L = rig.engine.getLatencySamples();
            double in = 0.0, out = 0.0;
            auto drums = [] (int n) { return 0.6f * std::exp (-(float) (n % 12000) / 2500.0f) * (sine (180.0, n, 1.0f) + sine (1370.0, n, 0.5f)); };
            auto lane1 = [&] (int n) { return drums (n) * 0.0316f + ((n / 48000) % 2 == 0 ? sine (620.0, n, 0.3f) : 0.0f); };   // leak at -30 dB, sings every other second
            rig.run (288000, [&] (int lane, int, int n) { return lane == 0 ? drums (n) : lane == 1 ? lane1 (n) : 0.0f; },
                     [&] (int lane, int ch, int n, float y)
                     {
                         const int src = n - L;
                         if (lane == 1 && ch == 0 && src > 144000 + 9600 && src % 96000 > 48000 + 9600 && src % 96000 < 96000 - 4800)
                         { out += y * y; in += std::pow (lane1 (src), 2.0f); }
                     });
            const double change = 10.0 * std::log10 (out / in);
            logMessage ("leak alone in the gaps " + juce::String (change, 1) + " dB");
            expectLessThan (change, -6.0);
        }

        beginTest ("CLIP also mends a clipped file that was turned down afterwards");
        {
            Rig rig;
            rig.set (id::amount (0, clip), 50.0f);
            rig.prepare();
            const int L = rig.engine.getLatencySamples();
            // chord that runs into the ceiling on its loudest peaks, then turned down 6 dB
            auto whole = [] (int n) { return sine (196.0, n, 0.55f) + sine (247.3, n, 0.45f) + sine (293.1, n, 0.4f); };
            auto file  = [&] (int n) { return 0.5f * juce::jlimit (-1.0f, 1.0f, whole (n)); };
            double before = 0.0, after = 0.0;
            rig.run (192000, [&] (int, int, int n) { return file (n); },
                     [&] (int lane, int ch, int n, float y)
                     {
                         const int src = n - L;
                         if (lane != 0 || ch != 0 || src < 96000) return;
                         before += std::pow (file (src) - 0.5f * whole (src), 2.0f);
                         after  += std::pow (y - 0.5f * whole (src), 2.0f);
                     });
            const double gain = 10.0 * std::log10 (before / after);
            logMessage ("distance from the unclipped sound: " + juce::String (gain, 1) + " dB smaller");
            expectGreaterThan (gain, 3.0);
        }

        beginTest ("FIZZ lowers steady hiss and keeps the tone");
        {
            Rig rig;
            rig.set (id::amount (0, fizz), 100.0f);   // lane 1: tone + hiss
            rig.set (id::amount (1, fizz), 100.0f);   // lane 2: hiss only
            rig.prepare();
            const int L = rig.engine.getLatencySamples();
            juce::Random rng (11);
            std::vector<float> noise (96000);
            for (auto& v : noise) v = (rng.nextFloat() - 0.5f) * 0.02f;
            std::vector<float> tone (96000), hiss (96000);
            rig.run (96000, [&] (int lane, int, int n) { return lane == 0 ? sine (1000.0, n, 0.3f) + noise[(size_t) n] : (lane == 1 ? noise[(size_t) n] : 0.0f); },
                     [&] (int lane, int ch, int n, float y) { if (ch == 0 && lane == 0) tone[(size_t) n] = y; if (ch == 0 && lane == 1) hiss[(size_t) n] = y; });
            double out = 0.0, in = 0.0;
            for (int n = 60000; n < 96000; ++n)
            {
                out += (double) hiss[(size_t) n] * hiss[(size_t) n];
                in += (double) noise[(size_t) (n - L)] * noise[(size_t) (n - L)];
            }
            const double change = 10.0 * std::log10 (out / in);
            const double toneKeep = 10.0 * std::log10 (bandEnergy (tone, 1000.0, 60000) / (std::pow (0.3, 2) * 36000.0 * 36000.0 / 16.0));
            logMessage ("cut telemetry lane2 " + juce::String (rig.engine.telemetry[1].cutDb.load(), 2) + " active " + juce::String ((int) rig.engine.telemetry[1].active.load()));
            logMessage ("hiss change " + juce::String (change, 1) + " dB, tone change " + juce::String (toneKeep, 2) + " dB");
            expectLessThan (change, -6.0);
            expectGreaterThan (toneKeep, -1.0);
        }

        beginTest ("SHIMMER calms flickering highs, leaves a steady high tone");
        {
            Rig rig;
            rig.set (id::amount (0, shimmer), 100.0f);
            rig.set (id::amount (1, shimmer), 100.0f);
            rig.prepare();
            const int L = rig.engine.getLatencySamples();
            juce::Random rng (5);
            // lane 1: 9 kHz tone whose level flickers frame to frame (codec-style); lane 2: steady 9 kHz tone
            std::vector<float> flick (96000);
            float g = 1.0f;
            for (int n = 0; n < 96000; ++n)
            {
                if (n % 512 == 0) g = rng.nextFloat() < 0.25f ? 1.0f : 0.15f;
                flick[(size_t) n] = sine (9000.0, n, 0.2f) * g;
            }
            std::vector<float> o1 (96000), o2 (96000);
            rig.run (96000, [&] (int lane, int, int n) { return lane == 0 ? flick[(size_t) n] : (lane == 1 ? sine (9000.0, n, 0.2f) : 0.0f); },
                     [&] (int lane, int ch, int n, float y) { if (ch == 0 && lane == 0) o1[(size_t) n] = y; if (ch == 0 && lane == 1) o2[(size_t) n] = y; });
            auto rms = [] (const std::vector<float>& v, int a, int b) { double s = 0; for (int i = a; i < b; ++i) s += (double) v[(size_t) i] * v[(size_t) i]; return std::sqrt (s / (b - a)); };
            const double inFlick = rms (flick, 48000 - L, 96000 - L), outFlick = rms (o1, 48000, 96000);
            const double steady = 20.0 * std::log10 (rms (o2, 48000, 96000) / (0.2 / std::sqrt (2.0)));
            logMessage ("flicker change " + juce::String (20.0 * std::log10 (outFlick / inFlick), 1) + " dB, steady tone change " + juce::String (steady, 2) + " dB");
            expectLessThan (outFlick, inFlick * 0.8);
            expectGreaterThan (steady, -0.5);
        }

        beginTest ("REVERB shortens a decaying tail");
        {
            Rig rig;
            rig.set (id::amount (0, reverb), 100.0f);
            rig.prepare();
            const int L = rig.engine.getLatencySamples();
            juce::Random rng (9);
            std::vector<float> in (96000), out (96000);
            for (int n = 0; n < 96000; ++n)   // noise burst 50 ms, then an exponential 0.8 s (RT60) tail
            {
                const int t = n % 48000;
                const double env = t < 2400 ? 1.0 : std::exp (-6.908 * (t - 2400) / (0.8 * kRate));
                in[(size_t) n] = (float) ((rng.nextFloat() - 0.5f) * 0.5 * env);
            }
            rig.run (96000, [&] (int lane, int, int n) { return lane == 0 ? in[(size_t) n] : 0.0f; },
                     [&] (int lane, int ch, int n, float y) { if (lane == 0 && ch == 0) out[(size_t) n] = y; });
            auto e = [] (const std::vector<float>& v, int a, int b) { double s = 0; for (int i = a; i < b; ++i) s += (double) v[(size_t) i] * v[(size_t) i]; return s; };
            const double tailIn = e (in, 48000 + 7200, 48000 + 30000), tailOut = e (out, 48000 + 7200 + L, 48000 + 30000 + L);
            const double burstIn = e (in, 48000, 48000 + 2400), burstOut = e (out, 48000 + L, 48000 + 2400 + L);
            logMessage ("tail change " + juce::String (10.0 * std::log10 (tailOut / tailIn), 1) + " dB, burst change "
                        + juce::String (10.0 * std::log10 (burstOut / burstIn), 1) + " dB");
            expectLessThan (10.0 * std::log10 (tailOut / tailIn), -4.0);
            expectGreaterThan (10.0 * std::log10 (burstOut / burstIn), -3.0);
        }

        beginTest ("Bypass / BYPASS ALL / KEY LISTEN");
        {
            Rig rig;
            rig.set (id::amount (0, clip), 80.0f);
            rig.set (id::laneBypass (0), 1.0f);
            rig.prepare();
            const int L = rig.engine.getLatencySamples();
            auto src = [] (int n) { return juce::jlimit (-1.0f, 1.0f, sine (100.0, n, 1.6f)); };
            double err = 0.0;
            rig.run (24000, [&] (int, int, int n) { return src (n); },
                     [&] (int lane, int, int n, float y) { if (lane == 0 && n >= L) err = juce::jmax (err, (double) std::abs (y - src (n - L))); });
            expectLessThan (err, 1.0e-6);   // bypassed: untouched audio, same latency

            Rig rig2;
            rig2.set (id::amount (0, clip), 80.0f);
            rig2.set (id::listen, 1.0f);
            rig2.prepare();
            double maxRem = 0.0;
            rig2.run (24000, [&] (int, int, int n) { return src (n); },
                      [&] (int lane, int, int n, float y) { if (n > L + 2000) { if (lane == 0) maxRem = juce::jmax (maxRem, (double) std::abs (y)); else err = juce::jmax (err, (double) std::abs (y)); } });
            expectGreaterThan (maxRem, 0.1);   // the rebuilt peaks show up as "removed"
            expectLessThan (err, 1.0e-6);      // lanes with nothing removed are silent in KEY LISTEN
        }

        beginTest ("HybridEngine reports SUNO FIX latency only while engaged, and exports stems through the tap");
        {
            HybridEngine engine;
            engine.prepareToPlay (kRate, kBlock);
            const int base = engine.getTotalLatency();
            auto* p = engine.getAPVTS().getParameter (id::amount (3, fizz));
            p->setValueNotifyingHost (p->convertTo0to1 (30.0f));
            expectEquals (engine.getTotalLatency(), base + engine.getSunoFix().getLatencySamples());
            p->setValueNotifyingHost (0.0f);
            expectEquals (engine.getTotalLatency(), base);
        }

        beginTest ("ANALYSIS suggests CLIP for a clipped file and nothing for a clean tone");
        {
            auto make = [] (std::function<float (int)> f, int len)
            {
                juce::AudioBuffer<float> b (2, len);
                for (int n = 0; n < len; ++n) b.setSample (0, n, f (n)), b.setSample (1, n, f (n));
                return SampleData::Ptr (new SampleData (std::move (b), kRate, {}));
            };
            std::array<SampleData::Ptr, kNumLanes> s {};
            std::array<juce::String, kNumLanes> names {};
            s[0] = make ([] (int n) { return juce::jlimit (-1.0f, 1.0f, sine (90.0, n, 1.5f) + sine (1300.0, n, 0.2f)); }, 48000 * 20);
            s[1] = make ([] (int n) { return sine (440.0, n, 0.3f); }, 48000 * 20);
            names[0] = "clipped.wav"; names[1] = "clean.wav";
            const auto report = Analyzer::analyse (s, names);
            logMessage (report[0].summary());
            logMessage (report[1].summary());
            expect (report[0].present && report[1].present && ! report[2].present);
            expectGreaterThan (report[0].suggest[clip], 0);
            expectEquals (report[1].suggest[clip], 0);
            expectEquals (report[1].suggest[clicks], 0);
        }
    }
};

static SunoFixTests sunoFixTests;
} // namespace

#include "IO/StemExport.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace
{
class SunoFixExportTests final : public juce::UnitTest
{
public:
    SunoFixExportTests() : juce::UnitTest ("Suno Fix Export All", "HEM") {}

    void runTest() override
    {
        beginTest ("EXPORT ALL writes the mix + one aligned, cleaned WAV per loaded lane");
        {
            using namespace hem;
            HybridEngine engine;
            const int len = 48000 * 2;
            auto make = [len] (float freq, bool clipIt)
            {
                juce::AudioBuffer<float> b (2, len);
                for (int c = 0; c < 2; ++c)
                    for (int n = 0; n < len; ++n)
                    {
                        float v = 0.8f * (float) std::sin (2.0 * std::numbers::pi * freq * n / 48000.0);
                        if (n == 24000) v = 1.0f;                       // a marker for alignment
                        b.setSample (c, n, clipIt ? juce::jlimit (-0.6f, 0.6f, v * 1.5f) : v * 0.5f);
                    }
                return SampleData::Ptr (new SampleData (std::move (b), 48000.0, juce::File ("/tmp/x.wav")));
            };
            engine.setLaneSample (0, make (100.0f, true));
            engine.setLaneSample (2, make (300.0f, false));
            for (int lane : { 0, 2 })
                engine.getAPVTS().getParameter (pid::laneMode (lane))->setValueNotifyingHost (1.0f);
            auto* p = engine.getAPVTS().getParameter (sunofix::id::amount (0, sunofix::clip));
            p->setValueNotifyingHost (p->convertTo0to1 (60.0f));
            engine.getAPVTS().getParameter (pid::play)->setValueNotifyingHost (1.0f);
            engine.setNonRealtime (true);

            StemExportOptions o;
            o.folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("hem-sunofix-export-test");
            o.folder.deleteRecursively();
            o.bitDepth = 32;
            o.laneNames[0] = "Clipped Lead";
            o.laneNames[2] = "Clean Pad";
            juce::String error;
            const auto files = StemExportJob::render (engine, o, error);
            expect (error.isEmpty(), error);
            expectEquals (files.size(), 3);

            juce::AudioFormatManager fm;
            fm.registerBasicFormats();
            const int expectedLen = len + HybridEngine::kSequencerPreRoll;
            for (auto& f : files)
            {
                std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
                expect (r != nullptr, f.getFileName());
                if (r == nullptr) continue;
                expectEquals ((int) r->lengthInSamples, expectedLen, f.getFileName());
                logMessage (f.getFileName() + "  " + juce::String (r->lengthInSamples) + " samples");
            }
            // the clean stem (lane 3) is untouched by SUNO FIX: sample-exact copy of the source after the pre-roll
            for (auto& f : files)
                if (f.getFileName().startsWith ("L03"))
                {
                    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
                    juce::AudioBuffer<float> b (2, (int) r->lengthInSamples);
                    r->read (&b, 0, b.getNumSamples(), 0, true, true);
                    double err = 0.0;
                    for (int n = 1000; n < len - 1000; ++n)
                    {
                        const float v = 0.8f * (float) std::sin (2.0 * std::numbers::pi * 300.0 * n / 48000.0);
                        err = juce::jmax (err, (double) std::abs (b.getSample (0, n + HybridEngine::kSequencerPreRoll) - (n == 24000 ? 0.5f : v * 0.5f)));
                    }
                    logMessage ("clean stem max error " + juce::String (err, 7));
                    expectLessThan (err, 1.0e-4);
                }
            o.folder.deleteRecursively();
        }
    }
};

static SunoFixExportTests sunoFixExportTests;
} // namespace
