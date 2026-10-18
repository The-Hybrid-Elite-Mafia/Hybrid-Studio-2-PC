#pragma once
// Synthetic "real music" material (drums, voice with consonants, plucks, 808, dense mix) for detector tests.
#include <vector>
#include <cmath>
#include <random>
#include <numbers>

namespace hemtest::sig
{
constexpr double R = 48000.0;
using Buf = std::vector<float>;   // mono, duplicated to stereo by the caller

struct Rng { std::mt19937 g; explicit Rng (unsigned s) : g (s) {} float n() { return std::uniform_real_distribution<float> (-1.f, 1.f) (g); } };

inline void addKick (Buf& b, int at, float amp)
{
    double ph = 0; Rng r (at);
    for (int i = 0; i < (int) (0.45 * R) && at + i < (int) b.size(); ++i)
    {
        const double t = i / R;
        const double f = 50.0 + 110.0 * std::exp (-t / 0.03);
        ph += 2 * std::numbers::pi * f / R;
        float s = (float) (std::sin (ph) * std::exp (-t / 0.25));
        if (i < 96) s += 0.35f * r.n() * (float) std::exp (-i / 20.0);   // beater click
        b[(size_t) (at + i)] += amp * s;
    }
}
inline void addSnare (Buf& b, int at, float amp)
{
    Rng r (at * 7); double ph = 0; float lp = 0, hpPrev = 0, hp = 0;
    for (int i = 0; i < (int) (0.25 * R) && at + i < (int) b.size(); ++i)
    {
        const double t = i / R;
        ph += 2 * std::numbers::pi * 190.0 / R;
        const float nz = r.n();
        hp = 0.9f * (hp + nz - hpPrev); hpPrev = nz;
        lp += 0.5f * (hp - lp);
        const float s = (float) (0.6 * std::sin (ph) * std::exp (-t / 0.05) + 0.8 * lp * std::exp (-t / 0.09));
        b[(size_t) (at + i)] += amp * s;
    }
}
inline void addHat (Buf& b, int at, float amp, double decay)
{
    Rng r (at * 13); float x1 = 0, y = 0;
    for (int i = 0; i < (int) (decay * 6 * R) && at + i < (int) b.size(); ++i)
    {
        const float nz = r.n();
        y = 0.6f * (y + nz - x1); x1 = nz;   // crude high-pass
        b[(size_t) (at + i)] += amp * y * (float) std::exp (-(i / R) / decay);
    }
}
inline void addRim (Buf& b, int at, float amp)
{
    double ph = 0; Rng r (at * 3);
    for (int i = 0; i < (int) (0.03 * R) && at + i < (int) b.size(); ++i)
    {
        ph += 2 * std::numbers::pi * 1700.0 / R;
        b[(size_t) (at + i)] += amp * (float) ((std::sin (ph) + 0.5 * r.n()) * std::exp (-i / (0.004 * R)));
    }
}
/** 4/4 trap-ish loop: kick, snare on 3, 16th hats with 32nd rolls, rims. */
inline Buf drums (double seconds, double bpm = 140.0)
{
    Buf b ((size_t) (seconds * R), 0.0f);
    const double step = R * 60.0 / bpm / 4.0;
    for (int s = 0; s * step < b.size(); ++s)
    {
        const int at = (int) (s * step), p = s % 16;
        if (p == 0 || p == 7 || p == 10) addKick (b, at, 0.8f);
        if (p == 8) addSnare (b, at, 0.6f);
        addHat (b, at, (p % 2 == 0) ? 0.25f : 0.15f, 0.012);
        if ((s / 16) % 2 == 1 && p >= 12) addHat (b, at + (int) (step / 2), 0.15f, 0.008);   // roll
        if (p == 3 || p == 14) addRim (b, at, 0.3f);
    }
    return b;
}
/** Sung vowel line with consonants (t, k, s, p) between notes. */
inline Buf vocal (double seconds)
{
    Buf b ((size_t) (seconds * R), 0.0f);
    Rng r (99);
    const double notes[] = { 220, 247, 262, 294, 330, 294, 262, 247 };
    double ph = 0; float f1 = 0, f2 = 0;
    const int noteLen = (int) (0.42 * R);
    for (size_t i = 0; i < b.size(); ++i)
    {
        const int n = (int) i / noteLen, inNote = (int) i % noteLen;
        const double f = notes[n % 8] * (1.0 + 0.004 * std::sin (2 * std::numbers::pi * 5.5 * i / R));
        ph += f / R; ph -= std::floor (ph);
        float saw = 0.0f;   // band-limited saw (harmonics to 9 kHz), like any real recording / codec output
        for (int h = 1; h * f < 9000.0; ++h) saw += (float) (std::sin (2 * std::numbers::pi * h * ph) / h);
        saw *= 0.6f;
        f1 += 0.3f * (saw - f1); f2 += 0.6f * (f1 - f2);
        float env = (float) std::min (1.0, inNote / (0.03 * R)) * (float) std::min (1.0, (noteLen - inNote) / (0.04 * R));
        float v = 0.5f * f2 * env;
        // consonant at the start of each note
        const int kind = n % 4;
        if (kind == 0 && inNote < (int) (0.006 * R)) v += 0.5f * r.n() * (float) std::exp (-inNote / (0.0015 * R));   // "t"
        if (kind == 1 && inNote < (int) (0.012 * R)) v += 0.35f * r.n() * (float) std::exp (-inNote / (0.003 * R));  // "k"
        if (kind == 2 && inNote < (int) (0.09 * R))  v += 0.12f * r.n();                                              // "s"
        if (kind == 3 && inNote < (int) (0.03 * R))  v += 0.5f * (float) (std::sin (2 * std::numbers::pi * 90.0 * inNote / R) * std::sin (std::numbers::pi * inNote / (0.03 * R)));   // "p": low thump
        b[i] = v;
    }
    return b;
}
/** Karplus-Strong plucks (guitar / harp). */
inline Buf plucks (double seconds)
{
    Buf b ((size_t) (seconds * R), 0.0f);
    Rng r (5);
    const double notes[] = { 110, 147, 196, 247, 330, 196, 147, 220 };
    const int every = (int) (0.25 * R);
    for (int at = 0, k = 0; at < (int) b.size(); at += every, ++k)
    {
        const int L = (int) (R / notes[k % 8]);
        std::vector<float> d ((size_t) L);
        for (auto& v : d) v = r.n();
        for (int i = 0; i < (int) (1.5 * R) && at + i < (int) b.size(); ++i)
        {
            const size_t a = (size_t) (i % L), c = (size_t) ((i + 1) % L);
            const float out = d[a];
            d[a] = 0.996f * 0.5f * (d[a] + d[c]);
            b[(size_t) (at + i)] += 0.3f * out;
        }
    }
    return b;
}
/** 808: sine notes starting at phase 0 with fast attack and glide. */
inline Buf bass808 (double seconds)
{
    Buf b ((size_t) (seconds * R), 0.0f);
    const double notes[] = { 41.2, 41.2, 49.0, 36.7 };
    const int every = (int) (0.43 * R);
    double ph = 0; float envS = 0.0f;
    for (size_t i = 0; i < b.size(); ++i)
    {
        const int n = (int) i / every, in = (int) i % every;
        // phase runs on across notes (a reset mid-note would be a real click)
        const double f = notes[n % 4];
        ph += 2 * std::numbers::pi * f / R;
        const float target = (float) std::exp (-(in / R) / 0.6);
        envS += (target - envS) * 0.01f;   // smooth retrigger (no hard jump)
        b[i] = 0.7f * (float) std::tanh (1.6 * std::sin (ph)) * envS;
    }
    return b;
}
/** Bright synth bass (saw, 41-55 Hz): one sharp edge per period, periods longer than 12 ms. */
inline Buf sawBass (double seconds)
{
    Buf b ((size_t) (seconds * R), 0.0f);
    const double notes[] = { 41.2, 55.0, 49.0, 43.65 };
    const int every = (int) (0.5 * R);
    double ph = 0; float lp = 0, envS = 0;
    for (size_t i = 0; i < b.size(); ++i)
    {
        const int n = (int) i / every;
        ph += notes[n % 4] / R; ph -= std::floor (ph);
        float saw = 0.0f;   // band-limited (harmonics to 12 kHz)
        for (int h = 1; h * notes[n % 4] < 12000.0; ++h) saw += (float) (std::sin (2 * std::numbers::pi * h * ph) / h);
        lp += 0.5f * (saw - lp);
        envS += (0.8f - envS) * 0.01f;
        b[i] = 0.35f * lp * envS;
    }
    return b;
}

/** Bright dense "Suno" full mix: everything plus some HF shimmer noise. */
inline Buf mix (double seconds)
{
    auto d = drums (seconds), v = vocal (seconds), p = plucks (seconds), bs = bass808 (seconds);
    Buf b (d.size());
    Rng r (1);
    float h = 0, x1 = 0;
    for (size_t i = 0; i < b.size(); ++i)
    {
        const float nz = r.n(); h = 0.5f * (h + nz - x1); x1 = nz;
        b[i] = 0.6f * d[i] + 0.5f * v[i] + 0.4f * p[i] + 0.5f * bs[i] + 0.004f * h;
    }
    return b;
}
inline void addNoise (Buf& b, float amp, unsigned seed) { Rng r (seed); for (auto& v : b) v += amp * r.n(); }
} // namespace hemtest::sig
