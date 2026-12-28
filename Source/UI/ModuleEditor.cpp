#include "ModuleEditor.h"
#include "PartsArt.h"
#include "Overlays.h"
#include "Engine/Modules/ModuleMakers.h"
#include "IO/PickedFile.h"
#include "UI/PlateImages.h"

namespace hem
{
namespace
{
    constexpr int kPlateW = 1672, kPlateH = 941;
    constexpr int kHistoryLen = 600;

    juce::Colour bandColour (int b)
    {
        static const juce::Colour c[] = { juce::Colour (0xff2ec8ff), juce::Colour (0xffff8a1e), juce::Colour (0xffbfe6ff), juce::Colour (0xfff5e14a) };
        return c[b & 3];
    }

    void glassBackground (juce::Graphics& g, juce::Rectangle<float> r)
    {
        juce::ColourGradient bg (juce::Colour (0xff070b10), r.getX(), r.getY(), juce::Colour (0xff020305), r.getX(), r.getBottom(), false);
        g.setGradientFill (bg);
        g.fillRect (r);
        g.setColour (colours::cyan.withAlpha (0.06f));
        for (int i = 1; i < 10; ++i)
            g.drawVerticalLine ((int) (r.getX() + r.getWidth() * (float) i / 10.0f), r.getY(), r.getBottom());
        for (int i = 1; i < 6; ++i)
            g.drawHorizontalLine ((int) (r.getY() + r.getHeight() * (float) i / 6.0f), r.getX(), r.getRight());
        g.setColour (colours::cyan.withAlpha (0.35f));
        g.drawRect (r, 1.0f);
    }

    float freqToX (double f, juce::Rectangle<float> r) { return r.getX() + r.getWidth() * (float) (std::log (f / 20.0) / std::log (1000.0)); }
}

//==============================================================================
// ModuleAnalysis
//==============================================================================
struct ModuleAnalysis::FftJob final : public juce::ThreadPoolJob
{
    explicit FftJob (ModuleAnalysis& a) : juce::ThreadPoolJob ("HEM Module FFT"), owner (a)
    {
        window.resize ((size_t) kFftSize);
        juce::dsp::WindowingFunction<float>::fillWindowingTables (window.data(), (size_t) kFftSize, juce::dsp::WindowingFunction<float>::hann, false);
        for (auto& in : input) in.resize ((size_t) kFftSize);
        work.resize ((size_t) kFftSize * 2);
    }

    JobStatus runJob() override
    {
        std::array<std::array<float, kBins>, numSpectra> out {};
        const float norm = 4.0f / (float) kFftSize;
        for (int s = 0; s < numSpectra; ++s)
        {
            std::fill (work.begin(), work.end(), 0.0f);
            for (int i = 0; i < kFftSize; ++i) work[(size_t) i] = input[(size_t) s][(size_t) i] * window[(size_t) i];
            fft.performFrequencyOnlyForwardTransform (work.data(), true);
            for (int b = 0; b < kBins; ++b)
                out[(size_t) s][(size_t) b] = juce::Decibels::gainToDecibels (work[(size_t) b] * norm, -120.0f);
        }
        {
            std::lock_guard<std::mutex> g (owner.lock);
            owner.fresh = out;
        }
        owner.ready.store (true);
        return jobHasFinished;
    }

    ModuleAnalysis& owner;
    juce::dsp::FFT fft { kFftOrder };
    std::vector<float> window, work;
    std::array<std::vector<float>, numSpectra> input;
};

ModuleAnalysis::ModuleAnalysis (ModuleBase& m) : module (m)
{
    for (auto& h : hist) h.assign ((size_t) kHistory, 0.0f);
    for (auto& s : scratch) s.assign ((size_t) kHistory, 0.0f);
    for (auto& v : view) v.fill (-120.0f);
    job = std::make_unique<FftJob> (*this);
    const int aux = module.getAuxChannels();
    auxHist.assign ((size_t) aux, std::vector<float> ((size_t) kAuxHistory, 0.0f));
    auxScratch.assign ((size_t) aux, std::vector<float> ((size_t) ModuleBase::kFifoSize, 0.0f));
    for (auto& v : auxScratch) auxPtrs.push_back (v.data());
    module.uiListening.store (true);
}

ModuleAnalysis::~ModuleAnalysis()
{
    module.uiListening.store (false);
    pool.removeAllJobs (true, 2000);
}

void ModuleAnalysis::recentOut (float* l, float* r, int n) const noexcept
{
    n = juce::jmin (n, kHistory);
    for (int i = 0; i < n; ++i)
    {
        const int idx = (write - n + i + kHistory) % kHistory;
        l[i] = hist[2][(size_t) idx];
        r[i] = hist[3][(size_t) idx];
    }
}

void ModuleAnalysis::recentIn (float* l, float* r, int n) const noexcept
{
    n = juce::jmin (n, kHistory);
    for (int i = 0; i < n; ++i)
    {
        const int idx = (write - n + i + kHistory) % kHistory;
        l[i] = hist[0][(size_t) idx];
        r[i] = hist[1][(size_t) idx];
    }
}

bool ModuleAnalysis::recentAux (int pair, float* l, float* r, int n) const noexcept
{
    if (2 * pair + 1 >= (int) auxHist.size()) return false;
    n = juce::jmin (n, kAuxHistory);
    for (int i = 0; i < n; ++i)
    {
        const int idx = (auxWrite - n + i + kAuxHistory) % kAuxHistory;
        l[i] = auxHist[(size_t) (2 * pair)][(size_t) idx];
        r[i] = auxHist[(size_t) (2 * pair + 1)][(size_t) idx];
    }
    return true;
}

bool ModuleAnalysis::update()
{
    if (! auxHist.empty())
    {
        const int gotAux = module.readAux (auxPtrs.data(), ModuleBase::kFifoSize);
        for (int i = 0; i < gotAux; ++i)
        {
            for (size_t c = 0; c < auxHist.size(); ++c) auxHist[c][(size_t) auxWrite] = auxScratch[c][(size_t) i];
            auxWrite = (auxWrite + 1) % kAuxHistory;
        }
    }

    const int got = module.readFifo (scratch[0].data(), scratch[1].data(), scratch[2].data(), scratch[3].data(), kHistory);
    for (int i = 0; i < got; ++i)
    {
        for (int c = 0; c < 4; ++c) hist[(size_t) c][(size_t) write] = scratch[(size_t) c][(size_t) i];
        write = (write + 1) % kHistory;

        const float mi = 0.5f * (scratch[0][(size_t) i] + scratch[1][(size_t) i]);
        const float mo = 0.5f * (scratch[2][(size_t) i] + scratch[3][(size_t) i]);
        accIn.min = juce::jmin (accIn.min, mi);   accIn.max = juce::jmax (accIn.max, mi);   accIn.mean += mi;
        accOut.min = juce::jmin (accOut.min, mo); accOut.max = juce::jmax (accOut.max, mo); accOut.mean += mo;
        if (++colFill >= kSamplesPerColumn)
        {
            accIn.mean /= (float) kSamplesPerColumn; accOut.mean /= (float) kSamplesPerColumn;
            inCols[(size_t) colWrite] = accIn; outCols[(size_t) colWrite] = accOut;
            colWrite = (colWrite + 1) % kColumns;
            accIn = {}; accOut = {}; colFill = 0;
        }

        const double l = scratch[2][(size_t) i], r = scratch[3][(size_t) i];
        constexpr double leak = 0.99986;
        sLR = sLR * leak + l * r; sLL = sLL * leak + l * l; sRR = sRR * leak + r * r;
    }
    const double den = std::sqrt (sLL * sRR);
    corr = den > 1.0e-12 ? (float) juce::jlimit (-1.0, 1.0, sLR / den) : 0.0f;

    if (got > 0 && ! pool.contains (job.get()))
    {
        for (int i = 0; i < kFftSize; ++i)
        {
            const int idx = (write - kFftSize + i + kHistory) % kHistory;
            const float il = hist[0][(size_t) idx], ir = hist[1][(size_t) idx];
            const float ol = hist[2][(size_t) idx], orr = hist[3][(size_t) idx];
            job->input[inMono][(size_t) i]  = 0.5f * (il + ir);
            job->input[outMono][(size_t) i] = 0.5f * (ol + orr);
            job->input[outMid][(size_t) i]  = 0.5f * (ol + orr);
            job->input[outSide][(size_t) i] = 0.5f * (ol - orr);
        }
        pool.addJob (job.get(), false);
    }

    if (ready.exchange (false))
    {
        std::lock_guard<std::mutex> g (lock);
        for (int s = 0; s < numSpectra; ++s)
            for (int b = 0; b < kBins; ++b)
            {
                const float v = fresh[(size_t) s][(size_t) b];
                auto& d = view[(size_t) s][(size_t) b];
                d = v > d ? v : d + (v - d) * 0.3f;
            }
        return true;
    }
    return false;
}

//==============================================================================
// SpectrumLab: the Spectrum / Spectrogram module's analyser (message thread only)
//==============================================================================
class ModuleEditor::SpectrumLab
{
public:
    static constexpr int kMaxOrder = 14, kMinOrder = 10, kMaxSize = 1 << kMaxOrder, kMaxBins = kMaxSize / 2 + 1;
    static constexpr int kGramW = 600, kGramH = 256, kWaterfall = 48, kWfPts = 256;

    explicit SpectrumLab (ModuleEditor& o) : owner (o)
    {
        for (int k = 0; k <= kMaxOrder - kMinOrder; ++k)
            ffts[(size_t) k] = std::make_unique<juce::dsp::FFT> (kMinOrder + k);
        work.assign ((size_t) kMaxSize * 2, 0.0f);
        winTable.assign ((size_t) kMaxSize, 0.0f);
        bufL.assign ((size_t) kMaxSize, 0.0f);
        bufR.assign ((size_t) kMaxSize, 0.0f);
        shown.assign ((size_t) kMaxBins, -200.0f);
        avgPow.assign ((size_t) kMaxBins, 0.0f);
        maxHold.assign ((size_t) kMaxBins, -200.0f);
        gram = juce::Image (juce::Image::RGB, kGramW, kGramH, true);
        waterfall.assign ((size_t) kWaterfall, std::array<float, kWfPts> {});
        clearAll();
    }

    /** Analyser setting; plates without that control (e.g. the suppressor's small spectrogram) get defaults. */
    float plain (const char* id) const
    {
        if (auto* p = owner.param (id)) return p->convertFrom0to1 (p->getValue());
        const juce::String k (id);
        if (k == "fftSize") return 2.0f;     // 4096
        if (k == "averaging") return 50.0f;
        if (k == "history") return 10.0f;
        if (k == "range") return 90.0f;
        return 0.0f;
    }

    /** Once per UI frame, after ModuleAnalysis::update(). */
    void update()
    {
        const int resets = owner.module.displayResetCount.load();
        if (resets != lastReset) { lastReset = resets; clearAll(); }

        const double now = juce::Time::getMillisecondCounterHiRes();
        const double elapsed = lastMs > 0.0 ? juce::jlimit (0.0, 1000.0, now - lastMs) : 0.0;
        lastMs = now;
        if (plain ("freeze") > 0.5f) return;

        const int order = kMinOrder + juce::jlimit (0, kMaxOrder - kMinOrder, (int) std::lround (plain ("fftSize")));
        const int win = juce::jlimit (0, 4, (int) std::lround (plain ("window")));
        const int mode = juce::jlimit (0, 1, (int) std::lround (plain ("specMode")));
        if (order != curOrder || win != curWindow)
        {
            curOrder = order; curWindow = win;
            buildWindow();
            clearSpectrum();
        }
        if (mode != curMode) { curMode = mode; clearSpectrum(); }

        const int N = 1 << curOrder, bins = N / 2 + 1;
        sampleRate = owner.analysis.sampleRate();
        owner.analysis.recentOut (bufL.data(), bufR.data(), N);
        const int ch = juce::jlimit (0, 3, (int) std::lround (plain ("channel")));
        std::fill (work.begin(), work.end(), 0.0f);
        for (int i = 0; i < N; ++i)
        {
            const float l = bufL[(size_t) i], r = bufR[(size_t) i];
            const float x = ch == 0 ? 0.5f * (l + r) : ch == 1 ? l : ch == 2 ? r : 0.5f * (l - r);
            work[(size_t) i] = x * winTable[(size_t) i];
        }
        ffts[(size_t) (curOrder - kMinOrder)]->performFrequencyOnlyForwardTransform (work.data(), true);

        const float a = 0.97f * juce::jlimit (0.0f, 1.0f, plain ("averaging") * 0.01f);
        const bool hold = plain ("maxHold") > 0.5f;
        if (! hold) holdValid = false;
        for (int b = 0; b < bins; ++b)
        {
            const float mag = work[(size_t) b] * ampNorm;
            const float pw = mag * mag;
            float& d = shown[(size_t) b];
            if (curMode == 0)   // peak: instant rise, release set by AVERAGING
            {
                const float db = juce::Decibels::gainToDecibels (mag, -200.0f);
                d = (db > d || d <= -199.0f) ? db : d + (db - d) * (1.0f - a);
            }
            else                // RMS: power average
            {
                avgPow[(size_t) b] = primed ? a * avgPow[(size_t) b] + (1.0f - a) * pw : pw;
                d = 10.0f * std::log10 (juce::jmax (1.0e-20f, avgPow[(size_t) b]));
            }
            if (hold) maxHold[(size_t) b] = holdValid ? juce::jmax (maxHold[(size_t) b], d) : d;
        }
        primed = true;
        if (hold) holdValid = true;

        findPeak (N, bins);
        advanceGram (elapsed);
    }

    // ---- results ----
    int size() const noexcept { return 1 << curOrder; }
    double rate() const noexcept { return sampleRate; }
    const std::vector<float>& spectrum() const noexcept { return shown; }
    const std::vector<float>* held() const noexcept { return holdValid ? &maxHold : nullptr; }
    float top() const noexcept { return 6.0f; }
    float bottom() const { return 6.0f - juce::jlimit (30.0f, 120.0f, plain ("range")); }
    const juce::Image& gramImage() const noexcept { return gram; }
    bool depthView() const { return plain ("specView") > 0.5f; }
    float historySeconds() const { return juce::jlimit (2.0f, 30.0f, plain ("history")); }
    /** Waterfall line j (0 = oldest), kWfPts log-spaced points 20 Hz..20 kHz in dB. */
    const std::array<float, kWfPts>& waterfallLine (int j) const noexcept { return waterfall[(size_t) ((wfWrite + j) % kWaterfall)]; }

