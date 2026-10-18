#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
/**
    Tape echo.
      Each channel: tape-saturated write head -> delay line (max 2 s) -> modulated read head
      (wow: slow sine + drift, flutter: fast sine) -> feedback path through the optional
      low cut / high cut, back into the write head. The echo you hear is the filtered read.
      Delay time changes glide (80 ms), like a tape machine changing speed.
      TEMPO SYNC: the DELAY TIME knob picks a note value at TEMPO; TAP TEMPO sets TEMPO.
      Wet/dry: out = dry * (1 - mix) + echo * mix, then Output. Zero latency.
*/
class TapeDelay final : public ModuleBase
{
public:
    static constexpr double kMaxSeconds = 2.0;
    static constexpr float kTimeLo = 1.0f, kTimeHi = 2000.0f, kTimeCentre = 300.0f;

    juce::String getText (int) const override
    {
        if (pSync == nullptr) return {};
        if (pSync->load() > 0.5f)
            return dsp::kSyncDivisions[dsp::syncIndex (dsp::toNormalised (pTime->load(), kTimeLo, kTimeHi, kTimeCentre))].name;
        return formatValue (pTime->load(), ParamSpec::Unit::ms);
    }

    void performAction (int id) override
    {
        if (id != 1 || tempoParam == nullptr) return;
        const double now = juce::Time::getMillisecondCounterHiRes();
        const double gap = now - lastTap;
        lastTap = now;
        if (gap < 200.0 || gap > 2000.0) { tapCount = 0; return; }   // first tap / too slow: start a new count
        tapSum = (tapCount == 0 ? 0.0 : tapSum) + gap;
        ++tapCount;
        const float bpm = (float) juce::jlimit (40.0, 240.0, 60000.0 / (tapSum / tapCount));
        tempoParam->beginChangeGesture();
        tempoParam->setValueNotifyingHost (tempoParam->convertTo0to1 (bpm));
        tempoParam->endChangeGesture();
        if (syncParam != nullptr && syncParam->getValue() < 0.5f)
        {
            syncParam->beginChangeGesture(); syncParam->setValueNotifyingHost (1.0f); syncParam->endChangeGesture();
        }
    }

protected:
    void bind (const Getter& get) override
    {
        pTime = get ("time"); pFeedback = get ("feedback"); pWow = get ("wow"); pFlutter = get ("flutter");
        pDrive = get ("drive"); pLowCut = get ("lowCut"); pHighCut = get ("highCut"); pMix = get ("mix");
        pOut = get ("output"); pSync = get ("sync"); pTempo = get ("tempo"); pLowOn = get ("lowCutOn"); pHighOn = get ("highCutOn");
    }
    void bindState (juce::AudioProcessorValueTreeState& s, const ModuleInfo& info) override
    {
        tempoParam = s.getParameter (info.paramId ("tempo"));
        syncParam = s.getParameter (info.paramId ("sync"));
    }

    void prepare (double fs, int) override
    {
        const int maxDelay = (int) std::ceil ((kMaxSeconds + 0.03) * fs) + 8;
        for (auto& l : line) l.prepare (maxDelay);
        timeSmooth.setup (fs, 80.0f);
        lastLow = lastHigh = -1.0f;
    }

    void reset() noexcept override
    {
        for (auto& l : line) l.reset();
        for (auto& f : lowCut) f.reset();
        for (auto& f : highCut) f.reset();
        timeSmooth.snap (targetDelay());
        wowPhase = flutterPhase = 0.0;
        drift = driftTarget = 0.0f;
    }

