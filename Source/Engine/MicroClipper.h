#pragma once

#include <juce_dsp/juce_dsp.h>
#include <array>
#include <cmath>
#include <memory>

namespace hem
{
/**
    1Fs MICRO-CLIPPER - final waveshaping safety stage (post-limiter, pre-output).

    Signal path per block:
        drive (smoothed) -> [upsample 2x/4x] -> curve @ ceiling -> [downsample] -> safety clamp @ ceiling

    Curves
        Hard : y = clamp(x, -c, +c)        (2x/4x: clip point c * kOsHeadroom, see below)
        Soft : linear below knee k = 0.7c; above it y = k + (c-k) * tanh((|x|-k)/(c-k)).
               C1-continuous at the knee, asymptotic to c, bit-transparent below the knee at 1x.

    Oversampling
        juce::dsp::Oversampling, half-band POLYPHASE IIR, max quality.
        IIR = no lookahead, no block buffering: sample in -> sample out.
        It is NOT phase-linear: a small frequency-dependent group delay exists
        (measured in Tests: "Micro-Clipper"). 1x mode is exactly zero delay.
        The downsampling filter can overshoot the ceiling slightly after clipping;
        the final safety clamp absorbs that residue (sample-peak guarantee).

    Real-time contract
        prepare(): constructs both oversamplers and calls initProcessing (all allocation).
        process(): no allocation, no locks. Factor / enable changes crossfade between
        the old and new path over kSwitchMs using preallocated scratch buffers.
*/
class MicroClipper
{
public:
    enum class Mode { hard = 0, soft = 1 };
    static constexpr double kSwitchMs = 5.0;
    static constexpr float kKneeRatio = 0.7f;
    /** In 2x/4x paths the curve clips at ceiling * kOsHeadroom (-0.26 dB). Measured: for
        program material the half-band downsampler overshoots by ~1-2 %, so this keeps the
        downsampled signal under the ceiling and the safety clamp idle -> no re-aliasing.
        Extreme HF clipping (e.g. full-scale 7 kHz) overshoots ~40-60 %; there the clamp must
        act and the oversampling benefit is limited. See Tests "Micro-Clipper". */
    static constexpr float kOsHeadroom = 0.97f;

    struct Settings
    {
        bool enabled = false;
        Mode mode = Mode::soft;
        float driveDb = 0.0f;
        float ceilingDb = -0.1f;
        int oversamplingIndex = 1;   // 0 = 1x, 1 = 2x, 2 = 4x
    };

    void prepare (double sampleRate, int maxBlockSize)
    {
        fs = sampleRate;
        maxBlock = juce::jmax (1, maxBlockSize);

        for (int i = 0; i < 2; ++i)
        {
            oversamplers[(size_t) i] = std::make_unique<juce::dsp::Oversampling<float>> (
                2, (size_t) (i + 1), juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, true, false);
            oversamplers[(size_t) i]->initProcessing ((size_t) maxBlock);
        }

        for (auto& s : scratch)
            s.setSize (2, maxBlock, false, true, false);

        switchLength = juce::jmax (1, (int) std::lround (kSwitchMs * 0.001 * fs));
        drive.reset (fs, 0.02);
        ceiling.reset (fs, 0.02);
        drive.setCurrentAndTargetValue (dbToGain (settings.driveDb));
        ceiling.setCurrentAndTargetValue (dbToGain (settings.ceilingDb));
        activePath = targetPath (settings);
        pendingPath = activePath;
        switchPos = 0;
        lastReductionDb = 0.0f;
        reset();
    }

    void reset() noexcept
    {
        for (auto& os : oversamplers)
            if (os != nullptr) os->reset();
    }

    void setSettings (const Settings& s) noexcept
    {
        settings = s;
        drive.setTargetValue (dbToGain (s.driveDb));
        ceiling.setTargetValue (dbToGain (s.ceilingDb));

        const int wanted = targetPath (s);
        if (wanted == activePath && pendingPath != activePath)
        {
            // reversed mid-fade: swap roles and mirror the position -> output stays continuous
            std::swap (activePath, pendingPath);
            switchPos = juce::jmax (0, switchLength - switchPos);
        }
        else if (wanted != activePath && wanted != pendingPath)
        {
            pendingPath = wanted;
            switchPos = 0;
            if (pendingPath > 0 && oversamplers[(size_t) (pendingPath - 1)] != nullptr)
                oversamplers[(size_t) (pendingPath - 1)]->reset();   // allocation-free
        }
    }

    /** In place, n <= maxBlock. Returns the block's peak reduction in dB (positive). */
    float process (float* left, float* right, int n) noexcept
    {
        jassert (n <= maxBlock);
        if (activePath < 0 && pendingPath == activePath)
        {
            lastReductionDb = 0.0f;
            return 0.0f;   // fully bypassed: untouched, zero cost
        }

        // drive + ceiling ramps are rendered once and shared by both paths
        float* d = scratch[2].getWritePointer (0);
        float* c = scratch[2].getWritePointer (1);
        float peakIn = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            d[i] = drive.getNextValue();
            c[i] = ceiling.getNextValue();
            peakIn = juce::jmax (peakIn, std::abs (left[i] * d[i]), std::abs (right[i] * d[i]));
        }

