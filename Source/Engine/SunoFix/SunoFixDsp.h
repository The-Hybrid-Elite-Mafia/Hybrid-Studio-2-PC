#pragma once

#include "SunoFixParams.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

/**
    SUNO FIX repair building blocks, shared by the real-time engine (SunoFixEngine) and the
    offline ANALYSIS scan (SunoFixAnalysis), so the analysis measures exactly what the knobs do.

    Everything here is allocation-free after prepare(). Amounts are 0..1 (knob % / 100).
*/
namespace hem::sunofix
{
inline float dbToGain (float db) noexcept { return std::pow (10.0f, db * 0.05f); }

/** Median of five values (insertion sort on a local copy). */
inline float median5Exact (float a, float b, float c, float d, float e) noexcept
{
    float v[5] = { a, b, c, d, e };
    for (int i = 1; i < 5; ++i)
        for (int j = i; j > 0 && v[j - 1] > v[j]; --j)
            std::swap (v[j - 1], v[j]);
    return v[2];
}

//==============================================================================
/** Time-domain repair for one stereo lane: CLIP (rebuilds flat-topped peaks) and CLICKS
    (replaces short impulsive spikes). Fixed delay kDelay samples; repairs happen inside the
    delay window, before the samples leave.

    CLICKS works in two steps:
      1. a causal trigger finds short bursts in the second difference of the mid signal that stand
         far above its recent level (candidates);
      2. each candidate is judged once the lookahead has seen what follows it. It is a click only if
         its peak stands above the loudest second-difference sample in the 25 ms before AND the 5 ms
         after it (3x as far for a step, the shape of every saw / square edge), the broadband level
         after it is not louder than before it, and no new sound began in the 8 ms before it.
         Periodic sharp corners (bright voices, saw synths: one per pitch period), drum hits,
         consonants and note onsets all fail one of those tests, so they are left alone. */
class TdRepair
{
public:
    static constexpr int kDelay = 384;          // lookahead: longest clip run (256) / click judgement (region 48 + 5 ms) + anchors
    static constexpr int kSize = 4096, kMask = kSize - 1;
    static constexpr int kMaxClipRun = 256, kMaxClickRegion = 48, kClickGap = 8;
    static constexpr int kBefore = 1200, kAfter = 240, kGuard = 4;  // judgement windows (samples at 48 kHz): 25 ms back covers one period down to 40 Hz
    static constexpr float kMinChange = 3.0e-3f;                    // -50 dBFS: smaller repairs are left alone

    void prepare (double sampleRate) noexcept
    {
        peakDecay = (float) std::exp (-1.0 / (20.0 * sampleRate));          // the recent peak fades 0.4 dB a second
        envCoeff = 1.0f - (float) std::exp (-1.0 / (0.02 * sampleRate));   // 20 ms residual envelope
        armSamples = (int) (0.02 * sampleRate);
        const double k = std::clamp (sampleRate / 48000.0, 0.5, 2.0);      // windows scale with the rate (and fit the ring up to 96 kHz)
        before = (int) (kBefore * k); after = (int) (kAfter * k);
        holdSamples = (int) (0.05 * sampleRate);
        armSamples = std::max (armSamples, before + kGuard + kMaxClickRegion);   // judge only with a full look-back window
        reset();
    }

    void reset() noexcept
    {
        for (auto& c : ch) c = Channel {};
        mid.fill (0.0f); d2.fill (0.0f);
        pos = 0; m1 = m2 = 0.0f; env = 1.0e-8f;
        inRegion = abandoned = false; regStart = lastDet = 0;
        candidate = false; candS = candE = 0;
        clicksFixed = clipsFixed = 0;
        quietRun = 0; armWait = armSamples; holdoff = 0;
    }

    /** One stereo sample in, one delayed (and possibly repaired) stereo sample out.
        clickAmt / clipAmt are 0..1; 0 switches that detector off. */
    void process (float& l, float& r, float clickAmt, float clipAmt) noexcept
    {
        const auto w = (size_t) (pos & kMask);
        ch[0].x[w] = ch[0].y[w] = l;
        ch[1].x[w] = ch[1].y[w] = r;

        if (clipAmt > 0.0f)
        {
            const float thr = dbToGain (-0.02f - 1.0f * clipAmt);
            const float tol = 1.0e-4f + 0.002f * clipAmt;   // how equal the flat-top samples must be
            for (int c = 0; c < 2; ++c)
            {
                clipStep (ch[(size_t) c], c == 0 ? l : r, thr, tol);
                plateauStep (ch[(size_t) c], c == 0 ? l : r, thr, clipAmt);
            }
        }
        else
            for (auto& c : ch) { c.inRun = false; c.pending = false; c.flatLen = 0; c.flatPending = false; }

        if (clickAmt > 0.0f)
            clickStep (0.5f * (l + r), clickAmt, clipAmt > 0.0f);
        else
            inRegion = abandoned = candidate = false;

        const auto o = (size_t) ((pos - kDelay) & kMask);
        l = pos >= kDelay ? ch[0].y[o] : 0.0f;
        r = pos >= kDelay ? ch[1].y[o] : 0.0f;
        ++pos;
    }

