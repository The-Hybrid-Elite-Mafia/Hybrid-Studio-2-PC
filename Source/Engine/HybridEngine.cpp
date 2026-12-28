#include "HybridEngine.h"

#include <cmath>

namespace hem
{
namespace
{
    inline float dbToGain (float db) noexcept { return db <= -59.9f ? 0.0f : std::pow (10.0f, db * 0.05f); }

    constexpr const char* kPatternTag = "PATTERN";
    constexpr const char* kMidiMapTag = "MIDIMAP";
    constexpr const char* kEngineTag  = "HEMENGINE";
}

//==============================================================================
HybridEngine::HybridEngine()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "HEMSTATE", createParameterLayout())
{
    emptySample = new SampleData();
    samplePool.add (emptySample);

    for (int i = 0; i < kNumLanes; ++i)
    {
        lanes[(size_t) i].current = emptySample;
        messageLaneSample[(size_t) i] = emptySample;
        pendingSample[(size_t) i].store (nullptr);
        pattern[(size_t) i].store (0u);
    }

    for (auto& slot : ccMap)
        slot.store (-1);

    for (auto* p : getParameters())
        if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (p))
            parameterList.add (ranged);

    cacheParameterPointers();
    rack.create (apvts);
    sunoFix.bind (apvts);
    beatForge.bind (apvts);
    eqCache.fill (std::numeric_limits<float>::quiet_NaN());
}

HybridEngine::~HybridEngine()
{
    for (auto& v : voices) v.sample = nullptr;
    for (auto& l : lanes)  l.current = nullptr;
}

void HybridEngine::cacheParameterPointers()
{
    auto get = [this] (const juce::String& id)
    {
        auto* p = apvts.getRawParameterValue (id);
        jassert (p != nullptr);
        return p;
    };

    for (int i = 0; i < kNumLanes; ++i)
        laneParams[(size_t) i] = { get (pid::laneGain (i)), get (pid::lanePan (i)), get (pid::laneTune (i)),
                                   get (pid::laneMute (i)), get (pid::laneSolo (i)), get (pid::laneChoke (i)),
                                   get (pid::laneMode (i)) };

    pPlay = get (pid::play); pBpm = get (pid::bpm); pSwing = get (pid::swing); pLoop = get (pid::loop);
    auto glide = [this, &get] (const juce::String& id)
    {
        const auto& range = apvts.getParameter (id)->getNormalisableRange();
        return masterSmooth.add (get (id), true, range.start, range.end);
    };
    pEqLowF = glide (pid::eqLowFreq); pEqLowG = glide (pid::eqLowGain);
    pEqM1F = glide (pid::eqMid1Freq); pEqM1G = glide (pid::eqMid1Gain); pEqM1Q = glide (pid::eqMid1Q);
    pEqM2F = glide (pid::eqMid2Freq); pEqM2G = glide (pid::eqMid2Gain); pEqM2Q = glide (pid::eqMid2Q);
    pEqHiF = glide (pid::eqHighFreq); pEqHiG = glide (pid::eqHighGain); pEqBypass = get (pid::eqBypass);
    pCompThr = glide (pid::compThresh); pCompRatio = glide (pid::compRatio); pCompAtk = glide (pid::compAttack);
    pCompRel = glide (pid::compRelease); pCompKnee = glide (pid::compKnee); pCompMakeup = glide (pid::compMakeup);
    pCompMix = glide (pid::compMix); pCompBypass = get (pid::compBypass);
    pDrive = get (pid::masterDrive); pLimCeil = get (pid::limCeiling); pLimRel = get (pid::limRelease);
    pLimBypass = get (pid::limBypass);
    pClipOn = get (pid::clipEnable); pClipMode = get (pid::clipMode); pClipDrive = get (pid::clipDrive);
    pClipCeil = get (pid::clipCeiling); pClipOs = get (pid::clipOversampling);
}

//==============================================================================
// PREPARE: every allocation the audio thread will ever touch happens here.
//==============================================================================
void HybridEngine::prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock)
{
    currentSampleRate = sampleRate > 0 ? sampleRate : 44100.0;
    maxBlock = juce::jmax (64, maximumExpectedSamplesPerBlock);
    fadeSamples = juce::jmax (1, (int) std::lround (kFadeMs * 0.001 * currentSampleRate));

    laneBus.setSize (2 * kNumLanes, maxBlock, false, true, false);
    masterBus.setSize (2, maxBlock, false, true, false);
    for (int ch = 0; ch < 2 * kNumLanes; ++ch)
        laneChannelPtrs[(size_t) ch] = laneBus.getWritePointer (ch);

    for (auto& lane : lanes)
    {
        lane.gainL.reset (currentSampleRate, 0.02);
        lane.gainR.reset (currentSampleRate, 0.02);
        lane.stemActive = false;
        lane.stemFade = 1.0f;
        lane.stemFadeStep = 0.0f;
    }

    for (auto& v : voices)
    {
        v.active = false;
        v.sample = nullptr;
    }

    for (auto& ch : eqState)
        for (auto& s : ch)
            s.reset();
    eqCache.fill (std::numeric_limits<float>::quiet_NaN());

    compressor.prepare (currentSampleRate);
    limiter.prepare (currentSampleRate, maxBlock);
    setLatencySamples (limiter.getLatencySamples());   // micro-clipper adds no buffering latency
    clipper.prepare (currentSampleRate, maxBlock);
    rack.prepare (currentSampleRate, maxBlock);
    sunoFix.prepare (currentSampleRate, maxBlock);
    beatForge.prepare (currentSampleRate, maxBlock);

    driveGain.reset (currentSampleRate, 0.02);
    driveGain.setCurrentAndTargetValue (dbToGain (pDrive->load()));

    laneGainsPrimed = false;   // the first block starts at the faders' real level: no fade-in on an export
    masterSmooth.prepare (currentSampleRate);

    scopeFifo.reset();
    wasPlaying = false;
    transportPos = 0;
    telemetry.sampleRate.store (currentSampleRate);
    updateMasterSettings();
}