        if (pendingPath == activePath)
        {
            runPath (activePath, left, right, left, right, d, c, n);
        }
        else
        {
            float* aL = scratch[0].getWritePointer (0); float* aR = scratch[0].getWritePointer (1);
            float* bL = scratch[1].getWritePointer (0); float* bR = scratch[1].getWritePointer (1);
            runPath (activePath,  left, right, aL, aR, d, c, n);
            runPath (pendingPath, left, right, bL, bR, d, c, n);

            for (int i = 0; i < n; ++i)
            {
                const float t = juce::jmin (1.0f, (float) (switchPos + i) / (float) switchLength);
                left[i]  = aL[i] + (bL[i] - aL[i]) * t;
                right[i] = aR[i] + (bR[i] - aR[i]) * t;
            }

            switchPos += n;
            if (switchPos >= switchLength)
            {
                activePath = pendingPath;
                switchPos = 0;
            }
        }

        float peakOut = 0.0f;
        for (int i = 0; i < n; ++i)
            peakOut = juce::jmax (peakOut, std::abs (left[i]), std::abs (right[i]));

        lastReductionDb = (peakIn > peakOut && peakOut > 1.0e-9f) ? 20.0f * std::log10 (peakIn / peakOut) : 0.0f;
        return lastReductionDb;
    }

    float getLastReductionDb() const noexcept { return lastReductionDb; }
    int getActivePath() const noexcept { return activePath; }

    // ---- static curve (also used by tests) ----
    static float hardClip (float x, float c) noexcept { return juce::jlimit (-c, c, x); }

    static float softClip (float x, float c) noexcept
    {
        const float k = kKneeRatio * c;
        const float a = std::abs (x);
        if (a <= k)
            return x;
        const float span = c - k;
        return std::copysign (k + span * std::tanh ((a - k) / span), x);
    }

private:
    static float dbToGain (float db) noexcept { return std::pow (10.0f, db * 0.05f); }
    static int targetPath (const Settings& s) noexcept { return s.enabled ? juce::jlimit (0, 2, s.oversamplingIndex) : -1; }

    /** path: -1 dry, 0 = 1x, 1 = 2x, 2 = 4x. in and out may alias. */
    void runPath (int path, const float* inL, const float* inR, float* outL, float* outR,
                  const float* d, const float* c, int n) noexcept
    {
        if (path < 0)
        {
            if (outL != inL) juce::FloatVectorOperations::copy (outL, inL, n);
            if (outR != inR) juce::FloatVectorOperations::copy (outR, inR, n);
            return;
        }

        const bool soft = settings.mode == Mode::soft;
        for (int i = 0; i < n; ++i)
        {
            outL[i] = inL[i] * d[i];
            outR[i] = inR[i] * d[i];
        }

        if (path == 0)
        {
            for (int i = 0; i < n; ++i)
            {
                outL[i] = soft ? softClip (outL[i], c[i]) : hardClip (outL[i], c[i]);
                outR[i] = soft ? softClip (outR[i], c[i]) : hardClip (outR[i], c[i]);
            }
            return;
        }

        auto& os = *oversamplers[(size_t) (path - 1)];
        float* chans[] = { outL, outR };
        juce::dsp::AudioBlock<float> block (chans, 2, (size_t) n);
        auto up = os.processSamplesUp (juce::dsp::AudioBlock<const float> (block));

        const int factor = 1 << path;
        const int upN = (int) up.getNumSamples();
        for (size_t ch = 0; ch < 2; ++ch)
        {
            float* x = up.getChannelPointer (ch);
            for (int i = 0; i < upN; ++i)
            {
                const float ci = c[juce::jmin (n - 1, i / factor)] * kOsHeadroom;
                x[i] = soft ? softClip (x[i], ci) : hardClip (x[i], ci);
            }
        }

        os.processSamplesDown (block);

        // safety clamp: absorbs downsampling-filter overshoot -> sample-peak guarantee
        for (int i = 0; i < n; ++i)
        {
            outL[i] = hardClip (outL[i], c[i]);
            outR[i] = hardClip (outR[i], c[i]);
        }
    }

    double fs = 44100.0;
    int maxBlock = 512;
    Settings settings;
    std::array<std::unique_ptr<juce::dsp::Oversampling<float>>, 2> oversamplers;   // [0] = 2x, [1] = 4x
    std::array<juce::AudioBuffer<float>, 3> scratch;   // A path, B path, drive/ceiling ramps
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Multiplicative> drive { 1.0f }, ceiling { 1.0f };
    int activePath = -1, pendingPath = -1;
    int switchPos = 0, switchLength = 1;
    float lastReductionDb = 0.0f;
};
} // namespace hem
