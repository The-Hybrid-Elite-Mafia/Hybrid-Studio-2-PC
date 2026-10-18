#pragma once

#include "BeatForgePattern.h"
#include "BeatForgeSynth.h"
#include "../Telemetry.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace hem::beatforge
{
/**
    BEAT FORGE: 8 synthesized tracks that play the current Pattern in time with the studio transport.

    THREAD CONTRACT
      Message thread : setPattern() (triple-buffer publish), getPattern(), state save / load.
      Any thread     : audition() (lock-free FIFO), telemetry reads.
      Audio thread   : process() only - no allocation, no locks. Every voice, buffer, delay line
                       and the reverb lives in memory allocated in the constructor / prepare().

    The output is added to the master bus before the insert rack, so the master chain (rack, EQ,
    compressor, limiter, 1Fs clipper) processes Beat Forge together with the lanes. HybridEngine
    passes a song position already delayed by SUNO FIX's latency, so beats stay locked to stems.
*/
class BeatForgeEngine
{
public:
    static constexpr int kMaxEvents = 512;
    static constexpr int kAuditionFifo = 64;

    BeatForgeEngine();
    ~BeatForgeEngine();

    void bind (juce::AudioProcessorValueTreeState&);
    void prepare (double sampleRate, int maxBlock);

    /** Message thread: replaces the playing pattern (lock-free handoff to the audio thread). */
    void setPattern (const Pattern&);
    /** Message thread: empties the pattern. */
    void clear() { edit->clear(); metaTree.removeAllProperties (nullptr); setPattern (*edit); }
    /** Message thread: the last pattern given to setPattern(). */
    const Pattern& getPattern() const noexcept { return *edit; }

    /** Any thread: plays one note now (pads, piano roll clicks). */
    void audition (int track, int pitch, int velocity) noexcept;

    /** Render a single track (and only its own reverb / delay sends): used for PRINT TO LANES.
        -1 = all tracks (normal). Message thread, before rendering. */
    void setIsolatedTrack (int track) noexcept { isolated = track; }

    /** Audio thread. Adds into outL / outR. songPos = Beat Forge timeline in samples (may be negative:
        nothing plays before 0). */
    void process (float* outL, float* outR, int numSamples, bool playing, juce::int64 songPos, double bpm, double swingPercent) noexcept;

    /** Message thread: pattern + its bar count as a ValueTree (project files). */
    juce::ValueTree getState() const;
    void setState (const juce::ValueTree&);

    /** Message thread: free-form extra properties saved with the pattern (composer seeds, last AI prompt). */
    juce::ValueTree& meta() noexcept { return metaTree; }

    // ---- telemetry (audio -> UI) ----
    std::array<PeakCell, kTracks> trackPeak;
    std::array<std::atomic<int>, kTracks> trackHit {};   // incremented on every note start (UI flashes)
    std::atomic<float> playStep { -1.0f };               // position in the pattern (16ths), -1 = stopped

    static double stepSamples (double sampleRate, double bpm) noexcept { return sampleRate * 60.0 / juce::jlimit (20.0, 400.0, bpm) / 4.0; }

private:
    struct Event { int offset; int track; int gate; unsigned char pitch, velocity; };
    struct Voices;
    struct Fx;

    void startNote (const Event&) noexcept;
    void updateMixTargets() noexcept;
    void snapMix() noexcept;
    void renderTracks (int from, int to) noexcept;
    void killAll() noexcept;

    std::unique_ptr<Voices> voices;
    std::unique_ptr<Fx> fx;
    TripleBuffer<Pattern> handoff;
    std::unique_ptr<Pattern> edit;          // message-thread copy
    juce::ValueTree metaTree { "BFMETA" };
    const Pattern* playing = nullptr;       // audio thread view (inside handoff)

    // parameters
    struct TrackParams { std::atomic<float>* level; std::atomic<float>* pan; std::atomic<float>* mute; std::atomic<float>* solo;
                         std::atomic<float>* rev; std::atomic<float>* dly; std::atomic<float>* type; std::array<std::atomic<float>*, kKnobs> k; };
    std::array<TrackParams, kTracks> tp {};
    std::atomic<float>* pOn = nullptr; std::atomic<float>* pMaster = nullptr; std::atomic<float>* pRevSize = nullptr;
    std::atomic<float>* pRevTone = nullptr; std::atomic<float>* pDlyTime = nullptr; std::atomic<float>* pDlyFb = nullptr;

    // per-block snapshot
    std::array<std::array<float, kKnobs>, kTracks> knob {};
    std::array<int, kTracks> type {};

    // audio state
    double sr = 48000.0;
    int maxBlock = 512;
    double stepLen = 6000.0;
    bool wasPlaying = false, wasOn = false;
    int isolated = -1;
    uint64_t ageCounter = 0;
    dsp::Noise jitter;
    std::array<Event, kMaxEvents> events {};
    std::vector<float> trackBuf;            // 2 * kTracks * maxBlock
    std::vector<float> revIn, dlyIn;        // 2 * maxBlock each
    std::vector<float> masterRamp;          // maxBlock
    std::array<juce::SmoothedValue<float>, kTracks> gainL, gainR, sendRev, sendDly;
    juce::SmoothedValue<float> master;

    juce::AbstractFifo auditionFifo { kAuditionFifo };
    std::array<Event, kAuditionFifo> auditionEvents {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BeatForgeEngine)
};
} // namespace hem::beatforge