void HybridEngine::releaseResources() {}

bool HybridEngine::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    return layouts.getMainInputChannelSet().isDisabled()
        && (out == juce::AudioChannelSet::stereo() || out == juce::AudioChannelSet::mono());
}

//==============================================================================
// PATTERN (lock-free bitmasks)
//==============================================================================
bool HybridEngine::getStep (int lane, int step) const noexcept
{
    return (pattern[(size_t) lane].load (std::memory_order_relaxed) >> step) & 1u;
}

void HybridEngine::setStep (int lane, int step, bool on) noexcept
{
    const auto bit = 1u << (juce::uint32) step;
    if (on) pattern[(size_t) lane].fetch_or (bit);
    else    pattern[(size_t) lane].fetch_and (~bit);
}

void HybridEngine::toggleStep (int lane, int step) noexcept { pattern[(size_t) lane].fetch_xor (1u << (juce::uint32) step); }
juce::uint32 HybridEngine::getLanePattern (int lane) const noexcept { return pattern[(size_t) lane].load(); }
void HybridEngine::setLanePattern (int lane, juce::uint32 bits) noexcept { pattern[(size_t) lane].store (bits); }
void HybridEngine::clearPattern() noexcept { for (auto& p : pattern) p.store (0u); }

//==============================================================================
// SAMPLE HANDOFF
//
// Invariant: the pool always holds one reference to every SampleData the audio
// thread could reach, so an audio-thread decrement can never reach zero, and
// destruction only ever happens in collectGarbage() on the message thread.
//
// Publish  (message): pending null -> p   (only when the slot is empty)
// Pick up  (audio)  : load p, take a reference, then CAS pending p -> null
// Collect  (message): free x only if pending != x AND refcount == 1 (pool only).
//   Because the audio thread takes its reference BEFORE clearing the slot, the
//   collector can never observe "not pending" and "refcount 1" for an object
//   the audio thread is about to use.
//==============================================================================
void HybridEngine::setLaneSample (int lane, SampleData::Ptr sample)
{
    JUCE_ASSERT_MESSAGE_THREAD
    jassert (juce::isPositiveAndBelow (lane, kNumLanes));

    if (sample == nullptr)
        sample = emptySample;

    samplePool.addIfNotAlreadyThere (sample.get());
    messageLaneSample[(size_t) lane] = sample;

    SampleData* expected = nullptr;
    if (pendingSample[(size_t) lane].compare_exchange_strong (expected, sample.get()))
        queuedSample[(size_t) lane] = nullptr;
    else
        queuedSample[(size_t) lane] = sample; // retried from collectGarbage()
}

SampleData::Ptr HybridEngine::getLaneSample (int lane) const
{
    return messageLaneSample[(size_t) lane];
}

void HybridEngine::collectGarbage()
{
    JUCE_ASSERT_MESSAGE_THREAD

    for (size_t lane = 0; lane < (size_t) kNumLanes; ++lane)
    {
        if (queuedSample[lane] != nullptr)
        {
            SampleData* expected = nullptr;
            if (pendingSample[lane].compare_exchange_strong (expected, queuedSample[lane].get()))
                queuedSample[lane] = nullptr;
        }
    }

    for (int i = samplePool.size(); --i >= 0;)
    {
        auto* obj = samplePool.getObjectPointerUnchecked (i);
        if (obj == emptySample.get())
            continue;

        bool isPending = false;
        for (auto& slot : pendingSample)
            isPending = isPending || slot.load() == obj;

        if (! isPending && obj->getReferenceCount() == 1)
            samplePool.remove (i);
    }
}

void HybridEngine::pickUpPendingSamples() noexcept
{
    for (int lane = 0; lane < kNumLanes; ++lane)
    {
        auto& slot = pendingSample[(size_t) lane];
        SampleData* p = slot.load();
        if (p == nullptr)
            continue;

        auto& state = lanes[(size_t) lane];
        fadeLaneVoices (lane);
        state.current = p;  // reference taken (atomic increment, no allocation)
        slot.compare_exchange_strong (p, nullptr);

        if (state.stemMode && wasPlaying && ! state.current->isEmpty())
        {
            // keep a newly loaded stem sample-aligned with the running transport
            state.stemPos = (double) (transportPos - kSequencerPreRoll) * laneRatio (lane, *state.current);
            state.stemActive = true;
            state.stemFade = 1.0f;
            state.stemFadeStep = 0.0f;
        }
        else if (state.stemMode)
        {
            state.stemActive = false;
        }
    }
}

