#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"
#include "../SampleData.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>

namespace hem
{
namespace refmatch
{
    constexpr int kBands = 31;
    constexpr float kCentres[kBands] = { 20, 25, 31.5f, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400, 500, 630, 800,
                                         1000, 1250, 1600, 2000, 2500, 3150, 4000, 5000, 6300, 8000, 10000, 12500, 16000, 20000 };
    constexpr double kThirdOctaveQ = 4.318;           // 1 / (2 sinh(ln2 / 6))
    constexpr float kMaxCurveDb = 18.0f;
    constexpr int kFftOrder = 12, kFftSize = 1 << kFftOrder;

    /** Spectral smoothing (Gaussian across bands) then Amount. Shared by audio thread and display. */
    inline void targets (const float* raw, float smoothingPct, float amountPct, float* out) noexcept
    {
        const float sigma = 0.15f + 0.0285f * juce::jlimit (0.0f, 100.0f, smoothingPct);   // bands: ~0.15 .. 3 (1 octave)
        const float amt = juce::jlimit (0.0f, 100.0f, amountPct) * 0.01f;
        for (int i = 0; i < kBands; ++i)
        {
            float acc = 0.0f, wsum = 0.0f;
            for (int j = 0; j < kBands; ++j)
            {
                const float d = (float) (i - j) / sigma;
                const float w = std::exp (-0.5f * d * d);
                acc += w * raw[j]; wsum += w;
            }
            out[i] = amt * acc / wsum;
        }
    }

    juce::String bandName (int i) { return "c" + juce::String (i).paddedLeft ('0', 2); }
}

namespace
{
using namespace refmatch;

/**
    Reference Match.
      CAPTURE (toggle)  : the audio thread copies mono input into a lock-free FIFO; the worker
                          thread accumulates a long-term 1/3-octave power spectrum + RMS.
      LOAD (file)       : the worker decodes the reference, analyses it the same way, and hands
                          the audio to the audio thread for REFERENCE listening (safe pool handoff).
      MATCH             : curve = (reference - source), both mean-normalised over 50 Hz - 16 kHz
                          (tonal balance only), clamped +/-18 dB (+/-6 dB below 31.5 Hz / above
                          16 kHz), written to 31 hidden parameters
                          on the message thread -> saved with the project, undo/automation safe.
      REVERT            : curve -> 0 dB.
      Audio path        : Smoothing (Gaussian across bands) x Amount -> 31-band 1/3-octave bell EQ.
                          Overlapping bells are pre-compensated with an interaction matrix
                          (built in prepare) and 16 Richardson iterations whenever the target changes.
      Status            : telemetry.state[0] = 0 idle, 1 loading, 2 ref loaded, 3 capturing,
                          4 ready, 5 matched, 6 error.
      SOURCE/REFERENCE  : A/B; the reference is level-matched to the captured source RMS and
                          bypasses the EQ. 10 ms crossfade. Zero latency.
*/
class ReferenceMatch final : public ModuleBase, public juce::AsyncUpdater, private juce::Thread
{
public:
    ReferenceMatch() : juce::Thread ("HEM Reference Match")
    {
        formats.registerBasicFormats();
        refPending.store (nullptr);
    }

    ~ReferenceMatch() override
    {
        cancelPendingUpdate();
        stopThread (3000);
        refCurrent = nullptr;
    }

    // ---------------- message thread API ----------------
    void loadFile (const juce::File& f) override
    {
        {
            const juce::SpinLock::ScopedLockType sl (textLock);
            pendingLoad = f;
        }
        if (state != nullptr)
            state->state.getOrCreateChildWithName ("refmatch_m15", nullptr).setProperty ("referencePath", f.getFullPathName(), nullptr);
        notify();
    }

    void performAction (int id) override
    {
        if (id == 1) { matchRequest.store (true); notify(); }
        if (id == 2)
        {
            applyCurve ({});
            setStatus (srcOk.load() && refOk.load() ? 4 : 2, "Reverted (flat)");
        }
    }

