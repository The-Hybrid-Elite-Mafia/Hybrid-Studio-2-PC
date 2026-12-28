#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"
#include "Convolver.h"
#include "Handoff.h"
#include "Oversampler.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace hem
{
namespace
{
using T = dsp::Svf::Type;

struct AmpModel { const char* name; float minDb, maxDb; float bias; float hpf; int shaper; };
constexpr AmpModel kAmps[] = {
    { "Clean",     0.0f, 18.0f, 0.02f, 40.0f, 0 },   // soft tanh, lots of headroom
    { "Crunch",    6.0f, 30.0f, 0.10f, 80.0f, 1 },   // asymmetric tube-style
    { "Lead",     12.0f, 40.0f, 0.08f, 120.0f, 1 },
    { "High Gain",18.0f, 50.0f, 0.05f, 160.0f, 2 },  // tight (pre high-pass) + harder clip
    { "Bass",      0.0f, 26.0f, 0.06f, 25.0f, 0 } };

struct CabModel { const char* name; float hpf, lpf, lowF, lowG, notchF, notchG, presF, presG; };
constexpr CabModel kCabs[] = {
    { "1x12 Open Back",   80.0f, 5500.0f, 120.0f, 3.0f, 1800.0f, -4.0f, 2800.0f, 3.0f },
    { "2x12 Closed Back", 70.0f, 5000.0f, 110.0f, 4.0f,  900.0f, -2.0f, 2500.0f, 3.0f },
    { "4x12 British",     75.0f, 4800.0f, 100.0f, 5.0f, 1200.0f, -3.0f, 3000.0f, 4.0f },
    { "4x12 Modern",      60.0f, 6000.0f,  90.0f, 6.0f,  700.0f, -4.0f, 3500.0f, 3.0f },
    { "1x15 Bass",        40.0f, 3500.0f,  70.0f, 4.0f,  800.0f, -2.0f, 2000.0f, 2.0f } };
constexpr int kCustomCab = 5;

/** Cabinet + microphone colouration filters for one set of settings (message or audio thread). */
struct CabChain
{
    std::array<dsp::Svf, 5> cab;    // hpf, lpf, low resonance, notch, presence
    std::array<dsp::Svf, 5> mic;    // model tone, model tone 2, position shelf, proximity shelf, off-axis shelf
    float micGain = 1.0f;

    void setup (double fs, int cabModel, int micModel, float position, float distance, float angle)
    {
        const auto& c = kCabs[juce::jlimit (0, 4, cabModel)];
        cab[0].setup (fs, c.hpf, 0.7071, T::highpass);
        cab[1].setup (fs, c.lpf, 0.7071, T::lowpass);
        cab[2].setup (fs, c.lowF, 1.2, T::peak, c.lowG);
        cab[3].setup (fs, c.notchF, 1.5, T::peak, c.notchG);
        cab[4].setup (fs, c.presF, 1.0, T::peak, c.presG);
        switch (micModel)
        {
            case 0:  mic[0].setup (fs, 5000.0, 1.0, T::peak, 4.0);   mic[1].setup (fs, 14000.0, 0.7071, T::lowpass); break;   // dynamic
            case 1:  mic[0].setup (fs, 10000.0, 0.7, T::highShelf, 2.0); mic[1].setup (fs, 20.0, 0.7071, T::highpass); break; // condenser
            default: mic[0].setup (fs, 150.0, 0.8, T::peak, 2.0);    mic[1].setup (fs, 8000.0, 0.7071, T::lowpass); break;   // ribbon
        }
        mic[2].setup (fs, 3000.0, 0.7, T::highShelf, 3.0 - 9.0 * position);          // centre (bright) .. edge (dark)
        mic[3].setup (fs, 200.0, 0.7, T::lowShelf, 5.0 * (1.0 - distance) - 1.0);    // proximity bass when close
        mic[4].setup (fs, 4000.0, 0.7, T::highShelf, -10.0 * angle);                 // off-axis treble loss
        micGain = dsp::dbToGain (-3.0f * distance);
    }

    double cabDb (double fs, double f) const { double s = 0; for (auto& x : cab) s += x.magnitudeDb (fs, f); return s; }
    double micDb (double fs, double f) const { double s = 20.0 * std::log10 (micGain); for (auto& x : mic) s += x.magnitudeDb (fs, f); return s; }
    void reset() noexcept { for (auto& x : cab) x.reset(); for (auto& x : mic) x.reset(); }
};

/**
    Amp & cabinet simulator.
      AMP HEAD (5 models): GAIN drives a waveshaper at 2x oversampling (soft tanh / asymmetric
        tube curve / tight high-gain clip), then a tone stack: BASS (shelf 120 Hz), MID (bell
        650 Hz), TREBLE (shelf 3.2 kHz), each 0..10 with 5 = flat (+/-12 dB), then MASTER.
      CABINET (5 modelled cabinets as filter networks, or a loaded cabinet IR via the
        partitioned convolver; the IR path adds 512 samples latency, reported).
      MICROPHONE: model (dynamic / condenser / ribbon), POSITION (centre = bright, edge = dark),
        DISTANCE (close = proximity bass, far = 3 dB quieter), ANGLE (off-axis treble loss).
      Each section can be switched off (AMP ENABLE / CAB ENABLE / MIC ENABLE). OUTPUT trims.
    Display: curveDb (0, f) cabinet response, (1, f) cabinet + microphone.
*/
class AmpCabinetLab final : public ModuleBase
{
public:
    AmpCabinetLab() { formats.registerBasicFormats(); }

    int getMaxLatency() const noexcept override { return 64 + dsp::Convolver::B; }
    juce::String fileWildcard() const override { return "*.wav;*.aif;*.aiff;*.flac"; }

    void loadFile (const juce::File& f) override
    {
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (f));
        if (reader == nullptr || reader->lengthInSamples <= 0) { cabText = "Cannot read " + f.getFileName(); return; }
        const int frames = (int) std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (reader->sampleRate * 1.0));
        const int ch = (int) juce::jlimit (1u, 2u, reader->numChannels);
        juce::AudioBuffer<float> b (ch, frames);
        reader->read (&b, 0, frames, 0, true, ch > 1);
        source = std::move (b); sourceRate = reader->sampleRate;
        cabText = f.getFileNameWithoutExtension();
        loadedPath = f.getFullPathName();
        rebuildIr();
        if (state != nullptr)
        {
            state->state.getOrCreateChildWithName ("ampcab_m25", nullptr).setProperty ("cabIrPath", loadedPath, nullptr);
            if (auto* p = state->getParameter (juce::String ("m25_cabModel")))   // a loaded IR is what the user wants to hear
                p->setValueNotifyingHost (p->convertTo0to1 ((float) kCustomCab));
        }
    }

    void onStateRestored() override
    {
        if (state == nullptr) return;
        const auto path = state->state.getChildWithName ("ampcab_m25").getProperty ("cabIrPath", "").toString();
        const juce::File f (path);
        if (! f.existsAsFile())   // this project has no cabinet file (or it is gone): do not keep the last project's one
        {
            source.setSize (0, 0); loadedPath = {};
            cabText = path.isNotEmpty() ? "Missing: " + f.getFileName() : juce::String();
            rebuildIr();
            return;
        }
        if (f.existsAsFile() && f.getFullPathName() != loadedPath)
        {
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (f));
            if (reader == nullptr) return;
            const int frames = (int) std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (reader->sampleRate));
            const int ch = (int) juce::jlimit (1u, 2u, reader->numChannels);
            juce::AudioBuffer<float> b (ch, frames);
            reader->read (&b, 0, frames, 0, true, ch > 1);
            source = std::move (b); sourceRate = reader->sampleRate;
            cabText = f.getFileNameWithoutExtension(); loadedPath = f.getFullPathName();
            rebuildIr();
        }
    }

    juce::String getText (int) const override
    {
        return cabText.isNotEmpty() ? cabText : juce::String ("no cabinet IR loaded");
    }

    double curveDb (int curve, double f) const override
    {
        if (pCab == nullptr) return 0.0;
        const int cabModel = juce::jlimit (0, kCustomCab, (int) std::lround (pCab->load()));
        CabChain view;
        view.setup (sampleRate, juce::jmin (cabModel, 4), juce::jlimit (0, 2, (int) std::lround (pMic->load())),
                    pPos->load() * 0.01f, pDist->load() * 0.01f, pAngle->load() / 90.0f);
        double cab = 0.0;
        if (pCabOn->load() > 0.5f)
        {
            if (cabModel == kCustomCab) cab = customResponse (f);
            else cab = view.cabDb (sampleRate, f);
        }
        if (curve == 0) return cab;
        return cab + (pMicOn->load() > 0.5f ? view.micDb (sampleRate, f) : 0.0);
    }

