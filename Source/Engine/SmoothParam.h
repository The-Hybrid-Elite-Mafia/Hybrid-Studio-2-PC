#pragma once

#include <atomic>
#include <cmath>
#include <deque>
#include <functional>

namespace hem
{
/** True on the audio thread while a processor reads its parameters for the current slice. */
inline thread_local bool tlReadingSmoothed = false;
struct ScopedSmoothedRead
{
    ScopedSmoothedRead() noexcept : previous (tlReadingSmoothed) { tlReadingSmoothed = true; }
    ~ScopedSmoothedRead() noexcept { tlReadingSmoothed = previous; }
    bool previous;
};

/**
    One parameter as a processor sees it.

    A knob that is being turned only reports a new value once per audio block; applied as-is
    that is a staircase, heard as zipper noise. The audio side therefore reads a copy that glides
    to the knob's position (two one-pole stages, about 30 ms), while screens, latency reports and
    every other thread read the knob itself. A knob that is not moving is exact, bit for bit.
*/
struct SmoothParam
{
    std::atomic<float>* raw = nullptr;
    float live = 0.0f;             // audio thread
    float stage = 0.0f;            // audio thread (log2 domain when logScale)
    float out = 0.0f;              // audio thread (log2 domain when logScale)
    float eps = 1.0e-5f;           // distance (same domain) at which the glide lands on the target
    bool continuous = false;       // switches and menus are never glided
    bool logScale = false;         // frequencies and times glide in octaves

    float load (std::memory_order = std::memory_order_relaxed) const noexcept
    {
        return tlReadingSmoothed ? live : raw->load (std::memory_order_relaxed);
    }
    /** The knob's real position, on any thread. */
    float target() const noexcept { return raw->load (std::memory_order_relaxed); }

    void configure (std::atomic<float>* source, bool isContinuous, float lo, float hi) noexcept
    {
        raw = source;
        continuous = isContinuous;
        logScale = isContinuous && lo > 0.0f && hi / lo >= 50.0f;
        eps = logScale ? 1.0e-5f : (hi - lo) * 1.0e-6f;
        snap();
    }
    void snap() noexcept
    {
        live = target();
        stage = out = domain (live);
    }
    /** Moves one slice towards the target. Returns false once it sits exactly on it. */
    bool advance (float coeff) noexcept
    {
        const float t = target();
        if (std::equal_to<float>{} (live, t)) return false;
        if (! continuous) { snap(); return false; }
        const float goal = domain (t);
        stage = goal + coeff * (stage - goal);
        out = stage + coeff * (out - stage);
        if (std::abs (stage - goal) <= eps && std::abs (out - goal) <= eps) snap();
        else live = logScale ? std::exp2 (out) : out;
        return true;
    }

private:
    float domain (float v) const noexcept { return logScale ? std::log2 (v > 1.0e-6f ? v : 1.0e-6f) : v; }
};

/** A processor's parameters plus the slicing that lets coefficients follow a moving knob. */
class SmoothParamSet
{
public:
    static constexpr int kSlice = 8;           // samples per coefficient update while a knob moves
    static constexpr double kStageMs = 6.0;

    SmoothParam* add (std::atomic<float>* source, bool isContinuous, float lo, float hi)
    {
        params.emplace_back();
        params.back().configure (source, isContinuous, lo, hi);
        return &params.back();
    }
    void prepare (double fs) noexcept
    {
        coeff = (float) std::exp (-(double) kSlice / (kStageMs * 0.001 * fs));
        snap();
    }
    void snap() noexcept { for (auto& p : params) p.snap(); }

    /** Calls fn (offset, length) over n samples: once when nothing moves, in short slices while
        something does. */
    template <typename Fn>
    void run (int n, Fn&& fn) noexcept
    {
        const ScopedSmoothedRead reading;
        for (int pos = 0; pos < n;)
        {
            bool moving = false;
            for (auto& p : params) moving = p.advance (coeff) || moving;
            const int len = moving && n - pos > kSlice ? kSlice : n - pos;
            fn (pos, len);
            pos += len;
        }
    }

private:
    std::deque<SmoothParam> params;            // stable addresses
    float coeff = 0.0f;
};
} // namespace hem
