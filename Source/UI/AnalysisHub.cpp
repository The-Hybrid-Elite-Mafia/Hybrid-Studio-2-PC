#include "AnalysisHub.h"

namespace hem
{
struct AnalysisHub::FftJob final : public juce::ThreadPoolJob
{
    explicit FftJob (AnalysisHub& h) : juce::ThreadPoolJob ("HEM FFT"), hub (h)
    {
        window.resize ((size_t) kFftSize);
        juce::dsp::WindowingFunction<float>::fillWindowingTables (window.data(), (size_t) kFftSize,
                                                                  juce::dsp::WindowingFunction<float>::hann, false);
        input.resize ((size_t) kFftSize);
        work.resize ((size_t) kFftSize * 2);
    }

    JobStatus runJob() override
    {
        std::fill (work.begin(), work.end(), 0.0f);
        for (int i = 0; i < kFftSize; ++i)
            work[(size_t) i] = input[(size_t) i] * window[(size_t) i];

        fft.performFrequencyOnlyForwardTransform (work.data(), true);

        const float norm = 2.0f / ((float) kFftSize * 0.5f); // Hann coherent gain 0.5
        {
            std::lock_guard<std::mutex> lock (hub.spectrumLock);
            for (int b = 0; b < kNumBins; ++b)
                hub.spectrumOut[(size_t) b] = juce::Decibels::gainToDecibels (work[(size_t) b] * norm, -120.0f);
        }
        hub.spectrumReady.store (true);
        return jobHasFinished;
    }

    AnalysisHub& hub;
    juce::dsp::FFT fft { kFftOrder };
    std::vector<float> window, input, work;
};

AnalysisHub::AnalysisHub (HybridEngine& e) : engine (e)
{
    histL.assign ((size_t) kHistory, 0.0f);
    histR.assign ((size_t) kHistory, 0.0f);
    scratchL.assign ((size_t) kHistory, 0.0f);
    scratchR.assign ((size_t) kHistory, 0.0f);
    spectrumView.fill (-120.0f);
    spectrumOut.fill (-120.0f);
    job = std::make_unique<FftJob> (*this);
}

AnalysisHub::~AnalysisHub()
{
    pool.removeAllJobs (true, 2000);
}

void AnalysisHub::copyRecent (float* l, float* r, int n) const noexcept
{
    n = juce::jmin (n, kHistory);
    int start = histWrite - n;
    if (start < 0) start += kHistory;
    for (int i = 0; i < n; ++i)
    {
        const int idx = (start + i) % kHistory;
        l[i] = histL[(size_t) idx];
        r[i] = histR[(size_t) idx];
    }
}

bool AnalysisHub::update()
{
    const int got = engine.readScope (scratchL.data(), scratchR.data(), kHistory);

    for (int i = 0; i < got; ++i)
    {
        const float l = scratchL[(size_t) i], r = scratchR[(size_t) i];
        histL[(size_t) histWrite] = l;
        histR[(size_t) histWrite] = r;
        histWrite = (histWrite + 1) % kHistory;

        const float m = 0.5f * (l + r);
        columnMin = juce::jmin (columnMin, m);
        columnMax = juce::jmax (columnMax, m);
        if (++columnFill >= kSamplesPerColumn)
        {
            waveColumns[(size_t) waveWrite] = { columnMin, columnMax };
            waveWrite = (waveWrite + 1) % kWaveColumns;
            columnFill = 0;
            columnMin = columnMax = 0.0f;
        }

        // leaky correlation integrator (~150 ms at 48 kHz)
        constexpr double leak = 0.99986;
        accLR = accLR * leak + (double) l * r;
        accLL = accLL * leak + (double) l * l;
        accRR = accRR * leak + (double) r * r;
    }

    const double denom = std::sqrt (accLL * accRR);
    correlation = denom > 1.0e-12 ? (float) juce::jlimit (-1.0, 1.0, accLR / denom) : 0.0f;

    // hand a fresh window to the FFT worker if it is idle
    if (got > 0 && ! pool.contains (job.get()))
    {
        int start = histWrite - kFftSize;
        if (start < 0) start += kHistory;
        for (int i = 0; i < kFftSize; ++i)
        {
            const int idx = (start + i) % kHistory;
            job->input[(size_t) i] = 0.5f * (histL[(size_t) idx] + histR[(size_t) idx]);
        }
        pool.addJob (job.get(), false);
    }

    if (spectrumReady.exchange (false))
    {
        std::lock_guard<std::mutex> lock (spectrumLock);
        // light temporal smoothing: fast attack, slow decay
        for (int b = 0; b < kNumBins; ++b)
        {
            const float v = spectrumOut[(size_t) b];
            auto& s = spectrumView[(size_t) b];
            s = v > s ? v : s + (v - s) * 0.25f;
        }
        return true;
    }
    return false;
}
} // namespace hem