protected:
    int latencySamples() const noexcept override
    {
        if (pCab == nullptr) return 0;
        const bool custom = pCabOn->load() > 0.5f && (int) std::lround (pCab->load()) == kCustomCab;
        return oversampler.latency (1) + (custom ? dsp::Convolver::B : 0);
    }

    void bindState (juce::AudioProcessorValueTreeState& s, const ModuleInfo&) override { state = &s; }

    void bind (const Getter& get) override
    {
        pAmp = get ("ampModel"); pAmpOn = get ("ampEnable"); pGain = get ("gain"); pBass = get ("bass"); pMid = get ("mid");
        pTreble = get ("treble"); pMaster = get ("master"); pCab = get ("cabModel"); pCabOn = get ("cabEnable");
        pMic = get ("micModel"); pMicOn = get ("micEnable"); pPos = get ("position"); pDist = get ("distance");
        pAngle = get ("angle"); pOut = get ("output");
    }

    void prepare (double, int maxBlockSize) override
    {
        oversampler.prepare (maxBlockSize);
        conv.prepare (4);   // cabinet IRs: up to 1 s is read, 4 partitions (~43 ms) are used
        for (auto& d : osDelay) d.prepare (64);
        rebuildIr();
        settings.fill (-1.0f);
    }

    void reset() noexcept override
    {
        oversampler.reset();
        conv.reset();
        for (auto& d : osDelay) d.reset();
        for (auto& c : chain) c.reset();
        for (auto& t : tone) for (auto& f : t) f.reset();
        for (auto& f : tight) f.reset();
        for (auto& x : dcX) x = 0.0f;
        for (auto& y : dcY) y = 0.0f;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const int amp = juce::jlimit (0, 4, (int) std::lround (pAmp->load()));
        const int cabModel = juce::jlimit (0, kCustomCab, (int) std::lround (pCab->load()));
        const int micModel = juce::jlimit (0, 2, (int) std::lround (pMic->load()));
        const bool ampOn = pAmpOn->load() > 0.5f, cabOn = pCabOn->load() > 0.5f, micOn = pMicOn->load() > 0.5f;
        const std::array<float, 9> now { (float) amp, (float) cabModel, (float) micModel, pBass->load(), pMid->load(),
                                         pTreble->load(), pPos->load(), pDist->load(), pAngle->load() };
        if (now != settings)
        {
            settings = now;
            for (auto& c : chain) c.setup (sampleRate, juce::jmin (cabModel, 4), micModel, pPos->load() * 0.01f, pDist->load() * 0.01f, pAngle->load() / 90.0f);
            auto tdb = [] (float v) { return (v - 5.0f) * 2.4f; };   // 0..10 -> -12..+12 dB
            for (int c = 0; c < 2; ++c)
            {
                tone[(size_t) c][0].setup (sampleRate, 120.0, 0.7, T::lowShelf, tdb (pBass->load()));
                tone[(size_t) c][1].setup (sampleRate, 650.0, 0.8, T::peak, tdb (pMid->load()));
                tone[(size_t) c][2].setup (sampleRate, 3200.0, 0.7, T::highShelf, tdb (pTreble->load()));
                tight[(size_t) c].setup (sampleRate, kAmps[amp].hpf, 0.7071, T::highpass);
            }
        }

        const auto& model = kAmps[amp];
        const float drive = dsp::dbToGain (model.minDb + (model.maxDb - model.minDb) * pGain->load() * 0.1f);
        const float master = dsp::dbToGain (-40.0f + 46.0f * pMaster->load() * 0.1f);
        const int lat = oversampler.latency (1);

        if (ampOn)
        {
            for (int i = 0; i < n; ++i) { L[i] = tight[0].process (L[i]); R[i] = tight[1].process (R[i]); }
            const float bias = model.bias, biasOut = std::tanh (bias);
            const int shaper = model.shaper;
            oversampler.process (1, L, R, n, sampleRate, [&] (float* l, float* r, int m, double)
            {
                for (int i = 0; i < m; ++i)
                {
                    l[i] = shape (shaper, l[i] * drive, bias, biasOut);
                    r[i] = shape (shaper, r[i] * drive, bias, biasOut);
                }
            });
            const float Rdc = 1.0f - (float) (juce::MathConstants<double>::twoPi * 10.0 / sampleRate);
            for (int i = 0; i < n; ++i)
            {
                float* io[2] = { L, R };
                for (int c = 0; c < 2; ++c)
                {
                    const float x = io[c][i];
                    const float y = x - dcX[(size_t) c] + Rdc * dcY[(size_t) c];
                    dcX[(size_t) c] = x; dcY[(size_t) c] = y;
                    float t = y;
                    for (auto& f : tone[(size_t) c]) t = f.process (t);
                    io[c][i] = t * master;
                }
            }
        }
        else
        {
            for (int i = 0; i < n; ++i)   // keep the amp's latency so switching never shifts timing
            {
                osDelay[0].push (L[i]); osDelay[1].push (R[i]);
                L[i] = osDelay[0].tap (lat); R[i] = osDelay[1].tap (lat);
            }
        }

        if (cabOn)
        {
            if (cabModel == kCustomCab)
            {
                auto* ir = irs.current();
                if (ir != nullptr) { conv.setLength (*ir, 1.0f, 0.1f); conv.process (L, R, L, R, n, ir); }
                else
                {
                    // nothing loaded yet: flat, but keep the IR path's latency constant
                    conv.process (L, R, L, R, n, flatIr ());
                }
            }
            else
                for (int i = 0; i < n; ++i)
                {
                    float a = L[i], b = R[i];
                    for (auto& f : chain[0].cab) a = f.process (a);
                    for (auto& f : chain[1].cab) b = f.process (b);
                    L[i] = a; R[i] = b;
                }
        }
        if (micOn)
            for (int i = 0; i < n; ++i)
            {
                float a = L[i], b = R[i];
                for (auto& f : chain[0].mic) a = f.process (a);
                for (auto& f : chain[1].mic) b = f.process (b);
                L[i] = a * chain[0].micGain; R[i] = b * chain[1].micGain;
            }
        const float outGain = dsp::dbToGain (pOut->load());
        juce::FloatVectorOperations::multiply (L, outGain, n);
        juce::FloatVectorOperations::multiply (R, outGain, n);
    }

