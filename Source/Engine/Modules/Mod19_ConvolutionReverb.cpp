#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"
#include "Convolver.h"
#include "Handoff.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace hem
{
namespace
{
/** Built-in impulse response (used until a file is loaded): 2.4 s of decorrelated stereo noise
    with an exponential decay (RT60 ~2.2 s), early reflections and treble that dies faster. */
juce::AudioBuffer<float> builtInHall (double fs)
{
    const int len = (int) (2.4 * fs);
    juce::AudioBuffer<float> b (2, len);
    juce::Random rng (19);
    for (int c = 0; c < 2; ++c)
    {
        float lp = 0.0f;
        for (int i = 0; i < len; ++i)
        {
            const double t = i / fs;
            const float decay = (float) std::exp (-6.9 * t / 2.2);
            const float damp = (float) juce::jlimit (0.05, 0.95, 0.95 - t * 0.35);   // darker over time
            lp += damp * ((rng.nextFloat() * 2.0f - 1.0f) - lp);
            b.setSample (c, i, lp * decay);
        }
        const int er[] = { 331, 787, 1213, 1931, 2659, 3373 };   // early reflections (samples at 48 k)
        for (int k = 0; k < 6; ++k)
        {
            const int idx = (int) (er[k] * fs / 48000.0) + c * 37;
            if (idx < len) b.addSample (c, idx, (k % 2 ? -0.6f : 0.7f) * (1.0f - 0.1f * k));
        }
    }
    return b;
}

/**
    Convolution reverb.
      Wet path: PREDELAY (0-250 ms) -> uniform-partitioned convolution (512-sample partitions,
      true stereo L*irL / R*irR) -> LOW CUT / HIGH CUT (12 dB/oct, each switchable).
      IR SIZE uses only the first part of the impulse response and fades out its last 20 %
      (applied per partition, so it changes in real time with no reload).
      LOAD IR reads a WAV/AIFF/FLAC (up to 8 s used), resamples it to the engine rate and
      normalises its energy. The file path is saved with the project and reloaded with it
      (also for exports). A built-in hall response is used until a file is loaded.
      out = (dry * (1 - mix) + wet * mix) * OUTPUT; SOLO WET = wet only.
      Latency: 512 samples (reported); the dry path is delayed to match.
    State: 0 / 1 = input / output peak dBFS.
*/
class ConvolutionReverb final : public ModuleBase
{
public:
    static constexpr double kMaxSeconds = 8.0;

    ConvolutionReverb() { formats.registerBasicFormats(); }

    int getMaxLatency() const noexcept override { return dsp::Convolver::B; }

    juce::String fileWildcard() const override { return "*.wav;*.aif;*.aiff;*.flac"; }

    void loadFile (const juce::File& f) override
    {
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (f));
        if (reader == nullptr || reader->lengthInSamples <= 0) { status = "Cannot read " + f.getFileName(); return; }
        const int frames = (int) std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (reader->sampleRate * kMaxSeconds));
        const int ch = (int) juce::jlimit (1u, 2u, reader->numChannels);
        juce::AudioBuffer<float> b (ch, frames);
        reader->read (&b, 0, frames, 0, true, ch > 1);
        source = std::move (b); sourceRate = reader->sampleRate; sourceName = f.getFileNameWithoutExtension();
        status = {};
        rebuild();
        if (state != nullptr)
            state->state.getOrCreateChildWithName ("convrev_m19", nullptr).setProperty ("irPath", f.getFullPathName(), nullptr);
        loadedPath = f.getFullPathName();
    }

    void onStateRestored() override
    {
        if (state == nullptr) return;
        const auto path = state->state.getChildWithName ("convrev_m19").getProperty ("irPath", "").toString();
        const juce::File f (path);
        if (! f.existsAsFile())   // this project uses the built-in hall (or its file is gone)
        {
            if (loadedPath.isNotEmpty())
            {
                source = builtInHall (sampleRate); sourceRate = sampleRate; sourceName = "Built-in Hall"; loadedPath = {};
                rebuild();
            }
            status = path.isNotEmpty() ? "Missing: " + f.getFileName() : juce::String();
            return;
        }
        if (f.existsAsFile() && f.getFullPathName() != loadedPath) loadFile (f);
    }

    juce::String getText (int which) const override
    {
        const auto* ir = irs.getLatest();
        if (which == 0) return status.isNotEmpty() ? status : (ir != nullptr ? ir->name : juce::String ("-"));
        if (ir == nullptr) return "-";
        if (which == 1) return juce::String (ir->seconds, 2) + " s";
        return juce::String (juce::roundToInt (ir->nativeRate)) + " Hz";
    }

    /** Display (message thread): 1 = IR seconds, 2 = envelope at t (0..1), 3 = IR SIZE fraction. */
    double curveDb (int curve, double t) const override
    {
        const auto* ir = irs.getLatest();
        if (curve == 3) return pSize != nullptr ? pSize->load() * 0.01 : 1.0;
        if (ir == nullptr) return 0.0;
        if (curve == 1) return ir->seconds;
        if (curve == 2 && ! ir->envelope.empty())
            return ir->envelope[(size_t) juce::jlimit (0, (int) ir->envelope.size() - 1, (int) (t * (double) ir->envelope.size()))];
        return 0.0;
    }

protected:
    void bindState (juce::AudioProcessorValueTreeState& s, const ModuleInfo&) override { state = &s; }

    void bind (const Getter& get) override
    {
        pPre = get ("predelay"); pSize = get ("irSize"); pLow = get ("lowCut"); pLowOn = get ("lowCutOn");
        pHigh = get ("highCut"); pHighOn = get ("highCutOn"); pMix = get ("mix"); pOut = get ("output"); pSolo = get ("soloWet");
    }

    void prepare (double fs, int maxBlockSize) override
    {
        conv.prepare ((int) std::ceil (kMaxSeconds * fs / dsp::Convolver::B) + 1);
        for (auto& d : pre) d.prepare ((int) (0.26 * fs));
        for (auto& d : dryDelay) d.prepare (dsp::Convolver::B + 2);
        preGlide.setup (fs, 15.0f);
        wetBuf.setSize (2, maxBlockSize, false, true, false);
        if (source.getNumSamples() == 0) { source = builtInHall (fs); sourceRate = fs; sourceName = "Built-in Hall"; }
        rebuild();
        lastLow = lastHigh = -1.0f;
    }

    void reset() noexcept override
    {
        conv.reset();
        for (auto& d : pre) d.reset();
        for (auto& d : dryDelay) d.reset();
        for (auto& f : lowF) f.reset();
        for (auto& f : highF) f.reset();
        inPk = outPk = -120.0f;
        preGlide.snap (preTarget());
    }

    void process (float* L, float* R, int n) noexcept override
    {
        auto* ir = irs.current();
        if (ir != nullptr) conv.setLength (*ir, pSize->load() * 0.01f, 0.2f);

        const float lowHz = pLow->load(), highHz = pHigh->load();
        if (lowHz != lastLow)   { for (auto& f : lowF) f.setup (sampleRate, lowHz, 0.7071, dsp::Svf::Type::highpass); lastLow = lowHz; }
        if (highHz != lastHigh) { for (auto& f : highF) f.setup (sampleRate, highHz, 0.7071, dsp::Svf::Type::lowpass); lastHigh = highHz; }
        const bool lowOn = pLowOn->load() > 0.5f, highOn = pHighOn->load() > 0.5f, solo = pSolo->load() > 0.5f;
        preGlide.setTarget (preTarget());
        const float mix = solo ? 1.0f : pMix->load() * 0.01f, outGain = dsp::dbToGain (pOut->load());

        float* wl = wetBuf.getWritePointer (0);
        float* wr = wetBuf.getWritePointer (1);
        float inMax = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            inMax = juce::jmax (inMax, std::abs (L[i]), std::abs (R[i]));
            pre[0].push (L[i]); pre[1].push (R[i]);
            preGlide.advance();
            wl[i] = preGlide.readOnly (pre[0]); wr[i] = preGlide.readOnly (pre[1]);
        }
        conv.process (wl, wr, wl, wr, n, ir);

        float outMax = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            float a = wl[i], b = wr[i];
            if (lowOn)  { a = lowF[0].process (a);  b = lowF[1].process (b); }
            if (highOn) { a = highF[0].process (a); b = highF[1].process (b); }
            dryDelay[0].push (L[i]); dryDelay[1].push (R[i]);
            const float dl = solo ? 0.0f : dryDelay[0].tap (dsp::Convolver::B), dr = solo ? 0.0f : dryDelay[1].tap (dsp::Convolver::B);
            L[i] = (dl * (1.0f - mix) + a * mix) * outGain;
            R[i] = (dr * (1.0f - mix) + b * mix) * outGain;
            outMax = juce::jmax (outMax, std::abs (L[i]), std::abs (R[i]));
        }
        const float fall = 20.0f * (float) n / (float) sampleRate;
        inPk = juce::jmax (juce::jmax (-120.0f, dsp::gainToDb (inMax)), inPk - fall);
        outPk = juce::jmax (juce::jmax (-120.0f, dsp::gainToDb (outMax)), outPk - fall);
        telemetry.state[0].store (inPk);
        telemetry.state[1].store (outPk);
    }

    int latencySamples() const noexcept override { return dsp::Convolver::B; }

