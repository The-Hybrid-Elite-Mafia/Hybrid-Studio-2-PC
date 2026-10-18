#include "BeatForgeEngine.h"

namespace hem::beatforge
{
using namespace dsp;

//==============================================================================
struct BeatForgeEngine::Voices
{
    std::array<KickVoice, 3> kick;
    std::array<SnareVoice, 4> snare;
    std::array<HatVoice, 4> hats;
    std::array<PercVoice, 6> perc;
    BassVoice bass;
    std::array<KeysVoice, 8> keys;
    LeadVoice lead;
    std::array<PadVoice, 8> pad;

    template <class Fn> void forEach (Fn&& fn)
    {
        for (auto& v : kick) fn (v);
        for (auto& v : snare) fn (v);
        for (auto& v : hats) fn (v);
        for (auto& v : perc) fn (v);
        fn (bass);
        for (auto& v : keys) fn (v);
        fn (lead);
        for (auto& v : pad) fn (v);
    }
};

namespace
{
    /** A free voice, else the oldest one (it restarts from its current level: no hard jump). */
    template <class Arr>
    auto& pickVoice (Arr& pool, uint64_t& age) noexcept
    {
        auto* best = &pool[0];
        for (auto& v : pool)
        {
            if (! v.on) { best = &v; break; }
            if (v.age < best->age) best = &v;
        }
        best->age = ++age;
        return *best;
    }

    /** Polyphonic: re-use the voice already playing this pitch. */
    template <class Arr>
    auto& pickPoly (Arr& pool, int pitch, uint64_t& age) noexcept
    {
        for (auto& v : pool)
            if (v.on && v.note == pitch) { v.age = ++age; return v; }
        return pickVoice (pool, age);
    }

    inline float dbToGain (float db) noexcept { return db <= -59.9f ? 0.0f : std::pow (10.0f, db * 0.05f); }
}

//==============================================================================
/** Send effects: an 8-line feedback-delay-network reverb and a tempo-synced ping-pong delay. */
struct BeatForgeEngine::Fx
{
    static constexpr int kLines = 8;
    double sr = 48000.0;

    // ---- reverb ----
    std::array<std::vector<float>, kLines> line;
    std::array<int, kLines> len {}, pos {};
    std::array<float, kLines> gain {}, lp {};
    std::array<std::vector<float>, 4> ap;     // input diffusers (2 per side)
    std::array<int, 4> apLen {}, apPos {};
    std::vector<float> pre; int preLen = 1, prePos = 0;
    float damp = 0.5f;
    float lastSize = -1.0f, lastTone = -1.0f;

    // ---- delay ----
    std::vector<float> dl, dr;
    int dSize = 1, dPos = 0;
    juce::SmoothedValue<float> dTime;
    float fbL = 0, fbR = 0, hpL = 0, hpR = 0, hpXL = 0, hpXR = 0, lpL = 0, lpR = 0, lpCoef = 0.5f, hpCoef = 0.99f;

    void prepare (double rate)
    {
        sr = rate;
        static constexpr double ms[kLines] = { 31.7, 37.3, 41.9, 47.3, 53.9, 59.1, 67.7, 73.3 };
        for (int i = 0; i < kLines; ++i)
        {
            len[(size_t) i] = juce::jmax (8, (int) std::lround (ms[i] * 0.001 * sr));
            line[(size_t) i].assign ((size_t) len[(size_t) i], 0.0f);
            pos[(size_t) i] = 0; lp[(size_t) i] = 0.0f;
        }
        static constexpr double apMs[4] = { 4.7, 3.6, 4.3, 3.1 };
        for (int i = 0; i < 4; ++i)
        {
            apLen[(size_t) i] = juce::jmax (4, (int) std::lround (apMs[i] * 0.001 * sr));
            ap[(size_t) i].assign ((size_t) apLen[(size_t) i], 0.0f);
            apPos[(size_t) i] = 0;
        }
        preLen = juce::jmax (1, (int) std::lround (0.014 * sr));
        pre.assign ((size_t) preLen * 2, 0.0f); prePos = 0;
        lastSize = lastTone = -1.0f;

        dSize = juce::nextPowerOfTwo ((int) std::ceil (3.3 * sr));
        dl.assign ((size_t) dSize, 0.0f); dr.assign ((size_t) dSize, 0.0f); dPos = 0;
        dTime.reset (sr, 0.12);
        dTime.setCurrentAndTargetValue ((float) (0.3 * sr));
        fbL = fbR = hpL = hpR = hpXL = hpXR = lpL = lpR = 0.0f;
        lpCoef = (float) std::exp (-2.0 * dsp::kPi * 5500.0 / sr);
        hpCoef = (float) std::exp (-2.0 * dsp::kPi * 140.0 / sr);
    }