//==============================================================================
// UI audition + MIDI learn
//==============================================================================
void HybridEngine::triggerLaneFromUI (int lane) noexcept
{
    if (! juce::isPositiveAndBelow (lane, kNumLanes))
        return;
    const auto scope = triggerFifo.write (1);
    if (scope.blockSize1 > 0) triggerLanes[(size_t) scope.startIndex1] = lane;
    if (scope.blockSize2 > 0) triggerLanes[(size_t) scope.startIndex2] = lane;
}

void HybridEngine::startMidiLearn (int parameterIndex) noexcept { midiLearnTarget.store (parameterIndex); }
void HybridEngine::cancelMidiLearn() noexcept { midiLearnTarget.store (-1); }

void HybridEngine::clearMidiMappingsFor (int parameterIndex) noexcept
{
    for (auto& slot : ccMap)
    {
        int expected = parameterIndex;
        slot.compare_exchange_strong (expected, -1);
    }
}

int HybridEngine::findMidiMappingFor (int parameterIndex) const noexcept
{
    for (size_t i = 0; i < ccMap.size(); ++i)
        if (ccMap[i].load() == parameterIndex)
            return (int) i;
    return -1;
}

void HybridEngine::dispatchMidiParameterChanges()
{
    JUCE_ASSERT_MESSAGE_THREAD
    const auto scope = ccFifo.read (ccFifo.getNumReady());

    auto apply = [this] (int start, int size)
    {
        for (int i = start; i < start + size; ++i)
        {
            const auto& e = ccEvents[(size_t) i];
            if (auto* p = parameterList[e.paramIndex])
            {
                p->beginChangeGesture();
                p->setValueNotifyingHost (e.value);
                p->endChangeGesture();
            }
        }
    };

    apply (scope.startIndex1, scope.blockSize1);
    apply (scope.startIndex2, scope.blockSize2);
}

int HybridEngine::getParameterIndex (const juce::String& paramID) const
{
    for (int i = 0; i < parameterList.size(); ++i)
        if (parameterList.getUnchecked (i)->getParameterID() == paramID)
            return i;
    return -1;
}

juce::ValueTree HybridEngine::getMidiMapState() const
{
    juce::ValueTree tree (kMidiMapTag);
    for (int i = 0; i < (int) ccMap.size(); ++i)
    {
        const int idx = ccMap[(size_t) i].load();
        if (idx >= 0 && idx < parameterList.size())
            tree.appendChild (juce::ValueTree ("MAP", { { "channel", i / 128 },
                                                        { "cc", i % 128 },
                                                        { "param", parameterList[idx]->getParameterID() } }), nullptr);
    }
    return tree;
}

void HybridEngine::setMidiMapState (const juce::ValueTree& tree)
{
    for (auto& slot : ccMap)
        slot.store (-1);

    for (const auto& child : tree)
    {
        const int ch = child["channel"], cc = child["cc"];
        const int idx = getParameterIndex (child["param"].toString());
        if (idx >= 0 && juce::isPositiveAndBelow (ch, 16) && juce::isPositiveAndBelow (cc, 128))
            ccMap[(size_t) (ch * 128 + cc)].store (idx);
    }
}

int HybridEngine::readScope (float* left, float* right, int maxFrames) noexcept
{
    const auto scope = scopeFifo.read (juce::jmin (maxFrames, scopeFifo.getNumReady()));
    auto copy = [&] (int src, int dst, int n)
    {
        if (n <= 0) return;
        juce::FloatVectorOperations::copy (left + dst,  scopeBuffer.getReadPointer (0, src), n);
        juce::FloatVectorOperations::copy (right + dst, scopeBuffer.getReadPointer (1, src), n);
    };
    copy (scope.startIndex1, 0, scope.blockSize1);
    copy (scope.startIndex2, scope.blockSize1, scope.blockSize2);
    return scope.blockSize1 + scope.blockSize2;
}

//==============================================================================
// STATE
//==============================================================================
juce::ValueTree HybridEngine::createStateTree()
{
    juce::ValueTree root (kEngineTag);
    root.appendChild (apvts.copyState(), nullptr);

    juce::ValueTree pat (kPatternTag);
    for (int i = 0; i < kNumLanes; ++i)
        pat.setProperty ("lane" + juce::String (i), juce::String::toHexString ((juce::int64) getLanePattern (i)), nullptr);
    root.appendChild (pat, nullptr);
    root.appendChild (getMidiMapState(), nullptr);
    root.appendChild (beatForge.getState(), nullptr);
    return root;
}

