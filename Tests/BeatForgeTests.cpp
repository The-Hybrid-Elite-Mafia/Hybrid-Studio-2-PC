// BEAT FORGE tests: pattern handoff and storage, composer (every genre, determinism, locks, harmony),
// every sound renders, sample-accurate timing with swing, zero audio-thread allocation, click-free
// retriggers (checked with SUNO FIX's own click detector), stop / tails, engine integration.

#include "Engine/HybridEngine.h"
#include "Engine/BeatForge/Composer.h"
#include "Engine/SunoFix/SunoFixDsp.h"
#include "IO/AiComposer.h"
#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <set>

namespace hemtest { void beginTracking(); int endTracking(); }

namespace
{
using namespace hem;
using namespace hem::beatforge;

constexpr double kRate = 48000.0;
constexpr int kBlock = 512;

/** Beat Forge alone, with its parameters in a minimal processor. */
struct BfRig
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
        using juce::AudioProcessor::processBlock;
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
    BeatForgeEngine engine;
    juce::int64 pos = 0;
    double bpm = 120.0, swing = 50.0;

    BfRig() { engine.bind (proc.apvts); engine.prepare (kRate, kBlock); }

    void set (const juce::String& id, float plain)
    {
        auto* p = proc.apvts.getParameter (id);
        p->setValueNotifyingHost (p->convertTo0to1 (plain));
    }
    /** Renders len samples (playing) into l / r. */
    void render (int len, std::vector<float>& l, std::vector<float>& r, bool playing = true, bool track = false, int* allocs = nullptr)
    {
        l.assign ((size_t) len, 0.0f); r.assign ((size_t) len, 0.0f);
        for (int done = 0; done < len; done += kBlock)
        {
            const int n = juce::jmin (kBlock, len - done);
            if (track) hemtest::beginTracking();
            engine.process (l.data() + done, r.data() + done, n, playing, pos, bpm, swing);
            if (track && allocs != nullptr) *allocs += hemtest::endTracking();
            if (playing) pos += n;
        }
    }
};

Note mk (float start, float len, int pitch, int vel = 110) { Note n; n.start = start; n.length = len; n.pitch = (unsigned char) pitch; n.velocity = (unsigned char) vel; return n; }

double rms (const std::vector<float>& x, size_t from = 0, size_t to = 0)
{
    if (to == 0 || to > x.size()) to = x.size();
    double s = 0.0;
    for (size_t i = from; i < to; ++i) s += (double) x[i] * x[i];
    return to > from ? std::sqrt (s / (double) (to - from)) : 0.0;
}
float peak (const std::vector<float>& x) { float p = 0.0f; for (float v : x) p = juce::jmax (p, std::abs (v)); return p; }
bool finite (const std::vector<float>& x) { for (float v : x) if (! std::isfinite (v)) return false; return true; }

ComposeSettings settingsFor (int genre, int scale, int bars, uint32_t seed)
{
    ComposeSettings s;
    s.genre = genre; s.scale = scale; s.bars = bars; s.key = (int) (seed % 12);
    s.density = 0.7f; s.variation = 0.6f; s.humanize = 0.3f;
    s.harmonySeed = seed;
    for (int t = 0; t < kTracks; ++t) s.trackSeed[(size_t) t] = seed * 31u + (uint32_t) t;
    return s;
}

bool samePattern (const Pattern& a, const Pattern& b)
{
    if (a.bars != b.bars) return false;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto& x = a.tracks[(size_t) t]; const auto& y = b.tracks[(size_t) t];
        if (x.count != y.count) return false;
        for (int i = 0; i < x.count; ++i)
        {
            const auto& p = x.notes[(size_t) i]; const auto& q = y.notes[(size_t) i];
            if (std::abs (p.start - q.start) > 1.0e-4f || std::abs (p.length - q.length) > 1.0e-4f || p.pitch != q.pitch || p.velocity != q.velocity)
                return false;
        }
    }
    return true;
}

//==============================================================================
class BeatForgeTests final : public juce::UnitTest
{
public:
    BeatForgeTests() : juce::UnitTest ("Beat Forge", "HEM") {}

