#pragma once

#include "IO/WavExporter.h"
#include <vector>

namespace hem
{
/** Whole-file loudness and true-peak meter (ITU-R BS.1770-4), stereo.
    Integrated loudness: K-weighting, 400 ms blocks every 100 ms, absolute gate -70 LUFS, relative gate -10 LU.
    True peak: 8x interpolation (32 taps per phase). Not for the audio thread. */
class ProgramMeter
{
public:
    explicit ProgramMeter (double sampleRate);
    void process (const float* left, const float* right, int numSamples);

    bool hasLoudness() const noexcept { return lufs() > kNoLoudness; }
    double lufs() const noexcept;          // kNoLoudness when nothing passes the -70 LUFS gate
    double truePeakDb() const noexcept;    // -200 for digital silence
    juce::int64 samples() const noexcept { return total; }

    static constexpr double kNoLoudness = -199.0;

private:
    static constexpr int kPhases = 8, kTaps = 32;
    struct Biquad
    {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        double process (double x) noexcept
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };
    Biquad shelf[2], rlb[2];
    std::vector<double> hundredMs;         // K-weighted energy of each finished 100 ms, both channels summed
    double energy = 0.0;
    int filled = 0, blockLength = 4800;
    float coef[kTaps][kPhases] {};
    float history[2][2 * kTaps] {};
    int position = 0;
    float peak = 0.0f;
    bool broken = false;                   // a value that is not a number went in
    juce::int64 total = 0;
};

/** What the STREAMING export did. Every number is measured, none is assumed. */
struct StreamingResult
{
    double lufs = 0.0, truePeakDb = 0.0;       // read back from the finished file
    double sourceLufs = 0.0, sourcePeakDb = 0.0;
    double gainDb = 0.0;                       // + turned up, - turned down
    double limiterDb = 0.0;                    // the most the limiter turned any moment down
    double limiterNeededDb = 0.0;              // what the target would have taken (at least)
    double sampleRate = 0.0, seconds = 0.0;
    bool quieterThanTarget = false;            // stopped at kMaxLimitDb, more than kTolerance under the target

    juce::String report() const;               // plain words + the numbers, for the window
    juce::String shortReport() const;          // one line, for the status bar
};

namespace streaming
{
    constexpr double kTargetLufs = -14.0, kToleranceLu = 0.5, kPeakDb = -2.0, kMaxLimitDb = 3.0;

    /** The song's own sample rate: that of the longest loaded STEM lane, else `fallback`. */
    double songSampleRate (HybridEngine&, double fallback);
    /** Turns the options into the untouched full-quality render that the level is then set on. */
    ExportOptions renderOptions (HybridEngine&, ExportOptions);
    /** Worker thread: reads a finished render, writes `target` as stereo 24-bit. Nothing is written on failure. */
    bool finish (const juce::File& render, const juce::File& target, StreamingResult&, juce::String& error,
                 std::function<void (double)> progress = {}, std::function<bool()> shouldCancel = {});
    /** Measures any WAV file with ProgramMeter. */
    bool measure (const juce::File&, double& lufs, double& truePeakDb, std::function<bool()> shouldCancel = {});
}
} // namespace hem
