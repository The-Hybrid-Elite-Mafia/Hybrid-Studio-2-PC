#pragma once

#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>
#include <numbers>

/** Allocation-free DSP building blocks shared by the insert modules. */
namespace hem::dsp
{
inline float dbToGain (float db) noexcept  { return std::pow (10.0f, db * 0.05f); }
inline float gainToDb (float g) noexcept   { return g > 1.0e-9f ? 20.0f * std::log10 (g) : -180.0f; }

/** One-pole coefficient for a time constant in ms. */
inline float msToCoeff (double fs, float ms) noexcept
{
    return (float) std::exp (-1.0 / std::max (1.0e-3, (double) ms * 0.001 * fs));
}

/** Topology-preserving-transform state-variable filter (Zavalishin). Stable under
    fast modulation; coefficient update is pure arithmetic. */
struct Svf
{
    enum class Type { lowpass, highpass, bandpass, notch, peak, lowShelf, highShelf, allpass };

    void setup (double fs, double freq, double q, Type t, double gainDb = 0.0) noexcept
    {
        type = t;
        const double f = std::clamp (freq, 5.0, fs * 0.49);
        A = std::pow (10.0, gainDb / 40.0);
        g = std::tan (std::numbers::pi * f / fs);
        if (t == Type::lowShelf)  g /= std::sqrt (A);
        if (t == Type::highShelf) g *= std::sqrt (A);
        k = 1.0 / std::max (0.025, q);
        if (t == Type::peak) k = 1.0 / (std::max (0.025, q) * A);
        a1 = 1.0 / (1.0 + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }

    float process (float xIn) noexcept
    {
        const double x = xIn;
        const double v3 = x - ic2;
        const double v1 = a1 * ic1 + a2 * v3;
        const double v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0 * v1 - ic1;
        ic2 = 2.0 * v2 - ic2;
        const double lp = v2, bp = v1, hp = x - k * v1 - v2;
        switch (type)
        {
            case Type::lowpass:   return (float) lp;
            case Type::highpass:  return (float) hp;
            case Type::bandpass:  return (float) (k * bp);              // unity peak gain
            case Type::notch:     return (float) (lp + hp);
            case Type::allpass:   return (float) (lp + hp - k * bp);
            case Type::peak:      return (float) (x + (A * A - 1.0) * k * bp);
            case Type::lowShelf:  return (float) (x + (A - 1.0) * k * bp + (A * A - 1.0) * lp);
            case Type::highShelf: return (float) (A * A * hp + A * k * bp + lp);
        }
        return (float) x;
    }

    /** Magnitude response in dB (message thread, for curves). */
    double magnitudeDb (double fs, double freq) const noexcept
    {
        const double w = std::tan (std::numbers::pi * std::clamp (freq, 1.0, fs * 0.499) / fs);
        // analog prototype evaluated at s = j*w/g (bilinear frequency warping)
        const std::complex<double> s (0.0, w / g);
        const auto s2 = s * s;
        const auto den = s2 + k * s + 1.0;
        std::complex<double> h;
        switch (type)
        {
            case Type::lowpass:   h = 1.0 / den; break;
            case Type::highpass:  h = s2 / den; break;
            case Type::bandpass:  h = k * s / den; break;
            case Type::notch:     h = (s2 + 1.0) / den; break;
            case Type::allpass:   h = (s2 - k * s + 1.0) / den; break;
            case Type::peak:      h = (s2 + k * A * A * s + 1.0) / den; break;
            case Type::lowShelf:  h = (s2 + k * A * s + A * A) / den; break;   // prototype with g pre-warped by sqrt(A)
            case Type::highShelf: h = (A * A * s2 + A * k * s + 1.0) / den; break;
        }
        return 20.0 * std::log10 (std::max (1.0e-9, std::abs (h)));
    }

    void reset() noexcept { ic1 = ic2 = 0.0; }

    Type type = Type::lowpass;
    double g = 0.1, k = 1.4, A = 1.0, a1 = 0, a2 = 0, a3 = 0;
    double ic1 = 0.0, ic2 = 0.0;
};

/** 4th-order Linkwitz-Riley split (two cascaded Butterworth SVFs per side).
    low + high sums to an allpass (flat magnitude). */
struct LR4
{
    void setup (double fs, double freq) noexcept
    {
        constexpr double butterQ = 0.70710678118654752;
        for (auto& f : lp) f.setup (fs, freq, butterQ, Svf::Type::lowpass);
        for (auto& f : hp) f.setup (fs, freq, butterQ, Svf::Type::highpass);
    }
    void split (float x, float& low, float& high) noexcept
    {
        low  = lp[1].process (lp[0].process (x));
        high = hp[1].process (hp[0].process (x));
    }
    void reset() noexcept { for (auto& f : lp) f.reset(); for (auto& f : hp) f.reset(); }
    Svf lp[2], hp[2];
};

/** Allpass with the same phase as an LR4 split at `freq` (keeps parallel bands phase-aligned). */
struct LR4Allpass
{
    void setup (double fs, double freq) noexcept { s.setup (fs, freq); }
    float process (float x) noexcept { float l, h; s.split (x, l, h); return l + h; }
    void reset() noexcept { s.reset(); }
    LR4 s;
};

/** Peak envelope follower with separate attack/release (linear domain). */
struct EnvFollower
{
    void setup (double fs, float attackMs, float releaseMs) noexcept
    {
        att = msToCoeff (fs, attackMs);
        rel = msToCoeff (fs, releaseMs);
    }
    float process (float x) noexcept
    {
        const float a = std::abs (x);
        env = a > env ? a + att * (env - a) : a + rel * (env - a);
        return env;
    }
    void reset() noexcept { env = 0.0f; }
    float att = 0.0f, rel = 0.0f, env = 0.0f;
};

/** Fixed-capacity delay line (capacity set in prepare, never resized on the audio thread). */
struct DelayLine
{
    void prepare (int maxDelaySamples)
    {
        size = juce::nextPowerOfTwo (std::max (2, maxDelaySamples + 2));
        buffer.assign ((size_t) size, 0.0f);
        mask = size - 1;
        write = 0;
    }
    void push (float x) noexcept { buffer[(size_t) write] = x; write = (write + 1) & mask; }
    /** Integer delay in samples (0 = most recent pushed sample). */
    float tap (int delay) const noexcept { return buffer[(size_t) ((write - 1 - delay) & mask)]; }
    /** Fractional delay, linear interpolation. */
    float tapFrac (float delay) const noexcept
    {
        const int i = (int) delay;
        const float f = delay - (float) i;
        return tap (i) + (tap (i + 1) - tap (i)) * f;
    }
    void reset() noexcept { std::fill (buffer.begin(), buffer.end(), 0.0f); write = 0; }

