#include "Engine/HybridEngine.h"
#include "IO/ProjectManager.h"
#include "IO/SampleLoader.h"
#include "IO/FileRouting.h"
#include "IO/MidiImport.h"
#include "IO/WavExporter.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <vector>

namespace hemtest { void beginTracking(); int endTracking(); }

using namespace hem;

namespace
{
constexpr double kFs = 48000.0;
constexpr int kBlock = 512;

SampleData::Ptr makeImpulse (double rate = kFs)
{
    juce::AudioBuffer<float> b (1, 1);
    b.setSample (0, 0, 1.0f);
    return new SampleData (std::move (b), rate, {});
}

SampleData::Ptr makeConstant (float value, int frames, int channels = 1, double rate = kFs)
{
    juce::AudioBuffer<float> b (channels, frames);
    for (int ch = 0; ch < channels; ++ch)
        juce::FloatVectorOperations::fill (b.getWritePointer (ch), value, frames);
    return new SampleData (std::move (b), rate, {});
}

SampleData::Ptr makeRamp (int frames, double rate = kFs)
{
    juce::AudioBuffer<float> b (1, frames);
    for (int i = 0; i < frames; ++i)
        b.setSample (0, i, 0.4f * std::sin ((float) i * 0.013f) + 0.1f * std::sin ((float) i * 0.17f));
    return new SampleData (std::move (b), rate, {});
}

void setParam (HybridEngine& e, const juce::String& id, float plainValue)
{
    auto* p = e.getAPVTS().getParameter (id);
    jassert (p != nullptr);
    p->setValueNotifyingHost (p->convertTo0to1 (plainValue));
}

/** Engine with a clean, transparent master bus so timing can be measured exactly. */
void prepareTransparent (HybridEngine& e, double fs = kFs, int block = kBlock)
{
    e.prepareToPlay (fs, block);
    setParam (e, pid::eqBypass, 1.0f);
    setParam (e, pid::compBypass, 1.0f);
    setParam (e, pid::limBypass, 1.0f);   // still delayed: constant latency
    setParam (e, pid::masterDrive, 0.0f);
}

/** Renders numSamples, returns L and R. */
std::pair<std::vector<float>, std::vector<float>> render (HybridEngine& e, int numSamples, int block = kBlock)
{
    std::vector<float> l, r;
    juce::AudioBuffer<float> buf (2, block);
    juce::MidiBuffer midi;
    for (int done = 0; done < numSamples; done += block)
    {
        buf.clear();
        e.processBlock (buf, midi);
        l.insert (l.end(), buf.getReadPointer (0), buf.getReadPointer (0) + block);
        r.insert (r.end(), buf.getReadPointer (1), buf.getReadPointer (1) + block);
    }
    l.resize ((size_t) numSamples);
    r.resize ((size_t) numSamples);
    return { l, r };
}

/** Lets the 20 ms lane-gain smoothers settle before the transport starts. */
void warmUp (HybridEngine& e) { render (e, (int) (kFs * 0.1)); }

double centroid (const std::vector<float>& x, size_t from, size_t to)
{
    double m0 = 0.0, m1 = 0.0;
    for (size_t i = from; i < juce::jmin (to, x.size()); ++i)
    {
        m0 += x[i];
        m1 += x[i] * (double) i;
    }
    return std::abs (m0) > 0.0 ? m1 / m0 : -1.0;
}
}

//==============================================================================
class LimiterTests final : public juce::UnitTest
{
public:
    LimiterTests() : juce::UnitTest ("Lookahead Limiter", "HEM") {}

    void runTest() override
    {
        for (double fs : { 44100.0, 48000.0, 96000.0, 192000.0 })
        {
            beginTest ("Brickwall holds at " + juce::String (fs) + " Hz");
            LookaheadLimiter lim;
            lim.prepare (fs, kBlock);
            lim.setCeilingDb (-1.0f);
            lim.setRelease (50.0f);
            const float ceiling = std::pow (10.0f, -1.0f / 20.0f);

            juce::Random rng (1234);
            std::vector<float> l (kBlock), r (kBlock);
            float maxOut = 0.0f;
            for (int b = 0; b < 400; ++b)
            {
                for (int i = 0; i < kBlock; ++i)
                {
                    const float spike = rng.nextInt (97) == 0 ? 8.0f : 1.0f;   // up to +18 dB spikes
                    l[(size_t) i] = (rng.nextFloat() * 2.0f - 1.0f) * 2.0f * spike;
                    r[(size_t) i] = (rng.nextFloat() * 2.0f - 1.0f) * 2.0f * spike;
                }
                lim.process (l.data(), r.data(), kBlock, false);
                for (int i = 0; i < kBlock; ++i)
                    maxOut = juce::jmax (maxOut, std::abs (l[(size_t) i]), std::abs (r[(size_t) i]));
            }
            expectLessOrEqual (maxOut, ceiling + 1.0e-6f, "output exceeded ceiling");
        }

        beginTest ("Latency is exactly L-1 and sub-ceiling audio is untouched");
        {
            LookaheadLimiter lim;
            lim.prepare (kFs, kBlock);
            lim.setCeilingDb (0.0f);
            const int latency = lim.getLatencySamples();
            expectEquals (latency, (int) std::lround (LookaheadLimiter::kLookaheadMs * 0.001 * kFs));

            std::vector<float> l (kBlock, 0.0f), r (kBlock, 0.0f);
            l[0] = 0.25f; r[0] = -0.25f;
            lim.process (l.data(), r.data(), kBlock, false);
            expectWithinAbsoluteError (l[(size_t) latency], 0.25f, 1.0e-6f);
            expectWithinAbsoluteError (r[(size_t) latency], -0.25f, 1.0e-6f);
            for (int i = 0; i < kBlock; ++i)
                if (i != latency)
                    expectWithinAbsoluteError (l[(size_t) i], 0.0f, 1.0e-7f);
        }

        beginTest ("Bypass keeps identical latency");
        {
            LookaheadLimiter lim;
            lim.prepare (kFs, kBlock);
            std::vector<float> l (kBlock, 0.0f), r (kBlock, 0.0f);
            l[3] = 4.0f;
            lim.process (l.data(), r.data(), kBlock, true);
            expectWithinAbsoluteError (l[(size_t) (3 + lim.getLatencySamples())], 4.0f, 1.0e-6f);
        }
    }
};

//==============================================================================
class DspMathTests final : public juce::UnitTest
{
public:
    DspMathTests() : juce::UnitTest ("DSP Math", "HEM") {}

    void runTest() override
    {
        beginTest ("Compressor static curve");
        expectWithinAbsoluteError (BusCompressor::staticCurveDb (-30.0f, -12.0f, 4.0f, 6.0f), -30.0f, 1.0e-4f);
        expectWithinAbsoluteError (BusCompressor::staticCurveDb (0.0f, -12.0f, 4.0f, 6.0f), -12.0f + 12.0f / 4.0f, 1.0e-4f);
        expectWithinAbsoluteError (BusCompressor::staticCurveDb (-12.0f, -12.0f, 4.0f, 0.0f), -12.0f, 1.0e-4f);

        beginTest ("Compressor steady-state gain reduction");
        {
            BusCompressor c;
            c.prepare (kFs);
            BusCompressor::Settings s;
            s.thresholdDb = -20.0f; s.ratio = 4.0f; s.kneeDb = 0.0f; s.attackMs = 1.0f; s.releaseMs = 50.0f;
            c.setSettings (s);
            std::vector<float> l (kBlock, 0.5f), r (kBlock, 0.5f);  // -6.02 dBFS DC
            float gr = 0.0f;
            for (int b = 0; b < 50; ++b) { std::fill (l.begin(), l.end(), 0.5f); std::fill (r.begin(), r.end(), 0.5f); gr = c.process (l.data(), r.data(), kBlock); }
            const float expected = (20.0f * std::log10 (0.5f) + 20.0f) * 0.75f;
            expectWithinAbsoluteError (gr, expected, 0.05f);
        }

        beginTest ("Biquad responses");
        {
            auto flat = BiquadCoeffs::peak (kFs, 1000.0, 0.7, 0.0);
            expectWithinAbsoluteError (flat.magnitudeDb (kFs, 1000.0), 0.0, 1.0e-6);
            auto boost = BiquadCoeffs::peak (kFs, 1000.0, 1.0, 6.0);
            expectWithinAbsoluteError (boost.magnitudeDb (kFs, 1000.0), 6.0, 1.0e-3);
            auto ls = BiquadCoeffs::lowShelf (kFs, 100.0, -9.0);
            expectWithinAbsoluteError (ls.magnitudeDb (kFs, 10.0), -9.0, 0.1);
            expectWithinAbsoluteError (ls.magnitudeDb (kFs, 10000.0), 0.0, 0.05);
            auto hs = BiquadCoeffs::highShelf (kFs, 8000.0, 4.0);
            expectWithinAbsoluteError (hs.magnitudeDb (kFs, 22000.0), 4.0, 0.2);
        }

        beginTest ("Swing + step length helpers");
        expectWithinAbsoluteError (HybridEngine::stepLengthSamples (48000.0, 120.0), 6000.0, 1.0e-9);
        expectWithinAbsoluteError (HybridEngine::swingOffsetSamples (6000.0, 50.0), 0.0, 1.0e-9);
        expectWithinAbsoluteError (HybridEngine::swingOffsetSamples (6000.0, 75.0), 3000.0, 1.0e-9);
    }
};

