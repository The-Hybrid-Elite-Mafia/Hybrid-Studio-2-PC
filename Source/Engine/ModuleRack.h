#pragma once

#include "Modules/ModuleRegistry.h"
#include "Modules/ModuleBase.h"

namespace hem
{
/**
    Master insert rack: 8 ordered slots on the master bus (before EQ -> comp -> limiter).

    Every implemented module type exists exactly once (constructed and bound at engine
    construction, prepared in prepareToPlay), so changing a slot never allocates.
    Slot assignment is an APVTS choice parameter per slot ("rack_slotN"); the audio thread
    reads those atomics, ignores duplicates / unbuilt types, and on any change crossfades
    the whole rack to dry (5 ms), swaps the chain, resets entering modules, and fades back.
*/
class ModuleRack
{
    static_assert (RackTaps::kTaps == kRackSlots + 1);
public:
    static constexpr double kSwapFadeMs = 5.0;

    void create (juce::AudioProcessorValueTreeState& apvts)
    {
        for (int s = 0; s < kRackSlots; ++s)
            slotParams[(size_t) s] = apvts.getRawParameterValue (rackSlotParamId (s));

        allBound = true;
        for (const auto& info : moduleRegistry())
            if (info.create)
            {
                auto mod = info.create();
                allBound = mod->bindParams (info, apvts) && allBound;
                modules[(size_t) info.index] = std::move (mod);
            }
        active.fill (0);
        pending.fill (0);
    }

    void prepare (double fs, int maxBlock)
    {
        for (auto& m : modules)
            if (m != nullptr) m->prepareBase (fs, maxBlock);
        dry.setSize (2, maxBlock, false, true, false);
        tapBuf.setSize (2 * RackTaps::kTaps, maxBlock, false, true, false);
        fadeStep = 1.0f / (float) juce::jmax (1, (int) std::lround (kSwapFadeMs * 0.001 * fs));
        active = wantedConfig();
        pending = active;
        mix = 1.0f;
        state = State::idle;
    }

    /** Audio thread. n <= maxBlock. */
    void process (float* left, float* right, int n) noexcept
    {
        const auto wanted = wantedConfig();
        if (wanted != active)
        {
            pending = wanted;
            if (state == State::idle || state == State::fadingIn)
                state = State::fadingOut;
        }

        const bool anyActive = std::any_of (active.begin(), active.end(), [] (int i) { return i > 0; });
        if (! anyActive && state == State::idle)
            return;

        juce::FloatVectorOperations::copy (dry.getWritePointer (0), left, n);
        juce::FloatVectorOperations::copy (dry.getWritePointer (1), right, n);

        // every point of the chain is kept for this block (Delta Monitor compares any two of them)
        auto keepTap = [&] (int k)
        {
            juce::FloatVectorOperations::copy (tapBuf.getWritePointer (2 * k), left, n);
            juce::FloatVectorOperations::copy (tapBuf.getWritePointer (2 * k + 1), right, n);
            taps.left[(size_t) k]  = tapBuf.getReadPointer (2 * k);
            taps.right[(size_t) k] = tapBuf.getReadPointer (2 * k + 1);
        };
        keepTap (0);
        taps.latency[0] = 0;
        for (int s = 0; s < kRackSlots; ++s)
        {
            const int idx = active[(size_t) s];
            int lat = 0;
            if (idx > 0)
            {
                auto& m = *modules[(size_t) idx];
                taps.slot = s;
                m.setRackTaps (&taps);
                m.run (left, right, n);
                m.setRackTaps (nullptr);
                lat = m.getLatency();
            }
            keepTap (s + 1);
            taps.latency[(size_t) s + 1] = taps.latency[(size_t) s] + lat;
        }

        if (state != State::idle || mix < 1.0f)
        {
            const float* dL = dry.getReadPointer (0);
            const float* dR = dry.getReadPointer (1);
            for (int i = 0; i < n; ++i)
            {
                if (state == State::fadingOut)
                {
                    mix = juce::jmax (0.0f, mix - fadeStep);
                }
                else if (state == State::fadingIn)
                {
                    mix = juce::jmin (1.0f, mix + fadeStep);
                    if (mix >= 1.0f) state = State::idle;
                }
                left[i]  = dL[i] + (left[i]  - dL[i]) * mix;
                right[i] = dR[i] + (right[i] - dR[i]) * mix;
            }

            if (state == State::fadingOut && mix <= 0.0f)
            {
                for (int idx : pending)
                    if (idx > 0 && std::find (active.begin(), active.end(), idx) == active.end())
                        modules[(size_t) idx]->resetBase();
                active = pending;
                state = State::fadingIn;
            }
        }
    }

    /** Latency of the configured chain for the current parameters (any thread). */
    int getLatency() const noexcept
    {
        int total = 0;
        for (int idx : wantedConfig())
            if (idx > 0) total += modules[(size_t) idx]->getLatency();
        return total;
    }

    ModuleBase* getModule (int index) const noexcept
    {
        return (index >= 1 && index <= kNumModuleTypes) ? modules[(size_t) index].get() : nullptr;
    }

    bool isAllBound() const noexcept { return allBound; }
    int getSlotModule (int slot) const noexcept { return wantedConfig()[(size_t) slot]; }

private:
    enum class State { idle, fadingOut, fadingIn };

    std::array<int, kRackSlots> wantedConfig() const noexcept
    {
        std::array<int, kRackSlots> cfg {};
        std::array<bool, kNumModuleTypes + 1> used {};
        for (int s = 0; s < kRackSlots; ++s)
        {
            const int idx = slotParams[(size_t) s] != nullptr ? (int) slotParams[(size_t) s]->load (std::memory_order_relaxed) : 0;
            if (idx >= 1 && idx <= kNumModuleTypes && modules[(size_t) idx] != nullptr && ! used[(size_t) idx])
            {
                cfg[(size_t) s] = idx;
                used[(size_t) idx] = true;
            }
        }
        return cfg;
    }

    std::array<std::atomic<float>*, kRackSlots> slotParams {};
    std::array<std::unique_ptr<ModuleBase>, kNumModuleTypes + 1> modules;
    std::array<int, kRackSlots> active {}, pending {};
    juce::AudioBuffer<float> dry, tapBuf;
    RackTaps taps;
    float mix = 1.0f, fadeStep = 0.01f;
    State state = State::idle;
    bool allBound = false;
};
} // namespace hem
