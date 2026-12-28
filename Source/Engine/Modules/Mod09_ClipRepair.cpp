#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
/**
    Clip repair (de-clipper) with a fixed lookahead.
      A clipped run = 2 .. INTERPOLATION LENGTH consecutive samples at or above THRESHOLD
      (same polarity). Once the run has ended (and 2 more samples have arrived) it is rebuilt:
        FAST    - cubic Hermite between the last good sample before and the first after,
                  with slopes taken from the neighbouring samples.
        PRECISE - least-squares cubic through 3 good samples on each side (follows the curve
                  of the waveform, so rounded peaks come back).
      The rebuilt peak only ever extends the clipped samples (it never pulls them inwards).
      REPAIR AMOUNT blends original -> rebuilt; LISTEN REPAIR outputs only the change.
      Rebuilt peaks can go above 0 dBFS: lower OUTPUT GAIN (or keep a limiter after this).
    Latency: fixed 264 samples (runs up to 256 samples + the 2 samples needed after them).
    State: 0 = clip events counted, 1 = samples repaired, 2 = clip LED (held 300 ms).
*/
class ClipRepair final : public ModuleBase
{
public:
    static constexpr int kMaxRun = 256, kLatency = kMaxRun + 8, kSize = 1024, kMask = kSize - 1;
    int getMaxLatency() const noexcept override { return kLatency; }

protected:
    int latencySamples() const noexcept override { return kLatency; }

    void bind (const Getter& get) override
    {
        pThr = get ("threshold"); pLen = get ("interpLength"); pAmt = get ("amount"); pOut = get ("outputGain");
        pAlgo = get ("algorithm"); pListen = get ("listen");
    }

    void prepare (double, int) override {}

    void reset() noexcept override
    {
        for (auto& ch : chans) ch = Channel {};
        pos = 0;
        events = 0.0; repaired = 0.0; ledSamples = 0;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const float thr = dsp::dbToGain (pThr->load());
        const int maxLen = juce::jlimit (2, kMaxRun, (int) std::lround (pLen->load()));
        const float amount = pAmt->load() * 0.01f;
        const float outGain = dsp::dbToGain (pOut->load());
        const bool precise = pAlgo->load() > 0.5f, listen = pListen->load() > 0.5f;
        float* io[2] = { L, R };

        for (int i = 0; i < n; ++i)
        {
            for (int c = 0; c < 2; ++c)
            {
                auto& ch = chans[(size_t) c];
                const float in = io[c][i];
                ch.x[(size_t) (pos & kMask)] = in;
                ch.y[(size_t) (pos & kMask)] = in;

                const bool clipped = std::abs (in) >= thr;
                const int sign = in >= 0.0f ? 1 : -1;
                if (ch.inRun && (! clipped || sign != ch.sign))
                {
                    endRun (ch, pos, maxLen);
                    ch.inRun = false;
                }
                if (clipped && ! ch.inRun) { ch.inRun = true; ch.runStart = pos; ch.sign = sign; }
                if (ch.inRun && pos - ch.runStart >= kMaxRun + 1) ch.inRun = false;   // too long to rebuild: leave it

                if (ch.pending && pos >= ch.pendEnd + 2)
                {
                    rebuildFlatTops (ch, precise, amount);
                    ch.pending = false;
                }

                const auto o = (size_t) ((pos - kLatency) & kMask);
                const float y = pos >= kLatency ? (listen ? ch.y[o] - ch.x[o] : ch.y[o]) : 0.0f;
                io[c][i] = y * outGain;
            }
            ++pos;
        }
        ledSamples = juce::jmax (0, ledSamples - n);
        telemetry.state[0].store ((float) events);
        telemetry.state[1].store ((float) repaired);
        telemetry.state[2].store (ledSamples > 0 ? 1.0f : 0.0f);
    }

private:
    struct Channel
    {
        std::array<float, kSize> x {}, y {};
        bool inRun = false, pending = false;
        juce::int64 runStart = 0, pendStart = 0, pendEnd = 0;
        int sign = 1, pendSign = 1, pendMaxLen = 64;
    };

    void endRun (Channel& ch, juce::int64 end, int maxLen) noexcept
    {
        const auto len = end - ch.runStart;
        if (len < 2) return;                       // a single sample at the threshold is just a peak
        events += 1.0;
        ledSamples = (int) (0.3 * sampleRate);
        if (ch.pending) return;
        ch.pending = true;
        ch.pendStart = ch.runStart; ch.pendEnd = end; ch.pendSign = ch.sign; ch.pendMaxLen = maxLen;
    }

    /** Only the flat top is broken. With THRESHOLD set well under it, the run also holds good samples on the
        way up and down: those are left alone, and only the parts within 0.35 dB of the run's peak are redrawn. */
    void rebuildFlatTops (Channel& ch, bool precise, float amount) noexcept
    {
        float top = 0.0f;
        for (auto p = ch.pendStart; p < ch.pendEnd; ++p) top = juce::jmax (top, std::abs (xAt (ch, p)));
        const float flat = top * 0.96f;
        for (auto p = ch.pendStart; p < ch.pendEnd;)
        {
            if (std::abs (xAt (ch, p)) < flat) { ++p; continue; }
            auto q = p;
            while (q < ch.pendEnd && std::abs (xAt (ch, q)) >= flat) ++q;
            if (q - p >= 2 && q - p <= ch.pendMaxLen) rebuild (ch, p, q, precise, amount);
            p = q;
        }
    }

    float xAt (const Channel& ch, juce::int64 p) const noexcept { return ch.x[(size_t) (p & kMask)]; }