//==============================================================================
class SequencerTests final : public juce::UnitTest
{
public:
    SequencerTests() : juce::UnitTest ("Sequencer + Mixer", "HEM") {}

    void runTest() override
    {
        beginTest ("Step 0 lands at pre-roll + latency");
        {
            HybridEngine e;
            prepareTransparent (e);
            e.setLaneSample (0, makeImpulse());
            e.setStep (0, 0, true);
            warmUp (e);
            setParam (e, pid::play, 1.0f);
            auto [l, r] = render (e, 4096);
            const double expected = HybridEngine::kSequencerPreRoll + e.getLimiterLatency();
            expectWithinAbsoluteError (centroid (l, 0, 2000), expected, 1.0e-3);
            double energy = 0.0; for (size_t i = 0; i < 2000; ++i) energy += l[i];
            expectWithinAbsoluteError (energy, 1.0, 1.0e-4);
        }

        beginTest ("Sub-sample accuracy at a fractional step length (97 BPM)");
        {
            HybridEngine e;
            prepareTransparent (e);
            setParam (e, pid::bpm, 97.0f);
            e.setLaneSample (0, makeImpulse());
            e.setStep (0, 1, true);   // odd step, swing 50% = straight
            warmUp (e);
            setParam (e, pid::play, 1.0f);
            const double bpm = e.getAPVTS().getRawParameterValue (pid::bpm)->load();
            const double stepLen = HybridEngine::stepLengthSamples (kFs, bpm);
            expect (std::abs (stepLen - std::round (stepLen)) > 0.01, "test needs a fractional step length");
            auto [l, r] = render (e, 16384);
            const double expected = stepLen + HybridEngine::kSequencerPreRoll + e.getLimiterLatency();
            expectWithinAbsoluteError (centroid (l, 0, 16384), expected, 1.0e-3);
        }

        beginTest ("Swing delays odd steps");
        {
            HybridEngine e;
            prepareTransparent (e);
            setParam (e, pid::swing, 66.0f);
            e.setLaneSample (0, makeImpulse());
            e.setStep (0, 1, true);
            warmUp (e);
            setParam (e, pid::play, 1.0f);
            const double swing = e.getAPVTS().getRawParameterValue (pid::swing)->load();
            const double stepLen = HybridEngine::stepLengthSamples (kFs, 120.0);
            auto [l, r] = render (e, 16384);
            const double expected = stepLen + HybridEngine::swingOffsetSamples (stepLen, swing)
                                  + HybridEngine::kSequencerPreRoll + e.getLimiterLatency();
            expectWithinAbsoluteError (centroid (l, 0, 16384), expected, 1.0e-3);
        }

        beginTest ("Choke group silences the choked lane within the micro-fade");
        {
            HybridEngine e;
            prepareTransparent (e);
            e.setLaneSample (0, makeConstant (0.5f, (int) kFs));   // 1 s sustained
            e.setLaneSample (1, makeImpulse());
            setParam (e, pid::laneChoke (0), 1.0f);
            setParam (e, pid::laneChoke (1), 1.0f);
            e.setStep (0, 0, true);
            e.setStep (1, 4, true);
            warmUp (e);
            setParam (e, pid::play, 1.0f);
            auto [l, r] = render (e, 48000);
            const int lat = e.getLimiterLatency() + HybridEngine::kSequencerPreRoll;
            const int chokeAt = 4 * 6000 + lat;
            const int fade = (int) std::lround (HybridEngine::kFadeMs * 0.001 * kFs);
            expectWithinAbsoluteError (l[(size_t) (chokeAt - 100)], 0.5f, 1.0e-4f);
            double residue = 0.0;
            for (int i = chokeAt + fade + 4; i < chokeAt + 5000; ++i) residue += std::abs (l[(size_t) i]);
            expectWithinAbsoluteError (residue, 0.0, 1.0e-6);
        }

        beginTest ("Solo mutes non-soloed lanes; mute silences");
        {
            HybridEngine e;
            prepareTransparent (e);
            e.setLaneSample (0, makeConstant (0.25f, 20000));
            e.setLaneSample (1, makeConstant (0.5f, 20000));
            e.setStep (0, 0, true);
            e.setStep (1, 0, true);
            setParam (e, pid::laneSolo (1), 1.0f);
            warmUp (e);
            setParam (e, pid::play, 1.0f);
            auto [l, r] = render (e, 8192);
            expectWithinAbsoluteError (l[4000], 0.5f, 1.0e-4f);

            setParam (e, pid::laneMute (1), 1.0f);
            auto [l2, r2] = render (e, 8192);   // 20 ms smoother -> silent after ~960 samples
            expectWithinAbsoluteError (l2[4000], 0.0f, 1.0e-6f);
        }

        beginTest ("Stem lanes are sample-aligned (hard-panned twins)");
        {
            HybridEngine e;
            prepareTransparent (e);
            auto stem = makeRamp (30000);
            e.setLaneSample (2, stem);
            e.setLaneSample (7, stem);
            setParam (e, pid::laneMode (2), 1.0f);
            setParam (e, pid::laneMode (7), 1.0f);
            setParam (e, pid::lanePan (2), -1.0f);
            setParam (e, pid::lanePan (7), 1.0f);
            warmUp (e);
            setParam (e, pid::play, 1.0f);
            auto [l, r] = render (e, 32768);
            double maxDiff = 0.0, energy = 0.0;
            for (size_t i = 0; i < l.size(); ++i) { maxDiff = juce::jmax (maxDiff, (double) std::abs (l[i] - r[i])); energy += std::abs (l[i]); }
            expect (energy > 100.0, "stems produced no audio");
            expectWithinAbsoluteError (maxDiff, 0.0, 1.0e-6);
            const int lat = e.getLimiterLatency() + HybridEngine::kSequencerPreRoll;
            expectWithinAbsoluteError ((double) l[(size_t) (lat + 1000)], 1.41421356 * stem->getBuffer().getSample (0, 1000), 1.0e-4);
        }

        beginTest ("Tune +12 st doubles playback rate");
        {
            HybridEngine e;
            prepareTransparent (e);
            e.setLaneSample (0, makeConstant (0.3f, 2000));
            setParam (e, pid::laneTune (0), 12.0f);
            e.setStep (0, 0, true);
            warmUp (e);
            setParam (e, pid::play, 1.0f);
            auto [l, r] = render (e, 4096);
            int nonZero = 0;
            for (size_t i = 0; i < 4096; ++i) if (std::abs (l[i]) > 1.0e-4f) ++nonZero;
            expect (std::abs (nonZero - 1000) <= 3, "expected ~1000 samples, got " + juce::String (nonZero));
        }
    }
};

//==============================================================================
class AllocationTests final : public juce::UnitTest
{
public:
    AllocationTests() : juce::UnitTest ("Audio Thread Allocation", "HEM") {}