    /** Level (dB) at frequency f: maximum over the bins one display pixel [f0, f1] spans. */
    float levelAt (const std::vector<float>& v, double f0, double f1) const noexcept
    {
        const double binHz = sampleRate / (double) size();
        const int b0 = juce::jlimit (1, size() / 2, (int) std::floor (f0 / binHz));
        const int b1 = juce::jlimit (1, size() / 2, (int) std::ceil (f1 / binHz));
        if (b1 - b0 <= 1)
        {
            const double pos = juce::jlimit (1.0, (double) size() / 2 - 1.0, 0.5 * (f0 + f1) / binHz);
            const int i = (int) pos; const float t = (float) (pos - i);
            return v[(size_t) i] + (v[(size_t) i + 1] - v[(size_t) i]) * t;
        }
        float m = -200.0f;
        for (int b = b0; b <= b1; ++b) m = juce::jmax (m, v[(size_t) b]);
        return m;
    }

    static double logFreq (double t) noexcept { return 20.0 * std::pow (1000.0, t); }   // t 0..1 -> 20 Hz..20 kHz

    /** Spectrogram colour: black -> deep blue -> cyan -> amber -> white. */
    static juce::Colour heat (float t) noexcept
    {
        t = juce::jlimit (0.0f, 1.0f, t);
        struct Stop { float p; juce::uint32 c; };
        static const Stop stops[] = { { 0.0f, 0xff020306 }, { 0.30f, 0xff06246a }, { 0.55f, 0xff1aa8ff },
                                      { 0.78f, 0xffff9a1e }, { 1.0f, 0xfffff4dc } };
        for (int i = 1; i < 5; ++i)
            if (t <= stops[i].p)
                return juce::Colour (stops[i - 1].c).interpolatedWith (juce::Colour (stops[i].c), (t - stops[i - 1].p) / (stops[i].p - stops[i - 1].p));
        return juce::Colour (stops[4].c);
    }

private:
    void buildWindow()
    {
        const int N = 1 << curOrder;
        using W = juce::dsp::WindowingFunction<float>;
        const W::WindowingMethod methods[] = { W::hann, W::hamming, W::blackmanHarris, W::flatTop, W::rectangular };
        juce::dsp::WindowingFunction<float>::fillWindowingTables (winTable.data(), (size_t) N, methods[curWindow], false);
        double sum = 0.0;
        for (int i = 0; i < N; ++i) sum += winTable[(size_t) i];
        ampNorm = sum > 0.0 ? (float) (2.0 / sum) : 0.0f;   // a full-scale sine reads 0 dBFS
    }

    void clearSpectrum()
    {
        std::fill (shown.begin(), shown.end(), -200.0f);
        std::fill (avgPow.begin(), avgPow.end(), 0.0f);
        std::fill (maxHold.begin(), maxHold.end(), -200.0f);
        holdValid = false; primed = false;
    }

    void clearAll()
    {
        clearSpectrum();
        gram.clear (gram.getBounds(), juce::Colour (0xff020306));
        for (auto& w : waterfall) w.fill (-200.0f);
        colAcc = wfAcc = 0.0;
        owner.displayText[0] = owner.displayText[1] = "---";
    }

    void findPeak (int N, int bins)
    {
        const double binHz = sampleRate / (double) N;
        const int lo = juce::jmax (1, (int) std::ceil (20.0 / binHz));
        const int hi = juce::jmin (bins - 2, (int) std::floor (20000.0 / binHz));
        int best = lo;
        for (int b = lo; b <= hi; ++b) if (shown[(size_t) b] > shown[(size_t) best]) best = b;
        const float L = shown[(size_t) best - 1], C = shown[(size_t) best], R = shown[(size_t) best + 1];
        const float den = L - 2.0f * C + R;
        const float p = std::abs (den) > 1.0e-6f ? juce::jlimit (-0.5f, 0.5f, 0.5f * (L - R) / den) : 0.0f;
        const double f = ((double) best + p) * binHz;
        const float lvl = C - 0.25f * (L - R) * p;
        if (lvl < -140.0f) { owner.displayText[0] = owner.displayText[1] = "---"; return; }
        owner.displayText[0] = f >= 1000.0 ? juce::String (f / 1000.0, 2) + " kHz" : juce::String (f, 1) + " Hz";
        owner.displayText[1] = juce::String (lvl, 1) + " dBFS";
    }

    void advanceGram (double elapsedMs)
    {
        const float lo = bottom(), hi = top();
        std::array<float, kWfPts> line {};
        for (int k = 0; k < kWfPts; ++k)
        {
            const double t0 = (double) k / (double) kWfPts, t1 = (double) (k + 1) / (double) kWfPts;
            line[(size_t) k] = levelAt (shown, logFreq (t0), logFreq (t1));
        }

        colAcc += elapsedMs * 0.001 * (double) kGramW / (double) historySeconds();
        const int cols = juce::jmin (kGramW, (int) colAcc);
        if (cols > 0)
        {
            colAcc -= cols;
            gram.moveImageSection (0, 0, cols, 0, kGramW - cols, kGramH);
            juce::Image::BitmapData bd (gram, kGramW - cols, 0, cols, kGramH, juce::Image::BitmapData::writeOnly);
            for (int y = 0; y < kGramH; ++y)
            {
                const int k = juce::jlimit (0, kWfPts - 1, (int) ((double) (kGramH - 1 - y) / (double) kGramH * kWfPts));
                const auto c = heat ((line[(size_t) k] - lo) / (hi - lo));
                for (int x = 0; x < cols; ++x) bd.setPixelColour (x, y, c);
            }
        }

        wfAcc += elapsedMs * 0.001 * (double) kWaterfall / (double) historySeconds();
        if (wfAcc >= 1.0)
        {
            wfAcc = std::fmod (wfAcc, 1.0);
            waterfall[(size_t) wfWrite] = line;
            wfWrite = (wfWrite + 1) % kWaterfall;
        }
    }

    ModuleEditor& owner;
    std::array<std::unique_ptr<juce::dsp::FFT>, kMaxOrder - kMinOrder + 1> ffts;
    std::vector<float> work, winTable, bufL, bufR, shown, avgPow, maxHold;
    int curOrder = 12, curWindow = -1, curMode = 0, lastReset = 0;
    float ampNorm = 0.0f;
    bool holdValid = false, primed = false;
    double sampleRate = 44100.0, lastMs = 0.0, colAcc = 0.0, wfAcc = 0.0;
    juce::Image gram;
    std::vector<std::array<float, kWfPts>> waterfall;
    int wfWrite = 0;
};

//==============================================================================
// Parts
//==============================================================================
class ModuleEditor::Canvas final : public juce::Component
{
public:
    explicit Canvas (juce::Image img) : plate (std::move (img)) { setOpaque (true); }
    const juce::Image& getImage() const noexcept { return plate; }
    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colours::black);
        if (plate.isValid())
            g.drawImage (plate, getLocalBounds().toFloat(), juce::RectanglePlacement::stretchToFit);
        else
        {
            g.setColour (colours::red);
            g.drawText ("Faceplate image not found (Assets/Faceplates)", getLocalBounds(), juce::Justification::centred);
        }
    }
    juce::Image plate;
};

class ModuleEditor::Display final : public juce::Component
{
public:
    Display (ModuleEditor& o, const ControlSpec& s) : owner (o), spec (s) { setInterceptsMouseClicks (false, false); setOpaque (true); }

    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat();
        glassBackground (g, r);
        r = r.reduced (4.0f);
        auto& a = owner.analysis;
        using D = ControlSpec::Display;
        switch (spec.display)
        {
            case D::waveCompare:   drawEnvelope (g, r, false, colours::amber.withAlpha (0.8f)); drawEnvelope (g, r, true, colours::cyan); break;
            case D::dcSignal:      drawMean (g, r, false, colours::amber); drawMean (g, r, true, colours::cyan); break;
            case D::gateActivity:  drawEnvelope (g, r, true, colours::cyan); drawGate (g, r); break;
            case D::grHistory:     drawGr (g, r, spec.option); break;
            case D::spectrum:      drawSpectrum (g, r, a.spectrum (ModuleAnalysis::inMono), colours::amber.withAlpha (0.55f), false);
                                   drawSpectrum (g, r, a.spectrum (ModuleAnalysis::outMono), colours::cyan, true); break;
            case D::spectrumHarmonics: drawSpectrum (g, r, a.spectrum (ModuleAnalysis::outMono), colours::cyan, true); drawHarmonics (g, r); break;
            case D::curveWithSpectrumMid:  drawSpectrum (g, r, a.spectrum (ModuleAnalysis::outMid), colours::cyan.withAlpha (0.5f), true);  drawCurve (g, r, 0, colours::cyan); break;
            case D::curveWithSpectrumSide: drawSpectrum (g, r, a.spectrum (ModuleAnalysis::outSide), colours::amber.withAlpha (0.5f), true); drawCurve (g, r, 1, colours::amber); break;
            case D::goniometer:    drawGonio (g, r); break;
            case D::correlation:   drawCorrelation (g, r); break;
            case D::bandGoniometer: drawBandGonio (g, r, spec.option); break;
            case D::referenceMatch: drawReferenceMatch (g, r); break;
            case D::tapTimeline:   drawTapTimeline (g, r); break;
            case D::lfoCurves:     drawLfoCurves (g, r); break;
            case D::decayCurve:    drawEnvelope (g, r, true, colours::cyan.withAlpha (0.55f)); drawDecay (g, r); break;
            case D::scopeCompare:  drawScope (g, r); break;
            case D::loudnessGraph:   drawLoudness (g, r, false); break;
            case D::loudnessHistory: drawLoudness (g, r, true); break;
            case D::fftSpectrum:     drawFft (g, r); break;
            case D::spectrogram:     drawGram (g, r); break;
            case D::deltaView:       drawDelta (g, r); break;
            case D::correlationCell: drawCorrCell (g, r); break;
            case D::detectHistory:   drawDetect (g, r); break;
            case D::riderTrace:      drawRider (g, r); break;
            case D::reductionCurve:  drawReduction (g, r); break;
            case D::impulseView:     drawImpulse (g, r); break;
            case D::responseCurves:  drawResponses (g, r); break;
            case D::pitchTrack:      drawPitch (g, r); break;
            case D::clipView:        drawClip (g, r); break;
        }
    }

    /** Once per UI frame: loudness displays sample their state cells at 10 Hz (wall clock). */
    void push (const ModuleFrame& f)
    {
        using D = ControlSpec::Display;
        if (spec.display != D::loudnessGraph && spec.display != D::loudnessHistory) return;
        const int len = juce::jmax (10, (int) std::lround (spec.scale * 10.0f));
        if ((int) histA.size() != len) { histA.assign ((size_t) len, -200.0f); histB.assign ((size_t) len, -200.0f); histWrite = 0; }
        if (f.state[15] != lastReset) { lastReset = f.state[15]; std::fill (histA.begin(), histA.end(), -200.0f); std::fill (histB.begin(), histB.end(), -200.0f); }
        const double now = juce::Time::getMillisecondCounterHiRes();
        if (lastPushMs <= 0.0 || now - lastPushMs > 2000.0) lastPushMs = now;
        while (now - lastPushMs >= 100.0)
        {
            lastPushMs += 100.0;
            if (f.state[14] > 0.5f) continue;   // paused: the graphs stop
            if (spec.display == D::loudnessGraph)
                histA[(size_t) histWrite] = f.state[(size_t) spec.option];
            else
            {
                histA[(size_t) histWrite] = f.state[0];   // momentary
                histB[(size_t) histWrite] = f.state[1];   // short-term
            }
            histWrite = (histWrite + 1) % len;
        }
    }

