#pragma once

#include "SunoFixDsp.h"
#include "SunoFixFFT.h"
#include "../Telemetry.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <atomic>

namespace hem::sunofix
{
/**
    SUNO FIX real-time engine: one fixed repair chain per lane, run on the lane bus before the mixer.

        lane in -> [CLICKS + CLIP, 384-sample lookahead] -> [STFT: SHIMMER x REVERB x BLEED x FIZZ x MUD] -> lane out

    THREADING
      Audio thread  : process() only. Every buffer is sized in prepare(); amounts are read from APVTS
                      atomics; nothing allocates, locks or does I/O.
      Message thread: prepare(), bind(), requestProfileClear() (an atomic flag the audio thread consumes).
      UI telemetry  : PeakCells / atomics in `telemetry`, taken once per frame by the UI.

    TIMING
      While any SUNO FIX knob on any lane is above 0 the stage is ENGAGED and every lane is delayed by the same
      fixed latency (getLatencySamples(): 384 + FFT size, ~51 ms at 48 kHz) whether or not that lane is
      processed, bypassed, or in KEY LISTEN, so stems never drift apart. When every knob is at 0 the stage is
      skipped completely (zero latency, zero CPU). Engaging / disengaging crossfades over 5 ms; engaging from
      cold first fills the delay lines (one latency period) before fading in.
*/
class SunoFixEngine
{
public:
    static constexpr int kMaxFftOrder = 12;

    struct LaneTelemetry
    {
        PeakCell inL, inR, outL, outR, removed;
        std::atomic<int> clicks { 0 }, clips { 0 };      // repairs since the UI last took them
        std::atomic<float> cutDb { 0.0f };               // average spectral cut of the last frame (positive dB)
        std::atomic<bool> profile { false };             // FIZZ has a captured noise profile
        std::atomic<bool> active { false };              // spectral stage running on this lane
    };

    SunoFixEngine();

    void bind (juce::AudioProcessorValueTreeState&);     // message thread, once
    void prepare (double sampleRate, int maxBlock);      // message thread (allocates)

    /** Audio thread. `lanes` = 2 * kLanes channel pointers (L0, R0, L1, R1, ...), processed in place. */
    void process (float* const* lanes, int numSamples) noexcept;

    int getLatencySamples() const noexcept { return latency; }
    int getFftSize() const noexcept { return fftSize; }
    /** Any thread: true while any lane has any SUNO FIX amount above 0 (the stage then adds getLatencySamples()). */
    bool engagedByParameters() const noexcept;
    int getActiveLatency() const noexcept { return engagedByParameters() ? latency : 0; }

    /** Message thread: forget lane's captured FIZZ noise profile (RESET). */
    void requestProfileClear (int lane) noexcept;

    std::array<LaneTelemetry, kLanes> telemetry;

private:
    using Cpx = Fft::Cpx;

    struct Lane
    {
        TdRepair td;
        SpectralModel model;
        std::array<std::vector<float>, 2> dry, inRing, outRing;
        std::vector<Cpx> spec;
        std::vector<float> power, gain;
        int zeroRun = 0;
        bool specOn = false, powerValid = false, silentReset = false;
        int warm = 0;
        float specMix = 0.0f, wetMix = 1.0f;
        float amt[kNumStages] {};
        bool bypass = false;
        std::atomic<bool> clearProfile { false };
    };

    void coldStart() noexcept;
    void processFrames (bool capture) noexcept;
    void runSegment (int start, int len) noexcept;

    std::array<std::array<std::atomic<float>*, kNumStages>, kLanes> pAmount {};
    std::array<std::atomic<float>*, kLanes> pBypass {};
    std::atomic<float>* pCompare = nullptr; std::atomic<float>* pListen = nullptr; std::atomic<float>* pCapture = nullptr;

    std::array<std::unique_ptr<Lane>, kLanes> lanes;
    Fft fft;
    std::vector<float> window;
    std::vector<float> engageRamp, listenRamp;
    std::array<const float*, kLanes> others {};
    float* const* io = nullptr;

    double sr = 48000.0;
    int fftSize = 2048, hop = 512, numBins = 1025, latency = 384 + 2048, dryMask = 4095, maxBlock = 512;
    int ringPos = 0, samplesToHop = 512;
    long long dryPos = 0;
    float fadeStep = 0.004f, olaNorm = 0.5f;
    float engageMix = 0.0f, listenMix = 0.0f;
    bool cold = true, compare = false, listen = false;
    int coldWarm = 0;

    JUCE_DECLARE_NON_COPYABLE (SunoFixEngine)
};
} // namespace hem::sunofix