    void reset()
    {
        for (auto& l : line) std::fill (l.begin(), l.end(), 0.0f);
        for (auto& a : ap) std::fill (a.begin(), a.end(), 0.0f);
        std::fill (pre.begin(), pre.end(), 0.0f);
        std::fill (dl.begin(), dl.end(), 0.0f);
        std::fill (dr.begin(), dr.end(), 0.0f);
        lp.fill (0.0f);
        fbL = fbR = hpL = hpR = hpXL = hpXR = lpL = lpR = 0.0f;
    }

    void setReverb (float size01, float tone01) noexcept
    {
        if (std::abs (size01 - lastSize) < 1.0e-6f && std::abs (tone01 - lastTone) < 1.0e-6f) return;
        lastSize = size01; lastTone = tone01;
        const double rt60 = 0.5 + 6.5 * std::pow ((double) size01, 1.6);
        for (int i = 0; i < kLines; ++i)
            gain[(size_t) i] = (float) std::pow (10.0, -3.0 * (double) len[(size_t) i] / (rt60 * sr));
        const double fc = 1500.0 * std::exp2 (3.2 * (double) tone01);
        damp = (float) std::exp (-2.0 * dsp::kPi * fc / sr);
    }

    float allpass (int i, float x) noexcept
    {
        auto& buf = ap[(size_t) i];
        auto& p = apPos[(size_t) i];
        const float d = buf[(size_t) p];
        const float y = d - 0.6f * x;
        buf[(size_t) p] = x + 0.6f * y;
        if (++p >= apLen[(size_t) i]) p = 0;
        return y;
    }

    /** Adds the wet reverb of in (2 x n) to out. */
    void reverb (const float* inL, const float* inR, float* outL, float* outR, int n) noexcept
    {
        for (int s = 0; s < n; ++s)
        {
            // pre-delay
            const float pl = pre[(size_t) prePos], pr = pre[(size_t) (prePos + preLen)];
            pre[(size_t) prePos] = inL[s]; pre[(size_t) (prePos + preLen)] = inR[s];
            if (++prePos >= preLen) prePos = 0;
            const float xl = allpass (1, allpass (0, pl));
            const float xr = allpass (3, allpass (2, pr));

            std::array<float, kLines> y {};
            for (int i = 0; i < kLines; ++i)
            {
                const float v = line[(size_t) i][(size_t) pos[(size_t) i]];
                lp[(size_t) i] = v + damp * (lp[(size_t) i] - v);   // one-pole low-pass in the loop
                y[(size_t) i] = lp[(size_t) i];
            }
            // Hadamard mix (fast Walsh-Hadamard, 3 stages)
            std::array<float, kLines> h = y;
            for (int w = 1; w < kLines; w <<= 1)
                for (int i = 0; i < kLines; i += w << 1)
                    for (int j = i; j < i + w; ++j)
                    {
                        const float a = h[(size_t) j], b = h[(size_t) (j + w)];
                        h[(size_t) j] = a + b; h[(size_t) (j + w)] = a - b;
                    }
            for (int i = 0; i < kLines; ++i)
            {
                const float inj = (i < 4 ? xl : xr) * 0.5f;
                line[(size_t) i][(size_t) pos[(size_t) i]] = (h[(size_t) i] * 0.35355339f + inj) * gain[(size_t) i];
                if (++pos[(size_t) i] >= len[(size_t) i]) pos[(size_t) i] = 0;
            }
            outL[s] += 0.4f * (y[0] - y[2] + y[4] - y[6]);
            outR[s] += 0.4f * (y[1] - y[3] + y[5] - y[7]);
        }
    }

