#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <array>
#include <vector>
#include <cmath>

namespace hem
{
/** Custom lookahead brickwall limiter (sample peaks and the peaks between samples).

    Gain path, per sample n:
        r[n]  = required gain so that max(|L|,|R|) * r <= ceiling       (<= 1)
        h[n]  = min(r[n-L+1 .. n])            sliding minimum, O(1) amortised
        hr[n] = h[n] if falling, else one-pole release toward h[n]  (hr <= h always)
        s[n]  = mean(hr[n-L+1 .. n])          box filter = smooth attack ramp
        y[n]  = x[n-(L-1)] * s[n]

    Proof of the brickwall: every hr[m] in the box window m in [n-L+1, n] is a
    minimum over a window r[m-L+1 .. m] that contains index n-(L-1). Therefore
    each term is <= r[n-(L-1)], so their mean is too, and |y[n]| <= ceiling.
    A final clamp at the ceiling absorbs float rounding only.

    Peaks between samples: 4x interpolation of the input (24-tap windowed sinc, known 12 samples
    late) finds waveform peaks that the samples step over. They get their own gain path of the same
    shape with a box L-12 long, so it is fully down when the peak leaves the delay line; the lower
    of the two gains is used. Music with no such peak above the ceiling is untouched by it.

    Latency = L-1 samples, constant (also while bypassed).
    All buffers are allocated in prepare(); process() never allocates. */
class LookaheadLimiter
{
public:
    static constexpr double kLookaheadMs = 1.5;
    static constexpr int kTaps = 24, kHalf = kTaps / 2, kPhases = 3;

    void prepare (double sampleRate, int /*maxBlockSize*/)
    {
        fs = sampleRate;
        windowLength = std::max (2, (int) std::lround (kLookaheadMs * 0.001 * fs) + 1);

        box.prepare (windowLength, windowLength);
        ispBox.prepare (windowLength, std::max (2, windowLength - kHalf));
        for (int p = 0; p < kPhases; ++p)
        {
            double sum = 0.0;
            for (int k = 0; k < kTaps; ++k)
            {
                const double x = (double) (k - (kHalf - 1)) - 0.25 * (p + 1);     // distance from the point between samples
                const double w = 0.42 + 0.5 * std::cos (juce::MathConstants<double>::pi * x / kHalf)
                                      + 0.08 * std::cos (2.0 * juce::MathConstants<double>::pi * x / kHalf);
                const double c = std::abs (x) >= kHalf ? 0.0 : w * std::sin (juce::MathConstants<double>::pi * x) / (juce::MathConstants<double>::pi * x);
                fir[(size_t) p][(size_t) k] = (float) c;
                sum += c;
            }
            for (auto& c : fir[(size_t) p]) c = (float) (c / sum);
        }

        delayL.assign ((size_t) windowLength, 0.0f);
        delayR.assign ((size_t) windowLength, 0.0f);
        reset();
        setRelease (releaseMs);
    }

    void reset() noexcept
    {
        std::fill (delayL.begin(), delayL.end(), 0.0f);
        std::fill (delayR.begin(), delayR.end(), 0.0f);
        box.reset();
        ispBox.reset();
        histL.fill (0.0f);
        histR.fill (0.0f);
        histPos = 0;
        writePos = 0;
        lastGrDb = 0.0f;
    }

    int getLatencySamples() const noexcept { return windowLength - 1; }

    void setCeilingDb (float db) noexcept { ceiling = std::pow (10.0f, db / 20.0f); }

    void setRelease (float ms) noexcept
    {
        releaseMs = ms;
        releaseCoeff = (float) (1.0 - std::exp (-1.0 / std::max (1.0, (double) ms * 0.001 * fs)));
    }

