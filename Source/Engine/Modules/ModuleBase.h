#pragma once

#include "ModuleSpec.h"
#include "DspUtil.h"
#include "../SmoothParam.h"
#include "../Telemetry.h"
#include <array>
#include <atomic>

namespace hem
{
/** Signals at every point of the master rack for the current block (set by ModuleRack before
    each module runs). tap 0 = rack input, tap s + 1 = output of slot s. latency[k] = total latency
    reported by the modules before tap k. Pointers stay valid only during that module's run(). */
struct RackTaps
{
    static constexpr int kTaps = 9;   // kRackSlots + 1
    std::array<const float*, kTaps> left {}, right {};
    std::array<int, kTaps> latency {};
    int slot = 0;                     // slot of the module being run (its input is tap `slot`)
};

/** audio -> UI telemetry for one module (all lock-free). */
struct ModuleTelemetry
{
    PeakCell inL, inR, outL, outR;
    std::array<PeakCell, 16> peak;               // module-defined, consumed with take()
    std::array<std::atomic<float>, 16> state {}; // module-defined, read with load()
};

/**
    Base for every insert module.

    The base owns everything common so each module only writes its DSP:
      - bypass with a 5 ms crossfade against a latency-compensated dry signal
      - knobs that glide instead of stepping once per block (see SmoothParam.h): process() is
        called in short slices while a knob moves and once per block, with exact values, otherwise
      - input/output peak metering
      - a 4-channel lock-free FIFO (in L/R, out L/R) for the editor's displays,
        written only while an editor is listening
    All buffers are allocated in prepareBase(); run() never allocates or locks.
*/
class ModuleBase
{
public:
    static constexpr int kFifoSize = 1 << 14;
    static constexpr double kBypassFadeMs = 5.0;

    ModuleBase() = default;
    virtual ~ModuleBase() = default;

    /** Message thread, once: resolves every local param id. Returns false if any id is missing. */
    bool bindParams (const ModuleInfo& info, juce::AudioProcessorValueTreeState& apvts)
    {
        bool ok = true;
        auto get = [&] (const char* local) -> SmoothParam*
        {
            static std::atomic<float> dummy { 0.0f };
            auto* p = apvts.getRawParameterValue (info.paramId (local));
            if (p == nullptr) { ok = false; jassertfalse; return smoothed.add (&dummy, false, 0.0f, 1.0f); }
            const auto* ranged = apvts.getParameter (info.paramId (local));
            const auto& range = ranged->getNormalisableRange();
            const bool isKnob = dynamic_cast<const juce::AudioParameterFloat*> (ranged) != nullptr;
            return smoothed.add (p, isKnob, range.start, range.end);
        };
        bypassParam = apvts.getRawParameterValue (info.paramId ("bypass"));
        bind (get);
        bindState (apvts, info);
        return ok;
    }

    // ---- optional message-thread hooks (default: nothing) ----
    /** Called after a project/state restore so modules can reload non-parameter resources. */
    virtual void onStateRestored() {}
    /** Offline (export) render: set before state restore / prepare. Monitoring-only features
        (A/B listen sources, analysis) must not reach a bounce. */
    void setOfflineRender (bool isOffline) noexcept { offlineRender = isOffline; }
    bool isOfflineRender() const noexcept { return offlineRender; }

    /** Text for readouts of format "text" (cell = which string). */
    virtual juce::String getText (int /*which*/) const { return {}; }
    /** File drop / chooser target (e.g. a reference track). */
    virtual void loadFile (const juce::File&) {}
    /** File chooser on a plate with several LOAD buttons (slot 0 = the plain loadFile). */
    virtual void loadFileFor (int slot, const juce::File& f) { if (slot == 0) loadFile (f); }
    virtual juce::String fileWildcard() const { return "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3"; }
    /** One-shot actions from plate buttons (module-defined ids). */
    virtual void performAction (int /*actionId*/) {}