private:
    static float shape (int s, float x, float bias, float biasOut) noexcept
    {
        switch (s)
        {
            case 1:  { const float y = std::tanh (x + bias) - biasOut; return y >= 0.0f ? y : y * 0.85f; }   // asymmetric tube
            case 2:  { const float y = std::tanh (1.6f * x + bias) - biasOut; return juce::jlimit (-0.9f, 0.9f, y) / 0.9f; }
            default: return std::tanh (x + bias) - biasOut;
        }
    }

    const dsp::ConvIr* flatIr() noexcept { return flat.get(); }

    void rebuildIr()
    {
        if (flat == nullptr || flat->engineRate != sampleRate)
        {
            juce::AudioBuffer<float> one (1, 1);
            one.setSample (0, 0, 1.0f);
            flat = dsp::ConvIr::build (one, sampleRate, sampleRate, 1.0, "flat", false);
        }
        if (source.getNumSamples() == 0)
        {
            if (irs.getLatest() != nullptr) irs.publish (flat);   // a file was unloaded: back to "no cabinet"
            return;
        }
        auto ir = dsp::ConvIr::build (source, sourceRate, sampleRate, 1.0, cabText);
        // display response (log 20 Hz..20 kHz, 256 points) from the whole IR
        const int n = juce::nextPowerOfTwo (juce::jmax (1024, ir->lengthSamples));
        const int order = juce::jlimit (10, 16, (int) std::log2 ((double) n));
        juce::dsp::FFT fft (order);
        std::vector<float> w ((size_t) (2 << order), 0.0f);
        juce::AudioBuffer<float> res (1, source.getNumSamples());
        res.copyFrom (0, 0, source, 0, 0, source.getNumSamples());
        for (int i = 0; i < juce::jmin (source.getNumSamples(), 1 << order); ++i) w[(size_t) i] = res.getSample (0, i);
        fft.performFrequencyOnlyForwardTransform (w.data(), true);
        float maxDb = -200.0f;
        for (int k = 0; k < 256; ++k)
        {
            const double f = 20.0 * std::pow (1000.0, k / 255.0);
            const int bin = juce::jlimit (0, (1 << order) / 2, (int) (f / sourceRate * (1 << order)));
            customDb[(size_t) k] = 20.0f * std::log10 (w[(size_t) bin] + 1.0e-9f);
            maxDb = juce::jmax (maxDb, customDb[(size_t) k]);
        }
        for (auto& v : customDb) v -= maxDb;   // peak at 0 dB
        irs.publish (ir);
    }

    double customResponse (double f) const
    {
        if (source.getNumSamples() == 0) return 0.0;
        const double t = std::log (juce::jlimit (20.0, 20000.0, f) / 20.0) / std::log (1000.0);
        return customDb[(size_t) juce::jlimit (0, 255, (int) std::lround (t * 255.0))];
    }

    SmoothParam* pAmp = nullptr; SmoothParam* pAmpOn = nullptr; SmoothParam* pGain = nullptr;
    SmoothParam* pBass = nullptr; SmoothParam* pMid = nullptr; SmoothParam* pTreble = nullptr;
    SmoothParam* pMaster = nullptr; SmoothParam* pCab = nullptr; SmoothParam* pCabOn = nullptr;
    SmoothParam* pMic = nullptr; SmoothParam* pMicOn = nullptr; SmoothParam* pPos = nullptr;
    SmoothParam* pDist = nullptr; SmoothParam* pAngle = nullptr; SmoothParam* pOut = nullptr;

    juce::AudioProcessorValueTreeState* state = nullptr;
    juce::AudioFormatManager formats;
    juce::AudioBuffer<float> source;
    double sourceRate = 48000.0;
    juce::String cabText, loadedPath;
    std::array<float, 256> customDb {};
    dsp::Handoff<dsp::ConvIr> irs;
    dsp::ConvIr::Ptr flat;
    dsp::Convolver conv;
    dsp::Oversampler oversampler;
    std::array<dsp::DelayLine, 2> osDelay;
    std::array<CabChain, 2> chain;
    std::array<std::array<dsp::Svf, 3>, 2> tone;
    std::array<dsp::Svf, 2> tight;
    std::array<float, 2> dcX {}, dcY {};
    std::array<float, 9> settings { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };
};
}