    void onStateRestored() override
    {
        if (state == nullptr || offlineRender) return;   // a bounce never plays the reference
        const juce::File f (state->state.getChildWithName ("refmatch_m15").getProperty ("referencePath", "").toString());
        juce::String loaded;
        {
            const juce::SpinLock::ScopedLockType sl (textLock);
            loaded = loadedPath;
        }
        if (f.existsAsFile())
        {
            if (f.getFullPathName() != loaded) loadFile (f);
            return;
        }
        // this project has no reference (or it is gone): do not keep the last project's one
        if (loaded.isNotEmpty() || f != juce::File())
        {
            const juce::SpinLock::ScopedLockType sl (textLock);
            pendingLoad = juce::File();
            unloadText = f != juce::File() ? "Missing: " + f.getFileName() : juce::String ("No reference loaded");
            unloadRequest.store (true);
        }
        notify();
    }

    juce::String getText (int which) const override
    {
        const juce::SpinLock::ScopedLockType sl (textLock);
        return which == 0 ? refText : statusText;
    }

    double curveDb (int, double freq) const override
    {
        std::array<float, kBands> raw {}, t {};
        for (int i = 0; i < kBands; ++i) raw[(size_t) i] = pCurve[(size_t) i]->load();
        targets (raw.data(), pSmooth->load(), pAmount->load(), t.data());
        // interpolate in log-frequency between the bells' (ISO nominal) centres
        if (freq <= kCentres[0]) return t[0];
        if (freq >= kCentres[kBands - 1]) return t[kBands - 1];
        int i0 = 0;
        while (i0 < kBands - 2 && freq > kCentres[i0 + 1]) ++i0;
        const double frac = std::log (freq / kCentres[i0]) / std::log ((double) kCentres[i0 + 1] / kCentres[i0]);
        return t[(size_t) i0] + (t[(size_t) i0 + 1] - t[(size_t) i0]) * frac;
    }

    /** Display data: mean-normalised source / reference spectra (dB). */
    bool getSpectra (std::array<float, kBands>& src, std::array<float, kBands>& ref, bool& hasSrc, bool& hasRef) const
    {
        const juce::SpinLock::ScopedLockType sl (textLock);
        src = srcDisplay; ref = refDisplay; hasSrc = srcValid; hasRef = refValid;
        return true;
    }

protected:
    void bindState (juce::AudioProcessorValueTreeState& s, const ModuleInfo&) override
    {
        state = &s;
        startThread (juce::Thread::Priority::low);
    }

    void bind (const Getter& get) override
    {
        pAmount = get ("amount"); pSmooth = get ("smoothing"); pOut = get ("output");
        pListen = get ("listen"); pCapture = get ("capture");
        for (int i = 0; i < kBands; ++i) pCurve[(size_t) i] = get (bandName (i).toRawUTF8());
    }

    void prepare (double fs, int) override
    {
        // interaction matrix: dB response at centre i of a +1 dB bell at band j
        for (int j = 0; j < kBands; ++j)
        {
            dsp::Svf probe;
            const double f = std::min ((double) kCentres[j], fs * 0.45);
            probe.setup (fs, f, kThirdOctaveQ, dsp::Svf::Type::peak, 1.0);
            for (int i = 0; i < kBands; ++i)
                interaction[(size_t) i][(size_t) j] = (float) probe.magnitudeDb (fs, std::min ((double) kCentres[i], fs * 0.45));
        }
        float rowMax = 1.0f;                     // omega = 1 / ||A||inf  (< 2 / lambda_max -> convergent)
        for (const auto& row : interaction)
        {
            float sum = 0.0f;
            for (float v : row) sum += std::abs (v);
            rowMax = juce::jmax (rowMax, sum);
        }
        omega = 1.0f / rowMax;
        cached.fill (std::numeric_limits<float>::quiet_NaN());
        out.reset (fs, 0.02);
        listenMix.reset (fs, 0.01);
        sampleRateAtomic.store (fs);
    }

    void reset() noexcept override
    {
        for (auto& ch : eq) for (auto& f : ch) f.reset();
        out.setCurrentAndTargetValue (dsp::dbToGain (pOut->load()));
        listenMix.setCurrentAndTargetValue (pListen->load() > 0.5f && refCurrent != nullptr && ! offlineRender ? 1.0f : 0.0f);
    }

