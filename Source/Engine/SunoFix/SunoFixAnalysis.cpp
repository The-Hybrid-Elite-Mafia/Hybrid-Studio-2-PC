#include "SunoFixAnalysis.h"
#include <map>

namespace hem::sunofix
{
namespace
{
    int ramp (double x, double x0, double x1, double s0, double s1)
    {
        const double t = juce::jlimit (0.0, 1.0, (x - x0) / (x1 - x0));
        return (int) std::lround (s0 + t * (s1 - s0));
    }

    juce::String mmss (double seconds)
    {
        const int s = (int) std::lround (seconds);
        return juce::String (s / 60) + ":" + juce::String (s % 60).paddedLeft ('0', 2);
    }
}

juce::String LaneReport::summary() const
{
    if (! present)
        return {};
    juce::String s;
    s << name << "  (" << mmss (seconds) << ")   "
      << "clicks " << juce::String (clicksPerMin, 1) << "/min   clips " << juce::String (clipsPerMin, 1) << "/min   "
      << "shimmer " << juce::String (removedDb[shimmer], 1) << " dB   reverb " << juce::String (removedDb[reverb], 1) << " dB   "
      << "bleed " << juce::String (removedDb[bleed], 1) << " dB   fizz " << juce::String (removedDb[fizz], 1) << " dB   "
      << "mud " << (mudExcessDb >= 0.0f ? "+" : "") << juce::String (mudExcessDb, 1) << " dB";
    juce::StringArray picks;
    for (int st = 0; st < kNumStages; ++st)
        if (suggest[(size_t) st] > 0)
            picks.add (stageName (st) + " " + juce::String (suggest[(size_t) st]));
    s << "   ->  " << (picks.isEmpty() ? juce::String ("nothing to fix") : picks.joinIntoString ("  "));
    return s;
}

void Analyzer::suggest (LaneReport& r)
{
    r.suggest.fill (0);
    if (! r.present)
        return;
    if (r.clicksPerMin >= 0.5) r.suggest[clicks] = ramp (std::log2 (r.clicksPerMin), -1.0, 4.0, 25, 60);
    if (r.clipsPerMin >= 0.5)  r.suggest[clip]   = ramp (std::log2 (r.clipsPerMin), -1.0, 5.0, 30, 80);
    if (r.removedDb[shimmer] >= 0.2f) r.suggest[shimmer] = ramp (r.removedDb[shimmer], 0.2, 2.0, 25, 70);
    if (r.removedDb[reverb] >= 1.0f)  r.suggest[reverb]  = ramp (r.removedDb[reverb], 1.0, 4.0, 20, 60);
    if (r.removedDb[bleed] >= 0.15f)  r.suggest[bleed]   = ramp (r.removedDb[bleed], 0.15, 2.0, 25, 70);
    if (r.removedDb[fizz] >= 0.3f)    r.suggest[fizz]    = ramp (r.removedDb[fizz], 0.3, 3.0, 20, 60);
    if (r.mudExcessDb >= 1.0f && r.midShare >= 0.05f) r.suggest[mud] = ramp (r.mudExcessDb, 1.0, 6.0, 20, 70);   // not on bass / kick stems
}

Report Analyzer::analyse (const std::array<SampleData::Ptr, kLanes>& samples,
                          const std::array<juce::String, kLanes>& names,
                          std::atomic<float>* progress, const std::function<bool()>& shouldStop)
{
    Report report;
    std::array<int, kLanes> length {};
    double totalWork = 0.0, doneWork = 0.0;

    for (int i = 0; i < kLanes; ++i)
    {
        const auto& s = samples[(size_t) i];
        auto& r = report[(size_t) i];
        if (s == nullptr || s->isEmpty())
            continue;
        r.present = true;
        r.name = names[(size_t) i];
        length[(size_t) i] = (int) juce::jmin ((double) s->getNumFrames(), kMaxSeconds * s->getSourceRate());
        r.seconds = (double) length[(size_t) i] / s->getSourceRate();
        totalWork += 2.0 * length[(size_t) i];   // time-domain pass + spectral pass
    }
    auto tick = [&] (double work)
    {
        doneWork += work;
        if (progress != nullptr && totalWork > 0.0)
            progress->store ((float) juce::jlimit (0.0, 1.0, doneWork / totalWork));
    };
    auto stop = [&] { return shouldStop && shouldStop(); };

    // ---- CLICKS / CLIP: run the real detectors at 50 % and count repairs ----
    for (int i = 0; i < kLanes; ++i)
    {
        auto& r = report[(size_t) i];
        if (! r.present) continue;
        const auto& buf = samples[(size_t) i]->getBuffer();
        const float* l = buf.getReadPointer (0);
        const float* rr = buf.getReadPointer (buf.getNumChannels() > 1 ? 1 : 0);
        auto td = std::make_unique<TdRepair>();
        td->prepare (samples[(size_t) i]->getSourceRate());
        const int len = length[(size_t) i];
        long long clickCount = 0, clipCount = 0;
        for (int n = 0; n < len; ++n)
        {
            float a = l[n], b = rr[n];
            td->process (a, b, 0.5f, 0.5f);
            if ((n & 0xffff) == 0)
            {
                clickCount += td->clicksFixed; clipCount += td->clipsFixed;
                td->clicksFixed = td->clipsFixed = 0;
                if (stop()) return report;
            }
        }
        clickCount += td->clicksFixed; clipCount += td->clipsFixed;
        const double minutes = juce::jmax (1.0 / 60.0, r.seconds / 60.0);
        r.clicksPerMin = (double) clickCount / minutes;
        r.clipsPerMin = (double) clipCount / minutes;
        tick (len);
    }

    // ---- spectral stages: frame-synchronous across lanes with the same sample rate (BLEED compares them) ----
    std::map<double, std::vector<int>> groups;
    for (int i = 0; i < kLanes; ++i)
        if (report[(size_t) i].present)
            groups[samples[(size_t) i]->getSourceRate()].push_back (i);

    for (auto& [rate, members] : groups)
    {
        const int order = rate > 64000.0 ? 12 : 11, N = 1 << order, K = N / 2 + 1, hop = N;   // no overlap: a scan, not a render
        Fft fft;
        fft.prepare (order);
        std::vector<float> window ((size_t) N);
        for (int k = 0; k < N; ++k)
            window[(size_t) k] = (float) std::sqrt (0.5 - 0.5 * std::cos (2.0 * juce::MathConstants<double>::pi * k / N));

        const size_t M = members.size();
        std::vector<SpectralModel> models (M);
        std::vector<std::vector<float>> power (M, std::vector<float> ((size_t) K, 0.0f));
        std::vector<char> valid (M, 0);
        std::vector<std::array<double, kNumStages>> removedE (M);
        std::vector<double> totalE (M, 0.0), mudAcc (M, 0.0), mudW (M, 0.0), shareAcc (M, 0.0);
        std::vector<Fft::Cpx> z ((size_t) N);
        std::vector<float> gains ((size_t) K);
        std::vector<const float*> others (M);
        int frames = 0;
        for (size_t m = 0; m < M; ++m)
        {
            models[m].prepare (rate, N, hop);
            removedE[m].fill (0.0);
            frames = juce::jmax (frames, (length[(size_t) members[m]] + hop - 1) / hop);
        }

        for (int f = 0; f < frames; ++f)
        {
            if ((f & 63) == 0 && stop()) return report;
            for (size_t m = 0; m < M; ++m)
            {
                const int lane = members[m];
                const int start = f * hop;
                valid[m] = 0;
                if (start >= length[(size_t) lane]) continue;
                const auto& buf = samples[(size_t) lane]->getBuffer();
                const float* l = buf.getReadPointer (0);
                const float* r = buf.getReadPointer (buf.getNumChannels() > 1 ? 1 : 0);
                double e = 0.0;
                for (int k = 0; k < N; ++k)
                {
                    const int idx = start + k;
                    const float a = idx < length[(size_t) lane] ? l[idx] : 0.0f;
                    const float b = idx < length[(size_t) lane] ? r[idx] : 0.0f;
                    e += (double) a * a + (double) b * b;
                    z[(size_t) k] = Fft::Cpx (a * window[(size_t) k], b * window[(size_t) k]);
                }
                if (e < 1.0e-12)
                {
                    models[m].resetHistory();
                    continue;
                }
                fft.forward (z.data());
                for (int k = 0; k < K; ++k)
                {
                    const auto a = z[(size_t) k], b = z[(size_t) ((N - k) & (N - 1))];
                    power[m][(size_t) k] = 0.25f * (std::norm (a) + std::norm (b));
                }
                valid[m] = 1;
            }

            for (size_t m = 0; m < M; ++m)
            {
                if (! valid[m]) continue;
                int count = 0;
                for (size_t o = 0; o < M; ++o)
                    if (o != m && valid[o]) others[(size_t) count++] = power[o].data();
                std::array<float, kNumStages> frac {};
                models[m].computeGains (power[m].data(), {}, { others.data(), count }, false, gains.data(), &frac);
                double e = 0.0;
                for (int k = 0; k < K; ++k) e += power[m][(size_t) k];
                for (int s = shimmer; s <= mud; ++s) removedE[m][(size_t) s] += (double) frac[(size_t) s] * e;
                totalE[m] += e;
                mudAcc[m] += (double) models[m].getMudExcessDb() * e;
                shareAcc[m] += (double) models[m].getRefShare() * e;
                mudW[m] += e;
            }
            tick ((double) hop * (double) M);
        }

        for (size_t m = 0; m < M; ++m)
        {
            auto& r = report[(size_t) members[m]];
            for (int s = shimmer; s <= mud; ++s)
            {
                const double frac = totalE[m] > 0.0 ? juce::jlimit (0.0, 0.999, removedE[m][(size_t) s] / totalE[m]) : 0.0;
                r.removedDb[(size_t) s] = (float) (-10.0 * std::log10 (1.0 - frac));
            }
            r.mudExcessDb = mudW[m] > 0.0 ? (float) (mudAcc[m] / mudW[m]) : 0.0f;
            r.midShare = mudW[m] > 0.0 ? (float) (shareAcc[m] / mudW[m]) : 0.0f;
        }
    }

    for (auto& r : report)
        suggest (r);
    if (progress != nullptr) progress->store (1.0f);
    return report;
}
} // namespace hem::sunofix