void HybridEngine::restoreStateTree (const juce::ValueTree& root)
{
    if (auto params = root.getChildWithName (apvts.state.getType()); params.isValid())
        apvts.replaceState (params);

    if (auto pat = root.getChildWithName (kPatternTag); pat.isValid())
        for (int i = 0; i < kNumLanes; ++i)
            setLanePattern (i, (juce::uint32) pat.getProperty ("lane" + juce::String (i), "0").toString().getHexValue64());

    if (auto map = root.getChildWithName (kMidiMapTag); map.isValid())
        setMidiMapState (map);

    beatForge.setState (root.getChildWithName ("BEATFORGE"));   // missing (older projects) = empty pattern

    reloadPluginFiles();
}

void HybridEngine::reloadPluginFiles()
{
    // non-parameter resources (e.g. Reference Match's reference file) reload from the restored tree
    for (int i = 1; i <= kNumModuleTypes; ++i)
        if (auto* m = rack.getModule (i))
            m->onStateRestored();
}

void HybridEngine::setNonRealtime (bool isNonRealtime) noexcept
{
    juce::AudioProcessor::setNonRealtime (isNonRealtime);
    for (int i = 1; i <= kNumModuleTypes; ++i)
        if (auto* m = rack.getModule (i))
            m->setOfflineRender (isNonRealtime);
}

void HybridEngine::getStateInformation (juce::MemoryBlock& dest)
{
    if (auto xml = createStateTree().createXml())
        copyXmlToBinary (*xml, dest);
}

void HybridEngine::setStateInformation (const void* data, int size)
{
    if (auto xml = getXmlFromBinary (data, size))
        restoreStateTree (juce::ValueTree::fromXml (*xml));
}

void HybridEngine::copyStateFrom (HybridEngine& other)
{
    JUCE_ASSERT_MESSAGE_THREAD
    restoreStateTree (other.createStateTree());
    for (int i = 0; i < kNumLanes; ++i)
        setLaneSample (i, other.getLaneSample (i));
}

//==============================================================================
// AUDIO THREAD
//==============================================================================
double HybridEngine::laneRatio (int lane, const SampleData& s) const noexcept
{
    const double semis = laneParams[(size_t) lane].tune->load (std::memory_order_relaxed);
    return std::exp2 (semis / 12.0) * s.getSourceRate() / currentSampleRate;
}

float HybridEngine::readCatmullRom (const SampleData& s, int channel, double pos) noexcept
{
    const int len = s.getNumFrames();
    const double fl = std::floor (pos);
    const int i = (int) fl;
    const float t = (float) (pos - fl);
    const float* d = s.getBuffer().getReadPointer (channel);

    auto at = [d, len] (int k) noexcept { return (k >= 0 && k < len) ? d[k] : 0.0f; };
    const float xm1 = at (i - 1), x0 = at (i), x1 = at (i + 1), x2 = at (i + 2);

    return x0 + 0.5f * t * (x1 - xm1 + t * (2.0f * xm1 - 5.0f * x0 + 4.0f * x1 - x2
                                            + t * (3.0f * (x0 - x1) + x2 - xm1)));
}

void HybridEngine::updateEqAndCompressor() noexcept
{
    const std::array<float, 10> now { pEqLowF->load(), pEqLowG->load(), pEqM1F->load(), pEqM1G->load(), pEqM1Q->load(),
                                      pEqM2F->load(),  pEqM2G->load(),  pEqM2Q->load(), pEqHiF->load(), pEqHiG->load() };
    if (now != eqCache)
    {
        eqCache = now;
        eqCoeffs[0] = BiquadCoeffs::lowShelf  (currentSampleRate, now[0], now[1]);
        eqCoeffs[1] = BiquadCoeffs::peak      (currentSampleRate, now[2], now[4], now[3]);
        eqCoeffs[2] = BiquadCoeffs::peak      (currentSampleRate, now[5], now[7], now[6]);
        eqCoeffs[3] = BiquadCoeffs::highShelf (currentSampleRate, now[8], now[9]);
    }

    BusCompressor::Settings cs;
    cs.thresholdDb = pCompThr->load();
    cs.ratio       = pCompRatio->load();
    cs.attackMs    = pCompAtk->load();
    cs.releaseMs   = pCompRel->load();
    cs.kneeDb      = pCompKnee->load();
    cs.makeupDb    = pCompMakeup->load();
    cs.mix         = pCompMix->load() * 0.01f;
    compressor.setSettings (cs);
}

void HybridEngine::updateMasterSettings() noexcept
{
    limiter.setCeilingDb (pLimCeil->load());
    limiter.setRelease (pLimRel->load());
    driveGain.setTargetValue (dbToGain (pDrive->load()));

    MicroClipper::Settings ms;
    ms.enabled = pClipOn->load() > 0.5f;
    ms.mode = pClipMode->load() > 0.5f ? MicroClipper::Mode::soft : MicroClipper::Mode::hard;
    ms.driveDb = pClipDrive->load();
    ms.ceilingDb = pClipCeil->load();
    ms.oversamplingIndex = (int) pClipOs->load();
    clipper.setSettings (ms);
}