    void process (float* L, float* R, int n) noexcept override
    {
        pickUpReference();

        // --- capture (mono) ---
        const bool capturing = pCapture->load() > 0.5f && ! offlineRender;
        if (capturing)
        {
            const auto w = captureFifo.write (n);
            auto put = [&] (int dst, int src, int len) { for (int i = 0; i < len; ++i) captureBuf[(size_t) (dst + i)] = 0.5f * (L[src + i] + R[src + i]); };
            put (w.startIndex1, 0, w.blockSize1);
            put (w.startIndex2, w.blockSize1, w.blockSize2);
        }
        isCapturing.store (capturing);

        updateEq();

        out.setTargetValue (dsp::dbToGain (pOut->load()));
        const bool haveRef = refCurrent != nullptr && ! refCurrent->isEmpty();
        listenMix.setTargetValue (pListen->load() > 0.5f && haveRef && ! offlineRender ? 1.0f : 0.0f);
        const float refGain = refLevelGain.load (std::memory_order_relaxed);
        const double ratio = haveRef ? refCurrent->getSourceRate() / sampleRate : 1.0;

        for (int i = 0; i < n; ++i)
        {
            float l = L[i], r = R[i];
            for (int b = 0; b < activeCount; ++b)
            {
                const int k = activeBands[(size_t) b];
                l = eq[0][(size_t) k].process (l);
                r = eq[1][(size_t) k].process (r);
            }

            const float mix = listenMix.getNextValue();
            if (mix > 0.0f && haveRef)
            {
                const auto& s = *refCurrent;
                const int len = s.getNumFrames();
                const int i0 = (int) refPos;
                const float frac = (float) (refPos - i0);
                const int i1 = (i0 + 1) % len;
                const auto& buf = s.getBuffer();
                const int rc = s.getNumChannels() > 1 ? 1 : 0;
                const float rl = buf.getSample (0, i0) + (buf.getSample (0, i1) - buf.getSample (0, i0)) * frac;
                const float rr = buf.getSample (rc, i0) + (buf.getSample (rc, i1) - buf.getSample (rc, i0)) * frac;
                refPos += ratio;
                if (refPos >= (double) len) refPos -= (double) len;
                l = l + (rl * refGain - l) * mix;
                r = r + (rr * refGain - r) * mix;
            }
            const float g = out.getNextValue();
            L[i] = l * g;
            R[i] = r * g;
        }
    }

private:
    // ---------------- audio thread helpers ----------------
    void updateEq() noexcept
    {
        std::array<float, kBands + 2> now {};
        for (int i = 0; i < kBands; ++i) now[(size_t) i] = pCurve[(size_t) i]->load (std::memory_order_relaxed);
        now[kBands] = pSmooth->load();
        now[kBands + 1] = pAmount->load();
        if (now == cached) return;
        cached = now;

        std::array<float, kBands> t {}, g {};
        targets (now.data(), now[kBands], now[kBands + 1], t.data());
        g = t;
        for (int it = 0; it < kSolveIterations; ++it)   // Richardson: solve interaction * g = t
        {
            std::array<float, kBands> resp {};
            for (int i = 0; i < kBands; ++i)
            {
                float acc = 0.0f;
                for (int j = 0; j < kBands; ++j) acc += interaction[(size_t) i][(size_t) j] * g[(size_t) j];
                resp[(size_t) i] = acc;
            }
            for (int i = 0; i < kBands; ++i)
                g[(size_t) i] = juce::jlimit (-kMaxCurveDb, kMaxCurveDb, g[(size_t) i] + omega * (t[(size_t) i] - resp[(size_t) i]));
        }

        activeCount = 0;
        for (int k = 0; k < kBands; ++k)
        {
            if (std::abs (g[(size_t) k]) < 0.02f || kCentres[k] > sampleRate * 0.45) continue;
            for (auto& ch : eq)
                ch[(size_t) k].setup (sampleRate, kCentres[k], kThirdOctaveQ, dsp::Svf::Type::peak, g[(size_t) k]);
            activeBands[(size_t) activeCount++] = k;
        }
    }

    void pickUpReference() noexcept
    {
        SampleData* p = refPending.load();
        if (p == nullptr) return;
        refCurrent = p;                       // take a reference first...
        refPending.compare_exchange_strong (p, nullptr);   // ...then clear the slot
        refPos = 0.0;
    }