    void runTest() override
    {
        beginTest ("processBlock performs zero heap allocations under full load");

        HybridEngine e;
        e.prepareToPlay (kFs, kBlock);
        for (int lane = 0; lane < kNumLanes; ++lane)
        {
            e.setLaneSample (lane, makeRamp (4000 + lane * 100));
            e.setLanePattern (lane, 0x55555555u >> (lane % 3));
        }
        setParam (e, pid::laneMode (12), 1.0f);       // one stem lane
        setParam (e, pid::laneChoke (0), 2.0f);
        setParam (e, pid::laneChoke (1), 2.0f);
        setParam (e, pid::bpm, 240.0f);
        setParam (e, pid::swing, 62.0f);
        setParam (e, pid::play, 1.0f);
        setParam (e, pid::clipEnable, 1.0f);
        setParam (e, pid::clipOversampling, 2.0f);   // 4x
        setParam (e, pid::clipDrive, 9.0f);

        juce::AudioBuffer<float> buf (2, kBlock);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, HybridEngine::kMidiNoteBase + 3, (juce::uint8) 100), 17);
        midi.addEvent (juce::MidiMessage::controllerEvent (1, 74, 90), 40);
        auto replacement = makeRamp (9000);
        e.getAPVTS().getParameter (pid::eqLowGain)->setValueNotifyingHost (0.8f);

        // warm (first-touch) pass outside tracking
        e.processBlock (buf, midi);

        e.startMidiLearn (e.getParameterIndex (pid::compThresh));
        e.triggerLaneFromUI (5);
        e.setLaneSample (4, replacement);   // message-thread side allocations happen here, before tracking

        // Only processBlock() itself is tracked; the parameter toggles below are
        // message-thread work and are deliberately outside the tracked window.
        int allocations = 0;
        for (int i = 0; i < 400; ++i)
        {
            if (i == 200) setParam (e, pid::play, 0.0f);    // stop -> fades
            if (i == 220) setParam (e, pid::play, 1.0f);    // restart
            if (i == 100) setParam (e, pid::clipOversampling, 1.0f);   // 4x -> 2x crossfade
            if (i == 150) setParam (e, pid::clipMode, 0.0f);           // soft -> hard
            if (i == 250) setParam (e, pid::clipOversampling, 0.0f);   // -> 1x
            if (i == 300) setParam (e, pid::clipEnable, 0.0f);         // -> dry
            if (i == 350) setParam (e, pid::clipEnable, 1.0f);         // -> back on
            hemtest::beginTracking();
            e.processBlock (buf, midi);
            allocations += hemtest::endTracking();
        }

        expectEquals (allocations, 0, "audio thread allocated");
        expect (e.findMidiMappingFor (e.getParameterIndex (pid::compThresh)) == 74, "MIDI learn did not bind CC74 on ch1");
    }
};

//==============================================================================
class ParameterWiringTests final : public juce::UnitTest
{
public:
    ParameterWiringTests() : juce::UnitTest ("APVTS Wiring", "HEM") {}

    void runTest() override
    {
        HybridEngine e;
        auto& apvts = e.getAPVTS();

        beginTest ("Every parameter ID resolves");
        juce::StringArray ids { pid::play, pid::loop, pid::bpm, pid::swing,
                                pid::eqLowFreq, pid::eqLowGain, pid::eqMid1Freq, pid::eqMid1Gain, pid::eqMid1Q,
                                pid::eqMid2Freq, pid::eqMid2Gain, pid::eqMid2Q, pid::eqHighFreq, pid::eqHighGain, pid::eqBypass,
                                pid::compThresh, pid::compRatio, pid::compAttack, pid::compRelease, pid::compKnee,
                                pid::compMakeup, pid::compMix, pid::compBypass,
                                pid::masterDrive, pid::limCeiling, pid::limRelease, pid::limBypass,
                                pid::clipEnable, pid::clipMode, pid::clipDrive, pid::clipCeiling, pid::clipOversampling };
        for (int i = 0; i < kNumLanes; ++i)
            ids.addArray ({ pid::laneGain (i), pid::lanePan (i), pid::laneTune (i), pid::laneMute (i),
                            pid::laneSolo (i), pid::laneChoke (i), pid::laneMode (i) });
        // SUNO FIX (2.0.8): 7 amounts + bypass per lane, 5 global switches
        for (int i = 0; i < kNumLanes; ++i)
        {
            for (int s = 0; s < sunofix::kNumStages; ++s)
                ids.add (sunofix::id::amount (i, s));
            ids.add (sunofix::id::laneBypass (i));
        }
        ids.addArray ({ sunofix::id::compare, sunofix::id::listen, sunofix::id::capture, sunofix::id::laneLock, sunofix::id::selected });
        // BEAT FORGE (2.0.9): per track level / pan / mute / solo / lock / sends / 5 knobs (+ sound type on melodic tracks), globals
        for (int t = 0; t < beatforge::kTracks; ++t)
        {
            ids.addArray ({ beatforge::id::level (t), beatforge::id::pan (t), beatforge::id::mute (t), beatforge::id::solo (t),
                            beatforge::id::lock (t), beatforge::id::rev (t), beatforge::id::dly (t) });
            if (! beatforge::typeChoices (t).isEmpty()) ids.add (beatforge::id::type (t));
            for (int k = 0; k < beatforge::kKnobs; ++k) ids.add (beatforge::id::knob (t, k));
        }
        ids.addArray ({ beatforge::id::on, beatforge::id::master, beatforge::id::revSize, beatforge::id::revTone, beatforge::id::dlyTime,
                        beatforge::id::dlyFb, beatforge::id::genre, beatforge::id::key, beatforge::id::scale, beatforge::id::bars,
                        beatforge::id::density, beatforge::id::variation, beatforge::id::humanize, beatforge::id::setTempo });
        // SONG FORGE (2.1.0): ACE-Step song maker settings
        ids.addArray ({ songforge::id::seconds, songforge::id::bpm, songforge::id::key, songforge::id::timeSig,
                        songforge::id::language, songforge::id::takes, songforge::id::smart, songforge::id::instrumental });
        for (auto& id : ids)
        {
            expect (apvts.getParameter (id) != nullptr, "missing " + id);
            expect (apvts.getRawParameterValue (id) != nullptr, "no raw atomic for " + id);
        }
        int moduleParams = kRackSlots;
        for (const auto& m : moduleRegistry())
            if (m.create) moduleParams += (int) m.params.size();
        expectEquals ((int) e.getParameters().size(), ids.size() + moduleParams, "unexpected extra/missing parameters");

        beginTest ("SliderAttachment drives the audio atomic both ways");
        {
            juce::Slider s;
            juce::AudioProcessorValueTreeState::SliderAttachment a (apvts, pid::laneGain (3), s);
            s.setValue (-6.0, juce::sendNotificationSync);
            expectWithinAbsoluteError (apvts.getRawParameterValue (pid::laneGain (3))->load(), -6.0f, 0.02f);
            setParam (e, pid::laneGain (3), 3.0f);
            expectWithinAbsoluteError ((float) s.getValue(), 3.0f, 0.02f);
        }

        beginTest ("ButtonAttachment");
        {
            juce::ToggleButton b;
            juce::AudioProcessorValueTreeState::ButtonAttachment a (apvts, pid::laneMute (5), b);
            b.setToggleState (true, juce::sendNotificationSync);
            expectEquals (apvts.getRawParameterValue (pid::laneMute (5))->load(), 1.0f);
        }

        beginTest ("ComboBoxAttachment");
        {
            juce::ComboBox c;
            c.addItemList (chokeChoices(), 1);
            juce::AudioProcessorValueTreeState::ComboBoxAttachment a (apvts, pid::laneChoke (2), c);
            c.setSelectedItemIndex (3, juce::sendNotificationSync);
            expectEquals (apvts.getRawParameterValue (pid::laneChoke (2))->load(), 3.0f);
        }

        beginTest ("MIDI learn -> CC -> parameter on the message thread");
        {
            e.prepareToPlay (kFs, kBlock);
            const int idx = e.getParameterIndex (pid::laneGain (0));
            e.startMidiLearn (idx);
            juce::AudioBuffer<float> buf (2, kBlock);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::controllerEvent (2, 7, 127), 0);
            e.processBlock (buf, midi);
            expectEquals (e.getMidiLearnTarget(), -1);
            expectEquals (e.findMidiMappingFor (idx), 1 * 128 + 7);
            e.dispatchMidiParameterChanges();
            expectWithinAbsoluteError (apvts.getRawParameterValue (pid::laneGain (0))->load(), 12.0f, 0.01f);

            auto saved = e.getMidiMapState();
            e.setMidiMapState (juce::ValueTree ("MIDIMAP"));
            expectEquals (e.findMidiMappingFor (idx), -1);
            e.setMidiMapState (saved);
            expectEquals (e.findMidiMappingFor (idx), 1 * 128 + 7);
        }

        beginTest ("Pattern bitmask API");
        e.clearPattern();
        e.setStep (4, 31, true);
        e.toggleStep (4, 0);
        expectEquals ((juce::int64) e.getLanePattern (4), (juce::int64) 0x80000001u);
        e.toggleStep (4, 0);
        expect (! e.getStep (4, 0));
    }
};

//==============================================================================
class ProjectAndExportTests final : public juce::UnitTest
{
public:
    ProjectAndExportTests() : juce::UnitTest ("Project + Export", "HEM") {}

    void runTest() override
    {
        auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("hem_tests_" + juce::String (juce::Time::currentTimeMillis()));
        dir.createDirectory();

        // a real WAV on disk for the sample paths
        auto wavFile = dir.getChildFile ("kick.wav");
        {
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::OutputStream> os = std::make_unique<juce::FileOutputStream> (wavFile);
            auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (kFs).withNumChannels (1).withBitsPerSample (24));
            juce::AudioBuffer<float> b (1, 4800);
            for (int i = 0; i < 4800; ++i) b.setSample (0, i, 0.8f * std::sin ((float) i * 0.05f) * (1.0f - (float) i / 4800.0f));
            w->writeFromAudioSampleBuffer (b, 0, 4800);
        }