void HybridEngine::fadeLaneVoices (int lane) noexcept
{
    for (auto& v : voices)
        if (v.active && v.lane == lane && ! v.fading)
        {
            v.fading = true;
            v.fadeStep = v.fadeGain / (float) fadeSamples;
        }
}

/** Stops a sounding STEM-lane audition. Returns false when there was none. */
bool HybridEngine::fadeAudition (int lane) noexcept
{
    bool sounding = false;
    for (const auto& v : voices)
        sounding = sounding || (v.active && v.lane == lane && ! v.fading);
    if (sounding) fadeLaneVoices (lane);
    return sounding;
}

void HybridEngine::fadeAllVoices() noexcept
{
    for (int lane = 0; lane < kNumLanes; ++lane)
        fadeLaneVoices (lane);
}

void HybridEngine::startVoice (const Event& e) noexcept
{
    auto& lane = lanes[(size_t) e.lane];
    if (lane.current == nullptr || lane.current->isEmpty())
        return;

    // mono-per-lane retrigger + choke groups, both with anti-click micro-fades
    fadeLaneVoices (e.lane);
    if (lane.choke > 0)
        for (int other = 0; other < kNumLanes; ++other)
            if (other != e.lane && lanes[(size_t) other].choke == lane.choke)
                fadeLaneVoices (other);

    Voice* target = nullptr;
    for (auto& v : voices)
        if (! v.active) { target = &v; break; }

    if (target == nullptr) // steal: oldest fading voice first, else oldest overall
    {
        for (auto& v : voices)
            if (v.fading && (target == nullptr || v.age < target->age)) target = &v;
        if (target == nullptr)
            for (auto& v : voices)
                if (target == nullptr || v.age < target->age) target = &v;
    }

    target->sample = lane.current;  // atomic increment only
    target->lane = e.lane;
    target->pos = e.startPos;
    target->inc = laneRatio (e.lane, *lane.current);
    target->fadeGain = 1.0f;
    target->fadeStep = 0.0f;
    target->fading = false;
    target->active = true;
    target->age = ++voiceAgeCounter;
}

void HybridEngine::renderVoices (int from, int to) noexcept
{
    if (to <= from)
        return;

    for (auto& v : voices)
    {
        if (! v.active)
            continue;

        const auto& s = *v.sample;
        const int len = s.getNumFrames();
        const bool stereo = s.getNumChannels() > 1;
        float* outL = laneBus.getWritePointer (2 * v.lane);
        float* outR = laneBus.getWritePointer (2 * v.lane + 1);

        for (int n = from; n < to; ++n)
        {
            if (v.pos >= (double) len + 2.0)
            {
                v.active = false;
                break;
            }

            const float l = readCatmullRom (s, 0, v.pos) * v.fadeGain;
            const float r = stereo ? readCatmullRom (s, 1, v.pos) * v.fadeGain : l;
            outL[n] += l;
            outR[n] += r;
            v.pos += v.inc;

            if (v.fading)
            {
                v.fadeGain -= v.fadeStep;
                if (v.fadeGain <= 0.0f)
                {
                    v.active = false;
                    break;
                }
            }
        }

        if (! v.active)
            v.sample = nullptr; // decrement only; the pool keeps the object alive
    }
}

juce::int64 HybridEngine::songLengthSamples() const noexcept
{
    double longest = 0.0;
    for (int lane = 0; lane < kNumLanes; ++lane)
    {
        const auto& st = lanes[(size_t) lane];
        if (! st.stemMode || st.current == nullptr || st.current->isEmpty())
            continue;
        const double ratio = laneRatio (lane, *st.current);
        if (ratio > 0.0)
            longest = juce::jmax (longest, ((double) st.current->getNumFrames() + 2.0) / ratio);
    }
    return longest > 0.0 ? (juce::int64) std::ceil (longest) + kSequencerPreRoll : 0;
}

void HybridEngine::restartTransport() noexcept
{
    transportPos = 0;
    nextStepBase = 0.0;
    nextStepIndex = 0;
    for (int lane = 0; lane < kNumLanes; ++lane)
    {
        auto& st = lanes[(size_t) lane];
        st.stemMode = laneParams[(size_t) lane].mode->load() > 0.5f;
        if (st.stemMode && st.current != nullptr && ! st.current->isEmpty())
        {
            st.stemPos = -(double) kSequencerPreRoll * laneRatio (lane, *st.current);
            st.stemActive = true;
            st.stemFade = 1.0f;
            st.stemFadeStep = 0.0f;
        }
    }
}