    // ---------------- worker thread ----------------
    void run() override
    {
        juce::dsp::FFT fft (kFftOrder);
        std::vector<float> window ((size_t) kFftSize), frame ((size_t) kFftSize), work ((size_t) kFftSize * 2), drain (1 << 15);
        juce::dsp::WindowingFunction<float>::fillWindowingTables (window.data(), (size_t) kFftSize, juce::dsp::WindowingFunction<float>::hann, false);
        int frameFill = 0;
        bool wasCapturing = false;

        auto accumulate = [&] (const float* x, double fs, std::array<double, kBands>& pow, double& frames)
        {
            for (int i = 0; i < kFftSize; ++i) work[(size_t) i] = x[i] * window[(size_t) i];
            std::fill (work.begin() + kFftSize, work.end(), 0.0f);
            fft.performFrequencyOnlyForwardTransform (work.data(), true);
            const double df = fs / kFftSize;
            for (int b = 0; b < kBands; ++b)
            {
                const double lo = kCentres[b] * 0.8908987, hi = juce::jmin ((double) kCentres[b] * 1.1224620, fs * 0.5 - df);
                if (hi <= lo) continue;
                int k0 = (int) std::ceil (lo / df), k1 = (int) std::floor (hi / df);
                if (k1 < k0) k0 = k1 = juce::jlimit (1, kFftSize / 2 - 1, (int) std::lround (kCentres[b] / df));
                double acc = 0.0;
                for (int k = k0; k <= k1; ++k) acc += (double) work[(size_t) k] * work[(size_t) k];
                pow[(size_t) b] += acc / (k1 - k0 + 1) * (hi - lo) / df;
            }
            frames += 1.0;
        };

        while (! threadShouldExit())
        {
            wait (50);
            tryPublish();
            collectGarbage();

            // ---- capture ----
            const bool capturing = isCapturing.load();
            if (capturing && ! wasCapturing)
            {
                srcPow.fill (0.0); srcFrames = 0.0; srcSumSq = 0.0; srcCount = 0; frameFill = 0;
                setStatus (3, "Capturing...");
            }
            const double fs = sampleRateAtomic.load();
            for (;;)
            {
                const auto r = captureFifo.read (juce::jmin ((int) drain.size(), captureFifo.getNumReady()));
                const int got = r.blockSize1 + r.blockSize2;
                if (got == 0) break;
                for (int i = 0; i < r.blockSize1; ++i) drain[(size_t) i] = captureBuf[(size_t) (r.startIndex1 + i)];
                for (int i = 0; i < r.blockSize2; ++i) drain[(size_t) (r.blockSize1 + i)] = captureBuf[(size_t) (r.startIndex2 + i)];
                for (int i = 0; i < got; ++i)
                {
                    const float v = drain[(size_t) i];
                    srcSumSq += (double) v * v; ++srcCount;
                    frame[(size_t) frameFill++] = v;
                    if (frameFill == kFftSize)
                    {
                        accumulate (frame.data(), fs, srcPow, srcFrames);
                        std::copy (frame.begin() + kFftSize / 2, frame.end(), frame.begin());   // 50 % overlap
                        frameFill = kFftSize / 2;
                    }
                }
            }
            if (capturing)
                setStatus (3, "Capturing  " + juce::String ((double) srcCount / fs, 1) + " s");
            if (! capturing && wasCapturing)
            {
                publishSpectra();
                setStatus (srcFrames > 4 ? 4 : 0, srcFrames > 4 ? "Source captured  " + juce::String ((double) srcCount / fs, 1) + " s"
                                                                : "Capture too short");
            }
            wasCapturing = capturing;

            // ---- load reference ----
            juce::File toLoad;
            {
                const juce::SpinLock::ScopedLockType sl (textLock);
                std::swap (toLoad, pendingLoad);
            }
            if (unloadRequest.exchange (false)) unloadReference();
            if (toLoad != juce::File())
                loadReference (toLoad, accumulate);

            // ---- match ----
            if (matchRequest.exchange (false))
                doMatch();
        }
    }