    /** Adds a ping-pong echo of in to out. timeSamples = echo spacing, fb = 0..0.95. */
    void delay (const float* inL, const float* inR, float* outL, float* outR, int n, float timeSamples, float fb) noexcept
    {
        dTime.setTargetValue (juce::jlimit (16.0f, (float) (dSize - 4), timeSamples));
        const int mask = dSize - 1;
        for (int s = 0; s < n; ++s)
        {
            const float t = dTime.getNextValue();
            double rp = (double) dPos - (double) t;
            while (rp < 0.0) rp += dSize;
            const int i0 = (int) rp; const float fr = (float) (rp - i0);
            const float yl = dl[(size_t) (i0 & mask)] + fr * (dl[(size_t) ((i0 + 1) & mask)] - dl[(size_t) (i0 & mask)]);
            const float yr = dr[(size_t) (i0 & mask)] + fr * (dr[(size_t) ((i0 + 1) & mask)] - dr[(size_t) (i0 & mask)]);
            // feedback tone: low-pass ~5.5 kHz, high-pass ~140 Hz
            lpL = yl + lpCoef * (lpL - yl); lpR = yr + lpCoef * (lpR - yr);
            hpL = hpCoef * (hpL + lpL - hpXL); hpXL = lpL;
            hpR = hpCoef * (hpR + lpR - hpXR); hpXR = lpR;
            dl[(size_t) dPos] = 0.5f * (inL[s] + inR[s]) + fb * hpR;   // left echo feeds the right line: ping-pong
            dr[(size_t) dPos] = fb * hpL;
            dPos = (dPos + 1) & mask;
            outL[s] += yl;
            outR[s] += yr;
        }
    }
};

//==============================================================================
BeatForgeEngine::BeatForgeEngine()
    : voices (std::make_unique<Voices>()), fx (std::make_unique<Fx>()), edit (std::make_unique<Pattern>())
{
    // publish an empty pattern so the audio thread always has a valid object
    handoff.writeBuffer() = *edit;
    handoff.publish();
    for (auto& h : trackHit) h.store (0);
}

BeatForgeEngine::~BeatForgeEngine() = default;

void BeatForgeEngine::bind (juce::AudioProcessorValueTreeState& apvts)
{
    auto get = [&apvts] (const juce::String& s)
    {
        auto* p = apvts.getRawParameterValue (s);
        jassert (p != nullptr);
        return p;
    };
    for (int t = 0; t < kTracks; ++t)
    {
        auto& p = tp[(size_t) t];
        p.level = get (id::level (t)); p.pan = get (id::pan (t)); p.mute = get (id::mute (t)); p.solo = get (id::solo (t));
        p.rev = get (id::rev (t)); p.dly = get (id::dly (t));
        p.type = typeChoices (t).isEmpty() ? nullptr : get (id::type (t));
        for (int k = 0; k < kKnobs; ++k) p.k[(size_t) k] = get (id::knob (t, k));
    }
    pOn = get (id::on); pMaster = get (id::master);
    pRevSize = get (id::revSize); pRevTone = get (id::revTone);
    pDlyTime = get (id::dlyTime); pDlyFb = get (id::dlyFb);
}

void BeatForgeEngine::prepare (double sampleRate, int block)
{
    sr = sampleRate > 0.0 ? sampleRate : 48000.0;
    maxBlock = juce::jmax (16, block);
    trackBuf.assign ((size_t) (2 * kTracks * maxBlock), 0.0f);
    revIn.assign ((size_t) (2 * maxBlock), 0.0f);
    dlyIn.assign ((size_t) (2 * maxBlock), 0.0f);
    masterRamp.assign ((size_t) maxBlock, 0.0f);
    voices->forEach ([this] (auto& v) { v.prepare (sr); v.on = false; v.gate = 0; v.resetChoke(); });
    fx->prepare (sr);
    for (int t = 0; t < kTracks; ++t)
        for (auto* s : { &gainL[(size_t) t], &gainR[(size_t) t], &sendRev[(size_t) t], &sendDly[(size_t) t] })
            s->reset (sr, 0.03);
    master.reset (sr, 0.03);
    snapMix();
    wasPlaying = false;
    playStep.store (-1.0f);
    auditionFifo.reset();
    jitter.seed (0x48454Du);
}

void BeatForgeEngine::updateMixTargets() noexcept
{
    bool anySolo = false;
    for (auto& p : tp) anySolo = anySolo || p.solo->load (std::memory_order_relaxed) > 0.5f;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto& p = tp[(size_t) t];
        const bool audible = isolated >= 0 ? (t == isolated)
                                           : (p.mute->load (std::memory_order_relaxed) < 0.5f && (! anySolo || p.solo->load (std::memory_order_relaxed) > 0.5f));
        const float g = audible ? dbToGain (p.level->load (std::memory_order_relaxed)) : 0.0f;
        const float theta = (juce::jlimit (-1.0f, 1.0f, p.pan->load (std::memory_order_relaxed)) + 1.0f) * juce::MathConstants<float>::pi * 0.25f;
        gainL[(size_t) t].setTargetValue (g * juce::MathConstants<float>::sqrt2 * std::cos (theta));
        gainR[(size_t) t].setTargetValue (g * juce::MathConstants<float>::sqrt2 * std::sin (theta));
        sendRev[(size_t) t].setTargetValue (audible ? p.rev->load (std::memory_order_relaxed) * 0.01f : 0.0f);
        sendDly[(size_t) t].setTargetValue (audible ? p.dly->load (std::memory_order_relaxed) * 0.01f : 0.0f);
    }
    master.setTargetValue (dbToGain (pMaster->load (std::memory_order_relaxed)));
}