    void runTest() override
    {
        beginTest ("Pattern survives save / load");
        {
            Pattern p; p.bars = 2;
            p.tracks[kick].add (mk (0, 1, 36)); p.tracks[kick].add (mk (10.25f, 1, 36, 90));
            p.tracks[keys].add (mk (4, 3.5f, 64, 77)); p.tracks[pad].add (mk (0, 31.9f, 57, 80));
            Pattern q;
            patternFromTree (patternToTree (p), q);
            expect (samePattern (p, q));
        }

        beginTest ("Triple buffer hands over whole objects, newest wins");
        {
            TripleBuffer<std::array<int, 64>> tb;
            for (int round = 1; round <= 5; ++round)
            {
                tb.writeBuffer().fill (round);
                tb.publish();
            }
            expect (tb.update());
            bool same = true;
            for (int v : tb.read()) same = same && v == 5;
            expect (same);
            expect (! tb.update());
        }

        beginTest ("Composer: every genre / scale / length gives a full, in-range pattern");
        {
            int checked = 0;
            for (int g = 0; g < kNumGenres; ++g)
                for (int scale : { 0, 1, 2, 3, 6, 8 })
                    for (int bars : { 1, 2, 4, 8 })
                    {
                        ComposeResult r;
                        Pattern none;
                        Composer::compose (settingsFor (g, scale, bars, (uint32_t) (g * 100 + scale * 10 + bars)), none, r);
                        const auto& p = r.pattern;
                        expectEquals (p.bars, bars);
                        int total = 0;
                        bool inRange = true;
                        for (int t = 0; t < kTracks; ++t)
                            for (int i = 0; i < p.tracks[(size_t) t].count; ++i)
                            {
                                const auto& n = p.tracks[(size_t) t].notes[(size_t) i];
                                inRange = inRange && n.start >= 0.0f && n.start < (float) p.lengthSteps() && n.length > 0.0f && n.velocity >= 1;
                                if (t == bass) inRange = inRange && n.pitch >= 24 && n.pitch <= 60;
                                if (t == keys || t == pad) inRange = inRange && n.pitch >= 45 && n.pitch <= 90;
                                if (t == lead) inRange = inRange && n.pitch >= 55 && n.pitch <= 92;
                                ++total;
                            }
                        expect (inRange, "notes out of range: genre " + juce::String (g));
                        expect (p.tracks[bass].count > 0, "no bass: genre " + juce::String (g));
                        expect (total >= 8 * bars, "too few notes: genre " + juce::String (g));
                        if (g != folk && g != cinematic) expect (p.tracks[kick].count >= bars, "no kick: genre " + juce::String (g));
                        expect (r.bpm >= 60.0 && r.bpm <= 160.0);
                        expect (r.chordNames.isNotEmpty());
                        ++checked;
                    }
            logMessage (juce::String (checked) + " combinations composed");
        }

        beginTest ("Composer: chords and bass stay in the key; the melody stays in the scale");
        {
            for (int g = 0; g < kNumGenres; ++g)
                for (int scale : { 0, 1, 6 })
                {
                    auto s = settingsFor (g, scale, 4, (uint32_t) (777 + g));
                    ComposeResult r;
                    Pattern none;
                    Composer::compose (s, none, r);
                    // allowed pitch classes: the chord scale (parent of pentatonics) + a raised 7th (major V in minor)
                    std::set<int> allowed;
                    const auto& sc = Composer::scaleSteps (scale == 6 ? 1 : (scale == 7 ? 0 : scale));
                    for (int st : sc) allowed.insert ((s.key + st) % 12);
                    allowed.insert ((s.key + 11) % 12);
                    std::set<int> melody;
                    for (int st : Composer::scaleSteps (scale)) melody.insert ((s.key + st) % 12);
                    int bad = 0, badLead = 0, leadNotes = 0;
                    for (int t : { keys, pad })
                        for (int i = 0; i < r.pattern.tracks[(size_t) t].count; ++i)
                            if (allowed.count (r.pattern.tracks[(size_t) t].notes[(size_t) i].pitch % 12) == 0) ++bad;
                    for (int i = 0; i < r.pattern.tracks[lead].count; ++i, ++leadNotes)
                    {
                        const int pc = r.pattern.tracks[lead].notes[(size_t) i].pitch % 12;
                        if (melody.count (pc) == 0 && allowed.count (pc) == 0) ++badLead;
                    }
                    expectEquals (bad, 0, "chord tone outside the key: genre " + juce::String (g) + " scale " + juce::String (scale));
                    expectEquals (badLead, 0, "melody note outside the scale / chords: genre " + juce::String (g));
                }
        }

        beginTest ("Composer is deterministic; locks keep tracks; a new track seed changes only that track");
        {
            auto s = settingsFor (trap, 1, 4, 4242);
            ComposeResult a, b;
            Pattern none;
            Composer::compose (s, none, a);
            Composer::compose (s, none, b);
            expect (samePattern (a.pattern, b.pattern), "same settings must give the same pattern");

            auto s2 = s; s2.trackSeed[lead] += 1;
            for (int t = 0; t < kTracks; ++t) s2.locked[(size_t) t] = t != lead;
            ComposeResult c;
            Composer::compose (s2, a.pattern, c);
            bool othersSame = true;
            for (int t = 0; t < kTracks; ++t)
            {
                if (t == lead) continue;
                Pattern x, y; x.bars = y.bars = 4;
                x.tracks[(size_t) t] = a.pattern.tracks[(size_t) t]; y.tracks[(size_t) t] = c.pattern.tracks[(size_t) t];
                othersSame = othersSame && samePattern (x, y);
            }
            expect (othersSame, "locked tracks changed");
            Pattern x, y; x.bars = y.bars = 4;
            x.tracks[lead] = a.pattern.tracks[lead]; y.tracks[lead] = c.pattern.tracks[lead];
            expect (! samePattern (x, y), "re-rolled lead did not change");
        }

        beginTest ("Every drum sound and every melodic sound type renders, bounded and finite");
        {
            const int drumNotes[4][8] = { { 36, 31, 43, 36, 36, 36, 36, 36 }, { 38, 39, 37, 40, 38, 38, 38, 38 },
                                          { 42, 44, 46, 42, 42, 42, 42, 42 }, { 45, 47, 50, 49, 54, 56, 70, 75 } };
            for (int t = 0; t < kTracks; ++t)
            {
                const int variants = isDrum (t) ? 8 : typeChoices (t).size();
                for (int vnt = 0; vnt < variants; ++vnt)
                {
                    BfRig rig;
                    rig.engine.setIsolatedTrack (t);
                    if (! isDrum (t)) rig.set (id::type (t), (float) vnt);
                    Pattern p; p.bars = 1;
                    const int pitch = isDrum (t) ? drumNotes[t][vnt] : (t == bass ? 36 : 60);
                    p.tracks[(size_t) t].add (mk (0, 4, pitch));
                    rig.engine.setPattern (p);
                    std::vector<float> l, r;
                    rig.render ((int) (kRate * 0.6), l, r);
                    const double level = juce::jmax (rms (l, 0, (size_t) (kRate * 0.15)), rms (r, 0, (size_t) (kRate * 0.15)));
                    const juce::String what = trackName (t) + " " + (isDrum (t) ? juce::String (pitch) : typeChoices (t)[vnt]);
                    expect (finite (l) && finite (r), what + " not finite");
                    const float pk = juce::jmax (peak (l), peak (r));
                    logMessage (what + ": peak " + juce::String (juce::Decibels::gainToDecibels (pk), 1) + " dB, rms "
                                + juce::String (juce::Decibels::gainToDecibels ((float) level), 1) + " dB");
                    expect (isDrum (t) ? pk > 0.05f : level > 0.003, what + " silent (peak " + juce::String (pk, 4) + ", rms " + juce::String (level, 5) + ")");
                    expect (peak (l) < 2.5f && peak (r) < 2.5f, what + " too loud: " + juce::String (juce::jmax (peak (l), peak (r))));
                }
            }
        }

        beginTest ("Notes start on the exact sample; swing delays odd 16ths");
        {
            // the kick's sine starts at phase 0, so its first non-zero sample is one after the note's start
            auto render = [] (double sw, bool withStep1)
            {
                BfRig rig;
                rig.engine.setIsolatedTrack (kick);
                rig.set (id::knob (kick, 3), 0.0f);   // no click noise: the onset is the sine start
                rig.set (id::rev (kick), 0.0f);
                rig.swing = sw;
                Pattern p; p.bars = 1;
                p.tracks[kick].add (mk (0, 1, 36)); p.tracks[kick].add (mk (4, 1, 36));
                if (withStep1) p.tracks[kick].add (mk (1, 1, 36));
                rig.engine.setPattern (p);
                std::vector<float> l, r;
                rig.render (30000, l, r);
                return l;
            };
            const double stepLen = BeatForgeEngine::stepSamples (kRate, 120.0);   // 6000 samples
            for (double sw : { 50.0, 66.0, 75.0 })
            {
                const auto a = render (sw, false), b = render (sw, true);
                int first = -1, diff = -1;
                for (int i = 0; i < (int) a.size(); ++i) if (std::abs (a[(size_t) i]) > 1.0e-7f) { first = i; break; }
                for (int i = 0; i < (int) a.size(); ++i) if (std::abs (a[(size_t) i] - b[(size_t) i]) > 1.0e-7f) { diff = i; break; }
                const int expected1 = (int) std::floor (stepLen * (1.0 + (sw / 50.0 - 1.0)));
                expect (first == 0 || first == 1, "step 0 starts at " + juce::String (first));
                expect (diff == expected1 || diff == expected1 + 1,
                        "swing " + juce::String (sw) + ": step 1 at " + juce::String (diff) + ", expected " + juce::String (expected1));
                // step 4 (even): a new voice starts exactly at 4 * stepLen
                const int e4 = (int) (4 * stepLen);
                double before = 0.0, after = 0.0;
                for (int i = e4 - 400; i < e4; ++i) before = juce::jmax (before, (double) std::abs (a[(size_t) i]));
                for (int i = e4; i < e4 + 400; ++i) after = juce::jmax (after, (double) std::abs (a[(size_t) i]));
                expect (after > 3.0 * before, "step 4 hit missing at " + juce::String (e4));
            }
        }

        beginTest ("Zero allocations on the audio thread (full pattern, FX, parameter moves, auditions)");
        {
            BfRig rig;
            ComposeResult r;
            Pattern none;
            auto s = settingsFor (gospel, 0, 8, 99);
            s.density = 1.0f; s.variation = 1.0f;
            Composer::compose (s, none, r);
            rig.engine.setPattern (r.pattern);
            for (int t = 0; t < kTracks; ++t) { rig.set (id::rev (t), 40.0f); rig.set (id::dly (t), 30.0f); }
            int allocs = 0;
            std::vector<float> l, rr;
            for (int round = 0; round < 12; ++round)
            {
                rig.set (id::knob (round % kTracks, round % kKnobs), (float) (round * 7 % 100));
                if (round % 3 == 0) rig.set (id::type (keys), (float) (round % 4));
                rig.engine.audition (round % kTracks, 60 + round, 100);
                rig.render (kRate / 2, l, rr, round != 7, true, &allocs);
            }
            expectEquals (allocs, 0);
        }

        beginTest ("Retriggers, slides and voice steals never click (checked with the SUNO FIX click detector)");
        {
            for (int t : { bass, keys, lead, pad })
                for (int ty = 0; ty < typeChoices (t).size(); ++ty)
                {
                    BfRig rig;
                    rig.engine.setIsolatedTrack (t);
                    rig.set (id::type (t), (float) ty);
                    rig.set (id::rev (t), 0.0f); rig.set (id::dly (t), 0.0f);
                    Pattern p; p.bars = 2;
                    const int base = t == bass ? 36 : 60;
                    // repeated same pitch, overlapping notes (legato / slide), fast re-hits, more notes than voices
                    for (int k = 0; k < 32; ++k)
                    {
                        const float st = (float) k;
                        const int pitch = base + ((k * 5) % 12);
                        const float len = (k % 4 == 3) ? 1.4f : (k % 2 == 0 ? 0.6f : 3.0f);
                        p.tracks[(size_t) t].add (mk (st, len, pitch, 90 + (k % 3) * 10));
                        if (t == keys || t == pad) for (int c = 1; c < 4; ++c) p.tracks[(size_t) t].add (mk (st, len, pitch + 3 * c, 80));
                    }
                    rig.engine.setPattern (p);
                    std::vector<float> l, r;
                    rig.render ((int) (kRate * 4), l, r);
                    sunofix::TdRepair td; td.prepare (kRate);
                    long long clicks = 0;
                    for (size_t i = 0; i < l.size(); ++i) { float a = l[i], b = r[i]; td.process (a, b, 0.7f, 0.0f); clicks += td.clicksFixed; td.clicksFixed = 0; }
                    expectEquals ((int) clicks, 0, trackName (t) + " " + typeChoices (t)[ty] + " clicks");
                }
        }

        beginTest ("Stop releases held notes; tails die away");
        {
            BfRig rig;
            Pattern p; p.bars = 1;
            for (int t = 0; t < kTracks; ++t) p.tracks[(size_t) t].add (mk (0, 16, isDrum (t) ? 36 + 2 * t : 48 + 5 * t));
            rig.engine.setPattern (p);
            std::vector<float> l, r;
            rig.render ((int) kRate, l, r, true);
            expect (rms (l) > 0.01);
            rig.render ((int) (kRate * 8), l, r, false);
            const double tail = juce::jmax (rms (l, (size_t) (kRate * 7)), rms (r, (size_t) (kRate * 7)));
            logMessage ("level 7 s after stop: " + juce::String (juce::Decibels::gainToDecibels (tail, -200.0), 1) + " dB");
            expectLessThan (tail, 1.0e-3);
        }

        beginTest ("Audition plays a note while the transport is stopped");
        {
            BfRig rig;
            rig.engine.audition (keys, 64, 110);
            std::vector<float> l, r;
            rig.render (12000, l, r, false);
            expect (rms (l) > 0.003);
        }

        beginTest ("HybridEngine: Beat Forge in the mix, locked to the stems through SUNO FIX latency, saved with the project");
        {
            auto onsetWith = [this] (bool suno)
            {
                HybridEngine engine;
                engine.prepareToPlay (kRate, kBlock);
                auto& apvts = engine.getAPVTS();
                auto setP = [&apvts] (const juce::String& pid, float plain) { auto* p = apvts.getParameter (pid); p->setValueNotifyingHost (p->convertTo0to1 (plain)); };
                for (int t = 0; t < kTracks; ++t) { setP (id::rev (t), 0.0f); setP (id::dly (t), 0.0f); }
                setP (id::knob (kick, 3), 0.0f);
                setP (pid::limBypass, 1.0f);
                if (suno) setP (sunofix::id::amount (5, sunofix::clicks), 50.0f);   // engages SUNO FIX (adds its latency)
                Pattern p; p.bars = 1; p.tracks[kick].add (mk (0, 1, 36));
                engine.getBeatForge().setPattern (p);
                setP (pid::play, 1.0f);
                juce::AudioBuffer<float> buf (2, kBlock);
                juce::MidiBuffer midi;
                int onset = -1;
                for (int pos = 0; pos < 20000 && onset < 0; pos += kBlock)
                {
                    engine.processBlock (buf, midi);
                    for (int i = 0; i < kBlock; ++i)
                        if (std::abs (buf.getSample (0, i)) > 1.0e-6f) { onset = pos + i; break; }
                }
                expect (onset >= 0, "Beat Forge silent in the engine");
                return std::make_pair (onset, engine.getTotalLatency());
            };
            const auto plain = onsetWith (false), withFix = onsetWith (true);
            logMessage ("onset " + juce::String (plain.first) + " (latency " + juce::String (plain.second) + "), with SUNO FIX "
                        + juce::String (withFix.first) + " (latency " + juce::String (withFix.second) + ")");
            const int expected = HybridEngine::kSequencerPreRoll + plain.second;
            expect (plain.first == expected || plain.first == expected + 1, "onset " + juce::String (plain.first) + ", expected " + juce::String (expected));
            expectEquals (withFix.first - plain.first, withFix.second - plain.second);

            HybridEngine a, b;
            ComposeResult r;
            Pattern none;
            Composer::compose (settingsFor (outlawCountry, 0, 4, 5), none, r);
            a.getBeatForge().setPattern (r.pattern);
            b.restoreStateTree (a.createStateTree());
            expect (samePattern (a.getBeatForge().getPattern(), b.getBeatForge().getPattern()), "pattern not restored from project state");
            b.restoreStateTree (juce::ValueTree ("HEMENGINE"));
            expect (b.getBeatForge().getPattern().isEmpty(), "an older project without Beat Forge must clear the pattern");
        }

        if (const auto demoDir = juce::SystemStats::getEnvironmentVariable ("HEM_RENDER_DEMOS", {}); demoDir.isNotEmpty())
        {
            beginTest ("Demo renders (HEM_RENDER_DEMOS)");
            for (int g = 0; g < kNumGenres; ++g)
            {
                HybridEngine engine;
                engine.prepareToPlay (kRate, kBlock);
                auto& apvts = engine.getAPVTS();
                auto setP = [&apvts] (const juce::String& pid, float plain) { auto* p = apvts.getParameter (pid); p->setValueNotifyingHost (p->convertTo0to1 (plain)); };
                auto s = settingsFor (g, g == outlawCountry || g == folk || g == gospel ? 0 : 1, 4, (uint32_t) (2026 + g * 17));
                s.density = 0.65f; s.variation = 0.5f; s.humanize = 0.35f;
                ComposeResult r;
                Pattern none;
                Composer::compose (s, none, r);
                for (int t = bass; t <= pad; ++t) setP (id::type (t), (float) r.soundType[(size_t) t]);
                setP (pid::bpm, (float) r.bpm);
                setP (pid::swing, (float) Composer::genreSwing (g));
                engine.getBeatForge().setPattern (r.pattern);
                setP (pid::play, 1.0f);
                const double secs = 2.0 * 4.0 * 4.0 * 60.0 / r.bpm + 2.0;   // two loops of 4 bars + tail
                juce::AudioBuffer<float> all (2, (int) (secs * kRate)), buf (2, kBlock);
                juce::MidiBuffer midi;
                for (int pos = 0; pos + kBlock <= all.getNumSamples(); pos += kBlock)
                {
                    engine.processBlock (buf, midi);
                    for (int ch = 0; ch < 2; ++ch) all.copyFrom (ch, pos, buf, ch, 0, kBlock);
                }
                const auto f = juce::File (demoDir).getChildFile (juce::String (g + 1) + " " + genreChoices()[g] + " (" + juce::String (juce::roundToInt (r.bpm)) + " bpm).wav");
                f.deleteFile();
                std::unique_ptr<juce::OutputStream> os (new juce::FileOutputStream (f));
                juce::WavAudioFormat wav;
                auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (kRate).withNumChannels (2).withBitsPerSample (24));
                expect (w != nullptr);
                if (w != nullptr) w->writeFromAudioSampleBuffer (all, 0, all.getNumSamples());
                if (juce::SystemStats::getEnvironmentVariable ("HEM_TRACK_LEVELS", {}).isNotEmpty())
                {
                    juce::String lv;
                    for (int t = 0; t < kTracks; ++t)
                    {
                        BfRig rig;
                        for (int tt = bass; tt <= pad; ++tt) rig.set (id::type (tt), (float) r.soundType[(size_t) tt]);
                        rig.bpm = r.bpm; rig.swing = Composer::genreSwing (g);
                        rig.engine.setIsolatedTrack (t);
                        rig.engine.setPattern (r.pattern);
                        std::vector<float> l, rr;
                        rig.render ((int) (kRate * 8), l, rr);
                        lv << trackName (t) << " " << juce::String (juce::Decibels::gainToDecibels ((float) rms (l), -99.0f), 0) << "  ";
                    }
                    logMessage ("LEVELS " + genreChoices()[g] + ": " + lv);
                }
                logMessage (f.getFileName() + "  peak " + juce::String (juce::Decibels::gainToDecibels (all.getMagnitude (0, all.getNumSamples())), 1)
                            + " dB  rms " + juce::String (juce::Decibels::gainToDecibels (juce::jmax (all.getRMSLevel (0, 0, all.getNumSamples()), all.getRMSLevel (1, 0, all.getNumSamples()))), 1)
                            + " dB  chords " + r.chordNames);
            }
        }