private:
    void drawEnvelope (juce::Graphics& g, juce::Rectangle<float> r, bool output, juce::Colour c)
    {
        const auto& cols = owner.analysis.columns (output);
        const int n = ModuleAnalysis::kColumns, start = owner.analysis.columnWrite();
        const float mid = r.getCentreY(), half = r.getHeight() * 0.45f;
        juce::Path p;
        for (int i = 0; i < n; ++i)
        {
            const auto& col = cols[(size_t) ((start + i) % n)];
            const float x = r.getX() + r.getWidth() * (float) i / (float) n;
            const float top = mid - juce::jlimit (0.0f, 1.0f, col.max) * half;
            const float bot = mid + juce::jlimit (0.0f, 1.0f, -col.min) * half;
            p.addRectangle (x, top, juce::jmax (1.0f, r.getWidth() / (float) n), juce::jmax (1.0f, bot - top));
        }
        g.setColour (c);
        g.fillPath (p);
    }

    void drawMean (juce::Graphics& g, juce::Rectangle<float> r, bool output, juce::Colour c)
    {
        const auto& cols = owner.analysis.columns (output);
        const int n = ModuleAnalysis::kColumns, start = owner.analysis.columnWrite();
        const float mid = r.getCentreY(), half = r.getHeight() * 0.45f;
        g.setColour (juce::Colours::white.withAlpha (0.15f));
        g.drawHorizontalLine ((int) mid, r.getX(), r.getRight());
        juce::Path p;
        for (int i = 0; i < n; ++i)
        {
            const auto& col = cols[(size_t) ((start + i) % n)];
            const float x = r.getX() + r.getWidth() * (float) i / (float) n;
            const float y = mid - juce::jlimit (-1.0f, 1.0f, col.mean) * half;
            if (i == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
        }
        g.setColour (c);
        g.strokePath (p, juce::PathStrokeType (1.6f));
    }

    void drawGate (juce::Graphics& g, juce::Rectangle<float> r)
    {
        const auto& h = owner.gateHistory;
        const float range = juce::jmin (-1.0f, owner.param ("range") != nullptr ? owner.param ("range")->convertFrom0to1 (owner.param ("range")->getValue()) : -60.0f);
        juce::Path p;
        for (int i = 0; i < kHistoryLen; ++i)
        {
            const float v = h[(size_t) ((owner.historyWrite + i) % kHistoryLen)];
            const float y = r.getY() + r.getHeight() * 0.08f + (r.getHeight() * 0.84f) * juce::jlimit (0.0f, 1.0f, v / range);
            const float x = r.getX() + r.getWidth() * (float) i / (float) kHistoryLen;
            if (i == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
        }
        g.setColour (colours::amber.withAlpha (0.35f));
        g.strokePath (p, juce::PathStrokeType (5.0f));
        g.setColour (colours::amber);
        g.strokePath (p, juce::PathStrokeType (1.8f));
    }

    void drawGr (juce::Graphics& g, juce::Rectangle<float> r, int bands)
    {
        for (int b = 0; b < juce::jmin (4, bands); ++b)
        {
            const auto& h = owner.grHistory[(size_t) b];
            const float lane = r.getHeight() / (float) bands;
            const float top = r.getY() + lane * (float) b + 3.0f;
            juce::Path p;
            for (int i = 0; i < kHistoryLen; ++i)
            {
                const float v = h[(size_t) ((owner.historyWrite + i) % kHistoryLen)];
                const float y = top + (lane - 6.0f) * juce::jlimit (0.0f, 1.0f, v / 18.0f);
                const float x = r.getX() + r.getWidth() * (float) i / (float) kHistoryLen;
                if (i == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
            }
            g.setColour (bandColour (b));
            g.strokePath (p, juce::PathStrokeType (1.6f));
        }
    }

    void drawSpectrum (juce::Graphics& g, juce::Rectangle<float> r, const std::array<float, ModuleAnalysis::kBins>& bins, juce::Colour c, bool fill)
    {
        const double fs = owner.analysis.sampleRate();
        auto dbToY = [&] (float db) { return juce::jmap (juce::jlimit (-96.0f, 6.0f, db), -96.0f, 6.0f, r.getBottom(), r.getY()); };
        juce::Path p;
        p.startNewSubPath (r.getX(), r.getBottom());
        const int cols = juce::jmax (2, (int) r.getWidth());
        for (int x = 0; x < cols; ++x)
        {
            const double f = 20.0 * std::pow (1000.0, (double) x / (double) (cols - 1));
            const int b = juce::jlimit (1, ModuleAnalysis::kBins - 1, (int) (f / fs * ModuleAnalysis::kFftSize));
            p.lineTo (r.getX() + (float) x, dbToY (bins[(size_t) b] + 4.5f * (float) std::log2 (f / 1000.0)));
        }
        p.lineTo (r.getRight(), r.getBottom());
        if (fill)
        {
            g.setGradientFill (juce::ColourGradient (c.withAlpha (0.45f), r.getX(), r.getY(), c.withAlpha (0.05f), r.getX(), r.getBottom(), false));
            g.fillPath (p);
        }
        g.setColour (c);
        g.strokePath (p, juce::PathStrokeType (1.2f));
    }

    void drawHarmonics (juce::Graphics& g, juce::Rectangle<float> r)
    {
        auto* base = owner.param ("baseFreq");
        auto* fine = owner.param ("fineTune");
        auto* harm = owner.param ("harmonics");
        if (base == nullptr || fine == nullptr || harm == nullptr) return;
        const float f0 = ((int) std::lround (base->convertFrom0to1 (base->getValue())) == 1 ? 60.0f : 50.0f) + fine->convertFrom0to1 (fine->getValue());
        const int n = (int) std::lround (harm->convertFrom0to1 (harm->getValue()));
        const float conf = owner.last.state[0];
        for (int k = 1; k <= n; ++k)
        {
            const float x = freqToX (f0 * k, r);
            g.setColour (colours::amber.withAlpha (0.25f + 0.6f * conf));
            g.fillRect (x - 1.0f, r.getY(), 2.0f, r.getHeight());
        }
    }

    void drawCurve (juce::Graphics& g, juce::Rectangle<float> r, int which, juce::Colour c)
    {
        juce::Path p;
        const int cols = juce::jmax (2, (int) r.getWidth());
        for (int x = 0; x < cols; ++x)
        {
            const double f = 20.0 * std::pow (1000.0, (double) x / (double) (cols - 1));
            const float db = (float) owner.module.curveDb (which, f);
            const float y = juce::jmap (juce::jlimit (-18.0f, 18.0f, db), -18.0f, 18.0f, r.getBottom(), r.getY());
            if (x == 0) p.startNewSubPath (r.getX(), y); else p.lineTo (r.getX() + (float) x, y);
        }
        g.setColour (c.withAlpha (0.35f));
        g.strokePath (p, juce::PathStrokeType (5.0f));
        g.setColour (c);
        g.strokePath (p, juce::PathStrokeType (2.0f));
    }

    void drawGonio (juce::Graphics& g, juce::Rectangle<float> r)
    {
        constexpr int n = 1024;
        float l[n], rr[n];
        owner.analysis.recentOut (l, rr, n);
        const auto c = r.getCentre();
        const float rad = juce::jmin (r.getWidth(), r.getHeight()) * 0.48f;
        g.setColour (juce::Colours::white.withAlpha (0.12f));
        g.drawLine (r.getX(), c.y, r.getRight(), c.y);
        g.drawLine (c.x, r.getY(), c.x, r.getBottom());
        g.setColour (colours::cyan.withAlpha (0.6f));
        for (int i = 0; i < n; ++i)
        {
            const float x = c.x + std::tanh ((l[i] - rr[i]) * 0.7071f) * rad;
            const float y = c.y - std::tanh ((l[i] + rr[i]) * 0.7071f) * rad;
            g.fillRect (x, y, 1.6f, 1.6f);
        }
    }

    /** Per-band vectorscope (aux pair) + that band's correlation bar along the bottom. */
    void drawBandGonio (juce::Graphics& g, juce::Rectangle<float> r, int band)
    {
        constexpr int n = 1024;
        float l[n], rr[n];
        if (! owner.analysis.recentAux (band, l, rr, n)) return;
        auto bar = r.removeFromBottom (12.0f);
        const auto c = r.getCentre();
        const float rad = juce::jmin (r.getWidth(), r.getHeight()) * 0.47f;
        g.setColour (juce::Colours::white.withAlpha (0.12f));
        g.drawLine (c.x - rad, c.y, c.x + rad, c.y);
        g.drawLine (c.x, c.y - rad, c.x, c.y + rad);
        g.drawLine (c.x - rad * 0.7071f, c.y - rad * 0.7071f, c.x + rad * 0.7071f, c.y + rad * 0.7071f);
        g.drawLine (c.x + rad * 0.7071f, c.y - rad * 0.7071f, c.x - rad * 0.7071f, c.y + rad * 0.7071f);
        const auto col = bandColour (band);
        g.setColour (col.withAlpha (0.65f));
        double sLR = 0, sLL = 0, sRR = 0;
        for (int i = 0; i < n; ++i)
        {
            const float x = c.x + std::tanh ((l[i] - rr[i]) * 1.4142f) * rad;
            const float y = c.y - std::tanh ((l[i] + rr[i]) * 1.4142f) * rad;
            g.fillRect (x, y, 1.5f, 1.5f);
            sLR += (double) l[i] * rr[i]; sLL += (double) l[i] * l[i]; sRR += (double) rr[i] * rr[i];
        }
        const double den = std::sqrt (sLL * sRR);
        const float corr = den > 1.0e-12 ? (float) juce::jlimit (-1.0, 1.0, sLR / den) : 0.0f;
        bar = bar.reduced (6.0f, 3.0f);
        g.setColour (juce::Colours::white.withAlpha (0.2f));
        g.drawLine (bar.getCentreX(), bar.getY(), bar.getCentreX(), bar.getBottom());
        const float x = bar.getCentreX() + corr * bar.getWidth() * 0.5f;
        g.setColour (corr < 0.0f ? colours::red : col);
        g.fillRect (juce::Rectangle<float>::leftTopRightBottom (juce::jmin (bar.getCentreX(), x), bar.getY() + 1.0f,
                                                                juce::jmax (bar.getCentreX(), x), bar.getBottom() - 1.0f));
    }

    /** Reference Match: reference (amber) vs captured source (cyan) tonal balance, the applied
        match curve (green, own +/-18 dB scale) and the live output spectrum underneath. */
    void drawReferenceMatch (juce::Graphics& g, juce::Rectangle<float> r)
    {
        auto legend = r.removeFromTop (16.0f);
        drawSpectrum (g, r, owner.analysis.spectrum (ModuleAnalysis::outMono), colours::cyan.withAlpha (0.18f), true);

        // grid: 0 dB line + octave marks
        g.setColour (juce::Colours::white.withAlpha (0.10f));
        for (double f : { 31.5, 63.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0 })
            g.drawVerticalLine ((int) freqToX (f, r), r.getY(), r.getBottom());
        g.setColour (juce::Colours::white.withAlpha (0.22f));
        g.drawHorizontalLine ((int) r.getCentreY(), r.getX(), r.getRight());

        std::array<float, 31> src {}, ref {};
        bool hasSrc = false, hasRef = false;
        referenceMatchSpectra (owner.module, src, ref, hasSrc, hasRef);
        auto band = [&] (const std::array<float, 31>& v, juce::Colour c, float range)
        {
            juce::Path p;
            for (int i = 0; i < 31; ++i)
            {
                const double f = 20.0 * std::pow (2.0, i / 3.0);
                const float x = freqToX (juce::jmin (f, 20000.0), r);
                const float y = juce::jmap (juce::jlimit (-range, range, v[(size_t) i]), -range, range, r.getBottom(), r.getY());
                if (i == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
            }
            g.setColour (c.withAlpha (0.3f));
            g.strokePath (p, juce::PathStrokeType (4.0f, juce::PathStrokeType::curved));
            g.setColour (c);
            g.strokePath (p, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved));
        };
        if (hasSrc) band (src, colours::cyan, 30.0f);
        if (hasRef) band (ref, colours::amber, 30.0f);
        drawCurve (g, r, 0, colours::green);

        g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        auto item = [&] (const juce::String& t, juce::Colour c, bool active)
        {
            auto cell = legend.removeFromLeft (150.0f);
            g.setColour (active ? c : c.withAlpha (0.3f));
            g.fillRect (cell.removeFromLeft (14.0f).withSizeKeepingCentre (14.0f, 3.0f));
            g.drawText (t, cell.withTrimmedLeft (6.0f), juce::Justification::centredLeft);
        };
        item ("REFERENCE", colours::amber, hasRef);
        item ("SOURCE", colours::cyan, hasSrc);
        item ("MATCH EQ  (+/-18 dB)", colours::green, true);
    }

    /** Multitap: a stem per tap at its delay time, height = level; silent taps dimmed. */
    void drawTapTimeline (juce::Graphics& g, juce::Rectangle<float> r)
    {
        std::array<float, 8> ms {}, lvl {};
        float maxMs = 250.0f;
        for (int k = 0; k < 8; ++k)
        {
            multitapInfo (owner.module, k, ms[(size_t) k], lvl[(size_t) k]);
            maxMs = juce::jmax (maxMs, ms[(size_t) k]);
        }
        maxMs *= 1.08f;
        g.setColour (juce::Colours::white.withAlpha (0.10f));
        const float stepMs = maxMs > 2000.0f ? 500.0f : maxMs > 800.0f ? 250.0f : 100.0f;
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        for (float t = stepMs; t < maxMs; t += stepMs)
        {
            const float x = r.getX() + r.getWidth() * t / maxMs;
            g.setColour (juce::Colours::white.withAlpha (0.10f));
            g.drawVerticalLine ((int) x, r.getY(), r.getBottom());
            g.setColour (juce::Colours::white.withAlpha (0.35f));
            g.drawText (juce::String ((int) t), juce::Rectangle<float> (x - 20.0f, r.getBottom() - 12.0f, 40.0f, 12.0f), juce::Justification::centred);
        }
        const float peak = juce::jmax (owner.last.outL, owner.last.outR);
        for (int k = 0; k < 8; ++k)
        {
            const float x = r.getX() + r.getWidth() * ms[(size_t) k] / maxMs;
            const float h = (r.getHeight() - 18.0f) * lvl[(size_t) k];
            const float y = r.getBottom() - 14.0f - h;
            const bool on = lvl[(size_t) k] > 0.0f;
            const auto c = on ? colours::cyan : colours::dimText.withAlpha (0.4f);
            g.setColour (c.withAlpha (0.35f));
            g.fillRect (x - 3.0f, y, 6.0f, h + 1.0f);
            g.setColour (c);
            g.fillRect (x - 1.0f, y, 2.0f, h + 1.0f);
            const float glow = on ? 5.0f + 6.0f * juce::jlimit (0.0f, 1.0f, peak) : 4.0f;
            g.setColour (colours::amber.withAlpha (on ? 0.5f : 0.15f));
            g.fillEllipse (x - glow, y - glow, glow * 2.0f, glow * 2.0f);
            g.setColour (on ? colours::cyan : colours::dimText);
            g.fillEllipse (x - 3.5f, y - 3.5f, 7.0f, 7.0f);
            g.setColour (juce::Colours::white.withAlpha (on ? 0.8f : 0.3f));
            g.drawText (juce::String (k + 1), juce::Rectangle<float> (x - 10.0f, y - 22.0f, 20.0f, 12.0f), juce::Justification::centred);
        }
    }

    /** Reverb: theoretical decay (amber, dB scale -60..0) over the live output envelope. */
    void drawDecay (juce::Graphics& g, juce::Rectangle<float> r)
    {
        const double window = owner.module.curveDb (1, 0.0);
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        const double step = window > 8.0 ? 2.0 : window > 3.0 ? 1.0 : 0.5;
        for (double t = step; t < window; t += step)
        {
            const float x = r.getX() + r.getWidth() * (float) (t / window);
            g.setColour (juce::Colours::white.withAlpha (0.10f));
            g.drawVerticalLine ((int) x, r.getY(), r.getBottom());
            g.setColour (juce::Colours::white.withAlpha (0.35f));
            g.drawText (juce::String (t, step < 1.0 ? 1 : 0) + " s", juce::Rectangle<float> (x - 22.0f, r.getBottom() - 12.0f, 44.0f, 12.0f), juce::Justification::centred);
        }
        juce::Path p;
        const int cols = juce::jmax (2, (int) r.getWidth() / 2);
        for (int i = 0; i < cols; ++i)
        {
            const double t = (double) i / (double) (cols - 1);
            const float dbv = (float) juce::jlimit (-60.0, 0.0, owner.module.curveDb (0, t));
            const float x = r.getX() + r.getWidth() * (float) t;
            const float y = juce::jmap (dbv, -60.0f, 0.0f, r.getBottom() - 4.0f, r.getY() + 6.0f);
            if (i == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
        }
        g.setColour (colours::amber.withAlpha (0.35f));
        g.strokePath (p, juce::PathStrokeType (5.0f, juce::PathStrokeType::curved));
        g.setColour (colours::amber);
        g.strokePath (p, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved));
        g.setColour (juce::Colours::white.withAlpha (0.45f));
        g.drawText ("-60 dB", r.withTrimmedLeft (4.0f).removeFromBottom (26.0f), juce::Justification::topLeft);
    }

    /** Input (cyan) and output (amber) waveforms, ~20 ms, triggered on a rising zero crossing. */
    void drawScope (juce::Graphics& g, juce::Rectangle<float> r)
    {
        constexpr int n = 4096;
        float il[n], ir[n], ol[n], orr[n];
        owner.analysis.recentIn (il, ir, n);
        owner.analysis.recentOut (ol, orr, n);
        const int span = juce::jlimit (64, n / 2, (int) (owner.analysis.sampleRate() * 0.02));
        int start = n - span - 1;
        for (int i = n - span - 2; i > n / 4; --i)
            if (il[i] <= 0.0f && il[i + 1] > 0.0f) { start = i; break; }
        float peak = 1.0e-4f;
        for (int i = start; i < start + span; ++i) peak = juce::jmax (peak, std::abs (il[i]), std::abs (ol[i]));
        const float scale = 0.45f / peak;
        g.setColour (juce::Colours::white.withAlpha (0.18f));
        g.drawHorizontalLine ((int) r.getCentreY(), r.getX(), r.getRight());
        auto trace = [&] (const float* x, juce::Colour c)
        {
            juce::Path p;
            for (int i = 0; i < span; ++i)
            {
                const float px = r.getX() + r.getWidth() * (float) i / (float) (span - 1);
                const float py = r.getCentreY() - juce::jlimit (-0.5f, 0.5f, x[start + i] * scale) * r.getHeight();
                if (i == 0) p.startNewSubPath (px, py); else p.lineTo (px, py);
            }
            g.setColour (c.withAlpha (0.3f));
            g.strokePath (p, juce::PathStrokeType (5.0f, juce::PathStrokeType::curved));
            g.setColour (c);
            g.strokePath (p, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved));
        };
        trace (il, colours::cyan);
        trace (ol, colours::amber);
        g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        g.setColour (colours::cyan);  g.drawText ("IN", r.removeFromTop (14.0f).removeFromLeft (24.0f), juce::Justification::centred);
        g.setColour (colours::amber); g.drawText ("OUT", r.removeFromTop (14.0f).removeFromLeft (30.0f), juce::Justification::centred);
    }

    /** Left (cyan) and right (amber) modulation from the module, scrolling with its LFO. */
    void drawLfoCurves (juce::Graphics& g, juce::Rectangle<float> r)
    {
        g.setColour (juce::Colours::white.withAlpha (0.18f));
        g.drawHorizontalLine ((int) r.getCentreY(), r.getX(), r.getRight());
        for (int ch = 1; ch >= 0; --ch)
        {
            juce::Path p;
            const int cols = juce::jmax (2, (int) r.getWidth() / 2);
            for (int i = 0; i < cols; ++i)
            {
                const double t = (double) i / (double) (cols - 1);
                const float v = (float) juce::jlimit (-1.0, 1.0, owner.module.curveDb (ch, t));
                const float x = r.getX() + r.getWidth() * (float) t;
                const float y = r.getCentreY() - v * r.getHeight() * 0.42f;
                if (i == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
            }
            const auto c = ch == 0 ? colours::cyan : colours::amber;
            g.setColour (c.withAlpha (0.3f));
            g.strokePath (p, juce::PathStrokeType (5.0f, juce::PathStrokeType::curved));
            g.setColour (c);
            g.strokePath (p, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved));
        }
        g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        g.setColour (colours::cyan);  g.drawText ("L", r.removeFromTop (14.0f).removeFromLeft (14.0f), juce::Justification::centred);
        g.setColour (colours::amber); g.drawText ("R", r.removeFromTop (14.0f).removeFromLeft (14.0f), juce::Justification::centred);
    }

    /** Loudness trace(s) on a -60..0 LUFS scale; values below -60 sit on the floor, "no value" leaves a gap. */
    void drawLoudness (juce::Graphics& g, juce::Rectangle<float> r, bool history)
    {
        const int len = (int) histA.size();
        if (len < 2) return;
        auto yOf = [&] (float v) { return juce::jmap (juce::jlimit (-60.0f, 0.0f, v), -60.0f, 0.0f, r.getBottom(), r.getY() + 2.0f); };
        g.setFont (juce::Font (juce::FontOptions (history ? 11.0f : 9.5f)));
        for (int db = -6; db > -60; db -= (history ? 6 : 12))
        {
            const float y = yOf ((float) db);
            g.setColour (juce::Colours::white.withAlpha (db % 12 == 0 ? 0.12f : 0.06f));
            g.drawHorizontalLine ((int) y, r.getX(), r.getRight());
            if (db % 12 == 0)
            {
                g.setColour (juce::Colours::white.withAlpha (0.4f));
                g.drawText (juce::String (db), juce::Rectangle<float> (r.getX() + 2.0f, y - 12.0f, 30.0f, 11.0f), juce::Justification::left);
            }
        }
        if (history)
            for (int s = 20; s < (int) spec.scale; s += 20)
            {
                const float x = r.getRight() - r.getWidth() * (float) s / spec.scale;
                g.setColour (juce::Colours::white.withAlpha (0.08f));
                g.drawVerticalLine ((int) x, r.getY(), r.getBottom());
                g.setColour (juce::Colours::white.withAlpha (0.4f));
                g.drawText ("-" + juce::String (s) + " s", juce::Rectangle<float> (x - 22.0f, r.getBottom() - 12.0f, 44.0f, 11.0f), juce::Justification::centred);
            }
        else
        {
            g.setColour (juce::Colours::white.withAlpha (0.4f));
            g.drawText (juce::String ((int) spec.scale) + " s", r.reduced (3.0f), juce::Justification::bottomRight);
        }

        auto trace = [&] (const std::vector<float>& h, juce::Colour c, bool fill)
        {
            juce::Path line, area;
            bool open = false;
            float firstX = 0.0f, lastX = 0.0f;
            auto closeArea = [&]
            {
                if (! open) return;
                area.lineTo (lastX, r.getBottom()); area.lineTo (firstX, r.getBottom()); area.closeSubPath();
                open = false;
            };
            for (int i = 0; i < len; ++i)
            {
                const float v = h[(size_t) ((histWrite + i) % len)];
                const float x = r.getX() + r.getWidth() * (float) i / (float) (len - 1);
                if (v <= -99.0f) { closeArea(); continue; }
                const float y = yOf (v);
                if (! open) { line.startNewSubPath (x, y); area.startNewSubPath (x, r.getBottom()); area.lineTo (x, y); firstX = x; open = true; }
                else        { line.lineTo (x, y); area.lineTo (x, y); }
                lastX = x;
            }
            closeArea();
            if (fill)
            {
                g.setGradientFill (juce::ColourGradient (c.withAlpha (0.55f), r.getX(), r.getY(), c.withAlpha (0.06f), r.getX(), r.getBottom(), false));
                g.fillPath (area);
            }
            g.setColour (c.withAlpha (0.3f));
            g.strokePath (line, juce::PathStrokeType (4.0f, juce::PathStrokeType::curved));
            g.setColour (c);
            g.strokePath (line, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved));
        };
        if (history)
        {
            trace (histA, colours::cyan, true);     // momentary
            trace (histB, colours::amber, false);   // short-term
            g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
            auto lg = r.reduced (6.0f).removeFromTop (14.0f);
            g.setColour (colours::cyan);  g.drawText ("MOMENTARY", lg.removeFromRight (78.0f), juce::Justification::right);
            g.setColour (colours::amber); g.drawText ("SHORT-TERM", lg.removeFromRight (86.0f), juce::Justification::right);
        }
        else
            trace (histA, spec.option == 2 ? colours::amber : colours::cyan, true);
        if (owner.last.state[14] > 0.5f)
        {
            g.setColour (colours::amber);
            g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
            g.drawText ("PAUSED", r.reduced (6.0f), juce::Justification::topLeft);
        }
    }

    void drawFftGrid (juce::Graphics& g, juce::Rectangle<float> r, float lo, float hi, bool labels)
    {
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        const double freqs[] = { 50, 100, 200, 500, 1000, 2000, 5000, 10000 };
        const char* names[] = { "50", "100", "200", "500", "1k", "2k", "5k", "10k" };
        for (int i = 0; i < 8; ++i)
        {
            const float x = freqToX (freqs[i], r);
            g.setColour (juce::Colours::white.withAlpha (0.10f));
            g.drawVerticalLine ((int) x, r.getY(), r.getBottom());
            if (labels)
            {
                g.setColour (juce::Colours::white.withAlpha (0.45f));
                g.drawText (names[i], juce::Rectangle<float> (x - 18.0f, r.getBottom() - 12.0f, 36.0f, 11.0f), juce::Justification::centred);
            }
        }
        for (float db = std::ceil (hi / 12.0f) * 12.0f; db > lo; db -= 12.0f)
        {
            const float y = juce::jmap (db, lo, hi, r.getBottom(), r.getY());
            if (y < r.getY() + 2.0f) continue;
            g.setColour (juce::Colours::white.withAlpha (0.10f));
            g.drawHorizontalLine ((int) y, r.getX(), r.getRight());
            if (labels)
            {
                g.setColour (juce::Colours::white.withAlpha (0.45f));
                g.drawText (juce::String ((int) db), juce::Rectangle<float> (r.getX() + 2.0f, y - 11.0f, 34.0f, 10.0f), juce::Justification::left);
            }
        }
    }

    void drawFft (juce::Graphics& g, juce::Rectangle<float> r)
    {
        auto* lab = owner.spectrumLab.get();
        if (lab == nullptr) return;
        const float lo = lab->bottom(), hi = lab->top();
        drawFftGrid (g, r, lo, hi, true);
        auto yOf = [&] (float db) { return juce::jmap (juce::jlimit (lo, hi, db), lo, hi, r.getBottom(), r.getY()); };
        const int cols = juce::jmax (2, (int) r.getWidth());
        auto build = [&] (const std::vector<float>& v, bool closed)
        {
            juce::Path p;
            if (closed) p.startNewSubPath (r.getX(), r.getBottom());
            for (int x = 0; x < cols; ++x)
            {
                const double f0 = ModuleEditor::SpectrumLab::logFreq ((double) x / cols), f1 = ModuleEditor::SpectrumLab::logFreq ((double) (x + 1) / cols);
                const float y = yOf (lab->levelAt (v, f0, f1));
                if (x == 0 && ! closed) p.startNewSubPath (r.getX(), y); else p.lineTo (r.getX() + (float) x, y);
            }
            if (closed) { p.lineTo (r.getRight(), r.getBottom()); p.closeSubPath(); }
            return p;
        };
        const auto area = build (lab->spectrum(), true);
        g.setGradientFill (juce::ColourGradient (colours::cyan.withAlpha (0.55f), r.getX(), r.getY(), colours::cyan.withAlpha (0.04f), r.getX(), r.getBottom(), false));
        g.fillPath (area);
        const auto line = build (lab->spectrum(), false);
        g.setColour (colours::cyan);
        g.strokePath (line, juce::PathStrokeType (1.3f));
        if (auto* held = lab->held())
        {
            const auto hl = build (*held, false);
            g.setColour (colours::amber.withAlpha (0.35f));
            g.strokePath (hl, juce::PathStrokeType (4.0f));
            g.setColour (colours::amber);
            g.strokePath (hl, juce::PathStrokeType (1.5f));
        }
        g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        g.setColour (colours::cyan.withAlpha (0.8f));
        juce::String info = juce::String (lab->size()) + " pt  |  "
                          + juce::String (lab->rate() / lab->size(), 1) + " Hz/bin";
        if (owner.spectrumLab->plain ("freeze") > 0.5f) info = "FROZEN  |  " + info;
        g.drawText (info, r.reduced (6.0f, 4.0f), juce::Justification::topRight);
    }

    void drawGram (juce::Graphics& g, juce::Rectangle<float> r)
    {
        auto* lab = owner.spectrumLab.get();
        if (lab == nullptr) return;
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        if (! lab->depthView())
        {
            g.drawImage (lab->gramImage(), r, juce::RectanglePlacement::stretchToFit);
            const double freqs[] = { 100, 1000, 10000 };
            const char* names[] = { "100", "1k", "10k" };
            for (int i = 0; i < 3; ++i)
            {
                const float y = r.getBottom() - r.getHeight() * (float) (std::log (freqs[i] / 20.0) / std::log (1000.0));
                g.setColour (juce::Colours::white.withAlpha (0.25f));
                g.drawHorizontalLine ((int) y, r.getX(), r.getX() + 8.0f);
                g.setColour (juce::Colours::white.withAlpha (0.7f));
                g.drawText (names[i], juce::Rectangle<float> (r.getX() + 10.0f, y - 6.0f, 30.0f, 12.0f), juce::Justification::left);
            }
        }
        else
        {
            const int n = ModuleEditor::SpectrumLab::kWaterfall, pts = ModuleEditor::SpectrumLab::kWfPts;
            const float lo = lab->bottom(), hi = lab->top();
            const float dx = r.getWidth() * 0.25f / (float) n, dy = r.getHeight() * 0.45f / (float) n;
            const float w = r.getWidth() - dx * (float) n, h = r.getHeight() - dy * (float) n;
            for (int j = 0; j < n; ++j)            // oldest (back, top-right) .. newest (front)
            {
                const auto& line = lab->waterfallLine (j);
                const int age = n - 1 - j;
                const float ox = r.getX() + dx * (float) age, base = r.getBottom() - dy * (float) age;
                juce::Path p;
                p.startNewSubPath (ox, base);
                for (int k = 0; k < pts; ++k)
                {
                    const float t = juce::jlimit (0.0f, 1.0f, (line[(size_t) k] - lo) / (hi - lo));
                    p.lineTo (ox + w * (float) k / (float) (pts - 1), base - h * t);
                }
                p.lineTo (ox + w, base);
                p.closeSubPath();
                const float fresh = (float) j / (float) (n - 1);
                g.setColour (juce::Colour (0xff04070c).withAlpha (0.92f));
                g.fillPath (p);
                g.setColour (ModuleEditor::SpectrumLab::heat (0.35f + 0.6f * fresh).withAlpha (0.35f + 0.65f * fresh));
                g.strokePath (p, juce::PathStrokeType (1.0f + fresh));
            }
        }
        g.setColour (juce::Colours::white.withAlpha (0.7f));
        g.drawText ("-" + juce::String (lab->historySeconds(), 1) + " s", r.reduced (6.0f, 3.0f), juce::Justification::bottomLeft);
        g.drawText ("now", r.reduced (6.0f, 3.0f), juce::Justification::bottomRight);
    }

    /** Delta monitor: dry (cyan) and processed (amber) envelopes, delta (green) on the same scale. */
    void drawDelta (juce::Graphics& g, juce::Rectangle<float> r)
    {
        constexpr int n = 4096;
        float dry[n], pro[n], del[n], nil[n];
        if (! owner.analysis.recentAux (0, dry, pro, n) || ! owner.analysis.recentAux (1, del, nil, n)) return;
        float peak = 1.0e-4f;
        for (int i = 0; i < n; ++i) peak = juce::jmax (peak, std::abs (dry[i]), std::abs (pro[i]));
        const float scale = 0.46f * r.getHeight() / peak, mid = r.getCentreY();
        const double ms = 1000.0 * n / juce::jmax (1.0, owner.analysis.sampleRate());
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        for (int t = 10; t < (int) ms; t += 10)
        {
            const float x = r.getX() + r.getWidth() * (float) t / (float) ms;
            g.setColour (juce::Colours::white.withAlpha (0.07f));
            g.drawVerticalLine ((int) x, r.getY(), r.getBottom());
            g.setColour (juce::Colours::white.withAlpha (0.35f));
            g.drawText (juce::String (t - (int) ms), juce::Rectangle<float> (x - 16.0f, r.getBottom() - 12.0f, 32.0f, 11.0f), juce::Justification::centred);
        }
        g.setColour (juce::Colours::white.withAlpha (0.2f));
        g.drawHorizontalLine ((int) mid, r.getX(), r.getRight());
        const int cols = juce::jmax (2, (int) r.getWidth());
        auto envelope = [&] (const float* x, juce::Colour c, float alpha)
        {
            juce::Path p;
            for (int px = 0; px < cols; ++px)
            {
                const int a = px * n / cols, b = juce::jmax (a + 1, (px + 1) * n / cols);
                float lo = 0.0f, hi = 0.0f;
                for (int i = a; i < b; ++i) { lo = juce::jmin (lo, x[i]); hi = juce::jmax (hi, x[i]); }
                const float top = mid - juce::jmin (hi * scale, r.getHeight() * 0.5f), bot = mid - juce::jmax (lo * scale, -r.getHeight() * 0.5f);
                p.addRectangle (r.getX() + (float) px, top, 1.0f, juce::jmax (1.0f, bot - top));
            }
            g.setColour (c.withAlpha (alpha));
            g.fillPath (p);
        };
        envelope (dry, colours::cyan, 0.55f);
        envelope (pro, colours::amber, 0.45f);
        envelope (del, colours::green, 0.95f);
        g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        auto lg = r.reduced (8.0f, 4.0f).removeFromTop (14.0f);
        g.setColour (colours::cyan);  g.drawText ("DRY", lg.removeFromLeft (36.0f), juce::Justification::left);
        g.setColour (colours::amber); g.drawText ("PROCESSED", lg.removeFromLeft (80.0f), juce::Justification::left);
        g.setColour (colours::green); g.drawText ("DELTA", lg.removeFromLeft (50.0f), juce::Justification::left);
        g.setColour (juce::Colours::white.withAlpha (0.75f));
        g.drawText (owner.module.getText (0), lg, juce::Justification::right);
    }

    /** Vertical -1..+1 correlation bar from a module state cell. */
    void drawCorrCell (juce::Graphics& g, juce::Rectangle<float> r)
    {
        const float v = juce::jlimit (-1.0f, 1.0f, owner.last.state[(size_t) spec.option]);
        const auto bar = r.reduced (0.0f, 12.0f);
        const float cy = bar.getCentreY(), x0 = r.getCentreX();
        g.setColour (juce::Colours::white.withAlpha (0.3f));
        g.drawVerticalLine ((int) x0, bar.getY(), bar.getBottom());
        g.drawHorizontalLine ((int) cy, r.getX() + 8.0f, r.getRight() - 8.0f);
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        g.setColour (juce::Colours::white.withAlpha (0.5f));
        g.drawText ("+1", r.withHeight (12.0f), juce::Justification::centred);
        g.drawText ("-1", r.withTrimmedTop (r.getHeight() - 12.0f), juce::Justification::centred);
        const float y = cy - v * bar.getHeight() * 0.5f;
        const auto c = v < 0.0f ? colours::red : colours::cyan;
        g.setColour (c.withAlpha (0.3f));
        g.fillRect (juce::Rectangle<float>::leftTopRightBottom (x0 - 12.0f, juce::jmin (cy, y), x0 + 12.0f, juce::jmax (cy, y)));
        g.setColour (c);
        g.fillRect (juce::Rectangle<float> (r.getX() + 10.0f, y - 2.5f, r.getWidth() - 20.0f, 5.0f));
    }

    /** Breath (cyan, filled) and mouth-click (amber spikes) detection, 0..1, one sample per UI frame. */
    void drawDetect (juce::Graphics& g, juce::Rectangle<float> r)
    {
        auto trace = [&] (const std::vector<float>& h, juce::Colour c, bool fill)
        {
            juce::Path line, area;
            area.startNewSubPath (r.getX(), r.getBottom());
            for (int i = 0; i < kHistoryLen; ++i)
            {
                const float v = juce::jlimit (0.0f, 1.0f, h[(size_t) ((owner.historyWrite + i) % kHistoryLen)]);
                const float x = r.getX() + r.getWidth() * (float) i / (float) (kHistoryLen - 1);
                const float y = r.getBottom() - 2.0f - v * (r.getHeight() - 8.0f);
                if (i == 0) line.startNewSubPath (x, y); else line.lineTo (x, y);
                area.lineTo (x, y);
            }
            area.lineTo (r.getRight(), r.getBottom()); area.closeSubPath();
            if (fill)
            {
                g.setGradientFill (juce::ColourGradient (c.withAlpha (0.55f), r.getX(), r.getY(), c.withAlpha (0.05f), r.getX(), r.getBottom(), false));
                g.fillPath (area);
            }
            g.setColour (c.withAlpha (0.3f)); g.strokePath (line, juce::PathStrokeType (4.0f));
            g.setColour (c);                  g.strokePath (line, juce::PathStrokeType (1.5f));
        };
        trace (owner.grHistory[0], colours::cyan, true);
        trace (owner.grHistory[1], colours::amber, false);
        g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        auto lg = r.reduced (8.0f, 4.0f).removeFromTop (14.0f);
        const auto names = juce::StringArray::fromTokens (juce::String (spec.text).isEmpty() ? juce::String ("BREATHS|MOUTH CLICKS") : juce::String (spec.text), "|", "");
        g.setColour (colours::cyan);  g.drawText (names[0], lg.removeFromLeft (80.0f), juce::Justification::left);
        g.setColour (colours::amber); g.drawText (names[1], lg.removeFromLeft (110.0f), juce::Justification::left);
    }

    /** Vocal rider: input level (cyan, -60..0 dB) and the applied ride gain (amber, +/- scale dB). */
    void drawRider (juce::Graphics& g, juce::Rectangle<float> r)
    {
        const float range = juce::jmax (1.0f, spec.scale);
        g.setColour (juce::Colours::white.withAlpha (0.18f));
        g.drawHorizontalLine ((int) r.getCentreY(), r.getX(), r.getRight());
        auto trace = [&] (const std::vector<float>& h, juce::Colour c, bool level)
        {
            juce::Path p;
            for (int i = 0; i < kHistoryLen; ++i)
            {
                const float v = h[(size_t) ((owner.historyWrite + i) % kHistoryLen)];
                const float t = level ? juce::jlimit (0.0f, 1.0f, (v + 60.0f) / 60.0f) : juce::jlimit (0.0f, 1.0f, 0.5f + 0.5f * v / range);
                const float x = r.getX() + r.getWidth() * (float) i / (float) (kHistoryLen - 1);
                const float y = r.getBottom() - 3.0f - t * (r.getHeight() - 6.0f);
                if (i == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
            }
            g.setColour (c.withAlpha (0.3f)); g.strokePath (p, juce::PathStrokeType (4.5f, juce::PathStrokeType::curved));
            g.setColour (c);                  g.strokePath (p, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved));
        };
        trace (owner.grHistory[0], colours::cyan, true);
        trace (owner.grHistory[1], colours::amber, false);
        g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        auto lg = r.reduced (8.0f, 4.0f).removeFromTop (14.0f);
        g.setColour (colours::cyan);  g.drawText ("INPUT LEVEL", lg.removeFromLeft (90.0f), juce::Justification::left);
        g.setColour (colours::amber); g.drawText ("RIDE GAIN  (+/-" + juce::String ((int) range) + " dB)", lg.removeFromLeft (150.0f), juce::Justification::left);
    }

    /** Reduction per frequency (amber, hanging from 0 dB at the top), log 20 Hz..20 kHz. */
    void drawReduction (juce::Graphics& g, juce::Rectangle<float> r)
    {
        const float range = juce::jmax (1.0f, spec.scale);
        juce::Path line, area;
        area.startNewSubPath (r.getX(), r.getY());
        const int cols = juce::jmax (2, (int) r.getWidth());
        for (int x = 0; x < cols; ++x)
        {
            const double f = 20.0 * std::pow (1000.0, (double) x / (double) (cols - 1));
            const float gr = juce::jlimit (0.0f, range, (float) owner.module.curveDb (0, f));
            const float y = r.getY() + 2.0f + (r.getHeight() - 4.0f) * gr / range;
            if (x == 0) line.startNewSubPath (r.getX(), y); else line.lineTo (r.getX() + (float) x, y);
            area.lineTo (r.getX() + (float) x, y);
        }
        area.lineTo (r.getRight(), r.getY()); area.closeSubPath();
        g.setGradientFill (juce::ColourGradient (colours::amber.withAlpha (0.05f), r.getX(), r.getY(), colours::amber.withAlpha (0.45f), r.getX(), r.getBottom(), false));
        g.fillPath (area);
        g.setColour (colours::amber.withAlpha (0.35f)); g.strokePath (line, juce::PathStrokeType (4.0f));
        g.setColour (colours::amber);                  g.strokePath (line, juce::PathStrokeType (1.5f));
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        g.setColour (juce::Colours::white.withAlpha (0.5f));
        g.drawText ("-" + juce::String ((int) range) + " dB", r.reduced (4.0f, 2.0f), juce::Justification::bottomLeft);
    }

    /** Impulse response envelope (cyan, mirrored) over its length, with the IR SIZE cut-off (amber). */
    void drawImpulse (juce::Graphics& g, juce::Rectangle<float> r)
    {
        const double secs = owner.module.curveDb (1, 0.0);
        if (secs <= 0.0) return;
        const float mid = r.getCentreY(), half = r.getHeight() * 0.46f;
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        const double step = secs > 4.0 ? 1.0 : secs > 1.5 ? 0.5 : 0.25;
        for (double t = step; t < secs; t += step)
        {
            const float x = r.getX() + r.getWidth() * (float) (t / secs);
            g.setColour (juce::Colours::white.withAlpha (0.08f)); g.drawVerticalLine ((int) x, r.getY(), r.getBottom());
            g.setColour (juce::Colours::white.withAlpha (0.4f));
            g.drawText (juce::String (t, step < 1.0 ? 2 : 0) + " s", juce::Rectangle<float> (x - 22.0f, r.getBottom() - 12.0f, 44.0f, 11.0f), juce::Justification::centred);
        }
        juce::Path p;
        const int cols = juce::jmax (2, (int) r.getWidth());
        float peak = 1.0e-6f;
        for (int x = 0; x < cols; ++x) peak = juce::jmax (peak, (float) owner.module.curveDb (2, (double) x / cols));
        for (int x = 0; x < cols; ++x)
        {
            const float v = (float) owner.module.curveDb (2, (double) x / cols) / peak;
            p.addRectangle (r.getX() + (float) x, mid - v * half, 1.0f, juce::jmax (1.0f, 2.0f * v * half));
        }
        g.setColour (colours::cyan.withAlpha (0.85f));
        g.fillPath (p);
        const float used = (float) juce::jlimit (0.0, 1.0, owner.module.curveDb (3, 0.0));
        const float cx = r.getX() + r.getWidth() * used;
        g.setColour (colours::amber.withAlpha (0.12f));
        g.fillRect (juce::Rectangle<float>::leftTopRightBottom (cx, r.getY(), r.getRight(), r.getBottom()));
        g.setColour (colours::amber);
        g.drawLine (cx, r.getY(), cx, r.getBottom(), 2.0f);
        g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        g.drawText ("IR SIZE " + juce::String (juce::roundToInt (used * 100.0f)) + " %", r.reduced (8.0f, 4.0f), juce::Justification::topRight);
    }

    /** Two response curves (cyan = curve 0, amber = curve 1), log frequency, -36..+12 dB. */
    void drawResponses (juce::Graphics& g, juce::Rectangle<float> r)
    {
        for (int which = 0; which < 2; ++which)
        {
            juce::Path p;
            const int cols = juce::jmax (2, (int) r.getWidth());
            for (int x = 0; x < cols; ++x)
            {
                const double f = 20.0 * std::pow (1000.0, (double) x / (double) (cols - 1));
                const float db = (float) juce::jlimit (-36.0, 12.0, owner.module.curveDb (which, f));
                const float y = juce::jmap (db, -36.0f, 12.0f, r.getBottom() - 2.0f, r.getY() + 2.0f);
                if (x == 0) p.startNewSubPath (r.getX(), y); else p.lineTo (r.getX() + (float) x, y);
            }
            const auto c = which == 0 ? colours::cyan : colours::amber;
            g.setColour (c.withAlpha (0.3f)); g.strokePath (p, juce::PathStrokeType (5.0f));
            g.setColour (c);                  g.strokePath (p, juce::PathStrokeType (2.0f));
        }
        g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        auto lg = r.reduced (8.0f, 4.0f).removeFromTop (14.0f);
        g.setColour (colours::cyan);  g.drawText ("CABINET", lg.removeFromLeft (70.0f), juce::Justification::left);
        g.setColour (colours::amber); g.drawText ("CABINET + MIC", lg.removeFromLeft (110.0f), juce::Justification::left);
    }

    /** Pitch tracking: input (cyan) and output (amber) pitch as notes, scrolling, +/- 1 octave around the input. */
    void drawPitch (juce::Graphics& g, juce::Rectangle<float> r)
    {
        const auto& in = owner.grHistory[0];
        const auto& out = owner.grHistory[1];
        float centre = 0.0f; int count = 0;
        for (int i = 0; i < kHistoryLen; ++i) if (in[(size_t) i] > 0.0f) { centre += in[(size_t) i]; ++count; }
        centre = count > 0 ? std::round (centre / (float) count) : 60.0f;
        const float lo = centre - 12.0f, hi = centre + 12.0f;
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        static const char* names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        for (int nte = (int) lo; nte <= (int) hi; ++nte)
        {
            const float y = juce::jmap ((float) nte, lo, hi, r.getBottom(), r.getY());
            const bool c = (nte % 12) == 0;
            g.setColour (juce::Colours::white.withAlpha (c ? 0.16f : 0.05f));
            g.drawHorizontalLine ((int) y, r.getX(), r.getRight());
            if (c || nte == (int) centre)
            {
                g.setColour (juce::Colours::white.withAlpha (0.45f));
                g.drawText (juce::String (names[((nte % 12) + 12) % 12]) + juce::String (nte / 12 - 1), juce::Rectangle<float> (r.getX() + 3.0f, y - 11.0f, 40.0f, 10.0f), juce::Justification::left);
            }
        }
        auto trace = [&] (const std::vector<float>& h, juce::Colour c)
        {
            juce::Path p; bool open = false;
            for (int i = 0; i < kHistoryLen; ++i)
            {
                const float v = h[(size_t) ((owner.historyWrite + i) % kHistoryLen)];
                const float x = r.getX() + r.getWidth() * (float) i / (float) (kHistoryLen - 1);
                if (v <= 0.0f) { open = false; continue; }
                const float y = juce::jmap (juce::jlimit (lo, hi, v), lo, hi, r.getBottom(), r.getY());
                if (! open) { p.startNewSubPath (x, y); open = true; } else p.lineTo (x, y);
            }
            g.setColour (c.withAlpha (0.3f)); g.strokePath (p, juce::PathStrokeType (4.0f));
            g.setColour (c);                  g.strokePath (p, juce::PathStrokeType (1.8f));
        };
        trace (in, colours::cyan);
        trace (out, colours::amber);
        g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        auto lg = r.reduced (8.0f, 4.0f).removeFromTop (14.0f);
        g.setColour (colours::cyan);  g.drawText ("INPUT", lg.removeFromRight (50.0f), juce::Justification::right);
        g.setColour (colours::amber); g.drawText ("OUTPUT", lg.removeFromRight (64.0f), juce::Justification::right);
    }

    /** Offline clip: source envelope (cyan) and the processed result (amber) on a shared time axis. */
    void drawClip (juce::Graphics& g, juce::Rectangle<float> r)
    {
        const double ratio = owner.module.curveDb (12, 0.0);
        g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        g.setColour (juce::Colours::white.withAlpha (0.75f));
        g.drawText (owner.module.getText (3), r.reduced (8.0f, 4.0f), juce::Justification::bottomLeft);
        if (ratio <= 0.0)
        {
            g.setColour (juce::Colours::white.withAlpha (0.6f));
            g.drawText ("LOAD CLIP to load an audio file", r, juce::Justification::centred);
            return;
        }
        if (const double step = owner.module.curveDb (13, 0.0); step > 0.002)
            for (double x = step; x < 1.0; x += step)
            {
                g.setColour (juce::Colours::white.withAlpha (0.10f));
                g.drawVerticalLine ((int) (r.getX() + r.getWidth() * (float) x), r.getY(), r.getBottom());
            }
        const double span = juce::jmax (1.0, ratio);   // the longer of source / result fills the width
        const float mid = r.getCentreY(), half = r.getHeight() * 0.45f;
        auto env = [&] (int curve, double len, juce::Colour c, float alpha)
        {
            juce::Path p;
            const int cols = juce::jmax (2, (int) (r.getWidth() * (float) (len / span)));
            for (int x = 0; x < cols; ++x)
            {
                const float v = (float) juce::jlimit (0.0, 1.0, owner.module.curveDb (curve, (double) x / cols));
                p.addRectangle (r.getX() + (float) x, mid - v * half, 1.0f, juce::jmax (1.0f, 2.0f * v * half));
            }
            g.setColour (c.withAlpha (alpha)); g.fillPath (p);
        };
        env (10, 1.0, colours::cyan, 0.55f);
        env (11, ratio, colours::amber, 0.6f);
        auto lg = r.reduced (8.0f, 4.0f).removeFromTop (14.0f);
        g.setColour (colours::cyan);  g.drawText ("SOURCE", lg.removeFromLeft (64.0f), juce::Justification::left);
        g.setColour (colours::amber); g.drawText ("RESULT", lg.removeFromLeft (64.0f), juce::Justification::left);
    }

    std::vector<float> histA, histB;
    int histWrite = 0;
    double lastPushMs = 0.0;
    float lastReset = -1.0f;

    void drawCorrelation (juce::Graphics& g, juce::Rectangle<float> r)
    {
        const float corr = owner.analysis.correlation();
        const auto bar = r.withSizeKeepingCentre (r.getWidth() - 20.0f, 16.0f);
        g.setColour (juce::Colours::white.withAlpha (0.25f));
        g.drawLine (bar.getX(), bar.getCentreY(), bar.getRight(), bar.getCentreY());
        g.drawLine (bar.getCentreX(), bar.getY() - 8.0f, bar.getCentreX(), bar.getBottom() + 8.0f);
        const float x = bar.getCentreX() + corr * bar.getWidth() * 0.5f;
        const auto c = corr < 0.0f ? colours::red : colours::cyan;
        g.setColour (c.withAlpha (0.35f));
        g.fillRect (juce::Rectangle<float>::leftTopRightBottom (juce::jmin (bar.getCentreX(), x), bar.getY() - 2.0f, juce::jmax (bar.getCentreX(), x), bar.getBottom() + 2.0f));
        g.setColour (c);
        g.fillRect (juce::Rectangle<float>::leftTopRightBottom (juce::jmin (bar.getCentreX(), x), bar.getY() + 4.0f, juce::jmax (bar.getCentreX(), x), bar.getBottom() - 4.0f));
    }

    ModuleEditor& owner;
    ControlSpec spec;
};

