#pragma once

#include "SunoFixDsp.h"
#include "SunoFixFFT.h"
#include "../SampleData.h"
#include <juce_core/juce_core.h>
#include <array>
#include <atomic>

namespace hem::sunofix
{
/** What ANALYSIS found on one lane, and the knob settings it suggests. */
struct LaneReport
{
    bool present = false;
    juce::String name;
    double seconds = 0.0;
    double clicksPerMin = 0.0, clipsPerMin = 0.0;
    std::array<float, kNumStages> removedDb {};   // spectral stages: energy each would remove at 50 % (dB)
    float mudExcessDb = 0.0f;                     // 150-500 Hz vs 500-2000 Hz balance above typical
    float midShare = 0.0f;                        // energy share in 500-2000 Hz (MUD is only suggested for full-range material)
    std::array<int, kNumStages> suggest {};       // 0..100 %

    juce::String summary() const;                 // one line for the ANALYSIS list
};

using Report = std::array<LaneReport, kLanes>;

/** Offline scan of the loaded lanes. Pure function of the audio: runs on a worker thread, touches no engine
    state (SampleData is immutable and reference counted, so reading it off the message thread is safe). */
class Analyzer
{
public:
    /** progress: 0..1 (may be null). shouldStop: polled between frames (may be null). */
    static Report analyse (const std::array<SampleData::Ptr, kLanes>& samples,
                           const std::array<juce::String, kLanes>& names,
                           std::atomic<float>* progress = nullptr,
                           const std::function<bool()>& shouldStop = {});

    /** The mapping from measurements to knob suggestions (exposed for tests). */
    static void suggest (LaneReport&);

    static constexpr double kMaxSeconds = 8.0 * 60.0;   // longer files: the first 8 minutes are scanned
};
} // namespace hem::sunofix