        beginTest ("CPU: 8 bars, every track, both effects (logged, not asserted)");
        {
            BfRig rig;
            ComposeResult r;
            Pattern none;
            auto s = settingsFor (trap, 1, 8, 7);
            s.density = 1.0f;
            Composer::compose (s, none, r);
            rig.engine.setPattern (r.pattern);
            std::vector<float> l, rr;
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            rig.render ((int) (kRate * 20), l, rr);
            const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
            logMessage ("20 s of Beat Forge rendered in " + juce::String (ms, 1) + " ms (" + juce::String (20000.0 / ms, 1) + "x real time)");
            expect (finite (l) && finite (rr));
        }
    }
};

static BeatForgeTests beatForgeTests;

//==============================================================================
/** Minimal HTTP server on 127.0.0.1 standing in for api.anthropic.com (plain HTTP, one canned reply). */
class MockApi final : public juce::Thread
{
public:
    MockApi (int status, juce::String body) : juce::Thread ("mock api"), replyStatus (status), replyBody (std::move (body))
    {
        for (int p = 47311; p < 47411 && port == 0; ++p)
            if (server.createListener (p, "127.0.0.1")) port = p;
        startThread();
    }
    ~MockApi() override { signalThreadShouldExit(); server.close(); stopThread (3000); }