    std::vector<float> buffer;
    int size = 0, mask = 0, write = 0;
};

//==============================================================================
// Tempo sync, LFOs and small helpers shared by the time-based modules.
//==============================================================================

/** Normalised (0..1) position of a plain value on a range skewed so `centre` sits at 0.5
    (identical to juce::NormalisableRange::setSkewForCentre). centre <= lo means linear. */
inline float toNormalised (float v, float lo, float hi, float centre) noexcept
{
    const float t = std::clamp ((v - lo) / (hi - lo), 0.0f, 1.0f);
    if (! (centre > lo && centre < hi)) return t;
    const float skew = std::log (0.5f) / std::log ((centre - lo) / (hi - lo));
    return std::pow (t, skew);
}

/** Note values for tempo sync, shortest first (length in quarter-note beats). */
struct SyncDivision { const char* name; double beats; };
inline constexpr SyncDivision kSyncDivisions[] = {
    { "1/64", 1.0 / 16.0 }, { "1/32", 0.125 }, { "1/16 T", 1.0 / 6.0 }, { "1/16", 0.25 }, { "1/16 D", 0.375 },
    { "1/8 T", 1.0 / 3.0 }, { "1/8", 0.5 }, { "1/8 D", 0.75 }, { "1/4 T", 2.0 / 3.0 }, { "1/4", 1.0 },
    { "1/4 D", 1.5 }, { "1/2 T", 4.0 / 3.0 }, { "1/2", 2.0 }, { "1/2 D", 3.0 }, { "1 bar", 4.0 }, { "2 bars", 8.0 } };
inline constexpr int kNumSyncDivisions = (int) (sizeof (kSyncDivisions) / sizeof (kSyncDivisions[0]));

/** Knob position (0..1) -> division index (sorted by length so the knob sweeps short to long). */
inline int syncIndex (float norm) noexcept
{
    // sort order by beats (T/D values interleave): fixed table of indices into kSyncDivisions
    static constexpr int order[] = { 0, 1, 2, 3, 5, 4, 6, 8, 7, 9, 11, 10, 12, 13, 14, 15 };
    const int i = std::clamp ((int) std::lround (norm * (float) (kNumSyncDivisions - 1)), 0, kNumSyncDivisions - 1);
    return order[i];
}
inline double syncSeconds (int divisionIndex, double bpm) noexcept
{
    return kSyncDivisions[std::clamp (divisionIndex, 0, kNumSyncDivisions - 1)].beats * 60.0 / std::max (1.0, bpm);
}

/** LFO shapes (phase 0..1 -> -1..1). Random = smoothed sample-and-hold, driven by `rnd`. */
enum class LfoShape { sine = 0, triangle, square, sawUp, sawDown, random };
inline juce::StringArray lfoShapeNames() { return { "Sine", "Triangle", "Square", "Saw Up", "Saw Down", "Random" }; }
inline float lfoValue (LfoShape s, double phase, float randomHeld = 0.0f) noexcept
{
    const float p = (float) (phase - std::floor (phase));
    switch (s)
    {
        case LfoShape::sine:     return std::sin (p * 6.283185307f);
        case LfoShape::triangle: return p < 0.5f ? 4.0f * p - 1.0f : 3.0f - 4.0f * p;
        case LfoShape::square:   return p < 0.5f ? 1.0f : -1.0f;
        case LfoShape::sawUp:    return 2.0f * p - 1.0f;
        case LfoShape::sawDown:  return 1.0f - 2.0f * p;
        case LfoShape::random:   return randomHeld;
    }
    return 0.0f;
}

/** Tiny allocation-free PRNG (xorshift32) for audio-thread randomness. */
struct Rng
{
    uint32_t s = 0x9e3779b9u;
    float next() noexcept   // -1..1
    {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        return (float) (s & 0xffffffu) / 8388607.5f - 1.0f;
    }
};

/** Tape-style soft saturation: unity slope at 0, smooth limit at +/-1. */
inline float tapeSat (float x) noexcept { return std::tanh (x); }

/** One-pole smoother toward a target. */
struct Smoother
{
    void setup (double fs, float ms) noexcept { c = msToCoeff (fs, ms); }
    float process (float target) noexcept { v = target + c * (v - target); return v; }
    void snap (float target) noexcept { v = target; }
    float c = 0.0f, v = 0.0f;
};

/** A delay time in whole samples that slides to a new value instead of jumping (a jump is a click).
    Settled = the plain integer tap, bit for bit. */
struct GlideDelay
{
    void setup (double fs, float stageMs) noexcept { c = msToCoeff (fs, stageMs); }
    void snap (int samples) noexcept { target = samples; a = b = (float) samples; settled = true; }
    void setTarget (int samples) noexcept { if (samples != target) { target = samples; settled = false; } }
    /** Call once per sample, after the push. */
    float read (const DelayLine& line) noexcept
    {
        advance();
        return settled ? line.tap (target) : line.tapFrac (b);
    }
    /** For several lines sharing one time: advance() once per sample, then readOnly per line. */
    void advance() noexcept
    {
        if (settled) return;
        const float t = (float) target;
        a = t + c * (a - t);
        b = a + c * (b - a);
        if (std::abs (a - t) < 1.0e-3f && std::abs (b - t) < 1.0e-3f) snap (target);
    }
    float readOnly (const DelayLine& line) const noexcept { return settled ? line.tap (target) : line.tapFrac (b); }

    float c = 0.0f, a = 0.0f, b = 0.0f;
    int target = 0;
    bool settled = true;
};

/** First-order allpass with a per-sample coefficient (phaser stage). */
struct Allpass1
{
    float process (float x, float a) noexcept { const float y = a * x + z; z = x - a * y; return y; }
    void reset() noexcept { z = 0.0f; }
    float z = 0.0f;
};

/** Cubic (4-point Hermite) fractional read from a DelayLine: smoother than linear for
    modulated delays (chorus / flanger / tape wow). delay >= 1. */
inline float hermite (const DelayLine& d, float delay) noexcept
{
    const int i = (int) delay;
    const float f = delay - (float) i;
    const float xm1 = d.tap (std::max (0, i - 1)), x0 = d.tap (i), x1 = d.tap (i + 1), x2 = d.tap (i + 2);
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * f + c2) * f + c1) * f + x0;
}
} // namespace hem::dsp