void HybridEngine::renderStems (int numSamples) noexcept
{
    for (int lane = 0; lane < kNumLanes; ++lane)
    {
        auto& st = lanes[(size_t) lane];
        if (! st.stemActive || st.current == nullptr || st.current->isEmpty())
            continue;

        const auto& s = *st.current;
        const double ratio = laneRatio (lane, s);
        const double end = (double) s.getNumFrames() + 2.0;
        const bool stereo = s.getNumChannels() > 1;
        float* outL = laneBus.getWritePointer (2 * lane);
        float* outR = laneBus.getWritePointer (2 * lane + 1);

        for (int n = 0; n < numSamples; ++n)
        {
            if (st.stemPos >= end) { st.stemActive = false; break; }

            const float l = readCatmullRom (s, 0, st.stemPos) * st.stemFade;
            outL[n] += l;
            outR[n] += stereo ? readCatmullRom (s, 1, st.stemPos) * st.stemFade : l;
            st.stemPos += ratio;

            if (st.stemFadeStep > 0.0f)
            {
                st.stemFade -= st.stemFadeStep;
                if (st.stemFade <= 0.0f) { st.stemActive = false; break; }
            }
        }
    }
}

void HybridEngine::handleMidi (const juce::MidiBuffer& midi, int midiOffset, int numSamples, Event* events, int& count) noexcept
{
    for (const auto meta : midi)
    {
        const int pos = meta.samplePosition - midiOffset;
        if (pos < 0 || pos >= numSamples || meta.numBytes < 3)
            continue;

        const auto* d = meta.data;
        const int type = d[0] & 0xF0, channel = d[0] & 0x0F;

        if (type == 0x90 && d[2] > 0)
        {
            const int lane = d[1] - kMidiNoteBase;
            if (juce::isPositiveAndBelow (lane, kNumLanes) && ! lanes[(size_t) lane].stemMode && count < kMaxEventsPerChunk)
            {
                events[count++] = { pos, lane, 0.0 };
                telemetry.triggerFlash.publishMax (1.0f);
            }
        }
        else if (type == 0xB0)
        {
            const int slot = channel * 128 + d[1];
            int target = midiLearnTarget.load();
            if (target >= 0 && midiLearnTarget.compare_exchange_strong (target, -1))
            {
                clearMidiMappingsFor (target);  // bounded loop over fixed array, no allocation
                ccMap[(size_t) slot].store (target);
            }

            const int mapped = ccMap[(size_t) slot].load();
            if (mapped >= 0)
            {
                const auto w = ccFifo.write (1);
                const CcEvent ev { mapped, (float) d[2] / 127.0f };
                if (w.blockSize1 > 0) ccEvents[(size_t) w.startIndex1] = ev;
                else if (w.blockSize2 > 0) ccEvents[(size_t) w.startIndex2] = ev;
            }
        }
    }
}

int HybridEngine::collectSequencerEvents (Event* events, int count, juce::int64 chunkStart, int numSamples) noexcept
{
    const double stepLen = stepLengthSamples (currentSampleRate, juce::jlimit (40.0, 240.0, (double) pBpm->load()));
    const double swingOff = swingOffsetSamples (stepLen, juce::jlimit (50.0, 75.0, (double) pSwing->load()));
    const juce::int64 chunkEnd = chunkStart + numSamples;

    while (count <= kMaxEventsPerChunk - kNumLanes)
    {
        if (offlineTriggerLimit >= 0 && nextStepBase >= (double) offlineTriggerLimit)
            break;

        const double tau = nextStepBase + ((nextStepIndex & 1) != 0 ? swingOff : 0.0) + (double) kSequencerPreRoll;
        const auto m0 = (juce::int64) std::floor (tau) - 1;
        if (m0 >= chunkEnd)
            break;

        const int step = (int) (nextStepIndex % kNumSteps);
        telemetry.playStep.store (step, std::memory_order_relaxed);
        bool fired = false;

        for (int lane = 0; lane < kNumLanes; ++lane)
        {
            const auto& st = lanes[(size_t) lane];
            if (st.stemMode || st.current->isEmpty())
                continue;
            if (((pattern[(size_t) lane].load (std::memory_order_relaxed) >> step) & 1u) == 0)
                continue;

            const auto startAbs = juce::jmax (m0, chunkStart);
            events[count++] = { (int) (startAbs - chunkStart), lane,
                                ((double) startAbs - tau) * laneRatio (lane, *st.current) };
            fired = true;
        }

        if (fired)
            telemetry.triggerFlash.publishMax (1.0f);

        ++nextStepIndex;
        nextStepBase += stepLen;
    }

    return count;
}