    void run() override
    {
        std::unique_ptr<juce::StreamingSocket> c (server.waitForNextConnection());
        if (c == nullptr) return;
        juce::MemoryBlock in;
        char buf[4096];
        int contentLength = -1;
        for (int guard = 0; guard < 400; ++guard)
        {
            if (c->waitUntilReady (true, 50) <= 0) { if (contentLength >= 0 && complete (in, contentLength)) break; continue; }
            const int n = c->read (buf, sizeof (buf), false);
            if (n <= 0) break;
            in.append (buf, (size_t) n);
            const auto text = in.toString();
            if (contentLength < 0 && text.contains ("\r\n\r\n"))
                for (auto& line : juce::StringArray::fromLines (text.upToFirstOccurrenceOf ("\r\n\r\n", false, false)))
                    if (line.startsWithIgnoreCase ("content-length:")) contentLength = line.fromFirstOccurrenceOf (":", false, false).trim().getIntValue();
            if (contentLength >= 0 && complete (in, contentLength)) break;
        }
        request = in.toString();
        const auto bodyUtf8 = replyBody.toStdString();
        juce::String head;
        head << "HTTP/1.1 " << replyStatus << (replyStatus == 200 ? " OK" : " Error") << "\r\nContent-Type: application/json\r\nContent-Length: "
             << (int) bodyUtf8.size() << "\r\nConnection: close\r\n\r\n";
        const auto all = head.toStdString() + bodyUtf8;
        c->write (all.data(), (int) all.size());
        juce::Thread::sleep (100);
        c->close();
    }