    /** In place. bypass keeps the delay so latency is constant. Returns max GR (dB, positive). */
    float process (float* left, float* right, int numSamples, bool bypass) noexcept
    {
        float minGain = 1.0f;
        const auto L = windowLength;

        for (int i = 0; i < numSamples; ++i)
        {
            const float xl = left[i], xr = right[i];
            const float peak = std::max (std::abs (xl), std::abs (xr));
            const float required = (! bypass && peak > ceiling) ? ceiling / peak : 1.0f;

            float gain = box.next (required, releaseCoeff);
            const float between = bypass ? (pushHistory (xl, xr), 0.0f) : peakBetweenSamples (xl, xr);
            // quarter-sample steps can miss the very top of a peak by up to 0.1 dB: aim that much under
            const float ispCeiling = ceiling * 0.988f;
            gain = std::min (gain, ispBox.next (between > ispCeiling ? ispCeiling / between : 1.0f, releaseCoeff));

            const auto slot = (size_t) writePos;
            // --- delay line: read the sample written L-1 samples ago ---
            const auto readSlot = (size_t) ((writePos + 1) % L);
            delayL[slot] = xl;
            delayR[slot] = xr;
            const float dl = delayL[readSlot];
            const float dr = delayR[readSlot];

            writePos = (writePos + 1) % L;

            if (bypass)
            {
                left[i] = dl;
                right[i] = dr;
            }
            else
            {
                left[i]  = std::clamp (dl * gain, -ceiling, ceiling);
                right[i] = std::clamp (dr * gain, -ceiling, ceiling);
                minGain = std::min (minGain, gain);
            }
        }

        lastGrDb = minGain < 1.0f ? -20.0f * std::log10 (std::max (minGain, 1.0e-9f)) : 0.0f;
        return lastGrDb;
    }

    float getLastGainReductionDb() const noexcept { return lastGrDb; }
    float getCeilingLinear() const noexcept { return ceiling; }

private:
    /** One gain path: sliding minimum -> release -> box average (see the class comment). */
    struct GainPath
    {
        void prepare (int holdLength, int averageLength)
        {
            hold = holdLength; average = averageLength;
            boxBuffer.assign ((size_t) average, 1.0f);
            value.assign ((size_t) hold, 1.0f);
            index.assign ((size_t) hold, 0);
        }
        void reset() noexcept
        {
            std::fill (boxBuffer.begin(), boxBuffer.end(), 1.0f);
            boxSum = (double) average;
            pos = head = tail = count = 0;
            now = 0;
            released = 1.0f;
        }
        float next (float required, float releaseCoeff) noexcept
        {
            // expire first so the ring never holds more than `hold` entries
            if (count > 0 && index[(size_t) head] <= now - hold) { head = (head + 1) % hold; --count; }
            while (count > 0 && value[(size_t) back()] >= required) { tail = back(); --count; }
            value[(size_t) tail] = required;
            index[(size_t) tail] = now;
            tail = (tail + 1) % hold;
            ++count;
            ++now;
            const float held = value[(size_t) head];

            released = held < released ? held : released + (held - released) * releaseCoeff;   // release: upward only

            boxSum += (double) released - (double) boxBuffer[(size_t) pos];
            boxBuffer[(size_t) pos] = released;
            pos = (pos + 1) % average;
            return (float) (boxSum / (double) average);
        }
        int back() const noexcept { return (tail + hold - 1) % hold; }

        std::vector<float> boxBuffer, value;
        std::vector<juce::int64> index;
        double boxSum = 0.0;
        float released = 1.0f;
        juce::int64 now = 0;
        int hold = 2, average = 2, pos = 0, head = 0, tail = 0, count = 0;
    };

    void pushHistory (float l, float r) noexcept
    {
        histPos = (histPos + kTaps - 1) % kTaps;                 // newest first; written twice so reads are contiguous
        histL[(size_t) histPos] = histL[(size_t) (histPos + kTaps)] = l;
        histR[(size_t) histPos] = histR[(size_t) (histPos + kTaps)] = r;
    }
    /** Largest interpolated value between the two samples kHalf-1 and kHalf back. */
    float peakBetweenSamples (float l, float r) noexcept
    {
        pushHistory (l, r);
        float peak = 0.0f;
        const float* a = histL.data() + histPos;
        const float* b = histR.data() + histPos;
        for (const auto& c : fir)
        {
            float sl = 0.0f, sr = 0.0f;
            for (int k = 0; k < kTaps; ++k) { sl += c[(size_t) k] * a[k]; sr += c[(size_t) k] * b[k]; }
            peak = std::max (peak, std::max (std::abs (sl), std::abs (sr)));
        }
        return peak;
    }

    double fs = 44100.0;
    int windowLength = 2;
    float ceiling = 1.0f, releaseMs = 80.0f, releaseCoeff = 0.0f, lastGrDb = 0.0f;

    std::vector<float> delayL, delayR;
    GainPath box, ispBox;
    std::array<std::array<float, kTaps>, kPhases> fir {};
    std::array<float, 2 * kTaps> histL {}, histR {};
    int writePos = 0, histPos = 0;
};
} // namespace hem