/** Live LED column drawn over a painted one (opaque, so painted lit state never shows). */
class ModuleEditor::LedMeter final : public juce::Component
{
public:
    explicit LedMeter (const ControlSpec& s) : spec (s) { setInterceptsMouseClicks (false, false); setOpaque (true); }

    static float toPos (float v) noexcept { return juce::jlimit (0.0f, 1.0f, (juce::Decibels::gainToDecibels (v, -100.0f) + 48.0f) / 51.0f); }

    /** hold < 0: no hold marker. */
    void setValue (float v, float hold = -1.0f)
    {
        const float target = spec.topDown ? juce::jlimit (0.0f, 1.0f, v / 24.0f) : toPos (v);
        const float next = target > shown ? target : juce::jmax (target, shown - 0.015f);
        const float h = hold < 0.0f ? -1.0f : toPos (hold);
        if (std::abs (next - shown) > 0.003f || std::abs (h - holdPos) > 0.003f) { shown = next; holdPos = h; repaint(); }
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff040506));
        const auto r = getLocalBounds().toFloat();
        if (r.getWidth() > r.getHeight() * 2.0f)   // horizontal bar (e.g. a REDUCTION strip): lights left -> right
        {
            const int segs = juce::jmax (4, (int) std::lround (r.getWidth() / 9.0f));
            const float segW = r.getWidth() / (float) segs;
            const int lit = (int) std::ceil (shown * (float) segs);
            for (int s = 0; s < segs; ++s)
            {
                const auto c = spec.topDown ? colours::amber : (s < segs * 6 / 10 ? colours::green : colours::amber);
                const auto seg = juce::Rectangle<float> (r.getX() + (float) s * segW + 1.0f, r.getY() + 2.0f, segW - 2.5f, r.getHeight() - 4.0f);
                g.setColour (s < lit ? c : c.withAlpha (0.12f));
                g.fillRoundedRectangle (seg, 1.5f);
            }
            return;
        }
        const int segs = juce::jmax (4, (int) std::lround (r.getHeight() / 13.0f));
        const float segH = r.getHeight() / (float) segs;
        const int lit = (int) std::ceil (shown * (float) segs);
        for (int s = 0; s < segs; ++s)
        {
            const float frac = (float) s / (float) (segs - 1);
            juce::Colour c = spec.topDown ? colours::amber
                           : (frac < 0.6f ? colours::green : (frac < 0.85f ? juce::Colour (0xfff5e14a) : colours::red));
            const bool on = s < lit;
            const float y = spec.topDown ? r.getY() + (float) s * segH : r.getBottom() - (float) (s + 1) * segH;
            const auto seg = juce::Rectangle<float> (r.getX() + 1.0f, y + 1.0f, r.getWidth() - 2.0f, segH - 2.5f);
            g.setColour (on ? c : c.withAlpha (0.12f));
            g.fillRoundedRectangle (seg, 1.5f);
        }
        if (holdPos > 0.0f)   // hold marker: the segment at the held level, outlined white
        {
            const int s = juce::jlimit (0, segs - 1, (int) std::ceil (holdPos * (float) segs) - 1);
            const float y = r.getBottom() - (float) (s + 1) * segH;
            const auto seg = juce::Rectangle<float> (r.getX() + 1.0f, y + 1.0f, r.getWidth() - 2.0f, segH - 2.5f);
            g.setColour (juce::Colours::white.withAlpha (0.9f));
            g.drawRoundedRectangle (seg, 1.5f, 1.6f);
        }
    }

    ControlSpec spec;
    float shown = 0.0f, holdPos = -1.0f;
};