    template <typename Accumulate>
    void loadReference (const juce::File& file, Accumulate& accumulate)
    {
        setStatus (1, "Loading reference...");
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        if (reader == nullptr || reader->lengthInSamples <= 0 || reader->lengthInSamples > (juce::int64) (reader->sampleRate * 600.0))
        {
            setStatus (6, "Cannot read " + file.getFileName());
            return;
        }
        const int ch = (int) juce::jlimit (1u, 2u, reader->numChannels);
        const int frames = (int) reader->lengthInSamples;
        juce::AudioBuffer<float> audio (ch, frames);
        reader->read (&audio, 0, frames, 0, true, ch > 1);

        std::array<double, kBands> pow {};
        double nFrames = 0.0, sumSq = 0.0;
        std::vector<float> mono ((size_t) frames);
        for (int i = 0; i < frames; ++i)
        {
            mono[(size_t) i] = ch > 1 ? 0.5f * (audio.getSample (0, i) + audio.getSample (1, i)) : audio.getSample (0, i);
            sumSq += (double) mono[(size_t) i] * mono[(size_t) i];
        }
        for (int start = 0; start + kFftSize <= frames && ! threadShouldExit(); start += kFftSize / 2)
            accumulate (mono.data() + start, reader->sampleRate, pow, nFrames);

        refPow = pow; refFrames = nFrames; refRms = std::sqrt (sumSq / juce::jmax (1, frames));
        updateLevelGain();

        // Queued here; published into the pending slot only when it is empty (tryPublish), so a
        // pointer the audio thread may be picking up is never replaced or collected.
        toPublish = new SampleData (std::move (audio), reader->sampleRate, file);
        tryPublish();

        const int secs = (int) (frames / reader->sampleRate);
        {
            const juce::SpinLock::ScopedLockType sl (textLock);
            refText = file.getFileNameWithoutExtension() + "   " + juce::String (secs / 60) + ":" + juce::String (secs % 60).paddedLeft ('0', 2);
            loadedPath = file.getFullPathName();
        }
        publishSpectra();
        setStatus (srcFrames > 4 ? 4 : 2, srcFrames > 4 ? "Ready - press MATCH" : "Reference loaded - capture source");
    }

    void unloadReference()
    {
        refPow = {}; refFrames = 0.0; refRms = 0.0;
        updateLevelGain();
        toPublish = new SampleData (juce::AudioBuffer<float> (2, 0), 48000.0, juce::File());
        tryPublish();
        {
            const juce::SpinLock::ScopedLockType sl (textLock);
            refText = unloadText; loadedPath = {};
        }
        publishSpectra();
        setStatus (srcFrames > 4 ? 2 : 0, srcFrames > 4 ? "Load a reference" : "Idle");
    }

    void tryPublish()
    {
        if (toPublish == nullptr) return;
        SampleData* expected = nullptr;
        pool.addIfNotAlreadyThere (toPublish.get());      // pool owns it before the audio thread can see it
        if (refPending.compare_exchange_strong (expected, toPublish.get()))
            toPublish = nullptr;
    }

    void collectGarbage()
    {
        for (int i = pool.size(); --i >= 0;)
        {
            auto* obj = pool.getObjectPointerUnchecked (i);
            if (refPending.load() != obj && obj != toPublish.get() && obj->getReferenceCount() == 1)
                pool.remove (i);
        }
    }

    static std::array<float, kBands> normalised (const std::array<double, kBands>& pow, double frames)
    {
        std::array<float, kBands> db {};
        double mean = 0.0; int count = 0;
        for (int i = 0; i < kBands; ++i)
        {
            db[(size_t) i] = (float) (10.0 * std::log10 (pow[(size_t) i] / juce::jmax (1.0, frames) + 1.0e-20));
            if (kCentres[i] >= 50.0f && kCentres[i] <= 16000.0f) { mean += db[(size_t) i]; ++count; }
        }
        mean /= juce::jmax (1, count);
        for (auto& v : db) v -= (float) mean;
        return db;
    }

    void publishSpectra()
    {
        const juce::SpinLock::ScopedLockType sl (textLock);
        srcValid = srcFrames > 4; refValid = refFrames > 4;
        srcOk.store (srcValid); refOk.store (refValid);
        if (srcValid) srcDisplay = normalised (srcPow, srcFrames);
        if (refValid) refDisplay = normalised (refPow, refFrames);
    }