        beginTest ("Decode WAV");
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        juce::String err;
        auto decoded = SampleLoader::decode (fm, wavFile, err);
        expect (decoded != nullptr, err);
        if (decoded == nullptr) return;
        expectEquals (decoded->getNumFrames(), 4800);

        beginTest (".hemproj round-trip");
        {
            HybridEngine a;
            SampleLoader la (a);
            ProjectManager pa (a, la);
            a.setLaneSample (6, decoded);
            setParam (a, pid::laneGain (6), -7.5f);
            setParam (a, pid::bpm, 133.0f);
            setParam (a, pid::laneChoke (6), 2.0f);
            a.setLanePattern (6, 0xF00F0F0Fu);
            {
                juce::ValueTree map ("MIDIMAP");
                map.appendChild (juce::ValueTree ("MAP", { { "channel", 0 }, { "cc", 21 }, { "param", juce::String (pid::bpm) } }), nullptr);
                a.setMidiMapState (map);
            }

            auto proj = dir.getChildFile ("song.hemproj");
            juce::String e1;
            expect (pa.saveTo (proj, e1), e1);

            auto xml = juce::XmlDocument::parse (proj);
            expect (xml != nullptr && xml->hasTagName (ProjectManager::kRootTag));
            auto tree = juce::ValueTree::fromXml (*xml);
            auto laneTree = tree.getChildWithName ("SAMPLES").getChild (0);
            expectEquals ((int) laneTree["index"], 6);
            expectEquals (laneTree["relative"].toString(), juce::String ("kick.wav"));
            expect (ProjectManager::resolveSamplePath ("kick.wav", "", proj) == wavFile, "relative path did not resolve");
            expect (ProjectManager::resolveSamplePath ("nope.wav", wavFile.getFullPathName(), proj) == wavFile, "absolute fallback did not resolve");

            HybridEngine b;
            SampleLoader lb (b);
            ProjectManager pb (b, lb);
            juce::String e2;
            expect (pb.applyProjectTree (tree, proj, e2), e2);
            expectWithinAbsoluteError (b.getAPVTS().getRawParameterValue (pid::laneGain (6))->load(), -7.5f, 0.01f);
            expectWithinAbsoluteError (b.getAPVTS().getRawParameterValue (pid::bpm)->load(), 133.0f, 0.01f);
            expectEquals (b.getAPVTS().getRawParameterValue (pid::laneChoke (6))->load(), 2.0f);
            expectEquals ((juce::int64) b.getLanePattern (6), (juce::int64) 0xF00F0F0Fu);
            expectEquals (b.findMidiMappingFor (b.getParameterIndex (pid::bpm)), 21);
            expectEquals (b.getAPVTS().getRawParameterValue (pid::play)->load(), 0.0f);
        }

        for (int bits : { 16, 24, 32 })
        {
            beginTest ("Offline WAV export " + juce::String (bits) + "-bit");
            HybridEngine live;
            live.setLaneSample (0, decoded);
            live.setLanePattern (0, 0x11111111u);
            setParam (live, pid::masterDrive, 18.0f);   // force the limiter to work
            setParam (live, pid::limCeiling, -1.0f);

            ExportOptions o;
            o.file = dir.getChildFile ("export" + juce::String (bits) + ".wav");
            o.bitDepth = bits;
            o.sampleRate = 44100.0;
            o.bars = 1;
            o.tailSeconds = 0.5;

            OfflineRenderer renderer (live, o);
            juce::String e3;
            double lastProgress = 0.0;
            expect (renderer.render ([&] (double p) { lastProgress = p; }, [] { return false; }, e3), e3);
            expectWithinAbsoluteError (lastProgress, 1.0, 1.0e-9);

            std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (o.file));
            expect (reader != nullptr);
            if (reader == nullptr) continue;
            expectEquals ((int) reader->bitsPerSample, bits);
            expectEquals ((int) reader->numChannels, 2);
            expectEquals ((juce::int64) reader->lengthInSamples, renderer.getLengthSamples() + (juce::int64) std::llround (0.5 * 44100.0));

            juce::AudioBuffer<float> back (2, (int) reader->lengthInSamples);
            reader->read (&back, 0, back.getNumSamples(), 0, true, true);
            const float ceiling = std::pow (10.0f, -1.0f / 20.0f);
            const float tolerance = bits == 16 ? 2.0f / 32768.0f : 1.0e-5f;
            expectLessOrEqual (back.getMagnitude (0, back.getNumSamples()), ceiling + tolerance);
            expectGreaterThan (back.getMagnitude (0, back.getNumSamples()), 0.5f);
        }

        beginTest ("Export cancellation removes partial output");
        {
            HybridEngine live;
            ExportOptions o;
            o.file = dir.getChildFile ("cancelled.wav");
            o.bars = 64;
            OfflineRenderer renderer (live, o);
            juce::String e4;
            int calls = 0;
            expect (! renderer.render ({}, [&] { return ++calls > 3; }, e4));
            expect (! o.file.existsAsFile());
        }

        dir.deleteRecursively();
    }
};

static LimiterTests limiterTests;
static DspMathTests dspMathTests;
static SequencerTests sequencerTests;
static AllocationTests allocationTests;
static ParameterWiringTests parameterWiringTests;
static ProjectAndExportTests projectAndExportTests;

//==============================================================================
class MicroClipperTests final : public juce::UnitTest
{
public:
    MicroClipperTests() : juce::UnitTest ("Micro-Clipper", "HEM") {}

    static void runClipper (MicroClipper& mc, std::vector<float>& l, std::vector<float>& r)
    {
        for (size_t off = 0; off < l.size(); off += kBlock)
        {
            const int n = (int) juce::jmin ((size_t) kBlock, l.size() - off);
            mc.process (l.data() + off, r.data() + off, n);
        }
    }

    static MicroClipper make (MicroClipper::Mode mode, int os, float driveDb, float ceilingDb, double fs = kFs)
    {
        MicroClipper mc;
        MicroClipper::Settings s;
        s.enabled = true; s.mode = mode; s.oversamplingIndex = os; s.driveDb = driveDb; s.ceilingDb = ceilingDb;
        mc.setSettings (s);          // set before prepare so the path starts active (no fade-in)
        mc.prepare (fs, kBlock);
        mc.setSettings (s);
        return mc;
    }

