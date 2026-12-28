#pragma once

#include "Parameters.h"
#include "SampleData.h"
#include "Telemetry.h"
#include "Biquad.h"
#include "BusCompressor.h"
#include "LookaheadLimiter.h"
#include "MicroClipper.h"
#include "ModuleRack.h"
#include "SunoFix/SunoFixEngine.h"
#include "BeatForge/BeatForgeEngine.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <atomic>

namespace hem
{
/**
    The Hybrid Studio 2.0 audio engine.

    THREAD CONTRACT
      Audio thread  : processBlock() only. No allocation, no locks, no I/O, no strings.
      Message thread: everything else (sample publishing, GC, MIDI-learn dispatch,
                      pattern edits via atomics, state save/load).
      Loader threads: decode files into SampleData, then hand the Ptr to the message
                      thread, which calls setLaneSample().

    Cross-thread channels (all lock-free):
      APVTS raw atomics ............ UI -> audio (parameters)
      pattern_[lane] atomic<uint32>  UI <-> audio (32-step bitmask per lane)
      pendingSample_[lane] atomic*   message -> audio (sample handoff)
      uiTriggerFifo_ (AbstractFifo)  message -> audio (audition triggers)
      ccFifo_ (AbstractFifo) ....... audio -> message (MIDI CC -> parameter)
      scopeFifo_ (AbstractFifo) .... audio -> message (post-master samples)
      Telemetry atomics ............ audio -> message (meters, GR, playhead)
*/
class HybridEngine final : public juce::AudioProcessor
{
public:
    static constexpr int kMaxVoices = 64;
    static constexpr int kMaxEventsPerChunk = 512;
    static constexpr int kScopeFifoSize = 1 << 15;
    static constexpr int kCcFifoSize = 512;
    static constexpr int kTriggerFifoSize = 128;
    static constexpr int kMidiNoteBase = 36;   // C1 -> lane 1 ... C2 -> lane 13
    static constexpr int kSequencerPreRoll = 2; // samples; keeps sub-sample starts inside the block
    static constexpr double kFadeMs = 3.0;     // anti-click micro-fade

    HybridEngine();
    ~HybridEngine() override;