    static bool complete (const juce::MemoryBlock& in, int contentLength)
    {
        const auto text = in.toString();
        const int headerEnd = text.indexOf ("\r\n\r\n");
        return headerEnd >= 0 && (int) in.getSize() >= headerEnd + 4 + contentLength;
    }

    juce::StreamingSocket server;
    int port = 0, replyStatus;
    juce::String replyBody, request;
};

class AskClaudeTests final : public juce::UnitTest
{
public:
    AskClaudeTests() : juce::UnitTest ("Ask Claude", "HEM") {}

    static juce::String envelope (const juce::String& text, const juce::String& stop = "end_turn")
    {
        auto* block = new juce::DynamicObject(); block->setProperty ("type", "text"); block->setProperty ("text", text);
        auto* usage = new juce::DynamicObject(); usage->setProperty ("input_tokens", 2900); usage->setProperty ("output_tokens", 3100);
        auto* root = new juce::DynamicObject();
        root->setProperty ("type", "message");
        root->setProperty ("content", juce::Array<juce::var> { juce::var (block) });
        root->setProperty ("stop_reason", stop);
        root->setProperty ("usage", juce::var (usage));
        return juce::JSON::toString (juce::var (root), true);
    }

    void runTest() override
    {
        beginTest ("Request body: model, system rules, the user's words, locks and the current beat");
        {
            Pattern cur; cur.bars = 2;
            cur.tracks[kick].add (mk (0, 1, 36)); cur.tracks[bass].add (mk (0, 3.5f, 33, 100));
            ai::Request r;
            r.userText = "dark outlaw \"country\", sparse";
            r.genre = "Outlaw Country"; r.key = "A"; r.scale = "Minor"; r.bars = 2; r.bpm = 96; r.model = ai::opus;
            r.current = &cur; r.locked[snare] = true;
            const auto body = juce::JSON::parse (ai::buildRequestBody (r));
            expectEquals (body.getProperty ("model", {}).toString(), juce::String ("claude-opus-5-5"));
            expect ((int) body.getProperty ("max_tokens", 0) >= 8000);
            expect (body.getProperty ("system", {}).toString().contains ("16th-note steps"));
            const auto user = body.getProperty ("messages", {})[0].getProperty ("content", {}).toString();
            expect (user.contains ("dark outlaw \"country\", sparse"), "quotes in the request must survive JSON escaping");
            expect (user.contains ("A Minor") && user.contains ("96 BPM") && user.contains ("locked") && user.contains ("snare"));
            expect (user.contains ("\"kick\":[[0") || user.contains ("\"kick\": [[0"), "current beat missing");
        }

        beginTest ("Beat JSON round trip");
        {
            ComposeResult cr;
            Pattern none;
            Composer::compose (settingsFor (gospel, 0, 4, 31), none, cr);
            ai::Reply rep;
            expect (ai::parsePatternJson (ai::patternToJson (cr.pattern), 4, rep));
            int a = 0, b = 0;
            for (int t = 0; t < kTracks; ++t) { a += cr.pattern.tracks[(size_t) t].count; b += rep.pattern.tracks[(size_t) t].count; }
            expectEquals (b, a);
        }

        beginTest ("Claude's answer: prose around the JSON, sounds, tempo, bad notes dropped, usage counted");
        {
            const juce::String json = R"(Here is your beat:
{"bpm": 92, "bars": 4, "chords": "Am | F | C | G",
 "sounds": {"bass": "Upright", "keys": "Guitar", "lead": "Kazoo"},
 "tracks": {"kick": [[0,1,36,120],[8,1,36,110],[70,1,36,100],[-1,1,36,90]],
            "snare": [[4,1,38],[12,1,38,100]], "hats": [], "bass": [[0,7.5,81,100]], "keys": [[4,3,57,80],[4,3,60,80],[4,3,64,80]]}}
Enjoy!)";
            ai::Reply r;
            ai::parseApiResponse (200, envelope (json), r);
            expect (r.ok, r.error);
            expectEquals (r.pattern.bars, 4);
            expectEquals (r.pattern.tracks[kick].count, 2, "notes outside 0..64 must be dropped");
            expectEquals (r.pattern.tracks[snare].count, 2);
            expectEquals ((int) r.pattern.tracks[snare].notes[0].velocity, 100, "missing velocity defaults to 100");
            expect (r.pattern.tracks[bass].notes[0].pitch <= 60, "bass folded down into its range");
            expectEquals (r.sound[bass], 3);
            expectEquals (r.sound[keys], 3);
            expectEquals (r.sound[lead], -1, "unknown sound names are ignored");
            expectEquals (r.bpm, 92.0);
            expectEquals (r.inputTokens, 2900);
            expectEquals (r.outputTokens, 3100);
            expectWithinAbsoluteError (ai::estimateCost (ai::sonnet, 2900, 3100), 0.0368, 1.0e-6);
        }

