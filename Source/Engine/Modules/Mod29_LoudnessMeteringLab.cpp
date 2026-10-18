#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
/** Direct-form-II-transposed biquad in double precision (K-weighting needs it at low frequencies). */
struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    double process (double x) noexcept
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void reset() noexcept { z1 = z2 = 0.0; }
};

/** Loudness histogram: 0.01 LU bins from -70 to +10 LUFS; count and summed power per bin, so
    gated means are exact and only the gate threshold is quantised (to 0.01 LU). */
struct LoudnessHistogram
{
    static constexpr double kLow = -70.0, kStep = 0.01;
    static constexpr int kBins = 8000;

    void clear() noexcept
    {
        std::fill (count.begin(), count.end(), 0u);
        std::fill (power.begin(), power.end(), 0.0);
        total = 0;
    }
    static int binOf (double lufs) noexcept { return juce::jlimit (0, kBins - 1, (int) std::floor ((lufs - kLow) / kStep)); }
    static double centreOf (int bin) noexcept { return kLow + ((double) bin + 0.5) * kStep; }

    void add (double lufs, double pw) noexcept
    {
        const int b = binOf (lufs);
        ++count[(size_t) b];
        power[(size_t) b] += pw;
        ++total;
    }

    /** Power-mean loudness of all entries at or above `fromBin`; returns false when there are none. */
    bool meanFrom (int fromBin, double& lufs, juce::uint64& n) const noexcept
    {
        double sum = 0.0; n = 0;
        for (int b = juce::jmax (0, fromBin); b < kBins; ++b) { sum += power[(size_t) b]; n += count[(size_t) b]; }
        if (n == 0 || sum <= 0.0) return false;
        lufs = -0.691 + 10.0 * std::log10 (sum / (double) n);
        return true;
    }

    /** Loudness at cumulative fraction q (0..1) of the entries at or above `fromBin`. */
    double percentile (int fromBin, juce::uint64 n, double q) const noexcept
    {
        const double target = q * (double) (n - 1);
        juce::uint64 seen = 0;
        for (int b = juce::jmax (0, fromBin); b < kBins; ++b)
        {
            seen += count[(size_t) b];
            if ((double) seen > target) return centreOf (b);
        }
        return centreOf (kBins - 1);
    }

    std::vector<juce::uint32> count = std::vector<juce::uint32> ((size_t) kBins, 0u);
    std::vector<double> power = std::vector<double> ((size_t) kBins, 0.0);
    juce::uint64 total = 0;
};

/**
    Loudness / metering lab (analysis only: audio passes through untouched).

      ITU-R BS.1770-4 / EBU R128:
        K-weighting (shelf + RLB high-pass, coefficients derived for the running sample rate),
        100 ms sub-blocks; Momentary = 400 ms, Short-term = 3 s (both ungated, refreshed every 100 ms).
        Integrated: 400 ms blocks every 100 ms, absolute gate -70 LUFS, relative gate -10 LU.
        LRA (EBU Tech 3342): short-term values every 100 ms, absolute gate -70, relative gate -20 LU,
        LRA = 95th - 10th percentile.
      True peak: polyphase windowed-sinc interpolation, 4x below 96 kHz (2x at 88.2/96 kHz, sample
        peak above), maximum since reset, in dBTP.
      Crest factor: sample peak / RMS over the last 3 s (unweighted, both channels).
      Meters (input = output, the signal is not changed): PEAK = sample peak, RMS = 300 ms RMS,
        VU = average-responding, 300 ms rise (critically damped 2-pole), sine-calibrated to RMS.
        Hold marker: 1.5 s then 20 dB/s fall; PEAK HOLD keeps the maximum until RESET.
      PAUSE freezes every loudness value and the history graphs (meters stay live).
      RESET (action 1) clears everything.

    State cells: 0 M, 1 S, 2 I (LUFS, -100 = no value), 3 LRA (LU, -1 = no value), 4 TP max (dBTP),
    5 crest (dB, -1 = no value), 6..9 in L/R, out L/R meter level (linear), 10..13 their holds,
    14 paused flag, 15 reset counter.
*/
class LoudnessLab final : public ModuleBase
{
public:
    static constexpr int kSubBlocks = 30;                    // 3 s of 100 ms sub-blocks
    static constexpr int kTpTaps = 12;                        // taps per polyphase phase

    void performAction (int id) override { if (id == 1) resetRequested.store (true); }

protected:
    void bind (const Getter& get) override
    {
        pView = get ("meterView"); pHold = get ("peakHold"); pPause = get ("pause");
    }