    void updateLevelGain()
    {
        const double srcRms = srcCount > 0 ? std::sqrt (srcSumSq / (double) srcCount) : 0.0;
        refLevelGain.store (srcRms > 1.0e-6 && refRms > 1.0e-6 ? (float) juce::jlimit (0.06, 16.0, srcRms / refRms) : 1.0f);
    }

    void doMatch()
    {
        if (srcFrames <= 4 || refFrames <= 4)
        {
            setStatus (6, refFrames <= 4 ? "Load a reference first" : "Capture the source first");
            return;
        }
        const auto s = normalised (srcPow, srcFrames), r = normalised (refPow, refFrames);
        std::array<float, kBands> curve {};
        float peak = 0.0f;
        for (int i = 0; i < kBands; ++i)
        {
            const float limit = (kCentres[i] < 31.5f || kCentres[i] > 16000.0f) ? 6.0f : kMaxCurveDb;
            curve[(size_t) i] = juce::jlimit (-limit, limit, r[(size_t) i] - s[(size_t) i]);
            peak = juce::jmax (peak, std::abs (curve[(size_t) i]));
        }
        updateLevelGain();
        postCurve (curve);
        setStatus (5, "Matched  (max " + juce::String (peak, 1) + " dB)");
    }

    /** Worker -> message thread mailbox for a computed curve. */
    void postCurve (const std::array<float, kBands>& curve)
    {
        {
            const juce::SpinLock::ScopedLockType sl (textLock);
            pendingCurve = curve;
            hasPendingCurve = true;
        }
        triggerAsyncUpdate();
    }

public:
    void handleAsyncUpdate() override
    {
        std::array<float, kBands> curve {};
        {
            const juce::SpinLock::ScopedLockType sl (textLock);
            if (! hasPendingCurve) return;
            curve = pendingCurve;
            hasPendingCurve = false;
        }
        applyCurve (curve);
    }

private:
    /** Message thread: curve parameters are written with normal APVTS gestures (host undo/automation safe). */
    void applyCurve (const std::array<float, kBands>& curve)
    {
        if (state == nullptr) return;
        for (int i = 0; i < kBands; ++i)
            if (auto* p = state->getParameter (moduleInfo (15)->paramId (bandName (i).toRawUTF8())))
            {
                p->beginChangeGesture();
                p->setValueNotifyingHost (p->convertTo0to1 (curve[(size_t) i]));
                p->endChangeGesture();
            }
    }

    void setStatus (int code, const juce::String& text)
    {
        telemetry.state[0].store ((float) code);
        const juce::SpinLock::ScopedLockType sl (textLock);
        statusText = text;
    }

    // params
    SmoothParam* pAmount = nullptr; SmoothParam* pSmooth = nullptr; SmoothParam* pOut = nullptr;
    SmoothParam* pListen = nullptr; SmoothParam* pCapture = nullptr;
    std::array<SmoothParam*, kBands> pCurve {};
    juce::AudioProcessorValueTreeState* state = nullptr;

    // audio thread
    std::array<std::array<dsp::Svf, kBands>, 2> eq;
    std::array<std::array<float, kBands>, kBands> interaction {};
    std::array<int, kBands> activeBands {};
    int activeCount = 0;
    float omega = 0.5f;
    static constexpr int kSolveIterations = 16;
    std::array<float, kBands + 2> cached {};
    juce::SmoothedValue<float> out, listenMix;
    SampleData::Ptr refCurrent;
    double refPos = 0.0;

    // cross-thread
    static constexpr int kCaptureSize = 1 << 17;
    juce::AbstractFifo captureFifo { kCaptureSize };
    std::vector<float> captureBuf = std::vector<float> ((size_t) kCaptureSize, 0.0f);
    std::atomic<SampleData*> refPending { nullptr };
    std::atomic<bool> isCapturing { false }, matchRequest { false }, unloadRequest { false };
    std::atomic<float> refLevelGain { 1.0f };
    std::atomic<double> sampleRateAtomic { 48000.0 };