void BeatForgeEngine::snapMix() noexcept
{
    if (pMaster == nullptr) return;   // not bound yet
    updateMixTargets();
    for (int t = 0; t < kTracks; ++t)
        for (auto* s : { &gainL[(size_t) t], &gainR[(size_t) t], &sendRev[(size_t) t], &sendDly[(size_t) t] })
            s->setCurrentAndTargetValue (s->getTargetValue());
    master.setCurrentAndTargetValue (master.getTargetValue());
}

//==============================================================================
void BeatForgeEngine::setPattern (const Pattern& p)
{
    JUCE_ASSERT_MESSAGE_THREAD
    if (&p != edit.get())
        *edit = p;
    edit->bars = juce::jlimit (1, kMaxBars, edit->bars);
    for (auto& t : edit->tracks) t.sort();
    handoff.writeBuffer() = *edit;
    handoff.publish();
}

juce::ValueTree BeatForgeEngine::getState() const
{
    juce::ValueTree t ("BEATFORGE");
    t.appendChild (patternToTree (*edit), nullptr);
    t.appendChild (metaTree.createCopy(), nullptr);
    return t;
}

void BeatForgeEngine::setState (const juce::ValueTree& t)
{
    auto p = std::make_unique<Pattern>();
    if (auto pt = t.getChildWithName ("BFPATTERN"); pt.isValid())
        patternFromTree (pt, *p);
    metaTree.removeAllProperties (nullptr);
    if (auto m = t.getChildWithName ("BFMETA"); m.isValid())
        metaTree.copyPropertiesFrom (m, nullptr);
    setPattern (*p);
}

void BeatForgeEngine::audition (int track, int pitch, int velocity) noexcept
{
    if (! juce::isPositiveAndBelow (track, kTracks)) return;
    const auto w = auditionFifo.write (1);
    const Event e { 0, track, 0, (unsigned char) juce::jlimit (0, 127, pitch), (unsigned char) juce::jlimit (1, 127, velocity) };
    if (w.blockSize1 > 0) auditionEvents[(size_t) w.startIndex1] = e;
    else if (w.blockSize2 > 0) auditionEvents[(size_t) w.startIndex2] = e;
}

//==============================================================================
void BeatForgeEngine::killAll() noexcept
{
    voices->forEach ([this] (auto& v) { if (v.on) v.startChoke (sr); v.gate = 0; });
}

void BeatForgeEngine::startNote (const Event& e) noexcept
{
    const float vel = std::pow ((float) e.velocity / 127.0f, 1.2f);
    const int t = e.track;
    const float* k = knob[(size_t) t].data();
    auto& V = *voices;
    switch (t)
    {
        case kick:  pickVoice (V.kick, ageCounter).start (e.pitch, vel, k); break;
        case snare: pickVoice (V.snare, ageCounter).start (e.pitch, vel, k); break;
        case hats:
        {
            if (e.pitch != drum::hatOpen)
                for (auto& h : V.hats) if (h.on && h.open) h.startChoke (sr);   // closed / pedal hat chokes the open one
            pickVoice (V.hats, ageCounter).start (e.pitch, vel, k, jitter.next() * k[4] * 0.006f);
            break;
        }
        case perc:  pickVoice (V.perc, ageCounter).start (e.pitch, vel, k, jitter.next() * k[4] * 0.008f); break;
        case bass:  V.bass.start (e.pitch, vel, k, type[(size_t) t], juce::jmax (1, e.gate)); break;
        case keys:  pickPoly (V.keys, e.pitch, ageCounter).start (e.pitch, vel, k, type[(size_t) t], juce::jmax (1, e.gate)); break;
        case lead:  V.lead.start (e.pitch, vel, k, type[(size_t) t], juce::jmax (1, e.gate)); break;
        case pad:
        {
            // re-use the voice already holding this pitch (matched by frequency)
            dsp::PadVoice* target = nullptr;
            const float f = dsp::midiHz ((float) e.pitch);
            for (auto& p : V.pad) if (p.on && std::abs (p.f - f) < 0.01f) { target = &p; break; }
            if (target == nullptr) target = &pickVoice (V.pad, ageCounter);
            target->start (e.pitch, vel, k, type[(size_t) t], juce::jmax (1, e.gate), 0.5f + 0.5f * jitter.next());
            break;
        }
        default: break;
    }
    trackHit[(size_t) t].fetch_add (1, std::memory_order_relaxed);
}