    void prepare (double fs, int) override
    {
        // --- K-weighting (BS.1770 analog prototypes, bilinear at fs) ---
        {
            const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
            const double K = std::tan (juce::MathConstants<double>::pi * f0 / fs);
            const double Vh = std::pow (10.0, G / 20.0), Vb = std::pow (Vh, 0.4996667741545416);
            const double a0 = 1.0 + K / Q + K * K;
            for (auto& s : shelf)
            {
                s.b0 = (Vh + Vb * K / Q + K * K) / a0; s.b1 = 2.0 * (K * K - Vh) / a0; s.b2 = (Vh - Vb * K / Q + K * K) / a0;
                s.a1 = 2.0 * (K * K - 1.0) / a0;       s.a2 = (1.0 - K / Q + K * K) / a0;
            }
        }
        {
            const double f0 = 38.13547087602444, Q = 0.5003270373238773;
            const double K = std::tan (juce::MathConstants<double>::pi * f0 / fs);
            const double a0 = 1.0 + K / Q + K * K;
            for (auto& h : rlb)
            {
                h.b0 = 1.0; h.b1 = -2.0; h.b2 = 1.0;
                h.a1 = 2.0 * (K * K - 1.0) / a0; h.a2 = (1.0 - K / Q + K * K) / a0;
            }
        }
        subLen = juce::jmax (1, (int) std::lround (fs * 0.1));

        // --- true-peak interpolator: windowed sinc (Kaiser, beta 8), each phase normalised to unity DC ---
        tpFactor = fs < 88000.0 ? 4 : (fs < 176000.0 ? 2 : 1);
        const int N = tpFactor * kTpTaps;
        const double centre = (double) (N - 1) * 0.5;
        auto bessel0 = [] (double x) { double s = 1.0, t = 1.0; for (int k = 1; k < 30; ++k) { t *= (x / (2.0 * k)) * (x / (2.0 * k)); s += t; } return s; };
        constexpr double beta = 8.0;
        for (int p = 0; p < tpFactor; ++p)
        {
            double sum = 0.0;
            for (int k = 0; k < kTpTaps; ++k)
            {
                const int n = p + k * tpFactor;
                const double x = ((double) n - centre) / (double) tpFactor;
                const double sinc = std::abs (x) < 1.0e-12 ? 1.0 : std::sin (juce::MathConstants<double>::pi * x) / (juce::MathConstants<double>::pi * x);
                const double r = ((double) n - centre) / centre;
                const double w = bessel0 (beta * std::sqrt (juce::jmax (0.0, 1.0 - r * r))) / bessel0 (beta);
                tpCoef[(size_t) p][(size_t) k] = sinc * w;
                sum += sinc * w;
            }
            for (int k = 0; k < kTpTaps; ++k) tpCoef[(size_t) p][(size_t) k] /= sum;
        }

        rmsCoeff = std::exp (-1.0 / (0.3 * fs));
        vuCoeff = std::exp (-1.0 / (0.045 * fs));
        holdSamples = (int) std::lround (1.5 * fs);
        holdFallPerSample = 20.0 / fs;   // dB per sample
    }

    void reset() noexcept override
    {
        for (auto& f : shelf) f.reset();
        for (auto& f : rlb) f.reset();
        clearMeasurement();
        for (auto& c : meterRms) c = 0.0;
        for (auto& c : vu) c = { 0.0, 0.0 };
        for (auto& h : hold) h = { 0.0f, 0 };
    }

    void process (float* L, float* R, int n) noexcept override
    {
        if (resetRequested.exchange (false))
        {
            clearMeasurement();
            for (auto& h : hold) h = { 0.0f, 0 };
            telemetry.state[15].store (telemetry.state[15].load() + 1.0f);
        }

        const bool paused = pPause->load() > 0.5f;
        const int view = juce::jlimit (0, 2, (int) std::lround (pView->load()));
        const bool holdForever = pHold->load() > 0.5f;
        telemetry.state[14].store (paused ? 1.0f : 0.0f);

        std::array<float, 2> level { 0.0f, 0.0f };
        for (int i = 0; i < n; ++i)
        {
            const double x[2] = { L[i], R[i] };
            for (int c = 0; c < 2; ++c)
            {
                const double a = std::abs (x[c]);
                // meter ballistics (always live)
                meterRms[(size_t) c] = rmsCoeff * meterRms[(size_t) c] + (1.0 - rmsCoeff) * x[c] * x[c];
                auto& v = vu[(size_t) c];
                v[0] = vuCoeff * v[0] + (1.0 - vuCoeff) * a;
                v[1] = vuCoeff * v[1] + (1.0 - vuCoeff) * v[0];
                const double lv = view == 0 ? a : (view == 1 ? std::sqrt (meterRms[(size_t) c]) : v[1] * kVuCal);
                level[(size_t) c] = juce::jmax (level[(size_t) c], (float) lv);
            }

            if (paused) continue;

            // K-weighted energy
            for (int c = 0; c < 2; ++c)
            {
                const double k = rlb[(size_t) c].process (shelf[(size_t) c].process (x[c]));
                subK += k * k;
                subSq += x[c] * x[c];
                subPeak = juce::jmax (subPeak, std::abs (x[c]));
            }
            truePeakSample (x);

            if (++subFill >= subLen)
                closeSubBlock();
        }

        // meters: in = out (pass-through)
        for (int c = 0; c < 2; ++c)
        {
            auto& h = hold[(size_t) c];
            if (level[(size_t) c] >= h.value) { h.value = level[(size_t) c]; h.age = 0; }
            else if (! holdForever)
            {
                h.age += n;
                if (h.age > holdSamples)
                    h.value = juce::jmax (level[(size_t) c], h.value * (float) std::pow (10.0, -holdFallPerSample * n / 20.0));
            }
            telemetry.state[(size_t) (6 + c)].store (level[(size_t) c]);
            telemetry.state[(size_t) (8 + c)].store (level[(size_t) c]);
            telemetry.state[(size_t) (10 + c)].store (h.value);
            telemetry.state[(size_t) (12 + c)].store (h.value);
        }
    }

private:
    static constexpr double kVuCal = 1.1107207345395915;   // pi / (2 sqrt 2): average of |sine| -> its RMS

