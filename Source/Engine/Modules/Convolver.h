#pragma once

#include <juce_dsp/juce_dsp.h>
#include <complex>
#include <vector>

namespace hem::dsp
{
/**
    Impulse response prepared for the uniform-partitioned convolver: resampled to the engine
    rate and transformed into 512-sample partitions (built on the message thread only).
*/
struct ConvIr final : public juce::ReferenceCountedObject
{
    using Ptr = juce::ReferenceCountedObjectPtr<ConvIr>;
    static constexpr int kBlock = 512, kFft = 2 * kBlock, kBins = kBlock + 1;

    int partitions = 0;
    int lengthSamples = 0;                    // at the engine rate
    double engineRate = 48000.0, nativeRate = 48000.0;
    double seconds = 0.0;
    juce::String name;
    std::array<std::vector<std::complex<float>>, 2> spectra;   // partitions * kBins per channel
    std::vector<float> envelope;              // 512 columns of peak |amplitude| (display)

    /** Message thread. ir: 1 or 2 channels at irRate. Energy-normalised so a full-scale
        impulse response sits near unity loudness. maxSeconds bounds the length. */
    static Ptr build (const juce::AudioBuffer<float>& ir, double irRate, double fs, double maxSeconds, const juce::String& name, bool normalise = true)
    {
        Ptr r (new ConvIr());
        r->engineRate = fs; r->nativeRate = irRate; r->name = name;
        const int inLen = ir.getNumSamples();
        const double ratio = irRate / fs;
        int outLen = (int) std::floor ((double) inLen / ratio);
        outLen = juce::jlimit (1, (int) (maxSeconds * fs), outLen);
        juce::AudioBuffer<float> res (2, outLen);
        for (int c = 0; c < 2; ++c)
        {
            const float* src = ir.getReadPointer (juce::jmin (c, ir.getNumChannels() - 1));
            float* dst = res.getWritePointer (c);
            if (std::abs (ratio - 1.0) < 1.0e-9)
                juce::FloatVectorOperations::copy (dst, src, juce::jmin (outLen, inLen));
            else
            {
                juce::LagrangeInterpolator interp;
                interp.process (ratio, src, dst, outLen, inLen, 0);
            }
        }
        if (normalise)
        {
            double e = 0.0;
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < outLen; ++i) e += (double) res.getSample (c, i) * res.getSample (c, i);
            const float g = e > 1.0e-12 ? (float) (1.0 / std::sqrt (e * 0.5)) : 0.0f;
            res.applyGain (g);
        }
        r->lengthSamples = outLen;
        r->seconds = outLen / fs;
        r->partitions = (outLen + kBlock - 1) / kBlock;

        juce::dsp::FFT fft (10);   // 1024
        std::vector<float> work ((size_t) kFft * 2);
        for (int c = 0; c < 2; ++c)
        {
            auto& s = r->spectra[(size_t) c];
            s.assign ((size_t) r->partitions * kBins, {});
            for (int p = 0; p < r->partitions; ++p)
            {
                std::fill (work.begin(), work.end(), 0.0f);
                for (int i = 0; i < kBlock; ++i)
                {
                    const int idx = p * kBlock + i;
                    if (idx < outLen) work[(size_t) i] = res.getSample (c, idx);
                }
                fft.performRealOnlyForwardTransform (work.data(), true);
                for (int b = 0; b < kBins; ++b)
                    s[(size_t) (p * kBins + b)] = { work[(size_t) (2 * b)], work[(size_t) (2 * b + 1)] };
            }
        }
        r->envelope.assign (512, 0.0f);
        for (int i = 0; i < outLen; ++i)
        {
            const int col = (int) ((juce::int64) i * 512 / outLen);
            r->envelope[(size_t) col] = juce::jmax (r->envelope[(size_t) col], std::abs (res.getSample (0, i)), std::abs (res.getSample (1, i)));
        }
        return r;
    }

private:
    ConvIr() = default;
};

/**
    Uniform-partitioned overlap-save convolver, stereo (true stereo per channel: L * irL, R * irR).
    Latency = 512 samples. All buffers are sized in prepare(); process() never allocates.
    Partition gains let a caller shorten / fade the tail in real time without rebuilding the IR.
*/
class Convolver
{
public:
    static constexpr int B = ConvIr::kBlock, N = ConvIr::kFft, K = ConvIr::kBins;

    void prepare (int maxPartitions)
    {
        maxParts = juce::jmax (1, maxPartitions);
        for (auto& f : fdl) f.assign ((size_t) maxParts * K, {});
        for (auto& w : work) w.assign ((size_t) N * 2, 0.0f);
        for (auto& h : history) h.assign ((size_t) N, 0.0f);
        for (auto& o : outBlock) o.assign ((size_t) B, 0.0f);
        acc.assign ((size_t) K, {});
        gains.assign ((size_t) maxParts, 1.0f);
        prevGains.assign ((size_t) maxParts, 1.0f);
        fadeOut.assign ((size_t) N * 2, 0.0f);
        reset();
    }