    /** Aux display channels (e.g. per-band audio for per-band scopes). Message thread reader. */
    int getAuxChannels() const noexcept { return auxChannels; }
    int readAux (float* const* dest, int maxFrames) noexcept
    {
        if (auxChannels == 0) return 0;
        const auto r = auxFifo.read (juce::jmin (maxFrames, auxFifo.getNumReady()));
        for (int c = 0; c < auxChannels; ++c)
        {
            if (r.blockSize1 > 0) juce::FloatVectorOperations::copy (dest[c], auxBuf.getReadPointer (c, r.startIndex1), r.blockSize1);
            if (r.blockSize2 > 0) juce::FloatVectorOperations::copy (dest[c] + r.blockSize1, auxBuf.getReadPointer (c, r.startIndex2), r.blockSize2);
        }
        return r.blockSize1 + r.blockSize2;
    }

    void prepareBase (double fs, int maxBlockSize)
    {
        sampleRate = fs;
        maxBlock = juce::jmax (1, maxBlockSize);
        dry.setSize (2, maxBlock, false, true, false);
        dryDelayL.prepare (juce::jmax (1, getMaxLatency()));
        dryDelayR.prepare (juce::jmax (1, getMaxLatency()));
        fadeStep = 1.0f / (float) juce::jmax (1, (int) std::lround (kBypassFadeMs * 0.001 * fs));
        fifo.reset();
        auxFifo.reset();
        if (auxChannels > 0)
            auxBuf.setSize (auxChannels, kFifoSize, false, true, false);
        smoothed.prepare (fs);
        prepare (fs, maxBlock);
        wet = (bypassParam != nullptr && bypassParam->load() > 0.5f) ? 0.0f : 1.0f;
        reset();
    }

    void resetBase() noexcept
    {
        dryDelayL.reset();
        dryDelayR.reset();
        smoothed.snap();
        reset();
    }

    /** Audio thread. In place, n <= maxBlock. */
    void run (float* left, float* right, int n) noexcept
    {
        jassert (n <= maxBlock);
        publishPeak (telemetry.inL, left, n);
        publishPeak (telemetry.inR, right, n);

        float* dL = dry.getWritePointer (0);
        float* dR = dry.getWritePointer (1);
        juce::FloatVectorOperations::copy (dL, left, n);
        juce::FloatVectorOperations::copy (dR, right, n);

        const bool bypassed = bypassParam != nullptr && bypassParam->load (std::memory_order_relaxed) > 0.5f;
        const float target = bypassed ? 0.0f : 1.0f;
        const int latency = juce::jlimit (0, getMaxLatency(), latencySamples());

        // latency-compensated dry (always fed so crossfades line up)
        for (int i = 0; i < n; ++i)
        {
            dryDelayL.push (dL[i]);
            dryDelayR.push (dR[i]);
            dL[i] = dryDelayL.tap (latency);
            dR[i] = dryDelayR.tap (latency);
        }

        if (bypassed && wet <= 0.0f)
        {
            juce::FloatVectorOperations::copy (left, dL, n);
            juce::FloatVectorOperations::copy (right, dR, n);
        }
        else
        {
            if (wet <= 0.0f)
            {
                smoothed.snap();
                reset();   // re-entering from full bypass: start from clean state (allocation-free)
            }

            smoothed.run (n, [&] (int pos, int len) { sliceStart = pos; process (left + pos, right + pos, len); });

            if (wet < target || wet > target || wet < 1.0f)
            {
                for (int i = 0; i < n; ++i)
                {
                    wet = target > wet ? juce::jmin (target, wet + fadeStep) : juce::jmax (target, wet - fadeStep);
                    left[i]  = dL[i] + (left[i]  - dL[i]) * wet;
                    right[i] = dR[i] + (right[i] - dR[i]) * wet;
                }
            }
        }

        publishPeak (telemetry.outL, left, n);
        publishPeak (telemetry.outR, right, n);

        if (uiListening.load (std::memory_order_relaxed))
        {
            const auto w = fifo.write (n);
            auto copy = [&] (int dst, int src, int len)
            {
                if (len <= 0) return;
                juce::FloatVectorOperations::copy (fifoBuf.getWritePointer (0, dst), dL + src, len);
                juce::FloatVectorOperations::copy (fifoBuf.getWritePointer (1, dst), dR + src, len);
                juce::FloatVectorOperations::copy (fifoBuf.getWritePointer (2, dst), left + src, len);
                juce::FloatVectorOperations::copy (fifoBuf.getWritePointer (3, dst), right + src, len);
            };
            copy (w.startIndex1, 0, w.blockSize1);
            copy (w.startIndex2, w.blockSize1, w.blockSize2);
        }
    }

