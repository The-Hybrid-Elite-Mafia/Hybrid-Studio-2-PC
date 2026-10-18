#pragma once

#include "Engine/HybridEngine.h"
#include <juce_dsp/juce_dsp.h>
#include <mutex>

namespace hem
{
/**
    Message-thread consumer of the engine's scope FIFO.

    - Drains post-master audio every frame (single consumer of the AbstractFifo).
    - Maintains waveform envelope history, goniometer points and correlation.
    - Offloads the FFT to a juce::ThreadPool job; the job and the message thread
      share only `spectrumOut`, guarded by a std::mutex (neither is the audio thread).
*/
class AnalysisHub
{
public:
    static constexpr int kFftOrder = 12;
    static constexpr int kFftSize = 1 << kFftOrder;
    static constexpr int kNumBins = kFftSize / 2;
    static constexpr int kHistory = 1 << 14;
    static constexpr int kWaveColumns = 600;
    static constexpr int kSamplesPerColumn = 256;

    explicit AnalysisHub (HybridEngine& engine);
    ~AnalysisHub();

    /** Call once per UI frame on the message thread. Returns true if a new spectrum arrived. */
    bool update();

    // read-only views for visualizers (message thread)
    const std::array<float, kNumBins>& getSpectrumDb() const noexcept { return spectrumView; }
    const std::array<std::pair<float, float>, kWaveColumns>& getWaveColumns() const noexcept { return waveColumns; }
    int getWaveWriteIndex() const noexcept { return waveWrite; }
    float getCorrelation() const noexcept { return correlation; }
    double getSampleRate() const noexcept { return engine.getTelemetry().sampleRate.load(); }

    /** Most recent n frames (oldest first) into l/r; n <= kHistory. */
    void copyRecent (float* l, float* r, int n) const noexcept;

private:
    struct FftJob;

    HybridEngine& engine;
    std::vector<float> histL, histR;     // ring, kHistory
    int histWrite = 0;
    std::vector<float> scratchL, scratchR;

    std::array<std::pair<float, float>, kWaveColumns> waveColumns {};
    int waveWrite = 0, columnFill = 0;
    float columnMin = 0.0f, columnMax = 0.0f;

    float correlation = 0.0f;
    double accLR = 0.0, accLL = 0.0, accRR = 0.0;

    juce::ThreadPool pool { juce::ThreadPoolOptions{}.withThreadName ("HEM Analysis").withNumberOfThreads (1) };
    std::unique_ptr<FftJob> job;
    std::mutex spectrumLock;
    std::array<float, kNumBins> spectrumOut {};
    std::array<float, kNumBins> spectrumView {};
    std::atomic<bool> spectrumReady { false };
};
} // namespace hem