    int clicksFixed = 0, clipsFixed = 0;   // events repaired since the last take (engine publishes them)

private:
    struct Channel
    {
        std::array<float, kSize> x {}, y {};
        bool inRun = false, pending = false;
        long long runStart = 0, pendStart = 0, pendEnd = 0;
        int sign = 1, streak = 0, flatStreak = 0;
        float runMax = 0.0f, prev = 0.0f;
        // flat tops below full scale (a clipped file that was turned down afterwards)
        long long flatStart = 0, flatS = 0, flatE = 0;
        int flatLen = 0;
        float flatLevel = 0.0f, recentPeak = 0.0f;
        bool flatPending = false;
    };

    float xAt (const Channel& c, long long p) const noexcept { return c.x[(size_t) (p & kMask)]; }
    float yAt (const Channel& c, long long p) const noexcept { return c.y[(size_t) (p & kMask)]; }

    void clipStep (Channel& c, float in, float thr, float tol) noexcept
    {
        const float a = std::abs (in);
        const bool clipped = a >= thr;
        const int sign = in >= 0.0f ? 1 : -1;

        if (c.inRun && (! clipped || sign != c.sign))
        {
            const long long len = pos - c.runStart;
            // a real clip has a flat top: at least 2 neighbouring samples (nearly) equal at the run's peak
            if (len >= 2 && len <= kMaxClipRun && c.flatStreak >= 2 && ! c.pending)
            {
                c.pending = true; c.pendStart = c.runStart; c.pendEnd = pos;
            }
            c.inRun = false;
        }
        if (clipped && ! c.inRun)
        {
            c.inRun = true; c.runStart = pos; c.sign = sign; c.runMax = a; c.prev = a; c.streak = 1; c.flatStreak = 0;
        }
        else if (c.inRun)
        {
            if (std::abs (a - c.prev) <= tol * c.runMax) ++c.streak; else c.streak = 1;
            c.prev = a;
            if (a > c.runMax * (1.0f + tol)) { c.runMax = a; c.flatStreak = 0; }   // still rising: no plateau yet
            if (a >= c.runMax * (1.0f - tol)) c.flatStreak = std::max (c.flatStreak, c.streak);
            c.runMax = std::max (c.runMax, a);
            if (pos - c.runStart > kMaxClipRun) c.inRun = false;   // too long to rebuild: leave it
        }

        if (c.pending && pos >= c.pendEnd + 2)
        {
            rebuildClip (c);
            c.pending = false;
            ++clipsFixed;
        }
    }

    /** Clipping that was turned down afterwards: the flat tops sit below full scale, but all at the same
        level, the loudest the lane reaches. A plateau counts as a clip when it is at least 3 samples of the
        same value, sits within 0.1 .. 1 dB (knob) of the lane's recent peak, and the waveform runs into it
        with a corner (the rebuilt peak would stand clearly above it). The smooth top of a bass note has no
        corner; the edge of a square wave is far steeper than any clipped peak. */
    void plateauStep (Channel& c, float in, float thr, float amt) noexcept
    {
        const float a = std::abs (in);
        c.recentPeak = std::max (a, c.recentPeak * peakDecay);
        if (c.flatPending && pos >= c.flatE + 2)
        {
            c.flatPending = false;
            const float reach = c.flatLevel * dbToGain (0.1f + 0.9f * amt);
            if (c.recentPeak <= reach && isClippedPlateau (c)) { rebuildSpan (c, c.flatS, c.flatE); ++clipsFixed; }
        }
        const bool same = c.flatLen > 0 && std::abs (in - xAt (c, c.flatStart)) <= 2.0e-4f * a + 4.0e-5f;
        if (same) { ++c.flatLen; return; }
        if (c.flatLen >= 3 && c.flatLen <= kMaxClipRun && ! c.flatPending)
        {
            const float level = std::abs (xAt (c, c.flatStart));
            if (level < thr && level > 0.05f)
            {
                c.flatPending = true; c.flatS = c.flatStart; c.flatE = pos; c.flatLevel = level;
            }
        }
        c.flatStart = pos; c.flatLen = 1;
    }