    // worker thread
    juce::AudioFormatManager formats;
    juce::ReferenceCountedArray<SampleData> pool;
    SampleData::Ptr toPublish;
    std::array<double, kBands> srcPow {}, refPow {};
    double srcFrames = 0.0, refFrames = 0.0, srcSumSq = 0.0, refRms = 0.0;
    std::atomic<bool> srcOk { false }, refOk { false };   // mirrored for the message thread
    juce::int64 srcCount = 0;

    // shared text / display (SpinLock: worker <-> message thread only, never the audio thread)
    mutable juce::SpinLock textLock;
    juce::File pendingLoad;
    juce::String refText { "No reference loaded" }, statusText { "Idle" }, loadedPath, unloadText;
    std::array<float, kBands> srcDisplay {}, refDisplay {};
    bool srcValid = false, refValid = false;
    std::array<float, kBands> pendingCurve {};
    bool hasPendingCurve = false;
};
}

ModuleInfo makeReferenceMatch()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 15; m.key = "m15"; m.name = "Reference Match";
    m.plate = "15-Reference-Match-Original-Faceplate.png";
    m.params = {
        f ("amount", "Match Amount", 0.0f, 100.0f, 100.0f, U::percent),
        f ("smoothing", "Smoothing", 0.0f, 100.0f, 50.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        c ("listen", "Listen", { "Source", "Reference" }, 0),
        b_ ("capture", "Capture Source", false),
        b_ ("bypass", "Bypass", false) };
    for (int i = 0; i < refmatch::kBands; ++i)
    {
        static std::array<std::string, refmatch::kBands> ids;
        ids[(size_t) i] = refmatch::bandName (i).toStdString();
        m.params.push_back (hide (f (ids[(size_t) i].c_str(), "Match Curve " + juce::String (refmatch::kCentres[i], 0) + " Hz",
                                     -refmatch::kMaxCurveDb, refmatch::kMaxCurveDb, 0.0f, U::db)));
    }

    m.controls = {
        ctl::knob ("amount",    529, 727, 88, { 448, 823, 166, 45 }),
        ctl::knob ("smoothing", 817, 724, 88, { 736, 823, 165, 45 }),
        ctl::knob ("output",   1106, 725, 88, { 1031, 823, 162, 45 }),
        ctl::radio ("listen", 0, { 1284, 671, 156, 50 }, juce::Colour (0xff2ec8ff)),
        ctl::radio ("listen", 1, { 1452, 671, 158, 50 }, juce::Colour (0xffff8a1e)),
        ctl::action (1, { 1277, 768, 158, 52 }, juce::Colour (0xff3bff7a)),       // MATCH
        ctl::action (2, { 1455, 768, 160, 52 }, juce::Colour (0xfff5c44a)),       // REVERT
        ctl::toggle ("bypass", { 1290, 836, 316, 50 }, juce::Colour (0xffff3b3b)),
        // empty wells under the painted captions: drawn titanium buttons + text readouts
        ctl::panelAction (C::kOpenFile, "LOAD", { 258, 237, 194, 48 }),
        ctl::readout (0, "text", { 258, 306, 194, 43 }),
        ctl::panelToggle ("capture", "CAPTURE", { 258, 419, 194, 48 }, juce::Colour (0xffff3b3b)),
        ctl::readout (1, "text", { 258, 523, 194, 43 }),
        ctl::display (C::Display::referenceMatch, { 536, 228, 874, 268 }),
        ctl::meter (C::MeterSource::inL,  { 76, 228, 31, 314 }),
        ctl::meter (C::MeterSource::inR,  { 139, 228, 30, 314 }),
        ctl::meter (C::MeterSource::outL, { 1501, 227, 31, 315 }),
        ctl::meter (C::MeterSource::outR, { 1563, 227, 31, 315 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new ReferenceMatch()); };
    return m;
}

// Display hook (message thread): exposes spectra without exposing the class.
bool referenceMatchSpectra (const ModuleBase& m, std::array<float, 31>& src, std::array<float, 31>& ref, bool& hasSrc, bool& hasRef)
{
    if (auto* rm = dynamic_cast<const ReferenceMatch*> (&m))
        return rm->getSpectra (src, ref, hasSrc, hasRef);
    return false;
}
} // namespace hem