class ModuleEditor::Led final : public juce::Component
{
public:
    explicit Led (const ControlSpec& s) : spec (s) { setInterceptsMouseClicks (false, false); }
    void setValue (float v)
    {
        const float b = juce::jlimit (0.0f, 1.0f, v * spec.scale);
        if (std::abs (b - level) > 0.02f) { level = b; repaint(); }
    }
    void paint (juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        g.setColour (juce::Colour (0xff050608));
        g.fillEllipse (r);
        const auto core = r.reduced (r.getWidth() * 0.22f);
        g.setColour (spec.accent.withAlpha (0.12f + 0.25f * level));
        g.fillEllipse (r.reduced (1.0f));
        g.setColour (spec.accent.withAlpha (0.25f + 0.75f * level));
        g.fillEllipse (core);
        g.setColour (juce::Colours::white.withAlpha (0.6f * level));
        g.fillEllipse (core.reduced (core.getWidth() * 0.3f));
    }
    ControlSpec spec;
    float level = -1.0f;
};

class ModuleEditor::Readout final : public juce::Component
{
public:
    Readout (const ControlSpec& s, ModuleEditor& o) : spec (s), owner (o) { setInterceptsMouseClicks (false, false); }
    void update (const ModuleFrame& f)
    {
        const juce::String fmt (spec.format);
        juce::String t;
        const float v = f.state[(size_t) spec.cell];
        if (fmt == "db")        t = (v > 0.0f ? "+" : "") + juce::String (v, 1) + " dB";
        else if (fmt == "dc")   t = (v >= 0.0f ? "+" : "") + juce::String (v, 4) + "  " + juce::String (juce::Decibels::gainToDecibels (std::abs (v), -120.0f), 1) + " dB";
        else if (fmt == "corr") t = (owner.analysis.correlation() >= 0.0f ? "+" : "") + juce::String (owner.analysis.correlation(), 2);
        else if (fmt == "text" || fmt == "mtext") t = owner.module.getText (spec.cell);
        else if (fmt == "dtext") t = owner.displayText[(size_t) spec.cell & 3];
        else if (fmt == "lufs") t = v <= -99.0f ? juce::String ("--.-") : juce::String (v, 1);
        else if (fmt == "lu" || fmt == "db1") t = v < 0.0f ? juce::String ("--.-") : juce::String (v, 1);
        else if (fmt == "dbtp") t = v <= -199.0f ? juce::String ("-inf") : (v > 0.0f ? "+" : "") + juce::String (v, 1);
        else if (fmt == "dbfs") t = v <= -119.0f ? juce::String ("-inf") : juce::String (v, 1);
        else if (fmt == "count") t = juce::String ((juce::int64) std::llround (juce::jmax (0.0f, v)));
        else if (fmt == "corrcell") t = (v >= 0.0f ? "+" : "") + juce::String (v, 2);
        else                    t = juce::String (v, 2);
        if (t != text) { text = t; repaint(); }
    }
    void paint (juce::Graphics& g) override
    {
        if (juce::String (spec.format) == "text")   // drawn glass well (the plate socket is empty)
        {
            HEMLookAndFeel::drawTitaniumWell (g, getLocalBounds().toFloat().reduced (1.0f), 6.0f, false, colours::cyan);
            g.setColour (colours::cyan);
            g.setFont (juce::Font (juce::FontOptions (juce::jlimit (11.0f, 16.0f, (float) getHeight() * 0.36f), juce::Font::bold)));
            g.drawFittedText (text, getLocalBounds().reduced (10, 4), juce::Justification::centred, 2, 0.7f);
            return;
        }
        if (juce::String (spec.format) == "mtext")   // module text in a painted value box (styled like value labels)
        {
            g.setColour (juce::Colour (0xff06080b));
            g.fillRoundedRectangle (getLocalBounds().toFloat().reduced (2.0f), 4.0f);
            g.setColour (colours::cyan);
            g.setFont (juce::Font (juce::FontOptions (juce::jlimit (10.0f, 20.0f, (float) getHeight() * 0.48f), juce::Font::bold)));
            g.drawFittedText (text, getLocalBounds().reduced (4, 1), juce::Justification::centred, 1, 0.75f);
            return;
        }
        g.setColour (colours::cyan);
        g.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), juce::jmin (22.0f, (float) getHeight() * 0.5f), juce::Font::bold)));
        g.drawFittedText (text, getLocalBounds().reduced (6, 2), juce::Justification::centred, 1, 0.6f);   // shrink, never clip
    }
    ControlSpec spec;
    ModuleEditor& owner;
    juce::String text;
};