    struct Hold { float value = 0.0f; int age = 0; };

    void truePeakSample (const double* x) noexcept
    {
        for (int c = 0; c < 2; ++c)
        {
            auto& h = tpHist[(size_t) c];
            tpPos[(size_t) c] = (tpPos[(size_t) c] + 1) % kTpTaps;
            h[(size_t) tpPos[(size_t) c]] = h[(size_t) (tpPos[(size_t) c] + kTpTaps)] = x[c];
            const double* recent = h.data() + tpPos[(size_t) c] + 1;   // oldest .. newest (kTpTaps values)
            for (int p = 0; p < tpFactor; ++p)
            {
                double y = 0.0;
                for (int k = 0; k < kTpTaps; ++k)
                    y += tpCoef[(size_t) p][(size_t) k] * recent[kTpTaps - 1 - k];
                tpMax = juce::jmax (tpMax, std::abs (y));
            }
        }
    }

    static double powerToLufs (double pw) noexcept { return pw > 0.0 ? -0.691 + 10.0 * std::log10 (pw) : -200.0; }

    void closeSubBlock() noexcept
    {
        subPower[(size_t) subWrite] = subK / (double) subLen;
        subRms[(size_t) subWrite] = subSq / (double) (2 * subLen);
        subPk[(size_t) subWrite] = subPeak;
        subWrite = (subWrite + 1) % kSubBlocks;
        subCount = juce::jmin (subCount + 1, 1 << 30);
        subK = subSq = subPeak = 0.0; subFill = 0;

        auto meanPower = [&] (int blocks)
        {
            double s = 0.0;
            for (int b = 1; b <= blocks; ++b) s += subPower[(size_t) ((subWrite - b + kSubBlocks) % kSubBlocks)];
            return s / (double) blocks;
        };

        if (subCount >= 4)
        {
            const double pw = meanPower (4);
            const double m = powerToLufs (pw);
            telemetry.state[0].store ((float) juce::jmax (-100.0, m));
            if (m >= -70.0)
            {
                gating.add (m, pw);
                juce::uint64 n = 0; double ungated = 0.0;
                if (gating.meanFrom (0, ungated, n))
                {
                    double gated = 0.0;
                    if (gating.meanFrom (LoudnessHistogram::binOf (ungated - 10.0), gated, n))
                        integrated = gated;
                }
            }
            telemetry.state[2].store ((float) integrated);
        }

        if (subCount >= kSubBlocks)
        {
            const double pw = meanPower (kSubBlocks);
            const double s = powerToLufs (pw);
            telemetry.state[1].store ((float) juce::jmax (-100.0, s));
            if (s >= -70.0)
            {
                shortTerm.add (s, pw);
                juce::uint64 n = 0; double ungated = 0.0;
                if (shortTerm.meanFrom (0, ungated, n))
                {
                    const int gateBin = LoudnessHistogram::binOf (ungated - 20.0);
                    double unused = 0.0;
                    if (shortTerm.meanFrom (gateBin, unused, n) && n >= 2)
                        lra = shortTerm.percentile (gateBin, n, 0.95) - shortTerm.percentile (gateBin, n, 0.10);
                }
            }
            telemetry.state[3].store ((float) lra);

            double pk = 0.0, sq = 0.0;
            for (int b = 0; b < kSubBlocks; ++b) { pk = juce::jmax (pk, subPk[(size_t) b]); sq += subRms[(size_t) b]; }
            const double rms = std::sqrt (sq / (double) kSubBlocks);
            telemetry.state[5].store (rms > 1.0e-7 ? (float) (20.0 * std::log10 (pk / rms)) : -1.0f);
        }
        telemetry.state[4].store (tpMax > 1.0e-9 ? (float) (20.0 * std::log10 (tpMax)) : -200.0f);
    }