void BeatForgeEngine::renderTracks (int from, int to) noexcept
{
    if (to <= from) return;
    const int n = to - from;
    auto bufL = [this, from] (int t) { return trackBuf.data() + (size_t) (2 * t) * (size_t) maxBlock + (size_t) from; };
    auto bufR = [this, from] (int t) { return trackBuf.data() + (size_t) (2 * t + 1) * (size_t) maxBlock + (size_t) from; };
    auto& V = *voices;
    for (auto& v : V.kick)  if (v.on) v.render (bufL (kick), bufR (kick), n);
    for (auto& v : V.snare) if (v.on) v.render (bufL (snare), bufR (snare), n);
    for (auto& v : V.hats)  if (v.on) v.render (bufL (hats), bufR (hats), n);
    for (auto& v : V.perc)  if (v.on) v.render (bufL (perc), bufR (perc), n);
    if (V.bass.on) V.bass.render (bufL (bass), bufR (bass), n);
    for (auto& v : V.keys)  if (v.on) v.render (bufL (keys), bufR (keys), n);
    if (V.lead.on) V.lead.render (bufL (lead), bufR (lead), n);
    for (auto& v : V.pad)   if (v.on) v.render (bufL (pad), bufR (pad), n);
}

void BeatForgeEngine::process (float* outL, float* outR, int numSamples, bool transportPlaying, juce::int64 songPos,
                               double bpm, double swingPercent) noexcept
{
    const bool on = pOn == nullptr || pOn->load (std::memory_order_relaxed) > 0.5f;
    if (! on || numSamples <= 0)
    {
        if (wasOn) { voices->forEach ([] (auto& v) { v.on = false; v.gate = 0; v.resetChoke(); }); fx->reset(); }
        wasOn = false;
        auditionFifo.reset();
        playStep.store (-1.0f, std::memory_order_relaxed);
        return;
    }
    if (! wasOn) snapMix();   // switched (back) on: start at the set levels, no fade-in that swallows the first hit
    wasOn = true;
    numSamples = juce::jmin (numSamples, maxBlock);

    if (handoff.update() || playing == nullptr)
        playing = &handoff.read();

    for (int t = 0; t < kTracks; ++t)
    {
        for (int k = 0; k < kKnobs; ++k)
            knob[(size_t) t][(size_t) k] = tp[(size_t) t].k[(size_t) k]->load (std::memory_order_relaxed);
        type[(size_t) t] = tp[(size_t) t].type != nullptr ? (int) tp[(size_t) t].type->load (std::memory_order_relaxed) : 0;
    }
    stepLen = stepSamples (sr, bpm);

    if (transportPlaying && ! wasPlaying)
        killAll();
    else if (! transportPlaying && wasPlaying)
    {
        auto& V = *voices;
        V.bass.release(); V.lead.release();
        for (auto& v : V.keys) v.release();
        for (auto& v : V.pad) v.release();
    }
    wasPlaying = transportPlaying;

    // ---- events ----
    int count = 0;
    {
        const auto r = auditionFifo.read (auditionFifo.getNumReady());
        auto take = [&] (int start, int size)
        {
            for (int i = start; i < start + size && count < kMaxEvents; ++i)
            {
                auto e = auditionEvents[(size_t) i];
                e.gate = (int) (0.35 * sr);
                events[(size_t) count++] = e;
            }
        };
        take (r.startIndex1, r.blockSize1);
        take (r.startIndex2, r.blockSize2);
    }

    const int patSteps = playing->lengthSteps();
    if (transportPlaying)
    {
        const double s0 = (double) songPos / stepLen, s1 = (double) (songPos + numSamples) / stepLen;
        playStep.store (s1 > 0.0 ? (float) std::fmod (juce::jmax (0.0, s0), (double) patSteps) : -1.0f, std::memory_order_relaxed);
        if (s1 > 0.0 && ! playing->isEmpty())
        {
            const double from = juce::jmax (0.0, s0);
            const double swing = juce::jlimit (0.0, 0.5, swingPercent / 50.0 - 1.0);
            const auto loop0 = (juce::int64) std::floor (from / patSteps);
            const auto loop1 = (juce::int64) std::floor ((s1 - 1.0e-9) / patSteps);
            for (auto loop = loop0; loop <= loop1; ++loop)
            {
                const double base = (double) loop * patSteps, lo = from - base, hi = s1 - base;
                for (int t = 0; t < kTracks; ++t)
                {
                    const auto& tn = playing->tracks[(size_t) t];
                    const auto first = std::lower_bound (tn.notes.begin(), tn.notes.begin() + tn.count, (float) (lo - 0.51),
                                                         [] (const Note& a, float v) { return a.start < v; });
                    for (auto it = first; it != tn.notes.begin() + tn.count && count < kMaxEvents; ++it)
                    {
                        if (it->start >= hi || it->start >= (float) patSteps) break;
                        const double r = std::round ((double) it->start);
                        const bool odd = std::abs ((double) it->start - r) < 0.2 && (((juce::int64) r) & 1) != 0;
                        const double eff = (double) it->start + (odd ? swing : 0.0);
                        if (eff < lo || eff >= hi) continue;
                        const int offset = juce::jlimit (0, numSamples - 1, (int) std::floor ((base + eff) * stepLen - (double) songPos));
                        events[(size_t) count++] = { offset, t, (int) juce::jmax (1.0, (double) it->length * stepLen), it->pitch, it->velocity };
                    }
                }
            }
        }
    }
    else
        playStep.store (-1.0f, std::memory_order_relaxed);

    for (int i = 1; i < count; ++i)   // insertion sort by offset (bounded, allocation-free)
    {
        const Event key = events[(size_t) i];
        int j = i - 1;
        while (j >= 0 && events[(size_t) j].offset > key.offset) { events[(size_t) j + 1] = events[(size_t) j]; --j; }
        events[(size_t) j + 1] = key;
    }

    // ---- render ----
    std::fill (trackBuf.begin(), trackBuf.end(), 0.0f);
    int cursor = 0;
    for (int i = 0; i < count; ++i)
    {
        const int at = juce::jlimit (0, numSamples, events[(size_t) i].offset);
        renderTracks (cursor, at);
        cursor = at;
        startNote (events[(size_t) i]);
    }
    renderTracks (cursor, numSamples);

    // ---- track mix + sends ----
    updateMixTargets();
    float* rl = revIn.data(); float* rr = revIn.data() + maxBlock;
    float* dlp = dlyIn.data(); float* drp = dlyIn.data() + maxBlock;
    std::fill (revIn.begin(), revIn.end(), 0.0f);
    std::fill (dlyIn.begin(), dlyIn.end(), 0.0f);
    float* mg = masterRamp.data();   // one master-gain ramp shared by every track and send
    for (int s = 0; s < numSamples; ++s) mg[s] = master.getNextValue();

    for (int t = 0; t < kTracks; ++t)
    {
        const float* L = trackBuf.data() + (size_t) (2 * t) * (size_t) maxBlock;
        const float* R = trackBuf.data() + (size_t) (2 * t + 1) * (size_t) maxBlock;
        float pk = 0.0f;
        for (int s = 0; s < numSamples; ++s)
        {
            const float l = L[s] * gainL[(size_t) t].getNextValue(), r = R[s] * gainR[(size_t) t].getNextValue();
            const float sr0 = sendRev[(size_t) t].getNextValue(), sd0 = sendDly[(size_t) t].getNextValue();
            const float m = mg[s];
            outL[s] += l * m; outR[s] += r * m;
            rl[s] += l * sr0 * m; rr[s] += r * sr0 * m;
            dlp[s] += l * sd0 * m; drp[s] += r * sd0 * m;
            pk = juce::jmax (pk, std::abs (l), std::abs (r));
        }
        trackPeak[(size_t) t].publishMax (pk);
    }

    // ---- send effects ----
    fx->setReverb (pRevSize->load (std::memory_order_relaxed) * 0.01f, pRevTone->load (std::memory_order_relaxed) * 0.01f);
    fx->reverb (rl, rr, outL, outR, numSamples);
    const float dTime = (float) (delaySteps ((int) pDlyTime->load (std::memory_order_relaxed)) * stepLen);
    fx->delay (dlp, drp, outL, outR, numSamples, dTime, pDlyFb->load (std::memory_order_relaxed) * 0.01f);
}
} // namespace hem::beatforge