        beginTest ("Errors become plain words");
        {
            ai::Reply r;
            ai::parseApiResponse (401, R"({"type":"error","error":{"type":"authentication_error","message":"invalid x-api-key"}})", r);
            expect (! r.ok && r.error.contains ("API key"), r.error);
            ai::parseApiResponse (200, envelope ("{\"tracks\": {\"kick\": [[0,1,36,100]", "max_tokens"), r);
            expect (! r.ok && r.error.contains ("cut off"), r.error);
            ai::parseApiResponse (200, envelope ("Sorry, no beat."), r);
            expect (! r.ok && r.error.isNotEmpty());
            ai::parseApiResponse (0, {}, r);
            expect (! r.ok && r.error.contains ("internet"), r.error);
        }

        beginTest ("Key storage: saved, read back, hint never shows the whole key, forget works");
        {
            juce::TemporaryFile tf (".settings");
            {
                ai::AiSettings s (tf.getFile());
                expect (! s.hasKey());
                s.setKey ("  sk-ant-api03-SECRETSECRETSECRET-wxyz  ");
                s.setModel (ai::opus);
                s.addUsage (ai::sonnet, 3000, 3000);
            }
            ai::AiSettings s (tf.getFile());
            expectEquals (s.getKey(), juce::String ("sk-ant-api03-SECRETSECRETSECRET-wxyz"));
            expect (! tf.getFile().loadFileAsString().contains ("SECRET"), "the key must not be stored as plain text");
            expect (! s.keyHint().contains ("SECRET"));
            expectEquals (s.getModel(), (int) ai::opus);
            expectEquals (s.getUsage().requests, 1);
            s.setKey ({});
            expect (! s.hasKey());
        }