    bool isClippedPlateau (const Channel& c) const noexcept
    {
        const long long s = c.flatS, e = c.flatE;
        if (s < 3) return false;
        const float sign = xAt (c, s) >= 0.0f ? 1.0f : -1.0f;
        const float in1 = sign * xAt (c, s - 1), in2 = sign * xAt (c, s - 2), out1 = sign * xAt (c, e), out2 = sign * xAt (c, e + 1);
        if (in1 >= c.flatLevel || out1 >= c.flatLevel || in2 >= in1 || out2 >= out1) return false;   // a peak: up into it, down out of it
        // middle of the rebuilt curve: (ends) / 2 + (slopes) * length / 8
        const float mid0 = 0.5f * (in1 + out1) + 0.125f * (float) (e - s + 1) * ((in1 - in2) + (out1 - out2));
        return mid0 > 1.01f * c.flatLevel && mid0 < 1.4f * c.flatLevel;
    }

    /** Cubic Hermite through the last good sample before / first after the run, slopes from the
        neighbours. The rebuilt peak only ever extends the clipped samples outward. */
    void rebuildClip (Channel& c) noexcept
    {
        rebuildSpan (c, c.pendStart, c.pendEnd);
    }

    void rebuildSpan (Channel& c, long long s, long long e) noexcept
    {
        const int len = (int) (e - s);
        const double p0 = xAt (c, s - 1), p1 = xAt (c, e);
        const double D = len + 1;
        const double m0 = (p0 - xAt (c, s - 2)) * D, mEnd = (xAt (c, e + 1) - p1) * D;
        for (int t = 0; t < len; ++t)
        {
            const double u = (t + 1) / D, u2 = u * u, u3 = u2 * u;
            const double h = (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * mEnd;
            const auto idx = (size_t) ((s + t) & kMask);
            const float orig = c.x[idx];
            if ((orig >= 0.0f && h > orig) || (orig < 0.0f && h < orig))
                c.y[idx] = (float) h;
        }
    }

    void clickStep (float m, float amt, bool clipActive) noexcept
    {
        const float e = m - 2.0f * m1 + m2;
        m2 = m1; m1 = m;
        const float e2 = e * e;
        mid[(size_t) (pos & kMask)] = m;
        d2[(size_t) ((pos - 1) & kMask)] = e2;   // e is centred on the previous sample
        const float thrK = 14.0f - 10.0f * amt;
        const bool hot = clipActive && std::abs (m) > 0.9f;   // flat-top corners belong to CLIP, not CLICKS
        // after a reset or silence the envelope is meaningless: let it settle (20 ms) before judging spikes
        quietRun = std::abs (m) < 1.0e-7f ? quietRun + 1 : 0;
        if (quietRun > 64) armWait = armSamples;
        else if (armWait > 0) --armWait;
        if (holdoff > 0) --holdoff;
        const bool det = ! hot && armWait == 0 && holdoff == 0 && std::abs (e) > 1.0e-3f && e2 > thrK * thrK * env;
        env += envCoeff * (std::min (e2, 16.0f * env + 1.0e-12f) - env);   // outliers can't inflate the envelope

        if (det)
        {
            if (! inRegion && ! abandoned) { inRegion = true; regStart = pos - 1; }
            lastDet = pos;
            if (inRegion && pos - regStart > kMaxClickRegion + 32)   // a transient (drum hit, consonant), not a click:
            {                                                       // leave it, and don't judge its ringing for 50 ms
                inRegion = false; abandoned = true; holdoff = holdSamples;
            }
        }

        if ((inRegion || abandoned) && pos - lastDet > kClickGap)
        {
            if (inRegion && ! candidate)
            {
                const long long s = regStart - 2, en = lastDet + 1;   // padded region [s, en]
                if (en - s + 1 <= kMaxClickRegion) { candidate = true; candS = s; candE = en; }
            }
            inRegion = abandoned = false;
        }

        if (candidate && pos >= candE + after + kGuard + 2)
        {
            // a repair that would move the waveform by less than -50 dBFS is a smooth corner, not a click
            if (isIsolatedClick (candS, candE, amt)
                && std::max (rebuildClick (ch[0], candS, candE, false), rebuildClick (ch[1], candS, candE, false)) > kMinChange)
            {
                for (auto& c : ch) rebuildClick (c, candS, candE, true);
                ++clicksFixed;
            }
            candidate = false;
        }
    }

    /** Step 2: the candidate's peak must stand out against both neighbourhoods, and the sound
        after it must not be louder than before it (that would be an onset, not a click). */
    bool isIsolatedClick (long long s, long long e, float amt) const noexcept
    {
        float peak = 0.0f, nb = 0.0f;
        for (long long p = s; p <= e; ++p) peak = std::max (peak, d2[(size_t) (p & kMask)]);
        for (long long p = s - kGuard - before; p < s - kGuard; ++p) nb = std::max (nb, d2[(size_t) (p & kMask)]);
        for (long long p = e + kGuard + 1; p <= e + kGuard + after; ++p) nb = std::max (nb, d2[(size_t) (p & kMask)]);
        float ratio = std::max (1.5f, 3.2f - 2.0f * amt);   // peak amplitude vs loudest neighbour: 2.2x at 50 %, 1.5x at 85 %+

        // Spike (the waveform returns to its path) or step (it lands somewhere else)? Steps are also how every
        // edge of a saw / square wave looks, and detuned unison saws (Reese, supersaw) through a resonant filter
        // make some edges several times sharper than the ones a period earlier, so a step must stand out 3x as far.
        const float m0 = mid[(size_t) ((s - 1) & kMask)], mm1 = mid[(size_t) ((s - 2) & kMask)];
        const float predicted = m0 + (m0 - mm1) * (float) (e - s + 2);
        const float shift = std::abs (mid[(size_t) ((e + 1) & kMask)] - predicted);
        if (shift > 0.5f * std::sqrt (peak)) ratio *= 3.0f;
        if (peak <= ratio * ratio * nb) return false;

        double eB = 0.0, eA = 0.0;
        const int win = after;
        for (long long p = s - kGuard - win; p < s - kGuard; ++p) { const double v = mid[(size_t) (p & kMask)]; eB += v * v; }
        for (long long p = e + kGuard + 1; p <= e + kGuard + win; ++p) { const double v = mid[(size_t) (p & kMask)]; eA += v * v; }
        if (eA > 2.0 * eB + 1.0e-9 * win) return false;   // more than 3 dB louder afterwards: an onset

        // a note that began within the last ~8 ms: its first full-level edge is not a click
        const int nearLen = before / 3;
        double eFar = 0.0, eNear = 0.0;
        for (long long p = s - kGuard - before; p < s - kGuard - nearLen; ++p) { const double v = mid[(size_t) (p & kMask)]; eFar += v * v; }
        for (long long p = s - kGuard - nearLen; p < s - kGuard; ++p) { const double v = mid[(size_t) (p & kMask)]; eNear += v * v; }
        const double farMean = eFar / (double) (before - nearLen), nearMean = eNear / (double) nearLen;
        return nearMean <= 2.0 * farMean + 1.0e-9;
    }

    /** Cubic Hermite across [s, e] from the neighbours. apply == false only measures the largest change. */
    float rebuildClick (Channel& c, long long s, long long e, bool apply) noexcept
    {
        const int len = (int) (e - s + 1);
        const double p0 = yAt (c, s - 1), p1 = yAt (c, e + 1);
        const double D = len + 1;
        const double m0 = (p0 - yAt (c, s - 2)) * D, m1v = (yAt (c, e + 2) - p1) * D;
        float change = 0.0f;
        for (int t = 0; t < len; ++t)
        {
            const double u = (t + 1) / D, u2 = u * u, u3 = u2 * u;
            const double h = (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * m1v;
            auto& y = c.y[(size_t) ((s + t) & kMask)];
            change = std::max (change, std::abs ((float) h - y));
            if (apply) y = (float) h;
        }
        return change;
    }

    std::array<Channel, 2> ch;
    std::array<float, kSize> mid {}, d2 {};   // mid signal and its squared second difference (judgement history)
    long long pos = 0;
    float m1 = 0.0f, m2 = 0.0f, env = 1.0e-8f, envCoeff = 0.001f, peakDecay = 1.0f;
    bool inRegion = false, abandoned = false, candidate = false;
    long long regStart = 0, lastDet = 0, candS = 0, candE = 0;
    int quietRun = 0, armWait = 0, armSamples = 960, holdoff = 0, holdSamples = 2400, before = kBefore, after = kAfter;
};

/** Sliding-window minimum or maximum over `n` values (window 2*w+1, clamped at the edges),
    van Herk / Gil-Werman: O(n) with two scratch arrays of n + 2*w values. */
inline void slidingExtreme (const float* in, float* out, int n, int w, bool takeMin, float* fwd, float* bwd) noexcept
{
    const int W = 2 * w + 1, len = n + 2 * w;
    auto pick = [takeMin] (float a, float b) { return takeMin ? std::min (a, b) : std::max (a, b); };
    auto src = [&] (int i) { return in[std::clamp (i - w, 0, n - 1)]; };   // padded input
    for (int i = 0; i < len; ++i)
        fwd[i] = (i % W == 0) ? src (i) : pick (fwd[i - 1], src (i));
    for (int i = len - 1; i >= 0; --i)
        bwd[i] = (i % W == W - 1 || i == len - 1) ? src (i) : pick (bwd[i + 1], src (i));
    for (int k = 0; k < n; ++k)   // window over padded [k, k + W - 1]
        out[k] = pick (bwd[k], fwd[k + W - 1]);
}

//==============================================================================
/** Per-lane spectral repair model: SHIMMER, REVERB, BLEED, FIZZ and MUD all become one real
    gain per frequency bin, applied once in a shared STFT. */
class SpectralModel
{
public:
    static constexpr int kMedianFrames = 5;
    static constexpr float kFloor = 0.01f;   // -40 dB: deepest combined cut

    struct Amounts { float shimmer = 0, reverb = 0, bleed = 0, fizz = 0, mud = 0;
                     bool any() const noexcept { return shimmer > 0 || reverb > 0 || bleed > 0 || fizz > 0 || mud > 0; } };

    /** Other lanes' power spectra for BLEED (current frame). A lane keeps the same index for the whole
        song; nullptr = that lane is silent now. */
    static constexpr int kMaxOthers = 16;
    struct Others { const float* const* power = nullptr; int count = 0; };

    void prepare (double sampleRate, int fftSize, int hop)
    {
        sr = sampleRate; N = fftSize; K = N / 2 + 1;
        hopSec = (double) hop / sampleRate;
        const auto sz = (size_t) K;
        medHist.assign (sz * kMedianFrames, 0.0f);
        peakEnv.assign (sz, 0.0f);
        psm.assign (sz, 0.0f); nSm.assign (sz, 0.0f); nMin.assign (sz, 0.0f);
        profile.assign (sz, 0.0f); capAcc.assign (sz, 0.0f);
        gPrev.assign (sz, 1.0f); gTmp.assign (sz, 1.0f); pMax.assign (sz, 0.0f);
        wShim.assign (sz, 0.0f); wFizz.assign (sz, 0.0f); bell.assign (sz, 0.0f); hp.assign (sz, 1.0f);
        floorBins = std::max (2, (int) std::lround (250.0 * (double) N / sr));   // opening half-width ~250 Hz
        floorEst.assign (sz, 0.0f); eroded.assign (sz, 0.0f);
        scratchA.assign (sz + (size_t) (2 * floorBins + 2), 0.0f); scratchB.assign (scratchA.size(), 0.0f);

        for (int k = 0; k < K; ++k)
        {
            const double f = (double) k * sr / (double) N;
            wShim[(size_t) k] = (float) std::clamp ((f - 3500.0) / 1500.0, 0.0, 1.0);            // 3.5 k -> 5 k ramp
            wFizz[(size_t) k] = (float) (0.25 + 0.75 * std::clamp ((f - 2000.0) / 4000.0, 0.0, 1.0));
            const double oct = f > 1.0 ? std::log2 (f / 274.0) : -10.0;                            // bell centre ~274 Hz
            bell[(size_t) k] = (float) (std::abs (oct) < 1.2 ? 0.5 * (1.0 + std::cos (std::numbers::pi * oct / 1.2)) : 0.0);
            hp[(size_t) k] = (float) std::min (1.0, std::pow (f / 35.0, 4.0));                     // 24 dB/oct below 35 Hz
        }
        kShim = binOf (3500.0);
        kMudLo = binOf (150.0); kMudHi = binOf (500.0); kRefHi = binOf (2000.0);
        envDecay = (float) std::pow (10.0, -6.0 * hopSec / 3.0);                                   // peak memory: 60 dB in 3 s
        nRise = (float) std::pow (10.0, 0.3 * hopSec);                                              // noise floor may rise 3 dB/s
        settleFrames = std::max (4, (int) std::lround (0.25 / hopSec));
        resetHistory();
        hasProfile = false;
        capturing = false; capCount = 0;
        relations.fill ({});
        relationDecay = std::exp (-hopSec / 20.0);
    }

    void resetHistory() noexcept
    {
        std::fill (medHist.begin(), medHist.end(), 0.0f);
        std::fill (peakEnv.begin(), peakEnv.end(), 0.0f);
        std::fill (psm.begin(), psm.end(), 0.0f);
        std::fill (gPrev.begin(), gPrev.end(), 1.0f);
        hfHist.fill (0.0f);
        medPos = hfPos = 0;
        mudSm = 0.0f; mudInit = false; noiseInit = false; frames = 0;
    }

    void clearProfile() noexcept { hasProfile = false; capCount = 0; }
    bool hasNoiseProfile() const noexcept { return hasProfile; }
    int getNumBins() const noexcept { return K; }

    /** Feeds one frame and writes the combined amplitude gain per bin into g[0..K).
        `power` = this lane's power spectrum (K bins). Also returns, per stage, the fraction of the
        frame's energy that stage alone would remove (used by ANALYSIS and the readouts). */
    void computeGains (const float* power, const Amounts& a, Others others, bool captureOn,
                       float* g, std::array<float, kNumStages>* removedFraction = nullptr) noexcept
    {
        ++frames;
        const auto sz = (size_t) K;
        handleCapture (power, captureOn);

        // ---- histories (always updated so switching a stage on mid-song is seamless) ----
        float* med = medHist.data() + sz * (size_t) medPos;
        std::copy (power, power + K, med);
        medPos = (medPos + 1) % kMedianFrames;

        for (int k = 0; k < K; ++k)
            psm[(size_t) k] = 0.6f * psm[(size_t) k] + 0.4f * power[k];
        for (int k = 0; k < K; ++k)
            peakEnv[(size_t) k] = std::max (psm[(size_t) k], peakEnv[(size_t) k] * envDecay);

        updateNoise (power);
        const bool needFloor = a.fizz > 0.0f || removedFraction != nullptr;
        if (needFloor && ! hasProfile)
        {
            // morphological opening of the tracked minimum: removes peaks narrower than ~500 Hz (steady tones and
            // held notes, which minimum tracking would otherwise mistake for noise) and keeps the broad noise floor
            slidingExtreme (nMin.data(), eroded.data(), K, floorBins, true, scratchA.data(), scratchB.data());
            slidingExtreme (eroded.data(), floorEst.data(), K, floorBins, false, scratchA.data(), scratchB.data());
        }

        double eMud = 0.0, eRef = 0.0, eHf = 0.0, eAll = 0.0;
        for (int k = kMudLo; k < kMudHi; ++k) eMud += power[k];
        for (int k = kMudHi; k < kRefHi; ++k) eRef += power[k];
        for (int k = kShim; k < K; ++k) eHf += power[k];
        for (int k = 0; k < K; ++k) eAll += power[k];
        const float ratioDb = 10.0f * (float) std::log10 ((eMud + 1.0e-12) / (eRef + 1.0e-12));
        refShare = eAll > 0.0 ? (float) (eRef / eAll) : 0.0f;
        if (! mudInit) { mudSm = ratioDb; mudInit = true; }
        else mudSm += (float) (1.0 - std::exp (-hopSec / 0.35)) * (ratioDb - mudSm);

        float hfMean = 0.0f;
        for (float v : hfHist) hfMean += v;
        hfMean /= (float) hfHist.size();
        const float onset = (frames > (int) hfHist.size() && (float) eHf > 2.5f * hfMean) ? 0.3f : 1.0f;   // broadband HF onset: protect the attack
        hfHist[(size_t) hfPos] = (float) eHf;
        hfPos = (hfPos + 1) % (int) hfHist.size();

        // ---- BLEED: strongest competing lane per bin (a full mix that contains this lane is ignored) ----
        bool bleedActive = false;
        if (a.bleed > 0.0f || removedFraction != nullptr)
        {
            std::fill (pMax.begin(), pMax.end(), 0.0f);
            for (int j = 0; j < std::min (others.count, kMaxOthers); ++j)
            {
                const float* o = others.power[j];
                if (o == nullptr || isMixOfThisLane (relations[(size_t) j], power, o)) continue;
                for (int k = 0; k < K; ++k) pMax[(size_t) k] = std::max (pMax[(size_t) k], o[k]);
                bleedActive = true;
            }
        }

        const float mudCut = std::min (std::max (0.0f, mudSm - 6.0f) * 0.8f, 8.0f);   // dB at amount 1 (scaled below)
        const float* mh = medHist.data();
        const float noiseBias = hasProfile ? 1.0f : 2.0f;
        std::array<double, kNumStages> removed {};
        // per-frame constants (keep transcendental maths out of the bin loop)
        auto revFloor = [] (float amt) { return dbToGain (-24.0f * amt); };
        const float fizzFloor = dbToGain (-20.0f * a.fizz), fizzFloorHalf = dbToGain (-10.0f);
        const float bleedT = std::pow (10.0f, -(36.0f - 24.0f * a.bleed) / 10.0f), bleedTHalf = std::pow (10.0f, -2.4f);

        for (int k = 0; k < K; ++k)
        {
            const auto i = (size_t) k;
            const float p = power[k] + 1.0e-20f;

            // SHIMMER: pull HF bins that flicker above their 5-frame median back to it
            float gS = 1.0f, gSref = 1.0f;
            if (k >= kShim && frames > kMedianFrames)   // the median needs 5 real frames (after a reset it holds zeros)
            {
                const float m5 = median5Exact (mh[i], mh[sz + i], mh[2 * sz + i], mh[3 * sz + i], mh[4 * sz + i]);
                const float base = 1.0f - std::sqrt (std::min (1.0f, m5 / p));
                gS = 1.0f - a.shimmer * wShim[i] * onset * base;
                gSref = 1.0f - 0.5f * wShim[i] * onset * base;
            }

            // REVERB: decay shaping. A bin that has fallen well below its recent peak (remembered with a slow
            // 3 s release) is a tail; it is pushed down further, so tails end sooner. Held notes stay at their
            // peak and onsets set it, so both pass untouched.   att (dB) = 2 * amt * (drop - 3 dB), max 24 * amt
            const float drop = (peakEnv[i] + 1.0e-20f) / (psm[i] + 1.0e-20f);   // power ratio >= 1
            auto revGain = [&] (float amt)
            {
                if (drop <= 1.9953f) return 1.0f;                               // within 3 dB of the peak
                return std::max (revFloor (amt), std::exp (-amt * std::log (drop * 0.50119f)));   // (drop / 3 dB) ^ -amt
            };
            const float gR = a.reverb > 0.0f ? revGain (a.reverb) : 1.0f;

            // FIZZ: spectral subtraction of the captured / tracked noise floor
            const float noise = (hasProfile ? profile[i] : floorEst[i]) * noiseBias;
            auto fizzGain = [&] (float amt, float floorGain)
            {
                const float v = 1.0f - 2.0f * amt * wFizz[i] * noise / p;
                return v >= 1.0f ? 1.0f : std::max (floorGain, std::sqrt (std::max (0.0f, v)));
            };
            const float gF = a.fizz > 0.0f ? fizzGain (a.fizz, fizzFloor) : 1.0f;

            // BLEED: this lane far below another lane in this bin -> it is that lane leaking in.
            //   T = -(36 - 24 * amt) dB; att = 1.2 * (T - level vs other lane), max 30 * amt dB
            auto bleedGain = [&] (float amt, float tPow)
            {
                if (! bleedActive || pMax[i] <= 0.0f || p >= tPow * pMax[i]) return 1.0f;
                const float below = (tPow * pMax[i]) / p;                       // > 1
                return std::max (dbToGain (-30.0f * amt), std::exp (-0.6f * std::log (below)));   // 10^(-1.2 * dB / 20)
            };
            const float gB = a.bleed > 0.0f ? bleedGain (a.bleed, bleedT) : 1.0f;

            // MUD: dynamic low-mid dip when 150-500 Hz is heavy against 500-2000 Hz, plus a 35 Hz high-pass
            auto mudGain = [&] (float amt)
            {
                float gm = 1.0f;
                if (bell[i] > 0.0f && mudCut > 0.0f) gm = dbToGain (-mudCut * amt * bell[i]);
                if (hp[i] < 1.0f) gm *= 1.0f - std::min (1.0f, 2.0f * amt) * (1.0f - hp[i]);
                return gm;
            };
            const float gM = a.mud > 0.0f ? mudGain (a.mud) : 1.0f;

            gTmp[i] = std::max (kFloor, gS * gR * gF * gB * gM);

            if (removedFraction != nullptr)   // what each stage would take out at 50 %
            {
                auto rem = [p] (float gain) { return (double) p * (1.0 - (double) gain * gain); };
                removed[shimmer] += rem (gSref);
                removed[reverb]  += rem (revGain (0.5f));
                removed[bleed]   += rem (bleedGain (0.5f, bleedTHalf));
                removed[fizz]    += rem (fizzGain (0.5f, fizzFloorHalf));
                removed[mud]     += rem (mudGain (0.5f));
            }
        }

        // time smoothing (fast attack, slower release) then 3-bin frequency smoothing
        for (int k = 0; k < K; ++k)
        {
            const auto i = (size_t) k;
            const float t = gTmp[i];
            gPrev[i] = t < gPrev[i] ? 0.25f * gPrev[i] + 0.75f * t : gPrev[i] + 0.35f * (t - gPrev[i]);
        }
        g[0] = gPrev[0];
        g[K - 1] = gPrev[(size_t) K - 1];
        for (int k = 1; k < K - 1; ++k)
            g[k] = 0.25f * gPrev[(size_t) k - 1] + 0.5f * gPrev[(size_t) k] + 0.25f * gPrev[(size_t) k + 1];

        if (removedFraction != nullptr)
            for (int s = 0; s < kNumStages; ++s)
                (*removedFraction)[(size_t) s] = eAll > 0.0 ? (float) (removed[(size_t) s] / eAll) : 0.0f;
    }

    float getMudExcessDb() const noexcept { return mudSm - 6.0f; }
    /** Share of the last frame's energy in 500-2000 Hz (bass-only material has almost none). */
    float getRefShare() const noexcept { return refShare; }

private:
    int binOf (double hz) const noexcept { return std::clamp ((int) std::lround (hz * (double) N / sr), 0, K - 1); }

    /** What another lane has looked like next to this one so far (energy of this lane, slowly forgotten). */
    struct Relation { double total = 0.0, covered = 0.0, matched = 0.0; };

    /** True when `other` is a mix that contains this lane. Judged over the song, weighted by how loud this
        lane is, because one quiet moment cannot tell: in a gap that holds only leak, the lane it leaks from
        covers every bin too.
          covered = this lane's energy in bins where the other lane is at least as strong (within 3 dB)
          matched = ... where the two are about equal (within 3 dB)
        A mix covers nearly everything and matches this lane wherever this lane is the loudest part of it.
        A leak is covered but never matched: it sits far below its source everywhere. */
    bool isMixOfThisLane (Relation& r, const float* self, const float* other) const noexcept
    {
        double total = 0.0, covered = 0.0, matched = 0.0;
        for (int k = 1; k < K; ++k)
        {
            total += self[k];
            if (other[k] < 0.5f * self[k]) continue;
            covered += self[k];
            if (other[k] <= 2.0f * self[k]) matched += self[k];
        }
        r.total = r.total * relationDecay + total;
        r.covered = r.covered * relationDecay + covered;
        r.matched = r.matched * relationDecay + matched;
        return r.total > 0.0 && r.covered >= 0.75 * r.total && r.matched >= 0.05 * r.total;
    }
    std::array<Relation, kMaxOthers> relations {};
    double relationDecay = 1.0;

    void updateNoise (const float* power) noexcept
    {
        if (! noiseInit)
        {
            for (int k = 0; k < K; ++k) { nSm[(size_t) k] = power[k]; nMin[(size_t) k] = power[k]; }
            noiseInit = true;
            noiseFrames = 0;
            return;
        }
        // the first frames after a start / silence are only partly filled: follow the average for ~0.25 s,
        // then track the minimum (which may rise 3 dB/s)
        const bool settling = noiseFrames < settleFrames;
        if (settling) ++noiseFrames;
        for (int k = 0; k < K; ++k)
        {
            const auto i = (size_t) k;
            nSm[i] = 0.85f * nSm[i] + 0.15f * power[k];
            nMin[i] = settling ? nSm[i] : (nSm[i] < nMin[i] ? nSm[i] : nMin[i] * nRise);
        }
    }

    void handleCapture (const float* power, bool on) noexcept
    {
        if (on && ! capturing) { std::fill (capAcc.begin(), capAcc.end(), 0.0f); capCount = 0; }
        if (on)
        {
            for (int k = 0; k < K; ++k) capAcc[(size_t) k] += power[k];
            ++capCount;
        }
        if (! on && capturing && capCount >= 8)
        {
            for (int k = 0; k < K; ++k) profile[(size_t) k] = capAcc[(size_t) k] / (float) capCount;
            hasProfile = true;
        }
        capturing = on;
    }

    double sr = 48000.0, hopSec = 0.01;
    int N = 2048, K = 1025;
    std::vector<float> medHist, peakEnv, psm, nSm, nMin, profile, capAcc, gPrev, gTmp, pMax, wShim, wFizz, bell, hp;
    std::vector<float> floorEst, eroded, scratchA, scratchB;
    int floorBins = 10;
    std::array<float, 8> hfHist {};
    int medPos = 0, hfPos = 0, frames = 0;
    int kShim = 0, kMudLo = 0, kMudHi = 0, kRefHi = 0;
    float envDecay = 0.99f, nRise = 1.0f, mudSm = 0.0f, refShare = 0.0f;
    bool mudInit = false, noiseInit = false, hasProfile = false, capturing = false;
    int capCount = 0, noiseFrames = 0, settleFrames = 24;
};
} // namespace hem::sunofix
