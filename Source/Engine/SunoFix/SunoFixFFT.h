#pragma once

#include <cmath>
#include <complex>
#include <numbers>
#include <vector>

namespace hem::sunofix
{
/** In-place iterative radix-2 complex FFT.
    prepare() allocates the twiddle and bit-reversal tables (message thread);
    forward() / inverse() only read them: no allocation, no locks, same results on every platform.
    inverse() includes the 1/N scale, so inverse (forward (x)) == x. */
class Fft
{
public:
    using Cpx = std::complex<float>;

    void prepare (int order)
    {
        n = 1 << order;
        twiddle.resize ((size_t) n / 2);
        for (int k = 0; k < n / 2; ++k)
        {
            const double a = -2.0 * std::numbers::pi * (double) k / (double) n;
            twiddle[(size_t) k] = Cpx ((float) std::cos (a), (float) std::sin (a));
        }
        bitrev.resize ((size_t) n);
        for (int i = 0; i < n; ++i)
        {
            int r = 0;
            for (int b = 0; b < order; ++b)
                if ((i >> b) & 1) r |= 1 << (order - 1 - b);
            bitrev[(size_t) i] = r;
        }
    }

    int size() const noexcept { return n; }

    void forward (Cpx* d) const noexcept { run (d, false); }

    void inverse (Cpx* d) const noexcept
    {
        run (d, true);
        const float s = 1.0f / (float) n;
        for (int i = 0; i < n; ++i) d[i] *= s;
    }

private:
    void run (Cpx* d, bool inv) const noexcept
    {
        for (int i = 0; i < n; ++i)
        {
            const int j = bitrev[(size_t) i];
            if (j > i) std::swap (d[i], d[j]);
        }
        for (int len = 2; len <= n; len <<= 1)
        {
            const int half = len >> 1, step = n / len;
            for (int start = 0; start < n; start += len)
                for (int k = 0; k < half; ++k)
                {
                    Cpx w = twiddle[(size_t) (k * step)];
                    if (inv) w = std::conj (w);
                    // explicit complex multiply (avoids the slow NaN-checking std::complex operator*)
                    const Cpx b = d[start + k + half];
                    const Cpx t (w.real() * b.real() - w.imag() * b.imag(), w.real() * b.imag() + w.imag() * b.real());
                    const Cpx a = d[start + k];
                    d[start + k] = Cpx (a.real() + t.real(), a.imag() + t.imag());
                    d[start + k + half] = Cpx (a.real() - t.real(), a.imag() - t.imag());
                }
        }
    }

    int n = 0;
    std::vector<Cpx> twiddle;
    std::vector<int> bitrev;
};
} // namespace hem::sunofix