    void process (float* L, float* R, int n) noexcept override
    {
        const float lowF = pLowCut->load(), highF = pHighCut->load();
        if (lowF != lastLow)   { for (auto& f : lowCut)  f.setup (sampleRate, lowF, 0.7071, dsp::Svf::Type::highpass); lastLow = lowF; }
        if (highF != lastHigh) { for (auto& f : highCut) f.setup (sampleRate, highF, 0.7071, dsp::Svf::Type::lowpass); lastHigh = highF; }
        const bool lowOn = pLowOn->load() > 0.5f, highOn = pHighOn->load() > 0.5f;

        const float fb = juce::jlimit (0.0f, 1.0f, pFeedback->load() * 0.01f);
        const float driveGain = dsp::dbToGain (pDrive->load() * 0.18f);          // 0..18 dB into the tape
        const float mix = pMix->load() * 0.01f, outGain = dsp::dbToGain (pOut->load());
        const float wowDepth = pWow->load() * 0.01f * 0.004f * (float) sampleRate;       // up to 4 ms
        const float flutterDepth = pFlutter->load() * 0.01f * 0.0004f * (float) sampleRate; // up to 0.4 ms
        const double wowInc = 0.55 / sampleRate, flutterInc = 6.8 / sampleRate;
        const float target = targetDelay();
        const float maxRead = (float) (line[0].size - 4);

        for (int i = 0; i < n; ++i)
        {
            const float base = timeSmooth.process (target);
            if ((i & 63) == 0)   // slow tape drift: new random target every 64 samples, heavily smoothed
                driftTarget = rng.next();
            drift += 0.0005f * (driftTarget - drift);
            const float wow = (std::sin ((float) (wowPhase * juce::MathConstants<double>::twoPi)) + 0.35f * drift) * wowDepth;
            const float fl = std::sin ((float) (flutterPhase * juce::MathConstants<double>::twoPi));
            wowPhase += wowInc;           if (wowPhase >= 1.0) wowPhase -= 1.0;
            flutterPhase += flutterInc;   if (flutterPhase >= 1.0) flutterPhase -= 1.0;

            float* io[2] = { L, R };
            for (int c = 0; c < 2; ++c)
            {
                const float flc = (c == 0 ? fl : -fl) * flutterDepth;
                const float d = juce::jlimit (1.0f, maxRead, base + wow + wowDepth + flc + flutterDepth);
                float echo = dsp::hermite (line[(size_t) c], d);
                if (highOn) echo = highCut[(size_t) c].process (echo);
                if (lowOn)  echo = lowCut[(size_t) c].process (echo);
                const float x = io[c][i];
                const float w = x + fb * echo;
                line[(size_t) c].push (dsp::tapeSat (w * driveGain) / driveGain);
                io[c][i] = (x * (1.0f - mix) + echo * mix) * outGain;
            }
        }
    }

private:
    float targetDelay() const noexcept
    {
        double secs;
        if (pSync->load() > 0.5f)
            secs = dsp::syncSeconds (dsp::syncIndex (dsp::toNormalised (pTime->load(), kTimeLo, kTimeHi, kTimeCentre)), pTempo->load());
        else
            secs = pTime->load() * 0.001;
        return (float) (juce::jlimit (0.001, kMaxSeconds, secs) * sampleRate);
    }

    std::atomic<float>* pTime = nullptr; std::atomic<float>* pFeedback = nullptr; std::atomic<float>* pWow = nullptr;
    std::atomic<float>* pFlutter = nullptr; std::atomic<float>* pDrive = nullptr; std::atomic<float>* pLowCut = nullptr;
    std::atomic<float>* pHighCut = nullptr; std::atomic<float>* pMix = nullptr; std::atomic<float>* pOut = nullptr;
    std::atomic<float>* pSync = nullptr; std::atomic<float>* pTempo = nullptr; std::atomic<float>* pLowOn = nullptr;
    std::atomic<float>* pHighOn = nullptr;
    juce::RangedAudioParameter* tempoParam = nullptr;
    juce::RangedAudioParameter* syncParam = nullptr;

    std::array<dsp::DelayLine, 2> line;
    std::array<dsp::Svf, 2> lowCut, highCut;
    dsp::Smoother timeSmooth;
    dsp::Rng rng;
    double wowPhase = 0.0, flutterPhase = 0.0;
    float drift = 0.0f, driftTarget = 0.0f, lastLow = -1.0f, lastHigh = -1.0f;
    double lastTap = 0.0, tapSum = 0.0;
    int tapCount = 0;
};
}

