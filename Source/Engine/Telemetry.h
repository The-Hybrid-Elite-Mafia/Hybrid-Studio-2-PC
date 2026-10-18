#pragma once

#include "Parameters.h"
#include <atomic>
#include <array>

namespace hem
{
/** Lock-free audio -> UI telemetry. The audio thread publishes with
    publishMax() (CAS max-accumulate, wait-free in practice); the UI consumes
    with take() (exchange to 0) so no peak is lost between UI frames. */
struct PeakCell
{
    std::atomic<float> value { 0.0f };

    void publishMax (float v) noexcept
    {
        float cur = value.load (std::memory_order_relaxed);
        while (v > cur && ! value.compare_exchange_weak (cur, v, std::memory_order_relaxed)) {}
    }

    float take() noexcept { return value.exchange (0.0f, std::memory_order_relaxed); }
    float peek() const noexcept { return value.load (std::memory_order_relaxed); }
};

struct Telemetry
{
    std::array<PeakCell, kNumLanes> lanePeak;
    PeakCell inPeakL, inPeakR;     // pre-master sum
    PeakCell outPeakL, outPeakR;   // post-limiter
    PeakCell outRms;               // block RMS (max of L/R), post-limiter
    PeakCell compGrDb, limGrDb;    // positive dB
    PeakCell clipDb;               // micro-clipper peak reduction, positive dB
    PeakCell triggerFlash;         // 1.0 whenever any lane fires (drives amber lights)
    std::atomic<int> playStep { -1 };
    std::atomic<juce::int64> transportSamples { 0 };
    std::atomic<double> sampleRate { 44100.0 };
};
} // namespace hem
