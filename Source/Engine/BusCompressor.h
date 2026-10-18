#pragma once

#include <algorithm>
#include <cmath>

namespace hem
{
/** Stereo-linked feed-forward bus compressor.
    Peak detector -> soft-knee static curve -> attack/release smoothing in the dB
    domain -> makeup -> dry/wet mix. All state is scalar; no allocation anywhere. */
class BusCompressor
{
public:
    struct Settings
    {
        float thresholdDb = -12.0f;
        float ratio       = 2.0f;
        float attackMs    = 10.0f;
        float releaseMs   = 120.0f;
        float kneeDb      = 6.0f;
        float makeupDb    = 0.0f;
        float mix         = 1.0f;   // 0..1
    };

    void prepare (double sampleRate) noexcept
    {
        fs = sampleRate;
        reset();
        setSettings (settings);
    }

    void reset() noexcept { envDb = 0.0f; lastGrDb = 0.0f; }

    void setSettings (const Settings& s) noexcept
    {
        settings = s;
        attackCoeff  = timeToCoeff (s.attackMs);
        releaseCoeff = timeToCoeff (s.releaseMs);
        makeupLin = std::pow (10.0f, s.makeupDb / 20.0f);
    }

    /** Processes in place. Returns the maximum gain reduction (positive dB) in the block. */
    float process (float* left, float* right, int numSamples) noexcept
    {
        float maxGr = 0.0f;
        const float slope = 1.0f - 1.0f / std::max (1.0f, settings.ratio);
        const float knee = settings.kneeDb;
        const float thr = settings.thresholdDb;
        const float wet = settings.mix, dry = 1.0f - settings.mix;

        for (int i = 0; i < numSamples; ++i)
        {
            const float l = left[i], r = right[i];
            const float peak = std::max (std::abs (l), std::abs (r));
            const float inDb = peak > 1.0e-9f ? 20.0f * std::log10 (peak) : -180.0f;

            float targetGr = 0.0f; // positive = reduction
            const float over = inDb - thr;
            if (knee > 0.0f && 2.0f * std::abs (over) <= knee)
                targetGr = slope * (over + knee * 0.5f) * (over + knee * 0.5f) / (2.0f * knee);
            else if (over > 0.0f)
                targetGr = slope * over;

            const float coeff = targetGr > envDb ? attackCoeff : releaseCoeff;
            envDb = targetGr + coeff * (envDb - targetGr);
            maxGr = std::max (maxGr, envDb);

            const float g = std::pow (10.0f, -envDb / 20.0f) * makeupLin;
            left[i]  = l * (dry + wet * g);
            right[i] = r * (dry + wet * g);
        }

        lastGrDb = maxGr;
        return maxGr;
    }

    float getLastGainReductionDb() const noexcept { return lastGrDb; }

    /** Static curve, exposed for unit tests: output level for a steady input level. */
    static float staticCurveDb (float inDb, float thr, float ratio, float knee) noexcept
    {
        const float slope = 1.0f - 1.0f / std::max (1.0f, ratio);
        const float over = inDb - thr;
        float gr = 0.0f;
        if (knee > 0.0f && 2.0f * std::abs (over) <= knee)
            gr = slope * (over + knee * 0.5f) * (over + knee * 0.5f) / (2.0f * knee);
        else if (over > 0.0f)
            gr = slope * over;
        return inDb - gr;
    }

private:
    float timeToCoeff (float ms) const noexcept
    {
        const double samples = std::max (1.0e-3, (double) ms * 0.001 * fs);
        return (float) std::exp (-1.0 / samples);
    }

    double fs = 44100.0;
    Settings settings;
    float attackCoeff = 0.0f, releaseCoeff = 0.0f, makeupLin = 1.0f;
    float envDb = 0.0f, lastGrDb = 0.0f;
};
} // namespace hem