    /** Energy (dB, relative to the fundamental) of everything that is not DC, f0 or a true harmonic. */
    static double aliasEnergyDb (const std::vector<float>& x, int f0Bin)
    {
        constexpr int order = 15, N = 1 << order;
        juce::dsp::FFT fft (order);
        std::vector<float> w ((size_t) N * 2, 0.0f);
        const size_t start = x.size() - (size_t) N;
        for (int i = 0; i < N; ++i)
        {
            const float hann = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) N);
            w[(size_t) i] = x[start + (size_t) i] * hann;
        }
        fft.performFrequencyOnlyForwardTransform (w.data());
        double fundamental = 0.0, other = 0.0;
        for (int b = 4; b < N / 2; ++b)
        {
            const double p = (double) w[(size_t) b] * w[(size_t) b];
            const int k = (b + f0Bin / 2) / f0Bin;   // nearest harmonic number
            if (std::abs (b - f0Bin) <= 3) fundamental += p;
            else if (k > 1 && std::abs (b - k * f0Bin) <= 3) {}   // true harmonic: not alias
            else other += p;
        }
        return 10.0 * std::log10 (other / fundamental);
    }

    void runTest() override
    {
        beginTest ("Static curves");
        {
            const float c = 0.9f;
            expectEquals (MicroClipper::hardClip (2.0f, c), c);
            expectEquals (MicroClipper::hardClip (-2.0f, c), -c);
            expectEquals (MicroClipper::softClip (0.5f, c), 0.5f);                 // below knee: identity
            expectEquals (MicroClipper::softClip (-0.6f, c), -0.6f);
            const float k = MicroClipper::kKneeRatio * c;
            expectWithinAbsoluteError (MicroClipper::softClip (k + 1.0e-4f, c), k + 1.0e-4f, 1.0e-6f);   // C1 at knee
            float prev = 0.0f;
            bool monotonic = true, bounded = true;
            for (int i = 0; i <= 20000; ++i)
            {
                const float y = MicroClipper::softClip ((float) i * 0.001f, c);
                monotonic = monotonic && y >= prev;
                bounded = bounded && y <= c;
                prev = y;
            }
            expect (monotonic, "soft curve not monotonic");
            expect (bounded, "soft curve exceeded ceiling");
        }

        const char* osNames[] = { "1x", "2x", "4x" };
        for (int os = 0; os < 3; ++os)
            for (auto mode : { MicroClipper::Mode::hard, MicroClipper::Mode::soft })
            {
                beginTest (juce::String ("Ceiling holds: ") + (mode == MicroClipper::Mode::hard ? "hard " : "soft ") + osNames[os]);
                auto mc = make (mode, os, 12.0f, -1.0f);
                const float ceiling = std::pow (10.0f, -1.0f / 20.0f);
                juce::Random rng (99);
                std::vector<float> l (48000), r (48000);
                for (size_t i = 0; i < l.size(); ++i)
                {
                    const float t = (float) i / (float) kFs;
                    l[i] = 0.8f * std::sin (juce::MathConstants<float>::twoPi * 9500.0f * t) + (rng.nextFloat() - 0.5f) * 0.6f;
                    r[i] = 0.8f * std::sin (juce::MathConstants<float>::twoPi * 13700.0f * t) + (rng.nextFloat() - 0.5f) * 0.6f;
                }
                runClipper (mc, l, r);
                float peak = 0.0f;
                bool finite = true;
                for (size_t i = 0; i < l.size(); ++i)
                {
                    peak = juce::jmax (peak, std::abs (l[i]), std::abs (r[i]));
                    finite = finite && std::isfinite (l[i]) && std::isfinite (r[i]);
                }
                expect (finite, "non-finite output");
                expectLessOrEqual (peak, ceiling + 1.0e-6f);
            }

        beginTest ("1x soft below knee is bit-transparent with zero delay");
        {
            auto mc = make (MicroClipper::Mode::soft, 0, 0.0f, 0.0f);
            std::vector<float> l (4096), r (4096);
            for (size_t i = 0; i < l.size(); ++i) l[i] = r[i] = 0.3f * std::sin ((float) i * 0.05f);
            auto ref = l;
            runClipper (mc, l, r);
            double maxErr = 0.0;
            for (size_t i = 0; i < l.size(); ++i) maxErr = juce::jmax (maxErr, (double) std::abs (l[i] - ref[i]));
            expectWithinAbsoluteError (maxErr, 0.0, 1.0e-7);
        }

        for (int os = 1; os < 3; ++os)
        {
            beginTest (juce::String ("Oversampled ") + osNames[os] + " below knee: level-transparent, group delay measured");
            auto mc = make (MicroClipper::Mode::soft, os, 0.0f, 0.0f);
            std::vector<float> l (48000), r (48000);
            for (size_t i = 0; i < l.size(); ++i) l[i] = r[i] = 0.25f * std::sin (juce::MathConstants<float>::twoPi * 1000.0f * (float) i / (float) kFs);
            runClipper (mc, l, r);
            double sumIn = 0.0, sumOut = 0.0;
            for (size_t i = 24000; i < l.size(); ++i)
            {
                const double in = 0.25 * std::sin (juce::MathConstants<double>::twoPi * 1000.0 * (double) i / kFs);
                sumIn += in * in; sumOut += (double) l[i] * l[i];
            }
            const double levelDb = 10.0 * std::log10 (sumOut / sumIn);
            expectWithinAbsoluteError (levelDb, 0.0, 0.05);

            auto mc2 = make (MicroClipper::Mode::soft, os, 0.0f, 0.0f);
            std::vector<float> il (2048, 0.0f), ir (2048, 0.0f);
            il[100] = ir[100] = 0.05f;
            runClipper (mc2, il, ir);
            const double delay = centroid (il, 0, il.size()) - 100.0;
            logMessage ("    measured group delay (impulse centroid) " + juce::String (osNames[os]) + ": " + juce::String (delay, 3) + " samples @ 48 kHz");
            expect (delay >= -0.01 && delay < 8.0, "group delay out of expected range: " + juce::String (delay));
        }

        beginTest ("4x oversampling reduces aliasing of heavy hard clipping (program-range frequencies)");
        {
            constexpr int N = 1 << 15;
            for (int f0Bin : { 137, 273 })   // ~201 Hz and ~400 Hz: non-integer ratio to fs, so aliases are measurable
            {
                const double f0 = (double) f0Bin * kFs / N;
                double alias[3] {};
                float peak4x = 0.0f;
                for (int os : { 0, 2 })
                {
                    auto mc = make (MicroClipper::Mode::hard, os, 12.0f, -0.1f);
                    std::vector<float> l ((size_t) N * 2), r ((size_t) N * 2);
                    for (size_t i = 0; i < l.size(); ++i)
                        l[i] = r[i] = (float) (0.9 * std::sin (juce::MathConstants<double>::twoPi * f0 * (double) i / kFs));
                    runClipper (mc, l, r);
                    alias[os] = aliasEnergyDb (l, f0Bin);
                    if (os == 2) for (auto v : l) peak4x = juce::jmax (peak4x, std::abs (v));
                }
                logMessage ("    " + juce::String (f0, 0) + " Hz, +12 dB hard: alias 1x " + juce::String (alias[0], 1) + " dB, 4x "
                            + juce::String (alias[2], 1) + " dB, improvement " + juce::String (alias[0] - alias[2], 1) + " dB");
                expectGreaterThan (alias[0] - alias[2], 12.0);
                expectLessOrEqual (peak4x, std::pow (10.0f, -0.1f / 20.0f) + 1.0e-6f);
            }
        }

        beginTest ("Extreme HF clipping: ceiling still guaranteed (alias benefit documented, clamp-limited)");
        {
            constexpr int N = 1 << 15;
            const int f0Bin = 4779;   // 7000.5 Hz full-scale square-ish clipping
            const double f0 = (double) f0Bin * kFs / N;
            double alias[3] {};
            for (int os : { 0, 2 })
            {
                auto mc = make (MicroClipper::Mode::hard, os, 12.0f, -0.1f);
                std::vector<float> l ((size_t) N * 2), r ((size_t) N * 2);
                for (size_t i = 0; i < l.size(); ++i)
                    l[i] = r[i] = (float) (0.9 * std::sin (juce::MathConstants<double>::twoPi * f0 * (double) i / kFs));
                runClipper (mc, l, r);
                alias[os] = aliasEnergyDb (l, f0Bin);
                float peak = 0.0f;
                for (auto v : l) peak = juce::jmax (peak, std::abs (v));
                expectLessOrEqual (peak, std::pow (10.0f, -0.1f / 20.0f) + 1.0e-6f);
            }
            logMessage ("    7 kHz, +12 dB hard: alias 1x " + juce::String (alias[0], 1) + " dB, 4x " + juce::String (alias[2], 1) + " dB (safety clamp active)");
        }

        beginTest ("Path switching under load stays finite and bounded");
        {
            MicroClipper mc;
            MicroClipper::Settings s;
            s.enabled = true; s.driveDb = 10.0f; s.ceilingDb = -0.5f;
            mc.setSettings (s);          // ceiling known before prepare -> no ramp from the default
            mc.prepare (kFs, kBlock);
            const float ceiling = std::pow (10.0f, -0.5f / 20.0f);
            std::vector<float> l (kBlock), r (kBlock);
            float peak = 0.0f;
            bool finite = true;
            for (int b = 0; b < 600; ++b)
            {
                s.oversamplingIndex = (b / 7) % 3;
                s.mode = (b / 11) % 2 == 0 ? MicroClipper::Mode::hard : MicroClipper::Mode::soft;
                s.enabled = (b / 23) % 4 != 3;
                mc.setSettings (s);
                for (int i = 0; i < kBlock; ++i)
                    l[(size_t) i] = r[(size_t) i] = 0.7f * std::sin ((float) (b * kBlock + i) * 0.31f);
                mc.process (l.data(), r.data(), kBlock);
                for (int i = 0; i < kBlock; ++i)
                {
                    finite = finite && std::isfinite (l[(size_t) i]);
                    if (s.enabled) peak = juce::jmax (peak, std::abs (l[(size_t) i]));
                }
            }
            expect (finite);
            expectLessOrEqual (peak, juce::jmax (ceiling, 0.7f) + 1.0e-5f);
        }

        beginTest ("Engine latency unchanged with clipper on (no buffering)");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            const int base = e.getLatencySamples();
            setParam (e, pid::clipEnable, 1.0f);
            setParam (e, pid::clipOversampling, 2.0f);
            e.prepareToPlay (kFs, kBlock);
            expectEquals (e.getLatencySamples(), base);
        }
    }
};

static MicroClipperTests microClipperTests;

//==============================================================================
class FileRoutingTests final : public juce::UnitTest
{
public:
    FileRoutingTests() : juce::UnitTest ("Open / Drop / MIDI import", "HEM") {}