ModuleInfo makeAmpCabinetLab()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 25; m.key = "m25"; m.name = "Amp & Cabinet Lab";
    m.plate = "25-Amp-Cabinet-Lab-Original-Faceplate.png";
    juce::StringArray amps, cabs;
    for (const auto& a : kAmps) amps.add (a.name);
    for (const auto& c : kCabs) cabs.add (c.name);
    cabs.add ("Custom IR (LOAD CAB IR)");
    m.params = {
        c ("ampModel", "Amp Model", amps, 1),
        b_ ("ampEnable", "Amp Enable", true),
        f ("gain", "Gain", 0.0f, 10.0f, 5.0f),
        f ("bass", "Bass", 0.0f, 10.0f, 5.0f),
        f ("mid", "Mid", 0.0f, 10.0f, 5.0f),
        f ("treble", "Treble", 0.0f, 10.0f, 5.0f),
        f ("master", "Master", 0.0f, 10.0f, 6.0f),
        c ("cabModel", "Cabinet Model", cabs, 2),
        b_ ("cabEnable", "Cab Enable", true),
        c ("micModel", "Mic Model", { "Dynamic (57 style)", "Condenser (87 style)", "Ribbon (121 style)" }, 0),
        b_ ("micEnable", "Mic Enable", true),
        f ("position", "Position", 0.0f, 100.0f, 30.0f, U::percent),
        f ("distance", "Distance", 0.0f, 100.0f, 20.0f, U::percent),
        f ("angle", "Angle", 0.0f, 90.0f, 0.0f),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        b_ ("bypass", "Bypass", false) };
    const auto green = juce::Colour (0xff3bff8a);
    m.controls = {
        ctl::combo ("ampModel", { 78, 322, 494, 40 }),
        ctl::toggle ("ampEnable", { 596, 302, 149, 62 }, green),
        ctl::knob ("gain",   124, 492, 64, { 67, 558, 108, 32 }),
        ctl::knob ("bass",   263, 491, 64, { 210, 558, 105, 32 }),
        ctl::knob ("mid",    405, 490, 64, { 352, 558, 106, 32 }),
        ctl::knob ("treble", 546, 492, 64, { 495, 558, 105, 32 }),
        ctl::knob ("master", 689, 488, 64, { 637, 558, 106, 32 }),
        ctl::combo ("cabModel", { 822, 316, 217, 33 }),
        ctl::action (ControlSpec::kOpenFile, { 1068, 302, 126, 50 }),
        ctl::readout (0, "mtext", { 1206, 304, 239, 44 }),
        ctl::toggle ("cabEnable", { 1459, 302, 147, 50 }, green),
        ctl::display (C::Display::responseCurves, { 845, 393, 756, 162 }),
        ctl::combo ("micModel", { 378, 722, 281, 40 }),
        ctl::knob ("position", 769, 748, 60, { 709, 813, 111, 35 }),
        ctl::knob ("distance", 902, 746, 60, { 851, 813, 107, 35 }),
        ctl::knob ("angle",   1036, 746, 60, { 986, 813, 108, 35 }),
        ctl::toggle ("micEnable", { 1132, 715, 115, 77 }, green),
        ctl::knob ("output",  1370, 746, 62, { 1316, 821, 111, 33 }),
        ctl::toggle ("bypass", { 1479, 728, 127, 61 }, juce::Colour (0xffff3b3b)),
        ctl::meter (C::MeterSource::inL,  { 122, 107, 25, 105 }),
        ctl::meter (C::MeterSource::inR,  { 175, 107, 25, 105 }),
        ctl::meter (C::MeterSource::outL, { 1470, 107, 26, 105 }),
        ctl::meter (C::MeterSource::outR, { 1523, 106, 25, 106 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new AmpCabinetLab()); };
    return m;
}
} // namespace hem