/** Glass display with the current preset name ("*" = edited since load/save). Click = preset menu. */
class ModuleEditor::PresetDisplay final : public juce::Component, public juce::SettableTooltipClient
{
public:
    PresetDisplay (ModuleEditor& o) : owner (o) { setMouseCursor (juce::MouseCursor::PointingHandCursor); setTooltip ("Presets"); }
    void refresh()
    {
        if (owner.presets == nullptr) return;
        const auto t = owner.presets->getCurrentName() + (owner.presets->isModified() ? " *" : "");
        if (t != text) { text = t; repaint(); }
    }
    void paint (juce::Graphics& g) override
    {
        HEMLookAndFeel::drawTitaniumWell (g, getLocalBounds().toFloat().reduced (1.0f), 6.0f, false, colours::cyan);
        auto r = getLocalBounds().reduced (9, 6);
        g.setColour (colours::gold.withAlpha (0.9f));
        g.setFont (juce::Font (juce::FontOptions (9.0f, juce::Font::bold)));
        g.drawText ("PRESET", r.removeFromTop (10), juce::Justification::centredLeft);
        g.setColour (colours::cyan);
        g.setFont (juce::Font (juce::FontOptions (15.0f, juce::Font::bold)));
        g.drawFittedText (text, r, juce::Justification::centredLeft, 1, 0.6f);
    }
    void mouseUp (const juce::MouseEvent& e) override { if (! e.mouseWasDraggedSinceMouseDown()) owner.showPresetMenu (this); }
private:
    ModuleEditor& owner;
    juce::String text;
};