    static juce::MidiFile makeMidi (int tpq, const std::vector<std::pair<double, int>>& notes, double bpm)
    {
        juce::MidiMessageSequence seq;
        if (bpm > 0.0) seq.addEvent (juce::MidiMessage::tempoMetaEvent ((int) std::lround (60.0e6 / bpm)), 0.0);
        for (auto& [tick, pitch] : notes)
        {
            seq.addEvent (juce::MidiMessage::noteOn (10, pitch, (juce::uint8) 100), tick);
            seq.addEvent (juce::MidiMessage::noteOff (10, pitch), tick + tpq / 8.0);
        }
        seq.updateMatchedPairs();
        juce::MidiFile mf;
        mf.setTicksPerQuarterNote (tpq);
        mf.addTrack (seq);
        return mf;
    }

    void runTest() override
    {
        using namespace hem::routing;
        const juce::File dir = juce::File::getSpecialLocation (juce::File::tempDirectory);
        auto f = [&] (const char* n) { return dir.getChildFile (n); };
        std::array<bool, hem::kNumLanes> none {};

        beginTest ("Classification and Open-dialog filter include audio, MIDI and projects");
        expect (classify (f ("Beat.WAV")) == Kind::audio);
        for (auto* n : { "a.wav", "a.aif", "a.aiff", "a.flac", "a.ogg", "a.mp3" }) expect (classify (f (n)) == Kind::audio, n);
        for (auto* n : { "a.mid", "a.MIDI", "a.smf" }) expect (classify (f (n)) == Kind::midi, n);
        expect (classify (f ("Song.hemproj")) == Kind::project);
        expect (classify (f ("notes.txt")) == Kind::other);
        for (auto* w : { "*.hemproj", "*.wav", "*.mp3", "*.flac", "*.mid", "*.midi" })
            expect (openWildcard().contains (w), juce::String ("filter missing ") + w);

        beginTest ("Audio fills free lanes in order, skipping occupied ones; MIDI picked out");
        auto occ = none; occ[0] = true; occ[2] = true;
        auto p = plan ({ f ("kick.wav"), f ("beat.mid"), f ("snare.mp3"), f ("hat.flac"), f ("other.mid") }, occ);
        expect (p.project == juce::File());
        expect (p.midi == f ("beat.mid"));
        expectEquals ((int) p.loads.size(), 3);
        expectEquals (p.loads[0].first, 1); expect (p.loads[0].second == f ("kick.wav"));
        expectEquals (p.loads[1].first, 3); expectEquals (p.loads[2].first, 4);
        expectEquals (p.ignored.size(), 1);   // the second MIDI file
        expect (p.overflow.isEmpty());

        beginTest ("Overflow when every lane is taken; non-audio ignored");
        auto full = none; full.fill (true); full[12] = false;
        p = plan ({ f ("a.wav"), f ("b.wav"), f ("readme.txt") }, full);
        expectEquals ((int) p.loads.size(), 1); expectEquals (p.loads[0].first, 12);
        expectEquals (p.overflow.size(), 1); expect (p.overflow[0] == f ("b.wav"));
        expectEquals (p.ignored.size(), 1);

        beginTest ("A project in the selection opens alone");
        p = plan ({ f ("a.wav"), f ("Song.hemproj"), f ("b.mp3") }, none);
        expect (p.project == f ("Song.hemproj"));
        expect (p.loads.empty() && p.midi == juce::File());
        expectEquals (p.ignored.size(), 2);

        beginTest ("The loader can decode every audio format the dialog offers (MP3 enabled)");
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        for (auto* ext : { ".wav", ".aiff", ".flac", ".ogg", ".mp3" })
            expect (fm.findFormatForFileExtension (ext) != nullptr, juce::String ("no reader for ") + ext);
        {
            // a real MP3 (1 s, 440 Hz, stereo, 44.1 kHz, made with ffmpeg) decodes through the app's loader
            juce::String err;
            auto mp3 = SampleLoader::decode (fm, juce::File (HEM_SOURCE_DIR).getChildFile ("Tests/data/tone440.mp3"), err);
            expect (mp3 != nullptr, "MP3 decode failed: " + err);
            if (mp3 != nullptr)
            {
                expectEquals (mp3->getNumChannels(), 2);
                expectWithinAbsoluteError (mp3->getSourceRate(), 44100.0, 0.5);
                expectWithinAbsoluteError ((double) mp3->getNumFrames() / 44100.0, 1.0, 0.1);
                // ffmpeg volumedetect on this file: max_volume -27.5 dB (0.042)
                expectWithinAbsoluteError ((double) mp3->getBuffer().getMagnitude (0, 0, mp3->getNumFrames()), 0.042, 0.004);
            }
        }

        beginTest ("Long files auto-switch to STEM; STEM plays with no steps lit, SEQ with an empty pattern is silent");
        {
            expect (! shouldAutoStem (0.5) && ! shouldAutoStem (8.0) && shouldAutoStem (8.01) && shouldAutoStem (152.8));
            juce::AudioBuffer<float> audio (2, 48000 * 10);
            for (int i = 0; i < audio.getNumSamples(); ++i)
                audio.setSample (0, i, 0.25f * std::sin (0.05f * (float) i)), audio.setSample (1, i, audio.getSample (0, i));
            hem::SampleData::Ptr stem (new hem::SampleData (std::move (audio), 48000.0, {}));
            auto rmsDb = [] (hem::HybridEngine& e)
            {
                juce::AudioBuffer<float> b (2, 512); juce::MidiBuffer m; double sum = 0; int n = 0;
                for (int i = 0; i < 200; ++i) { e.processBlock (b, m); for (int k = 0; k < 512; ++k) { sum += b.getSample (0, k) * b.getSample (0, k); ++n; } }
                return 20.0 * std::log10 (std::sqrt (sum / n) + 1.0e-12);
            };
            for (int mode = 0; mode < 2; ++mode)
            {
                hem::HybridEngine e;
                e.prepareToPlay (48000.0, 512);
                e.setLaneSample (0, stem);
                auto* pm = e.getAPVTS().getParameter (hem::pid::laneMode (0)); pm->setValueNotifyingHost ((float) mode);
                auto* pp = e.getAPVTS().getParameter (hem::pid::play); pp->setValueNotifyingHost (1.0f);
                const double level = rmsDb (e);
                logMessage (juce::String ("    ") + (mode == 0 ? "SEQ, no steps: " : "STEM: ") + juce::String (level, 1) + " dBFS");
                if (mode == 0) expectLessThan (level, -120.0);
                else           expectGreaterThan (level, -30.0);
            }
        }

        beginTest ("MIDI drum map: notes 36-48 land on lanes 1-13, 16ths quantised, tempo read");
        {
            const int tpq = 480, s16 = 120;
            auto mf = makeMidi (tpq, { { 0.0, 36 }, { 8.0 * s16, 36 }, { 4.0 * s16 + 7, 38 }, { 31.0 * s16, 42 }, { 32.0 * s16, 36 } }, 93.0);
            auto r = hem::midiimport::convert (mf);
            expect (r.ok, r.error);
            expect (r.usedDrumMap);
            expectEquals ((int) r.patterns[0], (int) ((1u << 0) | (1u << 8)));   // kick steps 1 and 9
            expectEquals ((int) r.patterns[2], (int) (1u << 4));                 // snare, 7 ticks late -> step 5
            expectEquals ((int) r.patterns[6], (int) (1u << 31));                // hat (42 -> lane 7) on step 32
            expectEquals (r.notesBeyondTwoBars, 1);                              // bar 3 downbeat
            expectWithinAbsoluteError (r.bpm, 93.0, 0.05);
        }

        beginTest ("MIDI off the drum map: distinct pitches lowest-first, extras beyond 13 reported");
        {
            std::vector<std::pair<double, int>> n;
            for (int i = 0; i < 15; ++i) n.push_back ({ i * 120.0, 60 + i });   // 15 pitches, one per 16th
            auto r = hem::midiimport::convert (makeMidi (480, n, 0.0));
            expect (r.ok, r.error);
            expect (! r.usedDrumMap);
            expectEquals ((int) r.patterns[0], 1);           // pitch 60 -> lane 1, step 1
            expectEquals ((int) r.patterns[12], 1 << 12);    // pitch 72 -> lane 13, step 13
            expectEquals (r.notesUnmapped, 2);
            expectEquals (r.bpm, 0.0);
        }

        beginTest ("MIDI file round trip through disk; empty / bad files are rejected with a message");
        {
            auto mid = dir.getNonexistentChildFile ("hem_import", ".mid");
            {
                juce::FileOutputStream os (mid);
                expect (makeMidi (96, { { 0.0, 36 }, { 48.0, 38 } }, 120.0).writeTo (os));
            }
            auto r = hem::midiimport::convertFile (mid);
            expect (r.ok, r.error);
            expectEquals ((int) r.patterns[0], 1); expectEquals ((int) r.patterns[2], 1 << 2);
            mid.deleteFile();
            auto bad = dir.getNonexistentChildFile ("hem_bad", ".mid");
            bad.replaceWithText ("not midi");
            expect (! hem::midiimport::convertFile (bad).ok);
            expect (hem::midiimport::convertFile (bad).error.isNotEmpty());
            bad.deleteFile();
            expect (! hem::midiimport::convert (makeMidi (480, {}, 120.0)).ok);
        }
    }
};
static FileRoutingTests fileRoutingTests;