    void clearMeasurement() noexcept
    {
        subK = subSq = subPeak = 0.0; subFill = 0; subWrite = 0; subCount = 0;
        subPower.fill (0.0); subRms.fill (0.0); subPk.fill (0.0);
        gating.clear(); shortTerm.clear();
        integrated = -100.0; lra = -1.0; tpMax = 0.0;
        for (auto& h : tpHist) h.fill (0.0);
        tpPos = { 0, 0 };
        telemetry.state[0].store (-100.0f); telemetry.state[1].store (-100.0f); telemetry.state[2].store (-100.0f);
        telemetry.state[3].store (-1.0f);   telemetry.state[4].store (-200.0f); telemetry.state[5].store (-1.0f);
    }

    std::atomic<float>* pView = nullptr; std::atomic<float>* pHold = nullptr; std::atomic<float>* pPause = nullptr;
    std::atomic<bool> resetRequested { false };

    std::array<Biquad, 2> shelf, rlb;
    int subLen = 4410, subFill = 0, subWrite = 0, subCount = 0;
    double subK = 0.0, subSq = 0.0, subPeak = 0.0;
    std::array<double, kSubBlocks> subPower {}, subRms {}, subPk {};
    LoudnessHistogram gating, shortTerm;
    double integrated = -100.0, lra = -1.0;

    int tpFactor = 4;
    std::array<std::array<double, kTpTaps>, 4> tpCoef {};
    std::array<std::array<double, 2 * kTpTaps>, 2> tpHist {};
    std::array<int, 2> tpPos {};
    double tpMax = 0.0;

    std::array<double, 2> meterRms {};
    std::array<std::array<double, 2>, 2> vu {};
    double rmsCoeff = 0.0, vuCoeff = 0.0, holdFallPerSample = 0.0;
    int holdSamples = 0;
    std::array<Hold, 2> hold {};
};
}

ModuleInfo makeLoudnessMeteringLab()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 29; m.key = "m29"; m.name = "Loudness / Metering Lab";
    m.plate = "29-Loudness-Metering-Lab-Original-Faceplate.png";
    m.params = {
        c ("meterView", "Meter View", { "Peak", "RMS", "VU" }, 0),
        b_ ("peakHold", "Peak Hold", false),
        b_ ("pause", "Pause", false),
        b_ ("bypass", "Bypass", false) };
    const auto amber = juce::Colour (0xffff8a1e);
    m.controls = {
        ctl::display (C::Display::loudnessGraph, { 384, 263, 277, 143 }, 2, 60.0f),    // LUFS-I
        ctl::display (C::Display::loudnessGraph, { 701, 263, 273, 143 }, 1, 30.0f),    // LUFS-S
        ctl::display (C::Display::loudnessGraph, { 1011, 263, 279, 143 }, 0, 10.0f),   // LUFS-M
        ctl::readout (2, "lufs", { 405, 419, 165, 50 }),
        ctl::readout (1, "lufs", { 723, 419, 164, 50 }),
        ctl::readout (0, "lufs", { 1041, 419, 164, 49 }),
        ctl::readout (3, "lu",   { 428, 543, 147, 44 }),
        ctl::readout (4, "dbtp", { 742, 543, 145, 44 }),
        ctl::readout (5, "db1",  { 1060, 543, 145, 44 }),
        ctl::display (C::Display::correlation, { 55, 665, 391, 60 }),
        ctl::readout (0, "corr", { 461, 677, 104, 43 }),
        ctl::display (C::Display::loudnessHistory, { 647, 658, 591, 132 }, 0, 120.0f),
        ctl::radio ("meterView", 0, { 1296, 667, 104, 53 }, amber),
        ctl::radio ("meterView", 1, { 1412, 667, 104, 53 }, amber),
        ctl::radio ("meterView", 2, { 1528, 667, 104, 53 }, amber),
        ctl::toggle ("peakHold", { 1297, 756, 115, 53 }, juce::Colour (0xfff5c44a)),
        ctl::toggle ("pause", { 1425, 756, 100, 53 }, juce::Colour (0xfff5c44a)),
        ctl::action (1, { 1537, 756, 96, 53 }, juce::Colour (0xffff3b3b)),
        ctl::meterState (6,  { 112, 239, 37, 312 }, 10),
        ctl::meterState (7,  { 242, 239, 37, 312 }, 11),
        ctl::meterState (8,  { 1394, 239, 37, 312 }, 12),
        ctl::meterState (9,  { 1522, 239, 37, 312 }, 13) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new LoudnessLab()); };
    return m;
}
} // namespace hem