private:
    int preTarget() const noexcept
    {
        return juce::jlimit (0, (int) (0.25 * sampleRate), (int) std::lround (pPre->target() * 0.001 * sampleRate));
    }
    dsp::GlideDelay preGlide;

    void rebuild()
    {
        if (source.getNumSamples() == 0) return;
        irs.publish (dsp::ConvIr::build (source, sourceRate, sampleRate, kMaxSeconds, sourceName));
    }

    SmoothParam* pPre = nullptr; SmoothParam* pSize = nullptr; SmoothParam* pLow = nullptr;
    SmoothParam* pLowOn = nullptr; SmoothParam* pHigh = nullptr; SmoothParam* pHighOn = nullptr;
    SmoothParam* pMix = nullptr; SmoothParam* pOut = nullptr; SmoothParam* pSolo = nullptr;

    juce::AudioProcessorValueTreeState* state = nullptr;
    juce::AudioFormatManager formats;
    juce::AudioBuffer<float> source;            // message thread
    double sourceRate = 48000.0;
    juce::String sourceName, status, loadedPath;
    dsp::Handoff<dsp::ConvIr> irs;
    dsp::Convolver conv;
    std::array<dsp::DelayLine, 2> pre, dryDelay;
    std::array<dsp::Svf, 2> lowF, highF;
    juce::AudioBuffer<float> wetBuf;
    float lastLow = -1.0f, lastHigh = -1.0f, inPk = -120.0f, outPk = -120.0f;
};
}