/** Value text inside a painted value box; refreshed from the parameter. */
class ValueLabel final : public juce::Component, private juce::Timer
{
public:
    ValueLabel (juce::RangedAudioParameter& p, bool opaqueBox, bool framedBox = false) : param (&p), opaque (opaqueBox), framed (framedBox)
    {
        setInterceptsMouseClicks (false, false);
        startTimerHz (20);
        timerCallback();
    }
    void paint (juce::Graphics& g) override
    {
        if (framed)
            HEMLookAndFeel::drawTitaniumWell (g, getLocalBounds().toFloat().reduced (1.0f), 5.0f, false, colours::cyan);
        else if (opaque)
        {
            g.setColour (juce::Colour (0xff06080b));
            g.fillRoundedRectangle (getLocalBounds().toFloat().reduced (2.0f), 4.0f);
        }
        g.setColour (colours::cyan);
        g.setFont (juce::Font (juce::FontOptions (juce::jlimit (10.0f, 20.0f, (float) getHeight() * 0.48f), juce::Font::bold)));
        g.drawFittedText (text, getLocalBounds().reduced (4, 1), juce::Justification::centred, 1, 0.75f);
    }
    void setParam (juce::RangedAudioParameter& p) { param = &p; timerCallback(); }
private:
    void timerCallback() override
    {
        auto t = param->getCurrentValueAsText();
        if (auto* b = dynamic_cast<juce::AudioParameterBool*> (param))
            t = b->get() ? "ON" : "OFF";
        if (t != text) { text = t; repaint(); }
    }
    juce::RangedAudioParameter* param;
    bool opaque, framed;
    juce::String text;
};

/** Engraved titanium caption for parts drawn into empty plate space. */
class EngravedLabel final : public juce::Component
{
public:
    explicit EngravedLabel (juce::String t) : text (std::move (t)) { setInterceptsMouseClicks (false, false); }
    void paint (juce::Graphics& g) override
    {
        g.setFont (juce::Font (juce::FontOptions (juce::jlimit (10.0f, 16.0f, (float) getHeight() * 0.62f), juce::Font::bold))
                       .withExtraKerningFactor (0.06f));
        const auto r = getLocalBounds();
        g.setColour (juce::Colours::black.withAlpha (0.85f));                 // engraving shadow
        g.drawFittedText (text, r.translated (0, 1), juce::Justification::centredLeft, 1);
        g.setColour (colours::cyan.withAlpha (0.35f));                        // neon bleed
        g.drawFittedText (text, r.translated (1, 0), juce::Justification::centredLeft, 1);
        g.setColour (juce::Colour (0xffdfe7ee));                              // titanium face
        g.drawFittedText (text, r, juce::Justification::centredLeft, 1);
    }
private:
    juce::String text;
};

struct ModuleEditor::RadioGroup
{
    juce::String paramId;
    juce::Array<std::pair<juce::Button*, int>> buttons;
    std::unique_ptr<juce::ParameterAttachment> attachment;
};

//==============================================================================
// ModuleEditor
//==============================================================================
juce::File ModuleEditor::faceplateFile (const ModuleInfo& m)
{
    auto f = juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                 .getParentDirectory().getChildFile ("Assets").getChildFile ("Faceplates").getChildFile (m.plate);
   #ifdef HEM_SOURCE_DIR
    if (! f.existsAsFile())   // test builds: read straight from the source tree
        f = juce::File (HEM_SOURCE_DIR).getChildFile ("Assets").getChildFile ("Faceplates").getChildFile (m.plate);
   #endif
    return f;
}

ModuleEditor::ModuleEditor (ControlContext& c, const ModuleInfo& i, ModuleBase& m, std::function<void()> close)
    : ctx (c), info (i), module (m), onClose (std::move (close)), analysis (m)
{
    setOpaque (true);
   #if JUCE_ANDROID
    canvas = std::make_unique<Canvas> (plates::load (info.plate));
   #else
    canvas = std::make_unique<Canvas> (juce::ImageCache::getFromFile (faceplateFile (info)));
   #endif
    canvas->setBounds (0, 0, kPlateW, kPlateH);
    addAndMakeVisible (*canvas);
    if (kTouchBuild)
    {
        nav.setThumbnail (canvas->getImage());
        nav.addAction ("Close", [this] { if (onClose) onClose(); });
        addChildComponent (nav);
        pinch.attach (*canvas, kPlateW, kPlateH);
    }
    for (auto& h : grHistory) h.assign ((size_t) kHistoryLen, 0.0f);
    gateHistory.assign ((size_t) kHistoryLen, 0.0f);
    for (const auto& cs : info.controls)   // a level trace starts at silence, not at 0 dBFS
        if (cs.kind == ControlSpec::Kind::display && cs.display == ControlSpec::Display::riderTrace)
            grHistory[0].assign ((size_t) kHistoryLen, -120.0f);
    const bool wantsPresets = std::any_of (info.controls.begin(), info.controls.end(), [] (const ControlSpec& cs)
                                           { return cs.kind == ControlSpec::Kind::presets || cs.kind == ControlSpec::Kind::presetName
                                                    || cs.kind == ControlSpec::Kind::presetStep || cs.kind == ControlSpec::Kind::presetSave; });
    if (wantsPresets)
        presets = std::make_unique<PresetManager> (ctx.engine.getAPVTS(), info);
    build();
    ctx.registry.refresh (ctx.engine);
}

ModuleEditor::~ModuleEditor()
{
    // attachments before the controls they reference
    selectorAtts.clear(); selectedBindings.clear();
    sliderAtts.clear(); buttonAtts.clear(); comboAtts.clear(); paramAtts.clear(); radios.clear();
    parts.clear();
}

juce::RangedAudioParameter* ModuleEditor::param (const char* local) const
{
    return dynamic_cast<juce::RangedAudioParameter*> (ctx.engine.getAPVTS().getParameter (info.paramId (local)));
}

juce::RangedAudioParameter* ModuleEditor::param (const juce::String& local) const
{
    return dynamic_cast<juce::RangedAudioParameter*> (ctx.engine.getAPVTS().getParameter (juce::String (info.key) + "_" + local));
}

juce::String ModuleEditor::localParam (const ControlSpec& spec) const
{
    if (juce::String (spec.selector).isEmpty()) return spec.param;
    int sel = 0;
    if (auto* p = param (spec.selector))
        sel = juce::roundToInt (p->convertFrom0to1 (p->getValue()));
    return spec.paramFor (sel);
}

void ModuleEditor::rebindSelected()
{
    auto& apvts = ctx.engine.getAPVTS();
    for (auto& b : selectedBindings)
    {
        const auto local = localParam (b->spec);
        const auto id = juce::String (info.key) + "_" + local;
        b->slider.reset(); b->button.reset(); b->combo.reset();
        if (auto* s = dynamic_cast<juce::Slider*> (b->comp))      b->slider = std::make_unique<SliderAttachment> (apvts, id, *s);
        else if (auto* t = dynamic_cast<juce::Button*> (b->comp)) b->button = std::make_unique<ButtonAttachment> (apvts, id, *t);
        else if (auto* c = dynamic_cast<juce::ComboBox*> (b->comp)) b->combo = std::make_unique<ComboAttachment> (apvts, id, *c);
        if (b->label != nullptr)
            if (auto* p = param (local)) b->label->setParam (*p);
        if (auto* lc = dynamic_cast<LearnableBase*> (b->comp)) lc->setParamId (id);
    }
}

void ModuleEditor::stepPreset (int direction)
{
    if (presets == nullptr) return;
    const auto& fps = presets->getFactoryPresets();
    const auto files = presets->getUserPresets();
    const int total = (int) fps.size() + files.size();
    if (total == 0) return;
    int current = -1;
    for (int i = 0; i < (int) fps.size(); ++i)
        if (presets->getCurrentUserFile() == juce::File() && presets->getCurrentName() == fps[(size_t) i].name) current = i;
    for (int i = 0; i < files.size(); ++i)
        if (files[i] == presets->getCurrentUserFile()) current = (int) fps.size() + i;
    const int next = current < 0 ? (direction > 0 ? 0 : total - 1) : (current + direction + total) % total;
    if (next < (int) fps.size()) presets->loadFactory (next);
    else
    {
        juce::String error;
        if (! presets->loadPreset (files[next - (int) fps.size()], error))
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Load Preset", error);
    }
    for (auto* d : presetDisplays) d->refresh();
}

