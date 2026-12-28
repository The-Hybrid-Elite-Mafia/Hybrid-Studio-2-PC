#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
/**
    Delta monitor: hear exactly what the processing in the master rack adds or removes.

      DRY SOURCE       : any earlier point of the rack (Rack Input = before slot 1, or after slot N).
      PROCESSED SOURCE : this slot's input (everything before the monitor) or after slot N.
                         A point at or after the monitor's own slot is not available yet in the
                         block, so it falls back to this slot's input.
      AUTO ALIGN       : the dry signal is delayed by the latency the rack modules in between report
                         (exact, sample accurate); DELAY TRIM adds -10..+10 ms on top (negative values
                         delay the processed side instead), with fractional (linear) interpolation.
      delta = processed - aligned dry.
      SOLO PROCESSED / DRY / DELTA picks what is heard, times MONITOR GAIN.
      Export (offline render) always passes the input through untouched: monitoring never reaches a bounce.
      Outside the rack (no taps) dry = processed = input, so the delta is silence.

    Peak cells: 0/1 dry L/R, 2/3 processed L/R, 4/5 delta L/R.
    State: 0/1/2 dry / processed / delta level (dBFS, 20 dB/s fall), 3 dry-vs-processed correlation,
           4 delta activity (0..1), 5 alignment in use (samples, + = dry delayed).
    Aux (display): 0 dry mono, 1 processed mono, 2 delta mono, 3 unused.
*/
class DeltaMonitor final : public ModuleBase
{
public:
    DeltaMonitor() { setAuxChannels (4); }

    juce::String getText (int) const override
    {
        const int d = (int) std::lround (telemetry.state[5].load());
        return "ALIGN  " + juce::String (d) + " smp  ("
             + juce::String (sampleRate > 0.0 ? 1000.0 * d / sampleRate : 0.0, 2) + " ms)";
    }

protected:
    void bind (const Getter& get) override
    {
        pSolo = get ("solo"); pGain = get ("monitorGain"); pTrim = get ("delayTrim");
        pDry = get ("drySource"); pProc = get ("processedSource"); pAuto = get ("autoAlign");
    }

    void prepare (double fs, int maxBlockSize) override
    {
        const int maxDelay = (int) std::ceil (0.5 * fs);
        for (auto& d : dryDelay) d.prepare (maxDelay);
        for (auto& d : procDelay) d.prepare (maxDelay);
        aux.setSize (4, maxBlockSize, false, true, false);
        smoothCoeff = (float) std::exp (-1.0 / (0.05 * fs));
        corrLeak = std::exp (-1.0 / (0.3 * fs));
        fallPerSecondDb = 20.0f;
    }

    void reset() noexcept override
    {
        for (auto& d : dryDelay) d.reset();
        for (auto& d : procDelay) d.reset();
        delaySm = -1.0e9f;
        gainSm = -1.0f;
        sDP = sDD = sPP = 0.0;
        levelDb.fill (-120.0f);
    }

    void process (float* L, float* R, int n) noexcept override
    {
        // --- choose the two rack points ---
        const float* dryL = L; const float* dryR = R; const float* prL = L; const float* prR = R;
        int autoDelay = 0;
        if (rackTaps != nullptr)
        {
            const int slot = rackTaps->slot;
            const int dk = juce::jlimit (0, slot, (int) std::lround (pDry->load()));
            int pk = (int) std::lround (pProc->load());     // 0 = this slot's input, k = after slot k
            pk = (pk == 0 || pk > slot) ? slot : pk;
            dryL = rackTaps->left[(size_t) dk] + sliceStart;  dryR = rackTaps->right[(size_t) dk] + sliceStart;
            prL  = rackTaps->left[(size_t) pk] + sliceStart;  prR  = rackTaps->right[(size_t) pk] + sliceStart;
            autoDelay = rackTaps->latency[(size_t) pk] - rackTaps->latency[(size_t) dk];
        }
        const bool autoOn = pAuto->load() > 0.5f;
        const float target = (float) (autoOn ? autoDelay : 0) + pTrim->load() * 0.001f * (float) sampleRate;
        const float maxD = (float) (dryDelay[0].size - 4);
        if (delaySm < -1.0e8f) delaySm = target;

        const int solo = juce::jlimit (0, 2, (int) std::lround (pSolo->load()));
        const float gainTarget = dsp::dbToGain (pGain->load());
        if (gainSm < 0.0f) gainSm = gainTarget;
        const bool passThrough = isOfflineRender();

        float* aDry = aux.getWritePointer (0); float* aPro = aux.getWritePointer (1);
        float* aDel = aux.getWritePointer (2); float* aNil = aux.getWritePointer (3);
        std::array<float, 6> pk6 {};
        for (int i = 0; i < n; ++i)
        {
            delaySm = target + (delaySm - target) * smoothCoeff;
            gainSm = gainTarget + (gainSm - gainTarget) * smoothCoeff;
            const float dD = juce::jlimit (0.0f, maxD, delaySm), dP = juce::jlimit (0.0f, maxD, -delaySm);

            dryDelay[0].push (dryL[i]); dryDelay[1].push (dryR[i]);
            procDelay[0].push (prL[i]); procDelay[1].push (prR[i]);
            const float dl = dryDelay[0].tapFrac (dD), dr = dryDelay[1].tapFrac (dD);
            const float pl = procDelay[0].tapFrac (dP), pr = procDelay[1].tapFrac (dP);
            const float el = pl - dl, er = pr - dr;

            pk6[0] = juce::jmax (pk6[0], std::abs (dl)); pk6[1] = juce::jmax (pk6[1], std::abs (dr));
            pk6[2] = juce::jmax (pk6[2], std::abs (pl)); pk6[3] = juce::jmax (pk6[3], std::abs (pr));
            pk6[4] = juce::jmax (pk6[4], std::abs (el)); pk6[5] = juce::jmax (pk6[5], std::abs (er));

            const double dm = 0.5 * (dl + dr), pm = 0.5 * (pl + pr);
            sDP = sDP * corrLeak + dm * pm; sDD = sDD * corrLeak + dm * dm; sPP = sPP * corrLeak + pm * pm;

            aDry[i] = (float) dm; aPro[i] = (float) pm; aDel[i] = 0.5f * (el + er); aNil[i] = 0.0f;

            if (! passThrough)
            {
                const float ol = solo == 0 ? pl : (solo == 1 ? dl : el);
                const float orr = solo == 0 ? pr : (solo == 1 ? dr : er);
                L[i] = ol * gainSm;
                R[i] = orr * gainSm;
            }
        }

        for (int c = 0; c < 6; ++c) telemetry.peak[(size_t) c].publishMax (pk6[(size_t) c]);
        const float fall = fallPerSecondDb * (float) n / (float) sampleRate;
        for (int k = 0; k < 3; ++k)
        {
            const float db = dsp::gainToDb (juce::jmax (pk6[(size_t) (2 * k)], pk6[(size_t) (2 * k + 1)]));
            levelDb[(size_t) k] = juce::jmax (juce::jmax (-120.0f, db), levelDb[(size_t) k] - fall);
            telemetry.state[(size_t) k].store (levelDb[(size_t) k]);
        }
        const double den = std::sqrt (sDD * sPP);
        telemetry.state[3].store (den > 1.0e-12 ? (float) juce::jlimit (-1.0, 1.0, sDP / den) : 0.0f);
        telemetry.state[4].store (juce::jlimit (0.0f, 1.0f, (levelDb[2] + 60.0f) / 48.0f));
        telemetry.state[5].store (delaySm);

        const float* chans[4] = { aDry, aPro, aDel, aNil };
        pushAux (chans, n);
    }

private:
    SmoothParam* pSolo = nullptr; SmoothParam* pGain = nullptr; SmoothParam* pTrim = nullptr;
    SmoothParam* pDry = nullptr;  SmoothParam* pProc = nullptr; SmoothParam* pAuto = nullptr;
    std::array<dsp::DelayLine, 2> dryDelay, procDelay;
    juce::AudioBuffer<float> aux;
    float smoothCoeff = 0.0f, delaySm = -1.0e9f, gainSm = -1.0f, fallPerSecondDb = 20.0f;
    double corrLeak = 0.0, sDP = 0.0, sDD = 0.0, sPP = 0.0;
    std::array<float, 3> levelDb {};
};
}

