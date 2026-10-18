#pragma once

#include <juce_dsp/juce_dsp.h>
#include <array>
#include <memory>

namespace hem::dsp
{
/**
    1x / 2x / 4x oversampling for the saturation modules (stereo, in place).
    Both oversamplers are built in prepare() (message thread); process() only runs
    juce::dsp::Oversampling's pre-allocated up/down filters, so it never allocates.
    Polyphase IIR half-band filters with integer latency, so the module can report
    an exact latency and the bypass dry path stays aligned.
*/
class Oversampler
{
public:
    void prepare (int maxBlock)
    {
        for (int k = 0; k < 2; ++k)
        {
            os[(size_t) k] = std::make_unique<juce::dsp::Oversampling<float>> (
                2, (size_t) (k + 1), juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, true, true);
            os[(size_t) k]->initProcessing ((size_t) maxBlock);
        }
    }

    void reset() noexcept
    {
        for (auto& o : os) if (o) o->reset();
    }

    /** factorIndex: 0 = 1x, 1 = 2x, 2 = 4x. */
    static int factor (int factorIndex) noexcept { return 1 << juce::jlimit (0, 2, factorIndex); }

    int latency (int factorIndex) const noexcept
    {
        const int k = juce::jlimit (0, 2, factorIndex);
        return k == 0 || os[(size_t) k - 1] == nullptr ? 0 : (int) std::lround (os[(size_t) k - 1]->getLatencyInSamples());
    }
    int maxLatency() const noexcept { return juce::jmax (latency (1), latency (2)); }

    /** Runs fn (float* l, float* r, int n, double rate) at the oversampled rate, in place on L/R. */
    template <typename Fn>
    void process (int factorIndex, float* L, float* R, int n, double baseRate, Fn&& fn) noexcept
    {
        const int k = juce::jlimit (0, 2, factorIndex);
        if (k == 0 || os[(size_t) k - 1] == nullptr)
        {
            fn (L, R, n, baseRate);
            return;
        }
        float* chans[2] = { L, R };
        juce::dsp::AudioBlock<float> block (chans, 2, (size_t) n);
        auto up = os[(size_t) k - 1]->processSamplesUp (block);
        fn (up.getChannelPointer (0), up.getChannelPointer (1), (int) up.getNumSamples(), baseRate * factor (k));
        os[(size_t) k - 1]->processSamplesDown (block);
    }

private:
    std::array<std::unique_ptr<juce::dsp::Oversampling<float>>, 2> os;   // [0] = 2x, [1] = 4x
};
} // namespace hem::dsp