void ModuleEditor::build()
{
    auto& apvts = ctx.engine.getAPVTS();
    using K = ControlSpec::Kind;

    auto addValueLabel = [this] (juce::RangedAudioParameter* p, juce::Rectangle<int> box, bool opaque, bool framed = false) -> ValueLabel*
    {
        if (p == nullptr || box.isEmpty()) return nullptr;
        auto* l = new ValueLabel (*p, opaque, framed);
        parts.add (l);
        l->setBounds (box);
        canvas->addAndMakeVisible (l);
        return l;
    };

    juce::StringArray selectors;
    auto bindSelected = [this, &selectors] (const ControlSpec& spec, juce::Component* comp, ValueLabel* label)
    {
        auto b = std::make_unique<SelectedBinding>();
        b->spec = spec; b->comp = comp; b->label = label;
        selectedBindings.push_back (std::move (b));
        selectors.addIfNotAlreadyThere (spec.selector);
    };

    // a 3D button takes the painted button's place and keeps the faceplate's own words
    // (the small painted lamp beside some words goes: the whole button lights now)
    auto dress = [this] (juce::Component& b, juce::Rectangle<int> area, juce::Rectangle<float> roundKey = {}, bool dropLamp = false)
    {
        if (! canvas->getImage().isValid()) return;
        auto words = parts::PaintedWords::lift (canvas->getImage(), area, (float) canvas->getImage().getWidth() / (float) kPlateW, dropLamp);
        words->round = roundKey;
        b.getProperties().set (props::words, juce::var (words.get()));
    };

    for (const auto& spec : info.controls)
    {
        const juce::String local = localParam (spec);
        const juce::String id = juce::String (info.key) + "_" + local;
        const bool sel = juce::String (spec.selector).isNotEmpty();
        switch (spec.kind)
        {
            case K::knob:
            {
                auto* k = new Knob (ctx, id);
                parts.add (k);
                styleKnob (*k, false);
                setAccent (*k, colours::cyan);
                k->getProperties().set (props::cover, true);
                if (! spec.valueBox.isEmpty())
                    k->getProperties().set (props::exclude, (spec.valueBox - spec.area.getPosition()).expanded (2).toString());
                k->setBounds (spec.area);
                canvas->addAndMakeVisible (k);
                ValueLabel* vl = nullptr;
                if (juce::String (spec.format) != "nolabel")
                    vl = addValueLabel (param (local), spec.valueBox, false, spec.drawnBox);
                if (sel) bindSelected (spec, k, vl);
                else     sliderAtts.add (new SliderAttachment (apvts, id, *k));
                break;
            }
            case K::fader:
            {
                auto* k = new Knob (ctx, id);
                parts.add (k);
                k->setSliderStyle (juce::Slider::LinearVertical);
                k->setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
                k->setDoubleClickReturnValue (false, 0.0);
                k->getProperties().set (props::cover, true);
                setAccent (*k, colours::amber);
                k->setBounds (spec.area);
                canvas->addAndMakeVisible (k);
                sliderAtts.add (new SliderAttachment (apvts, id, *k));
                addValueLabel (param (local), spec.valueBox, true);
                break;
            }
            case K::toggle:
            {
                auto* b = new LearnButton (ctx, id);
                parts.add (b);
                b->setClickingTogglesState (true);
                b->getProperties().set (props::overlay, true);
                setAccent (*b, spec.accent);
                b->setTooltip (param (local) != nullptr ? param (local)->getName (64) : juce::String());
                b->setBounds (spec.area);
                if (info.index == 11)                                     dress (*b, spec.area, { 0.0f, 0.0f, 1.0f, 1.0f });   // blank keys
                else if (info.index == 18 && local == "formantPreserve")  dress (*b, spec.area, { 0.27f, 0.52f, 0.46f, 0.46f });   // round key under its words
                else if (info.index == 3 || (info.index == 18 && (local == "tempoSync" || local == "bypass")))
                                                                          dress (*b, spec.area, {}, true);
                else                                                      dress (*b, spec.area);
                canvas->addAndMakeVisible (b);
                auto* vl = addValueLabel (param (local), spec.valueBox, true);   // live ON/OFF over painted "OFF"
                if (sel) bindSelected (spec, b, vl);
                else     buttonAtts.add (new ButtonAttachment (apvts, id, *b));
                break;
            }
            case K::radio:
            {
                auto* p = param (spec.param);
                if (p == nullptr) break;
                RadioGroup* group = nullptr;
                for (auto* rg : radios)
                    if (rg->paramId == id) group = rg;
                if (group == nullptr)
                {
                    group = radios.add (new RadioGroup());
                    group->paramId = id;
                    group->attachment = std::make_unique<juce::ParameterAttachment> (*p, [group] (float v)
                    {
                        for (auto& [btn, opt] : group->buttons)
                            btn->setToggleState ((int) std::lround (v) == opt, juce::dontSendNotification);
                    });
                }
                auto* b = new LearnButton (ctx, id);
                parts.add (b);
                b->getProperties().set (props::overlay, true);
                setAccent (*b, spec.accent);
                b->setBounds (spec.area);
                dress (*b, spec.area, {}, info.index == 3);
                canvas->addAndMakeVisible (b);
                const int option = spec.option;
                b->onClick = [group, option] { group->attachment->setValueAsCompleteGesture ((float) option); };
                group->buttons.add ({ b, option });
                group->attachment->sendInitialUpdate();
                break;
            }
            case K::combo:
            {
                auto* cb = new LearnCombo (ctx, id);
                parts.add (cb);
                cb->getProperties().set (props::overlay, true);
                if (auto* choice = dynamic_cast<juce::AudioParameterChoice*> (param (local)))
                    cb->addItemList (choice->choices, 1);
                cb->setBounds (spec.area);
                canvas->addAndMakeVisible (cb);
                auto* vl = addValueLabel (param (local), spec.valueBox, true);
                if (sel) bindSelected (spec, cb, vl);
                else     comboAtts.add (new ComboAttachment (apvts, id, *cb));
                break;
            }
            case K::stepper:
            {
                auto* p = param (spec.param);
                if (p == nullptr) break;
                auto* att = paramAtts.add (new juce::ParameterAttachment (*p, [] (float) {}));
                const float step = p->getNormalisableRange().interval > 0.0f ? p->getNormalisableRange().interval : 1.0f;
                const auto upR = spec.area.withHeight (spec.area.getHeight() / 2);
                const auto dnR = spec.area.withTrimmedTop (spec.area.getHeight() / 2);
                for (int dir : { 1, -1 })
                {
                    auto* z = new HitZone (dir > 0 ? "up" : "down", colours::cyan);
                    parts.add (z);
                    z->setBounds (dir > 0 ? upR : dnR);
                    z->setRepeatSpeed (400, 80);
                    canvas->addAndMakeVisible (z);
                    z->onClick = [p, att, dir, step]
                    {
                        const auto& range = p->getNormalisableRange();
                        const float now = range.convertFrom0to1 (p->getValue());
                        att->setValueAsCompleteGesture (juce::jlimit (range.start, range.end, now + (float) dir * step));
                    };
                }
                addValueLabel (p, spec.valueBox, true);
                break;
            }
            case K::display:
            {
                if ((spec.display == ControlSpec::Display::fftSpectrum || spec.display == ControlSpec::Display::spectrogram)
                    && spectrumLab == nullptr)
                    spectrumLab = std::make_unique<SpectrumLab> (*this);
                auto* d = new Display (*this, spec);
                parts.add (d);
                d->setBounds (spec.area);
                canvas->addAndMakeVisible (d);
                displays.add (d);
                break;
            }
            case K::meter:
            {
                auto* m = new LedMeter (spec);
                parts.add (m);
                m->setBounds (spec.area.expanded (2, 2));
                canvas->addAndMakeVisible (m);
                meters.add (m);
                break;
            }
            case K::led:
            {
                auto* l = new Led (spec);
                parts.add (l);
                l->setBounds (spec.area);
                canvas->addAndMakeVisible (l);
                leds.add (l);
                break;
            }
            case K::readout:
            {
                auto* r = new Readout (spec, *this);
                parts.add (r);
                r->setBounds (spec.area);
                canvas->addAndMakeVisible (r);
                readouts.add (r);
                break;
            }
            case K::close:
            {
                auto* z = new HitZone ("close", colours::red);
                parts.add (z);
                z->setBounds (spec.area);
                z->setTooltip ("Close");
                dress (*z, spec.area);
                canvas->addAndMakeVisible (z);
                z->onClick = [this] { if (onClose) onClose(); };
                break;
            }
            case K::presets:
            {
                auto* z = new HitZone ("presets", colours::cyan);
                parts.add (z);
                z->setBounds (spec.area);
                z->setTooltip ("Presets");
                dress (*z, spec.area);
                canvas->addAndMakeVisible (z);
                z->onClick = [this, z] { showPresetMenu (z); };
                break;
            }
            case K::presetStep:
            case K::presetSave:
            {
                const bool save = spec.kind == K::presetSave;
                auto* z = new HitZone (save ? "save" : (spec.option < 0 ? "previous" : "next"), colours::cyan);
                parts.add (z);
                z->setBounds (spec.area);
                z->setTooltip (save ? "Save preset" : (spec.option < 0 ? "Previous preset" : "Next preset"));
                dress (*z, spec.area);
                canvas->addAndMakeVisible (z);
                const int dir = spec.option;
                if (save) z->onClick = [this] { if (presets != nullptr) savePresetAs(); };
                else      z->onClick = [this, dir] { stepPreset (dir); };
                break;
            }
            case K::presetName:
            {
                auto* d = new PresetDisplay (*this);
                parts.add (d);
                d->setBounds (spec.area);
                canvas->addAndMakeVisible (d);
                presetDisplays.add (d);
                break;
            }
            case K::label:
            {
                auto* l = parts.add (new EngravedLabel (spec.text));
                l->setBounds (spec.area);
                canvas->addAndMakeVisible (l);
                break;
            }
            case K::panelToggle:
            {
                auto* b = new LearnButton (ctx, id);
                parts.add (b);
                b->setButtonText (spec.text);
                b->setClickingTogglesState (true);
                b->getProperties().set (props::panel, true);
                setAccent (*b, spec.accent);
                b->setTooltip (param (spec.param) != nullptr ? param (spec.param)->getName (64) : juce::String());
                b->setBounds (spec.area);
                canvas->addAndMakeVisible (b);
                buttonAtts.add (new ButtonAttachment (apvts, id, *b));
                break;
            }
            case K::action:
            case K::panelAction:
            {
                auto* b = new juce::TextButton (spec.text);
                parts.add (b);
                b->getProperties().set (spec.kind == K::action ? props::overlay : props::panel, true);
                setAccent (*b, spec.accent);
                b->setBounds (spec.area);
                if (spec.kind == K::action) dress (*b, spec.area);
                canvas->addAndMakeVisible (b);
                const int actionId = spec.option;
                if (actionId <= ControlSpec::kOpenFile)
                {
                    const int slot = -actionId - 1;
                    b->setTooltip ("Load file");
                    b->onClick = [this, slot] { chooseFile (slot); };
                }
                else
                    b->onClick = [this, actionId] { module.performAction (actionId); };
                break;
            }
        }
    }

    for (const auto& selector : selectors)
        if (auto* p = param (selector))
            selectorAtts.add (new juce::ParameterAttachment (*p, [this] (float) { rebindSelected(); }));
    rebindSelected();
}

void ModuleEditor::chooseFile (int slot)
{
    chooser = std::make_unique<juce::FileChooser> (juce::String (info.name) + "  -  load file",
                                                   juce::File::getSpecialLocation (juce::File::userMusicDirectory),
                                                   module.fileWildcard());
    juce::Component::SafePointer<ModuleEditor> safe (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [safe, slot] (const juce::FileChooser& fc)
    {
        if (safe == nullptr) return;
        const auto f = io::pickedFile (fc);
        if (f.existsAsFile()) safe->module.loadFileFor (slot, f);
    });
}

void ModuleEditor::showPresetMenu (juce::Component* target)
{
    if (presets == nullptr) return;
    enum { idFactory = 1000, idUser = 2000, idDelete = 3000, idSave = 1, idSaveAs, idReset, idFolder };

    juce::PopupMenu factory, user, del;
    const auto& fps = presets->getFactoryPresets();
    for (int i = 0; i < (int) fps.size(); ++i)
        factory.addItem (idFactory + i, fps[(size_t) i].name, true, presets->getCurrentName() == fps[(size_t) i].name);
    const auto files = presets->getUserPresets();
    for (int i = 0; i < files.size(); ++i)
    {
        user.addItem (idUser + i, files[i].getFileNameWithoutExtension(), true, files[i] == presets->getCurrentUserFile());
        del.addItem (idDelete + i, files[i].getFileNameWithoutExtension());
    }
    if (files.isEmpty())
        user.addItem (-1, "(no saved presets yet)", false);

    juce::PopupMenu m;
    m.addSectionHeader (juce::String (info.name) + "  -  " + presets->getCurrentName() + (presets->isModified() ? " *" : ""));
    m.addSubMenu ("Factory Presets", factory, ! fps.empty());
    m.addSubMenu ("My Presets", user);
    m.addSeparator();
    const bool canOverwrite = presets->getCurrentUserFile().existsAsFile();
    m.addItem (idSave, "Save  \"" + presets->getCurrentName() + "\"", canOverwrite && presets->isModified());
    m.addItem (idSaveAs, "Save As New Preset...");
    m.addSubMenu ("Delete Preset", del, ! files.isEmpty());
    m.addSeparator();
    m.addItem (idReset, "Reset to Defaults (Init)");
    m.addItem (idFolder, "Show Preset Folder");

    juce::Component::SafePointer<ModuleEditor> safe (this);
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (target), [safe, files] (int r)
    {
        if (safe == nullptr || r == 0) return;
        auto& pm = *safe->presets;
        juce::String error;
        if (r >= idDelete)
        {
            const auto f = files[r - idDelete];
            juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "Delete Preset",
                "Delete \"" + f.getFileNameWithoutExtension() + "\"? This cannot be undone.", "Delete", "Cancel", nullptr,
                juce::ModalCallbackFunction::create ([safe, f] (int ok) { if (ok == 1 && safe != nullptr) safe->presets->deletePreset (f); }));
        }
        else if (r >= idUser)     { if (! pm.loadPreset (files[r - idUser], error)) juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Load Preset", error); }
        else if (r >= idFactory)  pm.loadFactory (r - idFactory);
        else if (r == idSave)     { if (! pm.savePreset (pm.getCurrentName(), error)) juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Save Preset", error); }
        else if (r == idSaveAs)   safe->savePresetAs();
        else if (r == idReset)    pm.resetToDefaults();
        else if (r == idFolder)   { pm.getFolder().createDirectory(); pm.getFolder().revealToUser(); }
        for (auto* d : safe->presetDisplays) d->refresh();
    });
}

void ModuleEditor::savePresetAs()
{
    auto* aw = new juce::AlertWindow ("Save Preset", juce::String (info.name) + " preset name:", juce::MessageBoxIconType::NoIcon);
    const auto current = presets->getCurrentName();
    aw->addTextEditor ("name", current == "Init" || current == "Custom" ? juce::String() : current);
    aw->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    aw->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    juce::Component::SafePointer<ModuleEditor> safe (this);
    aw->enterModalState (true, juce::ModalCallbackFunction::create ([safe, aw] (int r)
    {
        std::unique_ptr<juce::AlertWindow> owner (aw);
        if (r != 1 || safe == nullptr) return;
        const auto name = aw->getTextEditorContents ("name").trim();
        if (name.isEmpty()) return;
        auto doSave = [safe, name]
        {
            if (safe == nullptr) return;
            juce::String error;
            if (! safe->presets->savePreset (name, error))
                juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Save Preset", error);
            for (auto* d : safe->presetDisplays) d->refresh();
        };
        if (safe->presets->fileFor (name).existsAsFile())
            juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "Save Preset",
                "\"" + name + "\" already exists. Replace it?", "Replace", "Cancel", nullptr,
                juce::ModalCallbackFunction::create ([doSave] (int ok) { if (ok == 1) doSave(); }));
        else
            doSave();
    }), false);
}

void ModuleEditor::resized()
{
    const auto vl = computeViewLayout (getLocalBounds(), kPlateW, kPlateH, view);
    canvas->setTransform (vl.transform);
    if (kTouchBuild)
    {
        nav.setBounds (vl.navArea);
        nav.setPortrait (vl.portrait);
        nav.setVisible (! vl.navArea.isEmpty());
        nav.toFront (false);
    }
}

void ModuleEditor::paint (juce::Graphics& g) { g.fillAll (juce::Colours::black); }

void ModuleEditor::frame (const ModuleFrame& f)
{
    last = f;
    const bool newSpectra = analysis.update();

    for (int b = 0; b < 4; ++b)
        grHistory[(size_t) b][(size_t) historyWrite] = f.state[(size_t) b];
    gateHistory[(size_t) historyWrite] = f.state[0];
    historyWrite = (historyWrite + 1) % kHistoryLen;

    using M = ControlSpec::MeterSource;
    for (auto* m : meters)
    {
        switch (m->spec.meter)
        {
            case M::inL:  m->setValue (f.inL); break;
            case M::inR:  m->setValue (f.inR); break;
            case M::outL: m->setValue (f.outL); break;
            case M::outR: m->setValue (f.outR); break;
            case M::peakCell: m->setValue (f.peak[(size_t) m->spec.cell]); break;
            case M::stateCell: m->setValue (f.state[(size_t) m->spec.cell],
                                            m->spec.option > 0 ? f.state[(size_t) (m->spec.option - 1)] : -1.0f); break;
        }
    }
    for (auto* l : leds) l->setValue (f.state[(size_t) l->spec.cell]);
    if (spectrumLab != nullptr) spectrumLab->update();
    for (auto* d : displays) d->push (f);
    for (auto* r : readouts) r->update (f);
    if ((historyWrite & 7) == 0)
        for (auto* p : presetDisplays) p->refresh();
    juce::ignoreUnused (newSpectra);
    for (auto* d : displays) d->repaint();
}

//==============================================================================
#if JUCE_ANDROID
ModuleWindow::ModuleWindow (ControlContext& c, const ModuleInfo& info, ModuleBase& m, std::function<void()> onClose)
{
    setOpaque (true);
    editor = std::make_unique<ModuleEditor> (c, info, m, std::move (onClose));
    addAndMakeVisible (*editor);
}

ModuleWindow::~ModuleWindow() = default;
#else
ModuleWindow::ModuleWindow (ControlContext& c, const ModuleInfo& info, ModuleBase& m, std::function<void()> onClose)
    : juce::DocumentWindow (juce::String ("HEM  |  ") + info.name, juce::Colours::black, juce::DocumentWindow::closeButton, true),
      shortcuts (c.shortcuts), onCloseRequested (std::move (onClose))
{
    setUsingNativeTitleBar (true);
    editor = new ModuleEditor (c, info, m, [this] { if (onCloseRequested) onCloseRequested(); });
    setContentOwned (editor, false);
    setResizable (true, false);
    if (auto* con = getConstrainer())
        con->setFixedAspectRatio ((double) kPlateW / (double) kPlateH);
    setResizeLimits (836, 470, 3344, 1882);
    centreWithSize (1254, 706);
    openGL.setComponentPaintingEnabled (true);
    openGL.setImageCacheSize (96 * 1024 * 1024);   // faceplate + 3D parts stay on the graphics card
    openGL.attachTo (*editor);
    setVisible (true);
}

ModuleWindow::~ModuleWindow()
{
    openGL.detach();   // before DocumentWindow deletes the editor
}
#endif
} // namespace hem