//==============================================================================
class LoopTests final : public juce::UnitTest
{
public:
    LoopTests() : juce::UnitTest ("Transport Loop", "HEM") {}

    /** Stem with a single click at frame `at` in an otherwise silent file of `frames`. */
    static SampleData::Ptr clickStem (int frames, int at, double rate = kFs)
    {
        juce::AudioBuffer<float> b (1, frames);
        b.clear();
        b.setSample (0, at, 1.0f);
        return new SampleData (std::move (b), rate, {});
    }

    static std::vector<int> peaks (const std::vector<float>& x, float threshold)
    {
        std::vector<int> p;
        for (int i = 0; i < (int) x.size(); ++i)
            if (std::abs (x[(size_t) i]) > threshold && (p.empty() || i - p.back() > 50))
                p.push_back (i);
        return p;
    }

    void runTest() override
    {
        constexpr int frames = 3000;
        constexpr int songLen = frames + 2 + 2;   // stem end (frames + 2) + 2-sample pre-roll

        auto run = [&] (bool loop, bool offline, int block)
        {
            HybridEngine e;
            prepareTransparent (e, kFs, block);
            e.setLaneSample (0, clickStem (frames, 0));
            setParam (e, pid::laneMode (0), 1.0f);
            setParam (e, pid::loop, loop ? 1.0f : 0.0f);
            e.setNonRealtime (offline);
            render (e, (int) (kFs * 0.1), block);   // let the lane gain settle
            setParam (e, pid::play, 1.0f);
            return peaks (render (e, songLen * 4 + 1000, block).first, 0.5f);
        };

        beginTest ("LOOP on: the song restarts sample-exactly at the end of the longest stem, without pressing Play");
        for (int block : { 512, 64, 4096 })
        {
            const auto p = run (true, false, block);
            expectEquals ((int) p.size(), 5, "expected the click on every pass (block " + juce::String (block) + ")");
            for (size_t i = 1; i < p.size(); ++i)
                expectEquals (p[i] - p[i - 1], songLen, "loop period, block " + juce::String (block));
        }

        beginTest ("LOOP off: the song plays once");
        expectEquals ((int) run (false, false, 512).size(), 1);

        beginTest ("Export (offline render) ignores LOOP so the file holds the song once");
        expectEquals ((int) run (true, true, 512).size(), 1);

        beginTest ("Longest stem sets the loop; a shorter stem and a resampled stem restart with it");
        {
            HybridEngine e;
            prepareTransparent (e);
            e.setLaneSample (0, clickStem (frames, 0));
            e.setLaneSample (1, clickStem (1000, 500));            // shorter stem, click half-way
            e.setLaneSample (2, clickStem (2000, 0, 24000.0));     // 24 kHz: plays 2x slower -> (2000 + 2) / 0.5 + 2 = 4006, the longest
            for (int lane : { 0, 1, 2 }) setParam (e, pid::laneMode (lane), 1.0f);
            setParam (e, pid::loop, 1.0f);
            render (e, (int) (kFs * 0.1));
            setParam (e, pid::play, 1.0f);
            const auto p = peaks (render (e, 4006 * 3 + 40).first, 0.7f);
            // per pass: lane 0 / lane 2 click at 0, lane 1 click at +500 -> 2 peaks per pass
            expectEquals ((int) p.size(), 6);
            if (p.size() == 6)
            {
                expectEquals (p[2] - p[0], 4006);
                expectEquals (p[4] - p[2], 4006);
                expectEquals (p[1] - p[0], 500);
            }
        }

        beginTest ("Loop wrap allocates nothing on the audio thread");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            e.setLaneSample (0, makeRamp (3000));
            e.setLaneSample (1, makeRamp (700));
            setParam (e, pid::laneMode (0), 1.0f);
            setParam (e, pid::laneMode (1), 1.0f);
            e.setLanePattern (2, 0x11111111u);
            e.setLaneSample (2, makeRamp (500));
            setParam (e, pid::loop, 1.0f);
            setParam (e, pid::play, 1.0f);
            juce::AudioBuffer<float> buf (2, kBlock);
            juce::MidiBuffer midi;
            e.processBlock (buf, midi);
            int allocations = 0;
            for (int i = 0; i < 300; ++i)   // ~50 wraps
            {
                hemtest::beginTracking();
                e.processBlock (buf, midi);
                allocations += hemtest::endTracking();
            }
            expectEquals (allocations, 0);
        }
    }
};

static LoopTests loopTests;

//==============================================================================
class DisplayAndExportDefaultsTests final : public juce::UnitTest
{
public:
    DisplayAndExportDefaultsTests() : juce::UnitTest ("Display + Export Defaults", "HEM") {}

    void runTest() override
    {
        beginTest ("Master EQ frequencies display as Hz / kHz, not long decimals");
        {
            HybridEngine e;
            auto text = [&] (const char* id, float hz)
            {
                auto* p = e.getAPVTS().getParameter (id);
                return p->getText (p->convertTo0to1 (hz), 64);
            };
            expectEquals (text (pid::eqLowFreq, 80.0f), juce::String ("80.0 Hz"));
            expectEquals (text (pid::eqMid1Freq, 350.0f), juce::String ("350 Hz"));
            expectEquals (text (pid::eqMid2Freq, 3500.0f), juce::String ("3.50 kHz"));
            expectEquals (text (pid::eqHighFreq, 10000.0f), juce::String ("10.00 kHz"));
        }

        beginTest ("Export dialog defaults to 'Longest stem' only when a STEM lane holds audio");
        {
            HybridEngine e;
            e.prepareToPlay (kFs, kBlock);
            expect (! WavExportJob::hasLoadedStem (e), "empty project");
            e.setLaneSample (3, makeRamp (4000));
            expect (! WavExportJob::hasLoadedStem (e), "SEQ lane is not a stem");
            setParam (e, pid::laneMode (3), 1.0f);
            expect (WavExportJob::hasLoadedStem (e), "STEM lane with audio");
            setParam (e, pid::laneMode (3), 0.0f);
            setParam (e, pid::laneMode (5), 1.0f);   // STEM mode but empty lane
            expect (! WavExportJob::hasLoadedStem (e), "empty STEM lane");
        }
    }
};

static DisplayAndExportDefaultsTests displayAndExportDefaultsTests;

class ValueTextTests final : public juce::UnitTest
{
public:
    ValueTextTests() : juce::UnitTest ("Plugin Value Text", "HEM") {}
    void runTest() override
    {
        beginTest ("dB values near zero read 0.0 dB, never -0.0 dB");
        expectEquals (formatValue (-0.0001f, ParamSpec::Unit::db), juce::String ("0.0 dB"));
        expectEquals (formatValue (-0.04f, ParamSpec::Unit::db), juce::String ("0.0 dB"));
        expectEquals (formatValue (0.0f, ParamSpec::Unit::db), juce::String ("0.0 dB"));
        expectEquals (formatValue (1.5f, ParamSpec::Unit::db), juce::String ("+1.5 dB"));
        expectEquals (formatValue (-18.0f, ParamSpec::Unit::db), juce::String ("-18.0 dB"));
    }
};
static ValueTextTests valueTextTests;

class ValueTextRoundingTests final : public juce::UnitTest
{
public:
    ValueTextRoundingTests() : juce::UnitTest ("Value Text Rounding", "HEM") {}
    void runTest() override
    {
        beginTest ("Whole-number displays round instead of printing full precision (30.5339 % -> 31 %)");
        expectEquals (formatValue (30.5339f, ParamSpec::Unit::percent), juce::String ("31 %"));
        expectEquals (formatValue (250.347f, ParamSpec::Unit::hz), juce::String ("250 Hz"));
        expectEquals (formatValue (47.26f, ParamSpec::Unit::hz), juce::String ("47.3 Hz"));
        expectEquals (formatValue (150.62f, ParamSpec::Unit::ms), juce::String ("151 ms"));
        expectEquals (formatValue (37.04f, ParamSpec::Unit::ms), juce::String ("37.0 ms"));
        expectEquals (formatValue (7.00001f, ParamSpec::Unit::none), juce::String ("7"));

        beginTest ("Master EQ Hz text rounds off-grid values");
        HybridEngine e;
        auto* p = e.getAPVTS().getParameter (pid::eqMid1Freq);
        expectEquals (p->getText (p->convertTo0to1 (351.77f), 64), juce::String ("352 Hz"));
        auto* lo = e.getAPVTS().getParameter (pid::eqLowFreq);
        expectEquals (lo->getText (lo->convertTo0to1 (83.456f), 64), juce::String ("83.5 Hz"));
    }
};
static ValueTextRoundingTests valueTextRoundingTests;