    /** Message thread (single consumer). Returns frames read into the 4 arrays. */
    int readFifo (float* inL, float* inR, float* outL, float* outR, int maxFrames) noexcept
    {
        const auto r = fifo.read (juce::jmin (maxFrames, fifo.getNumReady()));
        auto copy = [&] (int src, int dst, int len)
        {
            if (len <= 0) return;
            juce::FloatVectorOperations::copy (inL + dst,  fifoBuf.getReadPointer (0, src), len);
            juce::FloatVectorOperations::copy (inR + dst,  fifoBuf.getReadPointer (1, src), len);
            juce::FloatVectorOperations::copy (outL + dst, fifoBuf.getReadPointer (2, src), len);
            juce::FloatVectorOperations::copy (outR + dst, fifoBuf.getReadPointer (3, src), len);
        };
        copy (r.startIndex1, 0, r.blockSize1);
        copy (r.startIndex2, r.blockSize1, r.blockSize2);
        return r.blockSize1 + r.blockSize2;
    }

    /** Current latency for the current parameter values (any thread). */
    int getLatency() const noexcept { return juce::jlimit (0, getMaxLatency(), latencySamples()); }
    virtual int getMaxLatency() const noexcept { return 0; }

    /** Message thread: response curve in dB for displays (curve index is module-defined). */
    virtual double curveDb (int /*curve*/, double /*freq*/) const { return 0.0; }

    double getSampleRate() const noexcept { return sampleRate; }

    ModuleTelemetry telemetry;
    std::atomic<bool> uiListening { false };
    /** Bumped by display-only reset actions (e.g. clear an analyser's max hold); editors watch it. */
    std::atomic<int> displayResetCount { 0 };

    /** Audio thread (rack): taps for the block about to run; nullptr outside a rack. */
    void setRackTaps (const RackTaps* t) noexcept { rackTaps = t; }

protected:
    using Getter = std::function<SmoothParam* (const char*)>;
    virtual void bindState (juce::AudioProcessorValueTreeState&, const ModuleInfo&) {}

    /** Derived constructors call this to request aux display channels. */
    void setAuxChannels (int n) { auxChannels = juce::jlimit (0, 16, n); }

    /** Audio thread: push n frames of `auxChannels` channels (only while an editor listens). */
    void pushAux (const float* const* ch, int n) noexcept
    {
        if (auxChannels == 0 || ! uiListening.load (std::memory_order_relaxed)) return;
        const auto w = auxFifo.write (n);
        for (int c = 0; c < auxChannels; ++c)
        {
            if (w.blockSize1 > 0) juce::FloatVectorOperations::copy (auxBuf.getWritePointer (c, w.startIndex1), ch[c], w.blockSize1);
            if (w.blockSize2 > 0) juce::FloatVectorOperations::copy (auxBuf.getWritePointer (c, w.startIndex2), ch[c] + w.blockSize1, w.blockSize2);
        }
    }
    virtual void bind (const Getter& get) = 0;
    virtual void prepare (double fs, int maxBlockSize) = 0;
    virtual void reset() noexcept = 0;
    virtual void process (float* left, float* right, int n) noexcept = 0;
    virtual int latencySamples() const noexcept { return 0; }

    static void publishPeak (PeakCell& cell, const float* x, int n) noexcept
    {
        const auto r = juce::FloatVectorOperations::findMinAndMax (x, n);
        cell.publishMax (juce::jmax (std::abs (r.getStart()), std::abs (r.getEnd())));
    }

    double sampleRate = 44100.0;
    int maxBlock = 512;
    bool offlineRender = false;
    const RackTaps* rackTaps = nullptr;
    int sliceStart = 0;       // offset of the current process() call inside the block (index into rackTaps)

private:
    std::atomic<float>* bypassParam = nullptr;
    SmoothParamSet smoothed;       // every other parameter, gliding while its knob moves
    juce::AudioBuffer<float> dry;
    dsp::DelayLine dryDelayL, dryDelayR;
    float wet = 1.0f, fadeStep = 0.01f;
    juce::AbstractFifo fifo { kFifoSize };
    juce::AudioBuffer<float> fifoBuf { 4, kFifoSize };
    int auxChannels = 0;
    juce::AbstractFifo auxFifo { kFifoSize };
    juce::AudioBuffer<float> auxBuf;
};
} // namespace hem