ModuleInfo makeConvolutionReverb()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 19; m.key = "m19"; m.name = "Convolution Reverb";
    m.plate = "19-Convolution-Reverb-Original-Faceplate.png";
    m.params = {
        f ("predelay", "Predelay", 0.0f, 250.0f, 10.0f, U::ms, 40.0f),
        f ("irSize", "IR Size", 10.0f, 100.0f, 100.0f, U::percent),
        f ("lowCut", "Low Cut", 20.0f, 1000.0f, 120.0f, U::hz, 150.0f),
        f ("highCut", "High Cut", 1000.0f, 20000.0f, 12000.0f, U::hz, 6000.0f),
        f ("mix", "Mix", 0.0f, 100.0f, 30.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        b_ ("lowCutOn", "Low Cut On", true),
        b_ ("highCutOn", "High Cut On", false),
        b_ ("soloWet", "Solo Wet", false),
        b_ ("bypass", "Bypass", false) };
    const auto gold = juce::Colour (0xfff5c44a);
    m.controls = {
        ctl::knob ("predelay", 354, 748, 70, { 291, 816, 131, 34 }),
        ctl::knob ("irSize",   553, 748, 70, { 487, 816, 135, 34 }),
        ctl::knob ("lowCut",   754, 749, 70, { 692, 803, 127, 31 }),
        ctl::knob ("highCut",  961, 748, 70, { 899, 803, 129, 31 }),
        ctl::knob ("mix",     1160, 749, 70, { 1104, 816, 125, 34 }),
        ctl::knob ("output",  1349, 748, 70, { 1289, 816, 125, 34 }),
        ctl::toggle ("lowCutOn",  { 675, 840, 156, 40 }, gold),
        ctl::toggle ("highCutOn", { 880, 840, 166, 40 }, gold),
        ctl::toggle ("soloWet", { 1467, 699, 162, 53 }, gold),
        ctl::toggle ("bypass",  { 1467, 780, 162, 53 }, juce::Colour (0xffff3b3b)),
        ctl::action (ControlSpec::kOpenFile, { 310, 555, 183, 54 }),
        ctl::readout (0, "mtext", { 550, 577, 468, 31 }),
        ctl::readout (1, "mtext", { 1058, 580, 143, 30 }),
        ctl::readout (2, "mtext", { 1239, 580, 136, 30 }),
        ctl::display (C::Display::impulseView, { 322, 240, 1046, 243 }),
        ctl::meter (C::MeterSource::inL,  { 90, 225, 28, 301 }),
        ctl::meter (C::MeterSource::inR,  { 171, 225, 27, 301 }),
        ctl::meter (C::MeterSource::outL, { 1474, 225, 28, 301 }),
        ctl::meter (C::MeterSource::outR, { 1555, 225, 28, 301 }),
        ctl::readout (0, "dbfs", { 76, 546, 135, 33 }),
        ctl::readout (1, "dbfs", { 1462, 546, 134, 33 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new ConvolutionReverb()); };
    return m;
}
} // namespace hem