    /** Redraws samples s .. e-1 from their neighbours. */
    void rebuild (Channel& ch, juce::int64 s, juce::int64 e, bool precise, float amount) noexcept
    {
        const int len = (int) (e - s);
        double coef[4] {};
        if (precise)
        {
            // least squares cubic in u = t / (len + 2) through t = -3..-1 and len..len+2
            double A[4][5] {};
            const double scale = 1.0 / (double) (len + 2);
            for (int k = 0; k < 6; ++k)
            {
                const int t = k < 3 ? k - 3 : len + (k - 3);
                const double u = t * scale, v = xAt (ch, s + t);
                const double pw[4] = { 1.0, u, u * u, u * u * u };
                for (int r = 0; r < 4; ++r)
                {
                    for (int q = 0; q < 4; ++q) A[r][q] += pw[r] * pw[q];
                    A[r][4] += pw[r] * v;
                }
            }
            for (int col = 0; col < 4; ++col)   // Gauss-Jordan with partial pivoting
            {
                int piv = col;
                for (int r = col + 1; r < 4; ++r) if (std::abs (A[r][col]) > std::abs (A[piv][col])) piv = r;
                for (int q = 0; q < 5; ++q) std::swap (A[col][q], A[piv][q]);
                if (std::abs (A[col][col]) < 1.0e-15) return;
                for (int r = 0; r < 4; ++r)
                {
                    if (r == col) continue;
                    const double f = A[r][col] / A[col][col];
                    for (int q = col; q < 5; ++q) A[r][q] -= f * A[col][q];
                }
            }
            for (int r = 0; r < 4; ++r) coef[r] = A[r][4] / A[r][r];
            for (int t = 0; t < len; ++t)
            {
                const double u = t * scale;
                place (ch, s + t, (float) (coef[0] + u * (coef[1] + u * (coef[2] + u * coef[3]))), amount);
            }
        }
        else
        {
            const double p0 = xAt (ch, s - 1), p1 = xAt (ch, e);
            const double D = len + 1;
            const double m0 = (p0 - xAt (ch, s - 2)) * D, m1 = (xAt (ch, e + 1) - p1) * D;
            for (int t = 0; t < len; ++t)
            {
                const double u = (t + 1) / D, u2 = u * u, u3 = u2 * u;
                const double h = (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * m1;
                place (ch, s + t, (float) h, amount);
            }
        }
        repaired += len;
    }

    void place (Channel& ch, juce::int64 p, float rebuilt, float amount) noexcept
    {
        const auto i = (size_t) (p & kMask);
        const float orig = ch.x[i];
        // only push the clipped sample outwards (same polarity as the clip)
        const float mag = juce::jmax (std::abs (orig), (float) ch.pendSign * rebuilt);
        const float target = (float) ch.pendSign * juce::jmin (mag, 8.0f);
        ch.y[i] = orig + (target - orig) * amount;
    }

    SmoothParam* pThr = nullptr; SmoothParam* pLen = nullptr; SmoothParam* pAmt = nullptr;
    SmoothParam* pOut = nullptr; SmoothParam* pAlgo = nullptr; SmoothParam* pListen = nullptr;
    std::array<Channel, 2> chans;
    juce::int64 pos = 0;
    double events = 0.0, repaired = 0.0;
    int ledSamples = 0;
};
}

ModuleInfo makeClipRepair()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 9; m.key = "m09"; m.name = "Clip Repair";
    m.plate = "09-Clip-Repair-Original-Faceplate.png";
    m.params = {
        f ("threshold", "Threshold", -6.0f, 0.0f, -0.3f, U::db),
        f ("interpLength", "Interpolation Length", 2.0f, 256.0f, 64.0f, U::samples, 32.0f, 1.0f),
        f ("amount", "Repair Amount", 0.0f, 100.0f, 100.0f, U::percent),
        f ("outputGain", "Output Gain", -24.0f, 6.0f, -3.0f, U::db),
        c ("algorithm", "Algorithm", { "Fast", "Precise" }, 1),
        b_ ("listen", "Listen Repair", false),
        b_ ("bypass", "Bypass", false) };
    const auto amber = juce::Colour (0xffff8a1e);
    m.controls = {
        ctl::knob ("threshold",    463, 748, 88, { 358, 833, 198, 46 }),
        ctl::knob ("interpLength", 793, 747, 88, { 697, 833, 185, 46 }),
        ctl::knob ("amount",      1127, 746, 88, { 1028, 832, 191, 47 }),
        ctl::knob ("outputGain",  1461, 743, 88, { 1359, 832, 195, 47 }),
        ctl::radio ("algorithm", 0, { 550, 546, 149, 49 }, amber),
        ctl::radio ("algorithm", 1, { 712, 546, 152, 49 }, amber),
        ctl::toggle ("listen", { 1168, 535, 197, 55 }, juce::Colour (0xfff5c44a)),
        ctl::toggle ("bypass", { 1389, 535, 193, 55 }, juce::Colour (0xffff3b3b)),
        ctl::led (2, 283, 567, 19, juce::Colour (0xffff3b3b)),
        ctl::readout (0, "count", { 325, 558, 140, 33 }),
        ctl::readout (1, "count", { 933, 555, 162, 34 }),
        ctl::display (C::Display::scopeCompare, { 297, 248, 1104, 214 }),
        ctl::meter (C::MeterSource::inL,  { 88, 218, 25, 259 }),
        ctl::meter (C::MeterSource::inR,  { 139, 218, 24, 259 }),
        ctl::meter (C::MeterSource::outL, { 1509, 217, 24, 260 }),
        ctl::meter (C::MeterSource::outR, { 1559, 217, 24, 260 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new ClipRepair()); };
    return m;
}
} // namespace hem