        beginTest ("End to end over HTTP against a stand-in server: headers sent, reply parsed");
        {
            const juce::String json = R"({"bpm": 140, "bars": 2, "tracks": {"kick": [[0,1,36,120],[10,1,36,100]], "bass": [[0,9,33,110]]}})";
            MockApi api (200, envelope (json));
            expect (api.port > 0, "could not open a local port");
            ai::Request r; r.genre = "Trap"; r.key = "A"; r.scale = "Minor"; r.bars = 2;
            juce::WaitableEvent done;
            std::unique_ptr<ai::Reply> got;
            {
                ai::Job job (r, "sk-test-123", [&] (std::unique_ptr<ai::Reply> rep) { got = std::move (rep); done.signal(); },
                             "http://127.0.0.1:" + juce::String (api.port) + "/v1/messages", false);
                job.start();
                expect (done.wait (20000), "no reply within 20 s");
            }
            expect (got != nullptr && got->ok, got != nullptr ? got->error : juce::String ("null"));
            if (got != nullptr) expectEquals (got->pattern.tracks[kick].count, 2);
            api.stopThread (3000);
            expect (api.request.startsWith ("POST /v1/messages"), api.request.substring (0, 40));
            expect (api.request.containsIgnoreCase ("x-api-key: sk-test-123"));
            expect (api.request.containsIgnoreCase ("anthropic-version: 2023-06-01"));
            expect (api.request.contains ("\"model\""));
        }
    }
};

static AskClaudeTests askClaudeTests;
} // namespace
