#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"
#include "Handoff.h"
#include "Vocoder.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace hem
{
namespace
{
/** A rendered result, resampled to the engine rate for PREVIEW (built on the worker thread). */
struct RenderedClip final : public juce::ReferenceCountedObject
{
    using Ptr = juce::ReferenceCountedObjectPtr<RenderedClip>;
    juce::AudioBuffer<float> engine;   // 2 channels at the engine rate (preview)
};

/**
    Time / pitch stretch - an offline clip tool (not a live effect).
      LOAD CLIP reads an audio file. A worker thread renders it whenever a setting changes:
      phase-vocoder time stretch (STRETCH 25-400 %, or source / target TEMPO when TEMPO SYNC is on)
      and pitch shift (PITCH +/-12 st, FINE +/-100 cents) in one pass. FORMANT PRESERVE keeps the
      spectral envelope in place when the pitch moves. ALGORITHM: TONAL (4096-point, smooth),
      RHYTHMIC (1024-point, phases reset on transients = tight drums), MIXED (2048-point + resets).
      PREVIEW plays the result in a loop through this slot (monitoring only: an export passes the
      input through). APPLY writes the result as a 24-bit WAV next to the source file
      ("<name> stretched.wav", never overwriting). OUTPUT sets the preview level.
      SOURCE / TARGET LENGTH show seconds or beats (TIMEBASE); RATIO = target / source length.
    Display: curveDb (10 / 11, t) = source / result envelope, (12) = result / source length,
             (13) = grid spacing as a fraction of the shown span (0 = off). Text 3 = status.
*/
class TimePitchStretch final : public ModuleBase, private juce::Thread
{
public:
    TimePitchStretch() : juce::Thread ("HEM Time Stretch") { formats.registerBasicFormats(); }
    ~TimePitchStretch() override { stopThread (5000); }

    juce::String fileWildcard() const override { return "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg"; }

    void loadFile (const juce::File& f) override
    {
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (f));
        if (reader == nullptr || reader->lengthInSamples <= 0) { setStatus ("Cannot read " + f.getFileName()); return; }
        if (reader->lengthInSamples > (juce::int64) (reader->sampleRate * 600.0)) { setStatus ("Clip is longer than 10 minutes"); return; }
        const int frames = (int) reader->lengthInSamples;
        const int ch = (int) juce::jlimit (1u, 2u, reader->numChannels);
        juce::AudioBuffer<float> b (ch, frames);
        reader->read (&b, 0, frames, 0, true, ch > 1);
        {
            const juce::ScopedLock sl (lock);
            source = std::move (b); sourceRate = reader->sampleRate; sourceFile = f;
            sourceEnv = envelopeOf (source);
            resultEnv.clear(); resultRatio = 0.0; lastRendered = {};
        }
        if (state != nullptr)
            state->state.getOrCreateChildWithName ("stretch_m18", nullptr).setProperty ("clipPath", f.getFullPathName(), nullptr);
        setStatus ("Loaded " + f.getFileName() + " - rendering...");
        notify();
    }

    void onStateRestored() override
    {
        if (state == nullptr || offlineRender) return;   // a clip tool: nothing to load for an export
        const juce::File f (state->state.getChildWithName ("stretch_m18").getProperty ("clipPath", "").toString());
        juce::File current;
        { const juce::ScopedLock sl (lock); current = sourceFile; }
        if (f.existsAsFile()) { if (f != current) loadFile (f); return; }
        // this project has no clip (or it is gone): do not keep the last project's one
        const juce::ScopedLock sl (lock);
        source.setSize (0, 0); sourceFile = juce::File(); sourceEnv.clear();
        resultEnv.clear(); resultRatio = 0.0; lastRendered.setSize (0, 0);
        status = f != juce::File() ? "Missing: " + f.getFileName() : juce::String ("LOAD CLIP to start");
    }

    void performAction (int id) override
    {
        if (id != 1) return;
        juce::AudioBuffer<float> result; double rate; juce::File src;
        {
            const juce::ScopedLock sl (lock);
            result = lastRendered; rate = sourceRate; src = sourceFile;
        }
        if (result.getNumSamples() == 0) { setStatus ("Nothing to apply yet (load a clip, wait for the render)"); return; }
        const auto out = src.getSiblingFile (src.getFileNameWithoutExtension() + " stretched.wav").getNonexistentSibling();
        out.deleteFile();
        std::unique_ptr<juce::OutputStream> os (out.createOutputStream());
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer;
        if (os != nullptr)
            writer = wav.createWriterFor (os, juce::AudioFormatWriterOptions().withSampleRate (rate)
                                                  .withNumChannels (result.getNumChannels()).withBitsPerSample (24));
        if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (result, 0, result.getNumSamples()))
        {
            setStatus ("Could not write " + out.getFullPathName());
            return;
        }
        writer.reset();
        setStatus ("Saved " + out.getFileName());
    }

    juce::String getText (int which) const override
    {
        const juce::ScopedLock sl (lock);
        if (which == 3) return status;
        if (source.getNumSamples() == 0) return "--";
        const double srcSec = source.getNumSamples() / sourceRate;
        const double ratio = currentRatio();
        if (which == 2) return "x" + juce::String (ratio, 3);
        const bool beats = pTimebase != nullptr && pTimebase->load() > 0.5f;
        const double sec = which == 0 ? srcSec : srcSec * ratio;
        if (! beats) return juce::String (sec, 2) + " s";
        const double bpm = which == 0 ? pSrcTempo->load() : (pSync->load() > 0.5f ? pTgtTempo->load() : pSrcTempo->load());
        return juce::String (sec * bpm / 60.0, 2) + " beats";
    }

    double curveDb (int curve, double t) const override
    {
        const juce::ScopedLock sl (lock);
        auto at = [t] (const std::vector<float>& e) { return e.empty() ? 0.0 : (double) e[(size_t) juce::jlimit (0, (int) e.size() - 1, (int) (t * (double) e.size()))]; };
        if (curve == 10) return at (sourceEnv);
        if (curve == 11) return at (resultEnv);
        if (curve == 12) return source.getNumSamples() > 0 ? (resultRatio > 0.0 ? resultRatio : currentRatio()) : 0.0;
        if (curve == 13)
        {
            const int grid = pGrid != nullptr ? (int) std::lround (pGrid->load()) : 0;
            if (grid == 0 || source.getNumSamples() == 0) return 0.0;
            const double span = source.getNumSamples() / sourceRate * juce::jmax (1.0, resultRatio > 0.0 ? resultRatio : currentRatio());
            const double bpm = pSync->load() > 0.5f ? pTgtTempo->load() : pSrcTempo->load();
            const double step = grid == 3 ? 1.0 : (grid == 2 ? 60.0 / bpm : 240.0 / bpm);
            return step / span;
        }
        return 0.0;
    }

protected:
    void bindState (juce::AudioProcessorValueTreeState& s, const ModuleInfo&) override
    {
        state = &s;
        startThread (juce::Thread::Priority::low);
    }

    void bind (const Getter& get) override
    {
        pStretch = get ("stretch"); pPitch = get ("pitch"); pFine = get ("fine"); pOut = get ("output");
        pFormant = get ("formantPreserve"); pSrcTempo = get ("sourceTempo"); pTgtTempo = get ("targetTempo");
        pSync = get ("tempoSync"); pTimebase = get ("timebase"); pAlgo = get ("algorithm"); pPreview = get ("preview");
        pGrid = get ("grid");
    }

    void prepare (double, int) override { notify(); }   // re-render for a new engine rate
    void reset() noexcept override { playPos = 0; }

    void process (float* L, float* R, int n) noexcept override
    {
        auto* clip = clips.current();
        if (offlineRender || pPreview->load() < 0.5f || clip == nullptr || clip->engine.getNumSamples() == 0) return;
        const float g = dsp::dbToGain (pOut->load());
        const int len = clip->engine.getNumSamples();
        for (int i = 0; i < n; ++i)
        {
            if (playPos >= len) playPos = 0;
            L[i] = clip->engine.getSample (0, playPos) * g;
            R[i] = clip->engine.getSample (1, playPos) * g;
            ++playPos;
        }
    }

private:
    struct Settings
    {
        double ratio = 1.0, pitch = 1.0; bool formant = true; int algo = 2; double engineRate = 0.0;
        bool operator== (const Settings& o) const { return ratio == o.ratio && pitch == o.pitch && formant == o.formant && algo == o.algo && engineRate == o.engineRate; }
    };

    double currentRatio() const
    {
        if (pSync == nullptr) return 1.0;
        if (pSync->load() > 0.5f) return pSrcTempo->load() / juce::jmax (1.0f, pTgtTempo->load());
        return pStretch->load() * 0.01;
    }

    Settings snapshot() const
    {
        Settings s;
        s.ratio = currentRatio();
        s.pitch = std::pow (2.0, (pPitch->load() + pFine->load() * 0.01) / 12.0);
        s.formant = pFormant->load() > 0.5f;
        s.algo = juce::jlimit (0, 2, (int) std::lround (pAlgo->load()));
        s.engineRate = sampleRate;
        return s;
    }

    void setStatus (const juce::String& s) { const juce::ScopedLock sl (lock); status = s; }

    static std::vector<float> envelopeOf (const juce::AudioBuffer<float>& b)
    {
        std::vector<float> e (600, 0.0f);
        const int n = b.getNumSamples();
        if (n == 0) return e;
        for (int c = 0; c < b.getNumChannels(); ++c)
            for (int i = 0; i < n; ++i)
            {
                auto& v = e[(size_t) ((juce::int64) i * 600 / n)];
                v = juce::jmax (v, std::abs (b.getSample (c, i)));
            }
        const float pk = *std::max_element (e.begin(), e.end());
        if (pk > 0.0f) for (auto& v : e) v /= pk;
        return e;
    }

    void run() override
    {
        Settings done; done.engineRate = -1.0;
        juce::File doneFile;
        while (! threadShouldExit())
        {
            wait (200);
            if (threadShouldExit()) break;
            juce::AudioBuffer<float> src; double rate; juce::File file;
            bool unloaded = false;
            {
                const juce::ScopedLock sl (lock);
                unloaded = source.getNumSamples() == 0;
                file = sourceFile;
            }
            if (unloaded)
            {
                if (doneFile != juce::File())   // the preview must fall silent too
                {
                    clips.publish (RenderedClip::Ptr (new RenderedClip()));
                    doneFile = juce::File(); done.engineRate = -1.0;
                }
                continue;
            }
            const auto want = snapshot();
            if (want == done && file == doneFile) continue;
            {
                const juce::ScopedLock sl (lock);
                src.makeCopyOf (source); rate = sourceRate;
            }
            setStatus ("Rendering...");
            const int order = want.algo == 0 ? 12 : (want.algo == 1 ? 10 : 11);
            auto result = dsp::renderStretch (src, rate, want.ratio, want.pitch, want.formant, order, want.algo != 0,
                                              [this] { return threadShouldExit(); });
            if (threadShouldExit() || result.getNumSamples() == 0) continue;
            if (! (snapshot() == want)) continue;   // settings moved while rendering: render again

            // preview copy at the engine rate
            RenderedClip::Ptr clip (new RenderedClip());
            const double r = rate / juce::jmax (1.0, want.engineRate);
            const int outLen = juce::jmax (1, (int) (result.getNumSamples() / r));
            clip->engine.setSize (2, outLen);
            for (int c = 0; c < 2; ++c)
            {
                const float* in = result.getReadPointer (juce::jmin (c, result.getNumChannels() - 1));
                if (std::abs (r - 1.0) < 1.0e-9) clip->engine.copyFrom (c, 0, in, juce::jmin (outLen, result.getNumSamples()));
                else { juce::LagrangeInterpolator li; li.process (r, in, clip->engine.getWritePointer (c), outLen, result.getNumSamples(), 0); }
            }
            {
                const juce::ScopedLock sl (lock);
                if (sourceFile != file) continue;       // another clip was loaded, or this one unloaded, meanwhile
                resultEnv = envelopeOf (result);
                resultRatio = (double) result.getNumSamples() / juce::jmax (1, source.getNumSamples());
                lastRendered = std::move (result);
                status = "Ready - PREVIEW to listen, APPLY to save";
            }
            clips.publish (clip);
            done = want; doneFile = file;
        }
    }

    SmoothParam* pStretch = nullptr; SmoothParam* pPitch = nullptr; SmoothParam* pFine = nullptr;
    SmoothParam* pOut = nullptr; SmoothParam* pFormant = nullptr; SmoothParam* pSrcTempo = nullptr;
    SmoothParam* pTgtTempo = nullptr; SmoothParam* pSync = nullptr; SmoothParam* pTimebase = nullptr;
    SmoothParam* pAlgo = nullptr; SmoothParam* pPreview = nullptr; SmoothParam* pGrid = nullptr;

    juce::AudioProcessorValueTreeState* state = nullptr;
    juce::AudioFormatManager formats;
    juce::CriticalSection lock;                  // message thread <-> worker only (never the audio thread)
    juce::AudioBuffer<float> source, lastRendered;
    double sourceRate = 48000.0, resultRatio = 0.0;
    juce::File sourceFile;
    std::vector<float> sourceEnv, resultEnv;
    juce::String status { "LOAD CLIP to start" };
    dsp::Handoff<RenderedClip> clips;            // publish/collect on the worker thread only
    int playPos = 0;
};
}

