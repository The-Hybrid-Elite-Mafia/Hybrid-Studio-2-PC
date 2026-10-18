#pragma once

#include <juce_dsp/juce_dsp.h>
#include <vector>

namespace hem::dsp
{
/**
    One channel of a phase vocoder frame transform (allocation happens only in prepare()).
    Works on JUCE real-FFT data (interleaved re/im, bins 0..N/2).
      - instantaneous frequency from the phase advance over the analysis hop
      - spectral envelope = moving average of log magnitude (width grows with frequency)
      - pitch ratio p moves the fine structure (bin j reads bin j / p, frequency * p)
      - formant ratio fr places the envelope at E(j / fr): fr = 1 keeps the formants where
        they were (formant preserving), fr = p moves them with the pitch (classic shifter)
      - synthesis phases accumulate over the synthesis hop (time stretch when it differs)
      - transients (spectral flux > transientRatio x its running average) copy the analysis
        phases instead of accumulating, which keeps attacks sharp (transientRatio 0 = off)
    With p = 1, fr = 1 and equal hops the frame passes unchanged (bit-transparent).
*/
class PvChannel
{
public:
    void prepare (int fftSize, double sampleRate)
    {
        N = fftSize; K = N / 2 + 1;
        envBins = juce::jmax (2, (int) std::lround (300.0 * N / juce::jmax (1.0, sampleRate)));   // +/-300 Hz
        for (auto* v : { &lastPhase, &sumPhase, &mag, &phase, &freq, &env, &logPrefix, &prevMag, &peakLog })
            v->assign ((size_t) K + 1, 0.0f);
        reset();
    }
    void reset() noexcept
    {
        std::fill (lastPhase.begin(), lastPhase.end(), 0.0f);
        std::fill (sumPhase.begin(), sumPhase.end(), 0.0f);
        std::fill (prevMag.begin(), prevMag.end(), 0.0f);
        fluxAvg = 0.0f;
    }

    /** Spectral flux of this frame vs the previous one (call after transform). */
    float lastFlux() const noexcept { return flux; }

    void transform (float* data, int hopA, int hopS, float p, float fr, float transientRatio = 0.0f, bool forceReset = false) noexcept
    {
        const float twoPi = juce::MathConstants<float>::twoPi;
        flux = 0.0f;
        for (int k = 0; k < K; ++k)
        {
            const float re = data[2 * k], im = data[2 * k + 1];
            mag[(size_t) k] = std::sqrt (re * re + im * im);
            phase[(size_t) k] = std::atan2 (im, re);
            const float omega = twoPi * (float) k / (float) N;
            float d = phase[(size_t) k] - lastPhase[(size_t) k] - omega * (float) hopA;
            d -= twoPi * std::round (d / twoPi);
            freq[(size_t) k] = omega + d / (float) hopA;
            lastPhase[(size_t) k] = phase[(size_t) k];
            flux += juce::jmax (0.0f, mag[(size_t) k] - prevMag[(size_t) k]);
            prevMag[(size_t) k] = mag[(size_t) k];
        }
        const bool resetPhase = forceReset || (transientRatio > 0.0f && fluxAvg > 1.0e-6f && flux > transientRatio * fluxAvg);
        fluxAvg = fluxAvg * 0.9f + flux * 0.1f;

        if (std::abs (p - 1.0f) < 1.0e-5f && std::abs (fr - 1.0f) < 1.0e-5f && hopA == hopS)
        {
            for (int k = 0; k < K; ++k) sumPhase[(size_t) k] = phase[(size_t) k];
            return;   // unchanged
        }

        // spectral envelope: the peaks (moving maximum over +/-300 Hz or +/-8 %, wider than the
        // harmonic spacing of a voice) joined by a log-domain moving average
        for (int k = 0; k < K; ++k)
        {
            const int half = juce::jmax (envBins, (int) (k * 0.08f));
            float mx = 0.0f;
            for (int j = juce::jmax (0, k - half); j <= juce::jmin (K - 1, k + half); ++j) mx = juce::jmax (mx, mag[(size_t) j]);
            peakLog[(size_t) k] = std::log (mx + 1.0e-9f);
        }
        logPrefix[0] = 0.0f;
        for (int k = 0; k < K; ++k) logPrefix[(size_t) k + 1] = logPrefix[(size_t) k] + peakLog[(size_t) k];
        for (int k = 0; k < K; ++k)
        {
            const int half = juce::jmax (envBins / 2, (int) (k * 0.04f));
            const int a = juce::jmax (0, k - half), b = juce::jmin (K - 1, k + half);
            env[(size_t) k] = std::exp ((logPrefix[(size_t) b + 1] - logPrefix[(size_t) a]) / (float) (b - a + 1));
        }
        auto envAt = [&] (float pos)
        {
            if (pos >= (float) (K - 1)) return env[(size_t) K - 1];
            const int i = (int) pos; const float t = pos - (float) i;
            return env[(size_t) i] + (env[(size_t) i + 1] - env[(size_t) i]) * t;
        };

        for (int j = 0; j < K; ++j)
        {
            const float src = (float) j / p;
            float m = 0.0f, f = 0.0f, ph = 0.0f;
            if (src < (float) (K - 1))
            {
                const int k = (int) src; const float t = src - (float) k;
                const float flat0 = mag[(size_t) k] / env[(size_t) k], flat1 = mag[(size_t) k + 1] / env[(size_t) k + 1];
                m = (flat0 + (flat1 - flat0) * t) * envAt ((float) j / fr);
                const int near = t < 0.5f ? k : k + 1;
                f = freq[(size_t) near] * p;
                ph = phase[(size_t) near];
            }
            sumPhase[(size_t) j] = resetPhase ? ph : sumPhase[(size_t) j] + f * (float) hopS;
            sumPhase[(size_t) j] -= twoPi * std::floor (sumPhase[(size_t) j] / twoPi);
            data[2 * j] = m * std::cos (sumPhase[(size_t) j]);
            data[2 * j + 1] = m * std::sin (sumPhase[(size_t) j]);
        }
    }

private:
    int N = 2048, K = 1025, envBins = 13;
    float flux = 0.0f, fluxAvg = 0.0f;
    std::vector<float> lastPhase, sumPhase, mag, phase, freq, env, logPrefix, prevMag, peakLog;
};

/** Periodic Hann window. */
inline void periodicHann (float* w, int n)
{
    for (int k = 0; k < n; ++k) w[k] = (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * k / n));
}