ModuleInfo makeTapeDelay()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 22; m.key = "m22"; m.name = "Tape Delay";
    m.plate = "22-Tape-Delay-Original-Faceplate.png";
    m.params = {
        f ("time", "Delay Time", TapeDelay::kTimeLo, TapeDelay::kTimeHi, 350.0f, U::ms, TapeDelay::kTimeCentre),
        f ("feedback", "Feedback", 0.0f, 100.0f, 40.0f, U::percent),
        f ("wow", "Wow", 0.0f, 100.0f, 20.0f, U::percent),
        f ("flutter", "Flutter", 0.0f, 100.0f, 15.0f, U::percent),
        f ("drive", "Drive", 0.0f, 100.0f, 25.0f, U::percent),
        f ("lowCut", "Low Cut", 20.0f, 2000.0f, 120.0f, U::hz, 200.0f),
        f ("highCut", "High Cut", 1000.0f, 20000.0f, 6000.0f, U::hz, 5000.0f),
        f ("mix", "Mix", 0.0f, 100.0f, 35.0f, U::percent),
        f ("output", "Output", -24.0f, 12.0f, 0.0f, U::db),
        b_ ("sync", "Tempo Sync", false),
        f ("tempo", "Tempo", 40.0f, 240.0f, 120.0f, U::none, 0.0f, 1.0f),
        b_ ("lowCutOn", "Low Cut On", true),
        b_ ("highCutOn", "High Cut On", true),
        b_ ("bypass", "Bypass", false) };

    const char* order[] = { "time", "feedback", "wow", "flutter", "drive", "lowCut", "highCut", "mix", "output" };
    const int kx[] = { 112, 290, 469, 656, 836, 1020, 1201, 1378, 1565 };
    const int ky[] = { 684, 677, 677, 681, 679, 679, 682, 679, 680 };
    const juce::Rectangle<int> boxes[] = { { 50, 748, 123, 37 }, { 229, 748, 122, 37 }, { 410, 748, 122, 37 },
                                           { 592, 748, 122, 37 }, { 774, 748, 123, 37 }, { 956, 748, 123, 37 },
                                           { 1138, 748, 123, 37 }, { 1320, 748, 123, 37 }, { 1500, 748, 122, 37 } };
    m.controls.push_back (ctl::knobTextBox ("time", kx[0], ky[0], 64, boxes[0]));
    m.controls.push_back (ctl::readout (0, "mtext", boxes[0]));
    for (int k = 1; k < 9; ++k)
        m.controls.push_back (ctl::knob (order[k], kx[k], ky[k], 64, boxes[k]));

    for (auto&& c : std::initializer_list<ControlSpec> {
             ctl::toggle ("sync", { 215, 506, 147, 43 }, juce::Colour (0xfff5c44a)),
             ctl::action (1, { 435, 506, 145, 43 }, juce::Colour (0xff2ec8ff)),                // TAP TEMPO
             ctl::stepper ("tempo", { 652, 517, 163, 20 }, { 652, 537, 163, 20 }, { 652, 517, 163, 40 }),
             ctl::toggle ("lowCutOn", { 887, 506, 144, 43 }, juce::Colour (0xff3bff7a)),
             ctl::toggle ("highCutOn", { 1095, 506, 144, 43 }, juce::Colour (0xff3bff7a)),
             ctl::toggle ("bypass", { 1312, 506, 146, 43 }, juce::Colour (0xffff3b3b)),
             ctl::display (C::Display::waveCompare, { 270, 240, 1132, 188 }),
             ctl::meter (C::MeterSource::inL,  { 87, 213, 22, 228 }),
             ctl::meter (C::MeterSource::inR,  { 137, 213, 22, 228 }),
             ctl::meter (C::MeterSource::outL, { 1513, 213, 22, 228 }),
             ctl::meter (C::MeterSource::outR, { 1563, 213, 22, 228 }) })
        m.controls.push_back (c);

    m.create = [] { return std::unique_ptr<ModuleBase> (new TapeDelay()); };
    return m;
}
} // namespace hem