ModuleInfo makeDeltaMonitor()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 31; m.key = "m31"; m.name = "Delta Monitor";
    m.plate = "31-Delta-Monitor-Original-Faceplate.png";
    juce::StringArray dry { "Rack Input" }, proc { "This Slot's Input" };
    for (int s = 1; s < kRackSlots; ++s)
    {
        dry.add ("After Slot " + juce::String (s));
        proc.add ("After Slot " + juce::String (s));
    }
    m.params = {
        c ("solo", "Solo", { "Processed", "Dry", "Delta" }, 0),
        f ("monitorGain", "Monitor Gain", -24.0f, 24.0f, 0.0f, U::db),
        f ("delayTrim", "Delay Trim", -10.0f, 10.0f, 0.0f, U::ms),
        c ("drySource", "Dry Source", dry, 0),
        c ("processedSource", "Processed Source", proc, 0),
        b_ ("autoAlign", "Auto Align", true),
        b_ ("bypass", "Bypass", false) };
    const auto amber = juce::Colour (0xffff8a1e);
    m.controls = {
        ctl::display (C::Display::deltaView, { 288, 203, 824, 280 }),
        ctl::meter (C::MeterSource::peakCell, { 84, 222, 33, 232 }, 0),
        ctl::meter (C::MeterSource::peakCell, { 140, 222, 33, 232 }, 1),
        ctl::meter (C::MeterSource::peakCell, { 1173, 222, 33, 232 }, 2),
        ctl::meter (C::MeterSource::peakCell, { 1229, 222, 33, 232 }, 3),
        ctl::meter (C::MeterSource::peakCell, { 1338, 222, 29, 232 }, 4),
        ctl::meter (C::MeterSource::peakCell, { 1393, 222, 29, 232 }, 5),
        ctl::display (C::Display::correlationCell, { 1495, 213, 82, 252 }, 3),
        ctl::readout (0, "dbfs", { 71, 475, 118, 29 }),
        ctl::readout (1, "dbfs", { 1160, 475, 116, 30 }),
        ctl::readout (2, "dbfs", { 1326, 475, 110, 29 }),
        ctl::readout (3, "corrcell", { 1489, 475, 115, 29 }),
        ctl::knob ("monitorGain", 224, 653, 84, { 130, 726, 179, 36 }),
        ctl::knob ("delayTrim", 1447, 651, 84, { 1361, 726, 179, 36 }),
        ctl::radio ("solo", 0, { 447, 597, 216, 112 }, amber),
        ctl::radio ("solo", 1, { 722, 597, 226, 112 }, amber),
        ctl::radio ("solo", 2, { 1007, 597, 226, 112 }, juce::Colour (0xff3bff8a)),
        ctl::combo ("drySource", { 352, 832, 300, 46 }),
        ctl::toggleWithState ("autoAlign", { 734, 833, 196, 45 }, { 770, 840, 124, 31 }),
        ctl::combo ("processedSource", { 1018, 832, 299, 46 }),
        ctl::led (4, 1505, 848, 22, juce::Colour (0xff3bff8a)) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new DeltaMonitor()); };
    return m;
}
} // namespace hem