ModuleInfo makeTimePitchStretch()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 18; m.key = "m18"; m.name = "Time / Pitch Stretch";
    m.plate = "18-Time-Pitch-Stretch-Original-Faceplate.png";
    m.params = {
        f ("stretch", "Stretch", 25.0f, 400.0f, 100.0f, U::percent, 100.0f),
        f ("pitch", "Pitch", -12.0f, 12.0f, 0.0f, U::semitones, 0.0f, 1.0f),
        f ("fine", "Fine", -100.0f, 100.0f, 0.0f, U::none),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        b_ ("formantPreserve", "Formant Preserve", true),
        f ("sourceTempo", "Source Tempo", 40.0f, 240.0f, 120.0f, U::none, 0.0f, 1.0f),
        f ("targetTempo", "Target Tempo", 40.0f, 240.0f, 120.0f, U::none, 0.0f, 1.0f),
        b_ ("tempoSync", "Tempo Sync", false),
        c ("timebase", "Timebase", { "Seconds", "Beats" }, 0),
        c ("algorithm", "Algorithm", { "Tonal", "Rhythmic", "Mixed" }, 2),
        b_ ("preview", "Preview", false),
        c ("grid", "Grid", { "Off", "Bars", "Beats", "Seconds" }, 1),
        b_ ("bypass", "Bypass", false) };
    const auto amber = juce::Colour (0xffff8a1e), gold = juce::Colour (0xfff5c44a);
    m.controls = {
        ctl::knob ("stretch", 156, 633, 88, { 77, 714, 160, 44 }),
        ctl::knob ("pitch",   404, 631, 88, { 320, 715, 165, 43 }),
        ctl::knob ("fine",    644, 631, 88, { 565, 714, 161, 44 }),
        ctl::knob ("output",  885, 631, 88, { 808, 715, 152, 43 }),
        ctl::readout (2, "mtext", { 1022, 568, 119, 41 }),
        ctl::toggle ("formantPreserve", { 1026, 658, 110, 104 }, juce::Colour (0xff3bff8a)),
        ctl::stepper ("sourceTempo", { 1209, 584, 180, 20 }, { 1209, 604, 180, 20 }, { 1211, 586, 176, 36 }),
        ctl::stepper ("targetTempo", { 1192, 667, 196, 20 }, { 1192, 687, 196, 19 }, { 1194, 669, 192, 35 }),
        ctl::toggle ("tempoSync", { 1188, 720, 202, 47 }, gold),
        ctl::radio ("timebase", 0, { 1435, 546, 178, 36 }, amber),
        ctl::radio ("timebase", 1, { 1435, 589, 178, 37 }, amber),
        ctl::radio ("algorithm", 0, { 1435, 674, 178, 33 }, amber),
        ctl::radio ("algorithm", 1, { 1435, 713, 178, 32 }, amber),
        ctl::radio ("algorithm", 2, { 1435, 751, 178, 32 }, amber),
        ctl::combo ("grid", { 1286, 212, 120, 27 }),
        ctl::toggle ("preview", { 650, 822, 279, 62 }, juce::Colour (0xff3bff8a)),
        ctl::action (1, { 945, 822, 235, 62 }, gold),
        ctl::toggle ("bypass", { 1192, 822, 252, 62 }, juce::Colour (0xffff3b3b)),
        ctl::panelAction (ControlSpec::kOpenFile, "LOAD CLIP", { 440, 832, 146, 52 }),
        ctl::display (C::Display::clipView, { 305, 240, 1108, 156 }),
        ctl::readout (0, "mtext", { 335, 448, 188, 32 }),
        ctl::readout (1, "mtext", { 1148, 448, 188, 32 }),
        ctl::meter (C::MeterSource::inL,  { 84, 170, 25, 263 }),
        ctl::meter (C::MeterSource::inR,  { 133, 170, 24, 263 }),
        ctl::meter (C::MeterSource::outL, { 1514, 170, 25, 263 }),
        ctl::meter (C::MeterSource::outR, { 1562, 170, 25, 263 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new TimePitchStretch()); };
    return m;
}
} // namespace hem