void HybridEngine::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;

    const int total = buffer.getNumSamples();
    const int numCh = buffer.getNumChannels();
    buffer.clear();

    pickUpPendingSamples();
    updateMasterSettings();

    const bool playing = pPlay->load() > 0.5f;
    if (playing && ! wasPlaying)
    {
        for (int lane = 0; lane < kNumLanes; ++lane)
            if (lanes[(size_t) lane].stemMode)
                fadeAudition (lane);          // the stem itself starts now
        restartTransport();
    }
    else if (! playing && wasPlaying)
    {
        fadeAllVoices();
        for (auto& st : lanes)
            if (st.stemActive)
                st.stemFadeStep = 1.0f / (float) fadeSamples;
        telemetry.playStep.store (-1);
    }
    wasPlaying = playing;

    // LOOP: live playback only (an export renders the song once, tail included)
    const bool looping = playing && pLoop->load() > 0.5f && ! isNonRealtime();

    for (int done = 0; done < total;)
    {
        int n = juce::jmin (maxBlock, total - done);
        bool wrapAfter = false;
        if (looping)
        {
            const auto songEnd = songLengthSamples();
            if (songEnd > 0)
            {
                if (transportPos >= songEnd)
                    restartTransport();
                else if (transportPos + n >= songEnd)
                {
                    n = (int) (songEnd - transportPos);   // cut the chunk exactly at the song end
                    wrapAfter = true;
                }
            }
        }
        float* mL = masterBus.getWritePointer (0);
        float* mR = masterBus.getWritePointer (1);

        stemTapOffset = done;
        processChunk (mL, mR, n, transportPos, midi, done, playing);

        if (numCh >= 2)
        {
            juce::FloatVectorOperations::copy (buffer.getWritePointer (0, done), mL, n);
            juce::FloatVectorOperations::copy (buffer.getWritePointer (1, done), mR, n);
        }
        else if (numCh == 1)
        {
            auto* out = buffer.getWritePointer (0, done);
            for (int i = 0; i < n; ++i)
                out[i] = 0.5f * (mL[i] + mR[i]);
        }

        if (playing)
            transportPos += n;
        done += n;
        if (wrapAfter)
            restartTransport();
    }

    telemetry.transportSamples.store (transportPos, std::memory_order_relaxed);
}