//==============================================================================
// Faults found by the 2,375-control audit (docs/audit). Each test fails on the version before the fix.
class AuditEngineTests final : public juce::UnitTest
{
public:
    AuditEngineTests() : juce::UnitTest ("Audit fixes: engine and project", "HEM") {}

    static SampleData::Ptr tone (int frames, float amp = 0.5f, double freq = 997.0)
    {
        juce::AudioBuffer<float> b (1, frames);
        for (int i = 0; i < frames; ++i) b.setSample (0, i, amp * (float) std::sin (2.0 * juce::MathConstants<double>::pi * freq * i / kFs));
        return new SampleData (std::move (b), kFs, {});
    }
    static float peak (const std::vector<float>& x, size_t from)
    {
        float p = 0.0f;
        for (size_t i = from; i < x.size(); ++i) p = juce::jmax (p, std::abs (x[i]));
        return p;
    }

    void runTest() override
    {
        beginTest ("Audition plays a STEM lane from its start; STOP ends it");
        {
            HybridEngine e;
            prepareTransparent (e);
            e.setLaneSample (3, tone (96000));
            setParam (e, pid::laneMode (3), 1.0f);
            warmUp (e);
            e.triggerLaneFromUI (3);
            expectGreaterThan (peak (render (e, 12000).first, 4000), 0.4f, "nothing heard");
            e.stopAuditions();
            render (e, 4800);
            expectLessThan (peak (render (e, 4800).first, 0), 1.0e-4f, "still sounding after STOP");
        }

        beginTest ("The first milliseconds of an export are at full level");
        {
            HybridEngine live;
            setParam (live, pid::eqBypass, 1.0f); setParam (live, pid::compBypass, 1.0f);
            live.setLaneSample (0, tone (48000));
            setParam (live, pid::laneMode (0), 1.0f);
            ExportOptions o;
            o.file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("hem_first_ms.wav");
            o.sampleRate = kFs; o.bitDepth = 24; o.bars = 1; o.tailSeconds = 0.0;
            OfflineRenderer renderer (live, o);
            juce::String err;
            expect (renderer.render ([] (double) {}, [] { return false; }, err), err);
            juce::AudioFormatManager fm; fm.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> in (fm.createReaderFor (o.file));
            expect (in != nullptr);
            if (in != nullptr)
            {
                juce::AudioBuffer<float> b (2, 24000);
                in->read (&b, 0, 24000, 0, true, true);
                const float first = b.getMagnitude (0, 0, 240), later = b.getMagnitude (0, 12000, 240);
                logMessage ("first 5 ms " + juce::String (first, 4) + ", later " + juce::String (later, 4));
                expectWithinAbsoluteError (first / later, 1.0f, 0.02f);
            }
            in.reset();
            o.file.deleteFile();
        }

        beginTest ("Limiter: no peak between the samples goes over CEILING");
        {
            LookaheadLimiter lim;
            lim.prepare (kFs, kBlock); lim.setCeilingDb (-1.0f); lim.setRelease (50.0f);
            std::vector<float> l ((size_t) 48000), r;
            // quarter-rate tone 45 degrees off the samples: true peak is 3 dB above the highest sample
            for (size_t i = 0; i < l.size(); ++i) l[i] = 1.4f * (float) std::sin (juce::MathConstants<double>::halfPi * (double) i + juce::MathConstants<double>::pi / 4.0);
            r = l;
            for (size_t i = 0; i + kBlock <= l.size(); i += kBlock) lim.process (l.data() + i, r.data() + i, kBlock, false);
            juce::AudioBuffer<float> up (1, 8 * 4096);
            juce::dsp::Oversampling<float> os (1, 3, juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple);
            os.initProcessing (4096);
            const float* p[] = { l.data() + 20000 };
            auto block = os.processSamplesUp (juce::dsp::AudioBlock<const float> (p, 1, 4096));
            float tp = 0.0f;
            for (size_t i = 4096; i < block.getNumSamples(); ++i) tp = juce::jmax (tp, std::abs (block.getSample (0, (int) i)));
            logMessage ("true peak " + juce::String (juce::Decibels::gainToDecibels (tp), 2) + " dB with CEILING at -1");
            expectLessThan (juce::Decibels::gainToDecibels (tp), -0.95f);
        }

        beginTest ("Moving a master knob glides; a still knob changes nothing");
        {
            HybridEngine e;
            prepareTransparent (e);
            setParam (e, pid::eqBypass, 0.0f);
            e.setLaneSample (0, tone (480000, 0.25f, 200.0));
            setParam (e, pid::laneMode (0), 1.0f);
            warmUp (e);
            setParam (e, pid::play, 1.0f);
            render (e, 24000);
            auto roughness = [&] (bool move)
            {
                float worst = 0.0f;
                std::vector<float> x;
                for (int b = 0; b < 40; ++b)
                {
                    if (move) setParam (e, pid::eqLowGain, -12.0f + 0.6f * (float) b);
                    auto y = render (e, kBlock).first;
                    x.insert (x.end(), y.begin(), y.end());
                }
                for (size_t i = 3; i < x.size(); ++i)   // third difference: silent for a 200 Hz tone, spikes at a step
                    worst = juce::jmax (worst, std::abs (x[i] - 3.0f * x[i - 1] + 3.0f * x[i - 2] - x[i - 3]));
                return worst;
            };
            const float still = roughness (false), moving = roughness (true);
            logMessage ("still " + juce::String (still, 7) + ", moving " + juce::String (moving, 7));
            expectLessThan (moving, 0.0015f);
        }

        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("hem_audit_tests");
        dir.deleteRecursively();
        dir.createDirectory();
        beginTest ("Unsaved changes: knobs, steps and sounds count; PLAY and saving do not");
        {
            HybridEngine e; SampleLoader sl (e); ProjectManager p (e, sl);
            p.markSaved();
            expect (! p.hasUnsavedChanges(), "a fresh project");
            setParam (e, pid::play, 1.0f);
            expect (! p.hasUnsavedChanges(), "PLAY");
            setParam (e, pid::laneGain (2), -5.0f);
            expect (p.hasUnsavedChanges(), "a fader");
            juce::String err;
            expect (p.saveTo (dir.getChildFile ("a.hemproj"), err), err);
            expect (! p.hasUnsavedChanges(), "after saving");
            e.setStep (1, 4, true);
            expect (p.hasUnsavedChanges(), "a step");
            bool ran = false;
            p.markSaved();
            p.saveChangesThen ("closing", [&] { ran = true; });
            expect (ran, "nothing unsaved: goes straight on");
        }

        beginTest ("A plugin's file: a missing one is reported, a project without one clears it");
        {
            HybridEngine e; SampleLoader sl (e); ProjectManager p (e, sl);
            const auto ir = dir.getChildFile ("room.wav");
            {
                std::unique_ptr<juce::OutputStream> os = ir.createOutputStream();
                juce::WavAudioFormat wav;
                auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions().withSampleRate (kFs).withNumChannels (1).withBitsPerSample (24));
                juce::AudioBuffer<float> b (1, 4800);
                b.clear(); b.setSample (0, 0, 0.9f);
                w->writeFromAudioSampleBuffer (b, 0, 4800);
            }
            const auto empty = dir.getChildFile ("empty.hemproj"), with = dir.getChildFile ("with.hemproj");
            juce::String err;
            expect (p.saveTo (empty, err), err);
            auto& m = *e.getRack().getModule (19);
            m.prepareBase (kFs, kBlock);
            m.loadFile (ir);
            for (int i = 0; i < 300 && ! e.getAPVTS().state.getChildWithName ("convrev_m19").getProperty ("irPath").toString().contains ("room"); ++i) juce::Thread::sleep (10);
            expect (p.saveTo (with, err), err);
            err.clear();
            expect (p.loadFrom (empty, err), err);
            expect (e.getAPVTS().state.getChildWithName ("convrev_m19").getProperty ("irPath").toString().isEmpty(), "the old file is still in a project that never had it");
            ir.deleteFile();
            err.clear();
            expect (p.loadFrom (with, err));
            expect (err.contains ("Convolution Reverb") && err.contains ("room.wav"), "no word about the missing file: " + err);
        }
        dir.deleteRecursively();
    }
};
static AuditEngineTests auditEngineTests;