    //==========================================================================
    void prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override;
    void setNonRealtime (bool isNonRealtime) noexcept override;
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    const juce::String getName() const override { return "Hybrid Studio 2.0"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    /** Full engine state (parameters + pattern + MIDI map). Message thread. */
    juce::ValueTree createStateTree();
    void restoreStateTree (const juce::ValueTree&);
    void reloadPluginFiles();                           // message thread: plugins load / drop their files to match the state

    //==========================================================================
    juce::AudioProcessorValueTreeState& getAPVTS() noexcept { return apvts; }
    Telemetry& getTelemetry() noexcept { return telemetry; }

    // --- pattern (any thread; lock-free) ---
    bool getStep (int lane, int step) const noexcept;
    void setStep (int lane, int step, bool on) noexcept;
    void toggleStep (int lane, int step) noexcept;
    juce::uint32 getLanePattern (int lane) const noexcept;
    void setLanePattern (int lane, juce::uint32 bits) noexcept;
    void clearPattern() noexcept;

    // --- samples (message thread) ---
    void setLaneSample (int lane, SampleData::Ptr sample);
    SampleData::Ptr getLaneSample (int lane) const;   // message-thread view
    void collectGarbage();                             // call from a message-thread timer

    // --- audition (message thread -> audio) ---
    void triggerLaneFromUI (int lane) noexcept;
    /** Any thread: fades out sounds started by triggerLaneFromUI (the STOP button). */
    void stopAuditions() noexcept { auditionStopRequest.store (true); }

    // --- MIDI learn (message thread) ---
    void startMidiLearn (int parameterIndex) noexcept;
    void cancelMidiLearn() noexcept;
    int  getMidiLearnTarget() const noexcept { return midiLearnTarget.load(); }
    void clearMidiMappingsFor (int parameterIndex) noexcept;
    int  findMidiMappingFor (int parameterIndex) const noexcept; // returns channel*128+cc or -1
    void dispatchMidiParameterChanges();                         // drain ccFifo_ -> APVTS
    int  getParameterIndex (const juce::String& paramID) const;
    juce::ValueTree getMidiMapState() const;
    void setMidiMapState (const juce::ValueTree&);

    // --- analysis (message thread is the single consumer) ---
    int readScope (float* left, float* right, int maxFrames) noexcept;

    // --- offline render support ---
    void copyStateFrom (HybridEngine& other);           // message thread, before rendering
    void setOfflineTriggerLimit (juce::int64 samples) noexcept { offlineTriggerLimit = samples; }

    int getLimiterLatency() const noexcept { return limiter.getLatencySamples(); }
    /** Lane-to-output latency: SUNO FIX (only while engaged) + limiter + rack modules. */
    int getTotalLatency() const noexcept { return sunoFix.getActiveLatency() + limiter.getLatencySamples() + rack.getLatency(); }
    ModuleRack& getRack() noexcept { return rack; }
    sunofix::SunoFixEngine& getSunoFix() noexcept { return sunoFix; }
    beatforge::BeatForgeEngine& getBeatForge() noexcept { return beatForge; }

    /** Offline renders only (export thread, before processBlock): after each chunk the post-SUNO-FIX,
        pre-fader lane signals are copied into `tap` (2 * kNumLanes channels, at least one render block long)
        at the position of that chunk inside the current processBlock call. nullptr = off. */
    void setStemTap (juce::AudioBuffer<float>* tap) noexcept { stemTap = tap; }

    // Static helpers shared with the UI and tests
    static double stepLengthSamples (double sampleRate, double bpm) noexcept { return sampleRate * 60.0 / bpm / 4.0; }
    static double swingOffsetSamples (double stepLen, double swingPercent) noexcept { return (swingPercent / 50.0 - 1.0) * stepLen; }

private:
    //==========================================================================
    struct Voice
    {
        SampleData::Ptr sample;
        int lane = -1;
        double pos = 0.0, inc = 1.0;
        int startOffset = 0;          // first sample of the current render segment it may write to
        float fadeGain = 1.0f, fadeStep = 0.0f;
        bool active = false, fading = false;
        juce::uint64 age = 0;
    };

    struct Event
    {
        int offset = 0;     // sample within chunk
        int lane = 0;
        double startPos = 0.0; // initial read position in source samples (may be negative)
    };

    struct LaneState
    {
        SampleData::Ptr current;
        juce::SmoothedValue<float> gainL, gainR;
        int choke = 0;
        bool stemMode = false;
        // stem playback
        double stemPos = 0.0;
        bool stemActive = false;
        float stemFade = 1.0f, stemFadeStep = 0.0f;
    };

    struct CcEvent { int paramIndex; float value; };

    void cacheParameterPointers();
    void pickUpPendingSamples() noexcept;
    void processChunk (float* outL, float* outR, int numSamples, juce::int64 chunkStart,
                       const juce::MidiBuffer& midi, int midiOffset, bool playing);
    int  collectSequencerEvents (Event* events, int count, juce::int64 chunkStart, int numSamples) noexcept;
    void handleMidi (const juce::MidiBuffer& midi, int midiOffset, int numSamples, Event* events, int& count) noexcept;
    void startVoice (const Event& e) noexcept;
    void fadeLaneVoices (int lane) noexcept;
    void fadeAllVoices() noexcept;
    bool fadeAudition (int lane) noexcept;
    void renderVoices (int from, int to) noexcept;
    /** Audio thread: transport length of the song = end of the longest STEM-mode lane
        (output samples, pre-roll included); 0 when no stem is loaded. */
    juce::int64 songLengthSamples() const noexcept;
    /** Audio thread: back to the top - transport, sequencer and every STEM lane restart. */
    void restartTransport() noexcept;
    void renderStems (int numSamples) noexcept;
    void updateMasterSettings() noexcept;
    void updateEqAndCompressor() noexcept;
    double laneRatio (int lane, const SampleData& s) const noexcept;
    static float readCatmullRom (const SampleData& s, int channel, double pos) noexcept;

    //==========================================================================
    juce::AudioProcessorValueTreeState apvts;
    Telemetry telemetry;
    juce::Array<juce::RangedAudioParameter*> parameterList;

    struct LaneParams { std::atomic<float>* gain; std::atomic<float>* pan; std::atomic<float>* tune;
                        std::atomic<float>* mute; std::atomic<float>* solo; std::atomic<float>* choke; std::atomic<float>* mode; };
    std::array<LaneParams, kNumLanes> laneParams {};

    std::atomic<float>* pPlay = nullptr; std::atomic<float>* pBpm = nullptr; std::atomic<float>* pSwing = nullptr;
    std::atomic<float>* pLoop = nullptr;
    // EQ and compressor knobs glide while they are turned (SmoothParam.h); the rest are read directly
    SmoothParamSet masterSmooth;
    SmoothParam* pEqLowF = nullptr; SmoothParam* pEqLowG = nullptr;
    SmoothParam* pEqM1F = nullptr;  SmoothParam* pEqM1G = nullptr; SmoothParam* pEqM1Q = nullptr;
    SmoothParam* pEqM2F = nullptr;  SmoothParam* pEqM2G = nullptr; SmoothParam* pEqM2Q = nullptr;
    SmoothParam* pEqHiF = nullptr;  SmoothParam* pEqHiG = nullptr; std::atomic<float>* pEqBypass = nullptr;
    SmoothParam* pCompThr = nullptr; SmoothParam* pCompRatio = nullptr; SmoothParam* pCompAtk = nullptr;
    SmoothParam* pCompRel = nullptr; SmoothParam* pCompKnee = nullptr; SmoothParam* pCompMakeup = nullptr;
    SmoothParam* pCompMix = nullptr; std::atomic<float>* pCompBypass = nullptr;
    std::atomic<float>* pDrive = nullptr; std::atomic<float>* pLimCeil = nullptr; std::atomic<float>* pLimRel = nullptr;
    std::atomic<float>* pLimBypass = nullptr;
    std::atomic<float>* pClipOn = nullptr; std::atomic<float>* pClipMode = nullptr; std::atomic<float>* pClipDrive = nullptr;
    std::atomic<float>* pClipCeil = nullptr; std::atomic<float>* pClipOs = nullptr;

    // pattern
    std::array<std::atomic<juce::uint32>, kNumLanes> pattern {};

    // sample handoff
    SampleData::Ptr emptySample;
    std::array<std::atomic<SampleData*>, kNumLanes> pendingSample {};
    std::array<SampleData::Ptr, kNumLanes> queuedSample;      // message thread: waiting for a free pending slot
    std::array<SampleData::Ptr, kNumLanes> messageLaneSample; // message thread view
    juce::ReferenceCountedArray<SampleData> samplePool;       // message thread owns final refs

    // voices + lanes (audio thread)
    std::array<Voice, kMaxVoices> voices;
    std::array<LaneState, kNumLanes> lanes;
    std::array<Event, kMaxEventsPerChunk> eventScratch {};
    juce::AudioBuffer<float> laneBus;   // 2 * kNumLanes channels, maxBlock samples
    juce::AudioBuffer<float> masterBus; // 2 channels, maxBlock samples
    juce::uint64 voiceAgeCounter = 0;

    // transport (audio thread)
    bool wasPlaying = false;
    juce::int64 transportPos = 0;
    double nextStepBase = 0.0;
    juce::int64 nextStepIndex = 0;
    juce::int64 offlineTriggerLimit = -1;

    // master bus (audio thread)
    std::array<BiquadCoeffs, 4> eqCoeffs {};
    std::array<std::array<BiquadState, 4>, 2> eqState {};
    std::array<float, 10> eqCache {};
    BusCompressor compressor;
    LookaheadLimiter limiter;
    MicroClipper clipper;
    ModuleRack rack;
    sunofix::SunoFixEngine sunoFix;
    beatforge::BeatForgeEngine beatForge;   // synthesized instrumental tracks, mixed in before the master rack
    std::array<float*, 2 * kNumLanes> laneChannelPtrs {};
    juce::AudioBuffer<float>* stemTap = nullptr;
    int stemTapOffset = 0;
    juce::SmoothedValue<float> driveGain;

    // FIFOs
    juce::AbstractFifo scopeFifo { kScopeFifoSize };
    juce::AudioBuffer<float> scopeBuffer { 2, kScopeFifoSize };
    juce::AbstractFifo ccFifo { kCcFifoSize };
    std::array<CcEvent, kCcFifoSize> ccEvents {};
    juce::AbstractFifo triggerFifo { kTriggerFifoSize };
    std::array<int, kTriggerFifoSize> triggerLanes {};
    std::atomic<bool> auditionStopRequest { false };
    bool laneGainsPrimed = false;   // audio thread

    // MIDI learn
    std::atomic<int> midiLearnTarget { -1 };
    std::array<std::atomic<int>, 16 * 128> ccMap {};

    double currentSampleRate = 44100.0;
    int maxBlock = 512;
    int fadeSamples = 128;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HybridEngine)
};
} // namespace hem