/**
    Offline time stretch + pitch shift of a whole clip (message / worker thread only; allocates).
    stretch = output length / input length. pitchRatio = frequency ratio. preserveFormants keeps
    the spectral envelope in place. fftOrder 10 / 11 / 12; transients (spectral flux jumps)
    reset the synthesis phases when transientReset is true. shouldExit is polled to cancel.
*/
inline juce::AudioBuffer<float> renderStretch (const juce::AudioBuffer<float>& in, double sampleRate, double stretch, double pitchRatio,
                                               bool preserveFormants, int fftOrder, bool transientReset,
                                               const std::function<bool()>& shouldExit)
{
    const int N = 1 << fftOrder, hopA = N / 4;
    const int hopS = juce::jmax (1, (int) std::lround (hopA * stretch));
    const double exactStretch = (double) hopS / hopA;
    const int inLen = in.getNumSamples();
    const int frames = inLen / hopA + 2;
    const int outLen = (int) std::lround (inLen * exactStretch);
    const int chans = in.getNumChannels();
    juce::AudioBuffer<float> out (chans, outLen + N);
    out.clear();
    std::vector<float> win ((size_t) N), norm ((size_t) outLen + (size_t) N, 0.0f), data ((size_t) N * 2);
    periodicHann (win.data(), N);
    juce::dsp::FFT fft (fftOrder);
    const float p = (float) pitchRatio, fr = preserveFormants ? 1.0f : p;

    for (int c = 0; c < chans; ++c)
    {
        PvChannel pv;
        pv.prepare (N, sampleRate);
        const float* x = in.getReadPointer (c);
        float* y = out.getWritePointer (c);
        for (int f = 0; f < frames; ++f)
        {
            if (shouldExit && shouldExit()) return {};
            const int a = f * hopA - N / 2, s = f * hopS - N / 2;
            std::fill (data.begin(), data.end(), 0.0f);
            for (int i = 0; i < N; ++i)
            {
                const int idx = a + i;
                if (idx >= 0 && idx < inLen) data[(size_t) i] = x[idx] * win[(size_t) i];
            }
            fft.performRealOnlyForwardTransform (data.data(), true);
            pv.transform (data.data(), hopA, hopS, p, fr, transientReset ? 2.5f : 0.0f, f == 0);
            fft.performRealOnlyInverseTransform (data.data());
            for (int i = 0; i < N; ++i)
            {
                const int idx = s + i;
                if (idx < 0 || idx >= outLen) continue;
                y[idx] += data[(size_t) i] * win[(size_t) i];
                if (c == 0) norm[(size_t) idx] += win[(size_t) i] * win[(size_t) i];
            }
        }
    }
    for (int c = 0; c < chans; ++c)
    {
        float* y = out.getWritePointer (c);
        for (int i = 0; i < outLen; ++i) y[i] = norm[(size_t) i] > 1.0e-3f ? y[i] / norm[(size_t) i] : 0.0f;
    }
    out.setSize (chans, outLen, true);
    return out;
}
} // namespace hem::dsp