    void reset() noexcept
    {
        for (auto& f : fdl) std::fill (f.begin(), f.end(), std::complex<float> {});
        for (auto& h : history) std::fill (h.begin(), h.end(), 0.0f);
        for (auto& o : outBlock) std::fill (o.begin(), o.end(), 0.0f);
        fill = 0; head = 0;
        gainsKnown = false;
    }

    /** usedFraction 0..1 of the IR length; the last fadeFraction of what is used is faded out. */
    void setLength (const ConvIr& ir, float usedFraction, float fadeFraction) noexcept
    {
        const int parts = juce::jmin (ir.partitions, maxParts);
        used = juce::jlimit (1, juce::jmax (1, parts), (int) std::ceil (parts * juce::jlimit (0.01f, 1.0f, usedFraction)));
        const int fadeStart = (int) (used * (1.0f - juce::jlimit (0.0f, 1.0f, fadeFraction)));
        for (int p = 0; p < used; ++p)
            gains[(size_t) p] = p < fadeStart ? 1.0f : 1.0f - (float) (p - fadeStart + 1) / (float) (used - fadeStart + 1);
    }

    /** In place is allowed (in == out). */
    void process (const float* inL, const float* inR, float* outL, float* outR, int n, const ConvIr* ir) noexcept
    {
        const float* in[2] = { inL, inR };
        float* out[2] = { outL, outR };
        for (int i = 0; i < n; ++i)
        {
            float x[2] = { in[0][i], in[1][i] };
            for (int c = 0; c < 2; ++c)
            {
                out[c][i] = outBlock[(size_t) c][(size_t) fill];
                history[(size_t) c][(size_t) (B + fill)] = x[c];
            }
            if (++fill == B)
            {
                fill = 0;
                block (ir);
            }
        }
    }

private:
    void block (const ConvIr* ir) noexcept
    {
        head = (head + maxParts - 1) % maxParts;          // newest spectrum goes to slot `head`
        const bool changed = gainsKnown && (used != prevUsed || ! std::equal (gains.begin(), gains.begin() + used, prevGains.begin()));
        for (int c = 0; c < 2; ++c)
        {
            auto& h = history[(size_t) c];
            auto& w = work[(size_t) c];
            std::fill (w.begin(), w.end(), 0.0f);
            std::copy (h.begin(), h.end(), w.begin());
            fft.performRealOnlyForwardTransform (w.data(), true);
            auto* X = fdl[(size_t) c].data() + (size_t) head * K;
            for (int b = 0; b < K; ++b) X[b] = { w[(size_t) (2 * b)], w[(size_t) (2 * b + 1)] };
            std::copy (h.begin() + B, h.end(), h.begin());   // slide: newest block becomes the old half

            render (ir, c, gains, used, w);
            auto& out = outBlock[(size_t) c];
            for (int i = 0; i < B; ++i) out[(size_t) i] = w[(size_t) (B + i)];   // overlap-save: keep the last B
            if (changed)
            {
                // the length moved since the last partition: fade from the old tail into the new one
                render (ir, c, prevGains, prevUsed, fadeOut);
                for (int i = 0; i < B; ++i)
                {
                    const float t = (float) (i + 1) / (float) B;
                    out[(size_t) i] = fadeOut[(size_t) (B + i)] + (out[(size_t) i] - fadeOut[(size_t) (B + i)]) * t;
                }
            }
        }
        std::copy (gains.begin(), gains.end(), prevGains.begin());
        prevUsed = used;
        gainsKnown = true;
    }

    /** Sums partitions x history for one channel and transforms back into w. */
    void render (const ConvIr* ir, int c, const std::vector<float>& partGains, int usedParts, std::vector<float>& w) noexcept
    {
        std::fill (acc.begin(), acc.end(), std::complex<float> {});
        if (ir != nullptr && ir->partitions > 0)
        {
            const int parts = juce::jmin (usedParts, ir->partitions, maxParts);
            const auto& H = ir->spectra[(size_t) c];
            for (int p = 0; p < parts; ++p)
            {
                const auto* Xp = fdl[(size_t) c].data() + (size_t) ((head + p) % maxParts) * K;
                const auto* Hp = H.data() + (size_t) p * K;
                const float g = partGains[(size_t) p];
                for (int b = 0; b < K; ++b) acc[(size_t) b] += Xp[b] * Hp[b] * g;
            }
        }
        for (int b = 0; b < K; ++b) { w[(size_t) (2 * b)] = acc[(size_t) b].real(); w[(size_t) (2 * b + 1)] = acc[(size_t) b].imag(); }
        fft.performRealOnlyInverseTransform (w.data());
    }

    juce::dsp::FFT fft { 10 };
    int maxParts = 1, used = 1, fill = 0, head = 0;
    std::array<std::vector<std::complex<float>>, 2> fdl;
    std::array<std::vector<float>, 2> work, history, outBlock;
    std::vector<std::complex<float>> acc;
    std::vector<float> gains, prevGains, fadeOut;
    int prevUsed = 1;
    bool gainsKnown = false;
};
} // namespace hem::dsp
