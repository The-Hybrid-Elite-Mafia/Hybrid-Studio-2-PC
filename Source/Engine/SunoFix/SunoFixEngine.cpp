#include "SunoFixEngine.h"
#include "../Parameters.h"

namespace hem::sunofix
{
static_assert (kLanes == hem::kNumLanes, "SUNO FIX lane count must match the engine");

SunoFixEngine::SunoFixEngine()
{
    for (auto& l : lanes)
        l = std::make_unique<Lane>();
}

void SunoFixEngine::bind (juce::AudioProcessorValueTreeState& apvts)
{
    auto get = [&apvts] (const juce::String& pid)
    {
        auto* p = apvts.getRawParameterValue (pid);
        jassert (p != nullptr);
        return p;
    };
    for (int lane = 0; lane < kLanes; ++lane)
    {
        for (int s = 0; s < kNumStages; ++s)
            pAmount[(size_t) lane][(size_t) s] = get (id::amount (lane, s));
        pBypass[(size_t) lane] = get (id::laneBypass (lane));
    }
    pCompare = get (id::compare);
    pListen = get (id::listen);
    pCapture = get (id::capture);
}

bool SunoFixEngine::engagedByParameters() const noexcept
{
    for (const auto& laneParams : pAmount)
        for (auto* p : laneParams)
            if (p != nullptr && p->load (std::memory_order_relaxed) > 0.0f)
                return true;
    return false;
}

void SunoFixEngine::requestProfileClear (int lane) noexcept
{
    if (juce::isPositiveAndBelow (lane, kLanes))
        lanes[(size_t) lane]->clearProfile.store (true);
}

//==============================================================================
void SunoFixEngine::prepare (double sampleRate, int maximumBlock)
{
    sr = sampleRate > 0.0 ? sampleRate : 48000.0;
    maxBlock = juce::jmax (1, maximumBlock);
    const int order = sr > 64000.0 ? kMaxFftOrder : kMaxFftOrder - 1;   // ~43 ms frames at 44.1 / 48 / 88.2 / 96 kHz
    fftSize = 1 << order;
    hop = fftSize / 4;
    numBins = fftSize / 2 + 1;
    latency = TdRepair::kDelay + fftSize;
    int dryLen = 1;
    while (dryLen < latency + 1) dryLen <<= 1;
    dryMask = dryLen - 1;
    fadeStep = 1.0f / (float) juce::jmax (1.0, 0.005 * sr);
    olaNorm = 0.5f;   // sqrt-Hann analysis x synthesis = Hann; Hann at 75 % overlap sums to 2

    fft.prepare (order);
    window.resize ((size_t) fftSize);
    for (int i = 0; i < fftSize; ++i)
        window[(size_t) i] = (float) std::sqrt (0.5 - 0.5 * std::cos (2.0 * juce::MathConstants<double>::pi * (double) i / (double) fftSize));

    engageRamp.assign ((size_t) maxBlock, 0.0f);
    listenRamp.assign ((size_t) maxBlock, 0.0f);

    for (auto& lp : lanes)
    {
        auto& L = *lp;
        for (int c = 0; c < 2; ++c)
        {
            L.dry[(size_t) c].assign ((size_t) dryLen, 0.0f);
            L.inRing[(size_t) c].assign ((size_t) fftSize, 0.0f);
            L.outRing[(size_t) c].assign ((size_t) fftSize, 0.0f);
        }
        L.spec.assign ((size_t) fftSize, Cpx {});
        L.power.assign ((size_t) numBins, 0.0f);
        L.gain.assign ((size_t) numBins, 1.0f);
        L.td.prepare (sr);
        L.model.prepare (sr, fftSize, hop);
    }

    // start in the state the parameters ask for (no fade-in): an offline export renders from the first sample
    coldStart();
    cold = false;
    coldWarm = 0;
    engageMix = engagedByParameters() ? 1.0f : 0.0f;
    listenMix = pListen != nullptr && pListen->load() > 0.5f ? 1.0f : 0.0f;
    const bool comp = pCompare != nullptr && pCompare->load() > 0.5f;
    for (int i = 0; i < kLanes; ++i)
    {
        auto& L = *lanes[(size_t) i];
        bool spectral = false;
        for (int s = shimmer; s <= mud; ++s)
            spectral = spectral || (pAmount[(size_t) i][(size_t) s] != nullptr && pAmount[(size_t) i][(size_t) s]->load() > 0.0f);
        L.specOn = spectral;
        L.specMix = spectral ? 1.0f : 0.0f;
        L.warm = 0;
        const bool byp = pBypass[(size_t) i] != nullptr && pBypass[(size_t) i]->load() > 0.5f;
        L.wetMix = (byp || comp) ? 0.0f : 1.0f;
    }
}

void SunoFixEngine::coldStart() noexcept
{
    for (auto& lp : lanes)
    {
        auto& L = *lp;
        for (int c = 0; c < 2; ++c)
        {
            std::fill (L.dry[(size_t) c].begin(), L.dry[(size_t) c].end(), 0.0f);
            std::fill (L.inRing[(size_t) c].begin(), L.inRing[(size_t) c].end(), 0.0f);
            std::fill (L.outRing[(size_t) c].begin(), L.outRing[(size_t) c].end(), 0.0f);
        }
        L.td.reset();
        L.model.resetHistory();
        L.zeroRun = fftSize;
        L.specOn = false; L.specMix = 0.0f; L.warm = 0;
        L.powerValid = false; L.silentReset = true;
    }
    ringPos = 0;
    dryPos = 0;
    samplesToHop = hop;
}

//==============================================================================
void SunoFixEngine::process (float* const* laneChannels, int numSamples) noexcept
{
    if (numSamples <= 0 || pCompare == nullptr)
        return;
    jassert (numSamples <= maxBlock);
    numSamples = juce::jmin (numSamples, maxBlock);

    // ---- parameter snapshot ----
    bool engagedTarget = false;
    for (int i = 0; i < kLanes; ++i)
    {
        auto& L = *lanes[(size_t) i];
        for (int s = 0; s < kNumStages; ++s)
        {
            L.amt[s] = juce::jlimit (0.0f, 1.0f, pAmount[(size_t) i][(size_t) s]->load (std::memory_order_relaxed) * 0.01f);
            engagedTarget = engagedTarget || L.amt[s] > 0.0f;
        }
        L.bypass = pBypass[(size_t) i]->load (std::memory_order_relaxed) > 0.5f;
    }
    compare = pCompare->load (std::memory_order_relaxed) > 0.5f;
    listen = pListen->load (std::memory_order_relaxed) > 0.5f;
    const bool capture = pCapture->load (std::memory_order_relaxed) > 0.5f;

    if (! engagedTarget && engageMix <= 0.0f)
    {
        cold = true;   // fully off: zero latency, zero CPU; the next engage refills the delay lines first
        for (auto& t : telemetry) t.active.store (false, std::memory_order_relaxed);
        return;
    }
    if (cold)
    {
        coldStart();
        cold = false;
        coldWarm = latency;   // keep playing the untouched lanes until the delay lines hold real audio
        engageMix = 0.0f;
        for (auto& lp : lanes) lp->wetMix = (lp->bypass || compare) ? 0.0f : 1.0f;
    }

    io = laneChannels;

    // ---- global ramps (engage, KEY LISTEN) ----
    for (int n = 0; n < numSamples; ++n)
    {
        if (coldWarm > 0) --coldWarm;
        const float eT = (engagedTarget && coldWarm == 0) ? 1.0f : 0.0f;
        engageMix = eT > engageMix ? juce::jmin (eT, engageMix + fadeStep) : juce::jmax (eT, engageMix - fadeStep);
        const float lT = listen ? 1.0f : 0.0f;
        listenMix = lT > listenMix ? juce::jmin (lT, listenMix + fadeStep) : juce::jmax (lT, listenMix - fadeStep);
        engageRamp[(size_t) n] = engageMix;
        listenRamp[(size_t) n] = listenMix;
    }

    // ---- per-lane spectral state machine + RESET requests ----
    for (int i = 0; i < kLanes; ++i)
    {
        auto& L = *lanes[(size_t) i];
        if (L.clearProfile.exchange (false))
        {
            L.model.clearProfile();
            telemetry[(size_t) i].profile.store (false, std::memory_order_relaxed);
        }
        const bool wanted = L.amt[shimmer] > 0 || L.amt[reverb] > 0 || L.amt[bleed] > 0 || L.amt[fizz] > 0 || L.amt[mud] > 0;
        if (wanted && ! L.specOn)
        {
            L.specOn = true;
            L.warm = fftSize;   // frames fill the overlap-add ring before the spectral path is faded in
            L.model.resetHistory();
            std::fill (L.outRing[0].begin(), L.outRing[0].end(), 0.0f);
            std::fill (L.outRing[1].begin(), L.outRing[1].end(), 0.0f);
        }
    }

    // ---- sample loop, split at the shared STFT hop boundaries ----
    int done = 0;
    while (done < numSamples)
    {
        const int len = juce::jmin (numSamples - done, samplesToHop);
        runSegment (done, len);
        done += len;
        ringPos = (ringPos + len) & (fftSize - 1);
        dryPos += len;
        samplesToHop -= len;
        if (samplesToHop == 0)
        {
            processFrames (capture);
            samplesToHop = hop;
        }
    }

    for (int i = 0; i < kLanes; ++i)
    {
        auto& L = *lanes[(size_t) i];
        const bool wanted = L.amt[shimmer] > 0 || L.amt[reverb] > 0 || L.amt[bleed] > 0 || L.amt[fizz] > 0 || L.amt[mud] > 0;
        if (! wanted && L.specOn && L.specMix <= 0.0f)
            L.specOn = false;
        auto& t = telemetry[(size_t) i];
        if (L.td.clicksFixed > 0) { t.clicks.fetch_add (L.td.clicksFixed, std::memory_order_relaxed); L.td.clicksFixed = 0; }
        if (L.td.clipsFixed > 0)  { t.clips.fetch_add (L.td.clipsFixed, std::memory_order_relaxed);   L.td.clipsFixed = 0; }
        t.active.store (L.specOn, std::memory_order_relaxed);
    }
}

void SunoFixEngine::runSegment (int start, int len) noexcept
{
    const int ringMask = fftSize - 1;
    for (int i = 0; i < kLanes; ++i)
    {
        auto& L = *lanes[(size_t) i];
        float* xl = io[2 * i] + start;
        float* xr = io[2 * i + 1] + start;
        float* dry0 = L.dry[0].data(); float* dry1 = L.dry[1].data();
        float* in0 = L.inRing[0].data(); float* in1 = L.inRing[1].data();
        float* out0 = L.outRing[0].data(); float* out1 = L.outRing[1].data();
        const bool wanted = L.amt[shimmer] > 0 || L.amt[reverb] > 0 || L.amt[bleed] > 0 || L.amt[fizz] > 0 || L.amt[mud] > 0;
        const float wetT = (L.bypass || compare) ? 0.0f : 1.0f;
        const float aClick = L.amt[clicks], aClip = L.amt[clip];
        float pInL = 0, pInR = 0, pOutL = 0, pOutR = 0, pRem = 0;

        for (int j = 0; j < len; ++j)
        {
            const int n = start + j;
            const float x0 = xl[j], x1 = xr[j];

            // fixed-latency copy of the untouched lane (BYPASS / compare / KEY LISTEN reference)
            const long long dp = dryPos + j;
            dry0[dp & dryMask] = x0; dry1[dp & dryMask] = x1;
            const auto ro = (size_t) ((dp - latency) & dryMask);
            const float d0 = dry0[ro], d1 = dry1[ro];

            // CLICKS + CLIP (fixed 384-sample lookahead)
            float t0 = x0, t1 = x1;
            L.td.process (t0, t1, aClick, aClip);
            L.zeroRun = (std::abs (t0) < 1.0e-9f && std::abs (t1) < 1.0e-9f) ? juce::jmin (L.zeroRun + 1, fftSize) : 0;

            // STFT rings: what leaves `inRing` is the time-domain result delayed by one frame (same latency as the spectral path)
            const int r = (ringPos + j) & ringMask;
            const float old0 = in0[r], old1 = in1[r];
            in0[r] = t0; in1[r] = t1;
            const float s0 = out0[r], s1 = out1[r];
            out0[r] = 0.0f; out1[r] = 0.0f;

            if (L.warm > 0) --L.warm;
            const float sT = (wanted && L.specOn && L.warm == 0) ? 1.0f : 0.0f;
            L.specMix = sT > L.specMix ? juce::jmin (sT, L.specMix + fadeStep) : juce::jmax (sT, L.specMix - fadeStep);
            const float p0 = old0 + L.specMix * (s0 - old0);
            const float p1 = old1 + L.specMix * (s1 - old1);

            L.wetMix = wetT > L.wetMix ? juce::jmin (wetT, L.wetMix + fadeStep) : juce::jmax (wetT, L.wetMix - fadeStep);
            const float o0 = d0 + L.wetMix * (p0 - d0), o1 = d1 + L.wetMix * (p1 - d1);
            const float r0 = L.wetMix * (d0 - p0),      r1 = L.wetMix * (d1 - p1);
            const float lm = listenRamp[(size_t) n], em = engageRamp[(size_t) n];
            const float f0 = o0 + lm * (r0 - o0), f1 = o1 + lm * (r1 - o1);
            const float y0 = x0 + em * (f0 - x0), y1 = x1 + em * (f1 - x1);
            xl[j] = y0; xr[j] = y1;

            pInL = juce::jmax (pInL, std::abs (d0)); pInR = juce::jmax (pInR, std::abs (d1));
            pOutL = juce::jmax (pOutL, std::abs (y0)); pOutR = juce::jmax (pOutR, std::abs (y1));
            pRem = juce::jmax (pRem, std::abs (r0), std::abs (r1));
        }

        auto& t = telemetry[(size_t) i];
        t.inL.publishMax (pInL); t.inR.publishMax (pInR);
        t.outL.publishMax (pOutL); t.outR.publishMax (pOutR);
        t.removed.publishMax (pRem);
    }
}

void SunoFixEngine::processFrames (bool capture) noexcept
{
    const int mask = fftSize - 1;
    bool anyBleed = false;
    for (auto& lp : lanes)
        anyBleed = anyBleed || (lp->specOn && lp->amt[bleed] > 0.0f);

    // ---- phase A: spectra of every lane that is processed or serves as a BLEED reference ----
    for (auto& lp : lanes)
    {
        auto& L = *lp;
        L.powerValid = false;
        if (! (L.specOn || anyBleed))
            continue;
        if (L.zeroRun >= fftSize)   // whole frame silent: nothing to analyse or resynthesise
        {
            if (L.specOn && ! L.silentReset) { L.model.resetHistory(); L.silentReset = true; }
            continue;
        }
        const float* in0 = L.inRing[0].data();
        const float* in1 = L.inRing[1].data();
        Cpx* z = L.spec.data();
        for (int k = 0; k < fftSize; ++k)
        {
            const int idx = (ringPos + k) & mask;   // ringPos = oldest sample
            const float w = window[(size_t) k];
            z[k] = Cpx (in0[idx] * w, in1[idx] * w);
        }
        fft.forward (z);
        // L packed as real, R as imaginary: P = (|XL|^2 + |XR|^2) / 2 = (|Z[k]|^2 + |Z[N-k]|^2) / 4
        for (int k = 0; k < numBins; ++k)
        {
            const Cpx a = z[k], b = z[(fftSize - k) & mask];
            L.power[(size_t) k] = 0.25f * (a.real() * a.real() + a.imag() * a.imag() + b.real() * b.real() + b.imag() * b.imag());
        }
        L.powerValid = true;
        L.silentReset = false;
    }

    // ---- phase B: gains, resynthesis, overlap-add ----
    for (int i = 0; i < kLanes; ++i)
    {
        auto& L = *lanes[(size_t) i];
        if (! L.specOn || ! L.powerValid)
            continue;

        int count = 0;
        for (int j = 0; j < kLanes; ++j)
            if (j != i && lanes[(size_t) j]->powerValid)
                others[(size_t) count++] = lanes[(size_t) j]->power.data();

        SpectralModel::Amounts a;
        a.shimmer = L.amt[shimmer]; a.reverb = L.amt[reverb]; a.bleed = L.amt[bleed]; a.fizz = L.amt[fizz]; a.mud = L.amt[mud];
        L.model.computeGains (L.power.data(), a, { others.data(), count }, capture && a.fizz > 0.0f, L.gain.data());
        telemetry[(size_t) i].profile.store (L.model.hasNoiseProfile(), std::memory_order_relaxed);

        double eIn = 0.0, eOut = 0.0;
        for (int k = 0; k < numBins; ++k)
        {
            const double p = L.power[(size_t) k], g = L.gain[(size_t) k];
            eIn += p; eOut += p * g * g;
        }
        telemetry[(size_t) i].cutDb.store (eIn > 1.0e-12 ? (float) (10.0 * std::log10 (eIn / juce::jmax (1.0e-30, eOut))) : 0.0f,
                                           std::memory_order_relaxed);

        Cpx* z = L.spec.data();
        for (int k = 0; k < fftSize; ++k)
        {
            const float g = L.gain[(size_t) (k <= fftSize / 2 ? k : fftSize - k)];
            z[k] = Cpx (z[k].real() * g, z[k].imag() * g);
        }
        fft.inverse (z);

        float* out0 = L.outRing[0].data();
        float* out1 = L.outRing[1].data();
        for (int k = 0; k < fftSize; ++k)
        {
            const int idx = (ringPos + k) & mask;
            const float w = window[(size_t) k] * olaNorm;
            out0[idx] += z[k].real() * w;
            out1[idx] += z[k].imag() * w;
        }
    }
}
} // namespace hem::sunofix