void HybridEngine::processChunk (float* outL, float* outR, int numSamples, juce::int64 chunkStart,
                                 const juce::MidiBuffer& midi, int midiOffset, bool playing)
{
    juce::FloatVectorOperations::clear (outL, numSamples);
    juce::FloatVectorOperations::clear (outR, numSamples);
    for (int ch = 0; ch < laneBus.getNumChannels(); ++ch)
        juce::FloatVectorOperations::clear (laneBus.getWritePointer (ch), numSamples);

    // ---- lane parameter snapshot ----
    bool anySolo = false;
    for (const auto& lp : laneParams)
        anySolo = anySolo || lp.solo->load() > 0.5f;

    for (int lane = 0; lane < kNumLanes; ++lane)
    {
        auto& st = lanes[(size_t) lane];
        const auto& lp = laneParams[(size_t) lane];
        st.choke = (int) lp.choke->load();

        const bool stem = lp.mode->load() > 0.5f;
        if (stem != st.stemMode)
        {
            st.stemMode = stem;
            if (stem && playing && ! st.current->isEmpty())
            {
                fadeLaneVoices (lane);
                st.stemPos = (double) (chunkStart - kSequencerPreRoll) * laneRatio (lane, *st.current);
                st.stemActive = true; st.stemFade = 1.0f; st.stemFadeStep = 0.0f;
            }
            else if (! stem && st.stemActive)
            {
                st.stemFadeStep = 1.0f / (float) fadeSamples;
            }
        }

        const bool audible = lp.mute->load() < 0.5f && (! anySolo || lp.solo->load() > 0.5f);
        const float g = audible ? dbToGain (lp.gain->load()) : 0.0f;
        const float theta = (juce::jlimit (-1.0f, 1.0f, lp.pan->load()) + 1.0f) * juce::MathConstants<float>::pi * 0.25f;
        const float gl = g * juce::MathConstants<float>::sqrt2 * std::cos (theta);
        const float gr = g * juce::MathConstants<float>::sqrt2 * std::sin (theta);
        if (laneGainsPrimed)
        {
            st.gainL.setTargetValue (gl);
            st.gainR.setTargetValue (gr);
        }
        else
        {
            st.gainL.setCurrentAndTargetValue (gl);
            st.gainR.setCurrentAndTargetValue (gr);
        }
    }
    laneGainsPrimed = true;

    // ---- events: UI audition, MIDI, sequencer ----
    if (auditionStopRequest.exchange (false) && ! playing)
        fadeAllVoices();
    Event* events = eventScratch.data();
    int count = 0;

    {
        const auto r = triggerFifo.read (triggerFifo.getNumReady());
        auto take = [&] (int start, int size)
        {
            for (int i = start; i < start + size && count < kMaxEventsPerChunk; ++i)
            {
                const int lane = triggerLanes[(size_t) i];
                // On a STEM lane the sound can be the whole song part: a second click stops it.
                if (lanes[(size_t) lane].stemMode && fadeAudition (lane))
                    continue;
                events[count++] = { 0, lane, 0.0 };
            }
        };
        take (r.startIndex1, r.blockSize1);
        take (r.startIndex2, r.blockSize2);
    }

    handleMidi (midi, midiOffset, numSamples, events, count);

    if (playing)
        count = collectSequencerEvents (events, count, chunkStart, numSamples);

    // insertion sort by offset (stable, bounded, allocation-free)
    for (int i = 1; i < count; ++i)
    {
        const Event key = events[i];
        int j = i - 1;
        while (j >= 0 && events[j].offset > key.offset) { events[j + 1] = events[j]; --j; }
        events[j + 1] = key;
    }

    // ---- render voices segment-by-segment so chokes land on the exact sample ----
    int cursor = 0;
    for (int i = 0; i < count; ++i)
    {
        const int at = juce::jlimit (0, numSamples, events[i].offset);
        renderVoices (cursor, at);
        cursor = at;
        startVoice (events[i]);
    }
    renderVoices (cursor, numSamples);
    renderStems (numSamples);

    // ---- SUNO FIX: fixed-order repair on every lane, before the mixer ----
    sunoFix.process (laneChannelPtrs.data(), numSamples);

    if (stemTap != nullptr && stemTapOffset + numSamples <= stemTap->getNumSamples())
        for (int ch = 0; ch < 2 * kNumLanes && ch < stemTap->getNumChannels(); ++ch)
            juce::FloatVectorOperations::copy (stemTap->getWritePointer (ch, stemTapOffset), laneBus.getReadPointer (ch), numSamples);

    // ---- lane mix ----
    for (int lane = 0; lane < kNumLanes; ++lane)
    {
        auto& st = lanes[(size_t) lane];
        const float* inL = laneBus.getReadPointer (2 * lane);
        const float* inR = laneBus.getReadPointer (2 * lane + 1);
        float peak = 0.0f;

        if (! st.gainL.isSmoothing() && ! st.gainR.isSmoothing()
            && st.gainL.getCurrentValue() <= 0.0f && st.gainR.getCurrentValue() <= 0.0f)
            continue;

        for (int n = 0; n < numSamples; ++n)
        {
            const float l = inL[n] * st.gainL.getNextValue();
            const float r = inR[n] * st.gainR.getNextValue();
            outL[n] += l;
            outR[n] += r;
            peak = juce::jmax (peak, std::abs (l), std::abs (r));
        }
        telemetry.lanePeak[(size_t) lane].publishMax (peak);
    }

    // ---- BEAT FORGE: synthesized tracks join the mix here (same timeline as the stems, SUNO FIX latency included) ----
    beatForge.process (outL, outR, numSamples, playing, chunkStart - kSequencerPreRoll - sunoFix.getActiveLatency(),
                       (double) pBpm->load(), (double) pSwing->load());

    // ---- master bus ----
    {
        const auto rl = juce::FloatVectorOperations::findMinAndMax (outL, numSamples);
        const auto rr = juce::FloatVectorOperations::findMinAndMax (outR, numSamples);
        telemetry.inPeakL.publishMax (juce::jmax (std::abs (rl.getStart()), std::abs (rl.getEnd())));
        telemetry.inPeakR.publishMax (juce::jmax (std::abs (rr.getStart()), std::abs (rr.getEnd())));
    }

    // master insert rack (8 slots), before the master EQ
    rack.process (outL, outR, numSamples);

    const bool eqOn = pEqBypass->load() < 0.5f, compOn = pCompBypass->load() < 0.5f;
    masterSmooth.run (numSamples, [&] (int start, int length)
    {
        updateEqAndCompressor();
        if (eqOn)
        {
            for (int n = start; n < start + length; ++n)
            {
                float l = outL[n], r = outR[n];
                for (size_t b = 0; b < eqCoeffs.size(); ++b)
                {
                    l = eqState[0][b].process (eqCoeffs[b], l);
                    r = eqState[1][b].process (eqCoeffs[b], r);
                }
                outL[n] = l;
                outR[n] = r;
            }
        }
        if (compOn)
            telemetry.compGrDb.publishMax (compressor.process (outL + start, outR + start, length));
    });

    for (int n = 0; n < numSamples; ++n)
    {
        const float g = driveGain.getNextValue();
        outL[n] *= g;
        outR[n] *= g;
    }

    telemetry.limGrDb.publishMax (limiter.process (outL, outR, numSamples, pLimBypass->load() > 0.5f));

    // 1Fs micro-clipper: final stage before the output
    telemetry.clipDb.publishMax (clipper.process (outL, outR, numSamples));

    // ---- output telemetry ----
    float pl = 0.0f, pr = 0.0f;
    double sumL = 0.0, sumR = 0.0;
    for (int n = 0; n < numSamples; ++n)
    {
        pl = juce::jmax (pl, std::abs (outL[n]));
        pr = juce::jmax (pr, std::abs (outR[n]));
        sumL += (double) outL[n] * outL[n];
        sumR += (double) outR[n] * outR[n];
    }
    telemetry.outPeakL.publishMax (pl);
    telemetry.outPeakR.publishMax (pr);
    telemetry.outRms.publishMax ((float) std::sqrt (juce::jmax (sumL, sumR) / juce::jmax (1, numSamples)));

    const auto w = scopeFifo.write (numSamples); // drops what does not fit; never blocks
    auto push = [&] (int dst, int src, int n)
    {
        if (n <= 0) return;
        juce::FloatVectorOperations::copy (scopeBuffer.getWritePointer (0, dst), outL + src, n);
        juce::FloatVectorOperations::copy (scopeBuffer.getWritePointer (1, dst), outR + src, n);
    };
    push (w.startIndex1, 0, w.blockSize1);
    push (w.startIndex2, w.blockSize1, w.blockSize2);
}
} // namespace hem
