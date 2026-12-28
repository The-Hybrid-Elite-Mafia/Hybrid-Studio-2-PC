#include "SunoFixEditor.h"
#include "PartsArt.h"
#include "UI/PlateImages.h"
#include "IO/StemExport.h"

namespace hem
{
using namespace sunofix;

namespace
{
    constexpr const char* kPlateName = "32-Suno-Fix-Faceplate.png";
    constexpr const char* kStateNode = "SUNOFIX_ANALYSIS";

    /** CNC map of 32-Suno-Fix-Faceplate (1673 x 940 space; measured from the plate's pixels at 2x). */
    namespace geo
    {
        const juce::Rectangle<int> keyListen   { 103, 92, 227, 126 };
        const juce::Rectangle<int> laneBypass  { 1345, 92, 227, 126 };
        const juce::Rectangle<int> laneBar     { 396, 198, 886, 58 };
        const juce::Rectangle<int> screen      { 392, 306, 768, 234 };
        const juce::Rectangle<int> wells[3]    { { 375, 573, 176, 57 }, { 578, 573, 177, 57 }, { 783, 573, 175, 57 } };
        const juce::Rectangle<int> analysis    { 998, 570, 164, 64 };
        const juce::Rectangle<int> capture     { 1485, 296, 160, 72 };
        const juce::Rectangle<int> laneLock    { 1485, 383, 160, 72 };
        const juce::Rectangle<int> reset       { 1485, 470, 160, 73 };
        const juce::Rectangle<int> compare     { 1485, 558, 160, 74 };
        const juce::Rectangle<int> exportAll   { 44, 728, 164, 89 };
        const std::array<juce::Rectangle<int>, 4> meters { juce::Rectangle<int> { 96, 354, 34, 236 }, { 249, 354, 34, 236 },
                                                           { 1242, 354, 32, 236 }, { 1386, 354, 33, 236 } };
        constexpr int kMeterSegments = 16;
        const juce::Point<int> knobCentre[kNumStages] { { 330, 776 }, { 529, 776 }, { 726, 776 }, { 927, 776 },
                                                        { 1128, 776 }, { 1330, 776 }, { 1536, 775 } };
        constexpr int kKnobRadius = 84;   // covers the painted body, two-tone ring and tick marks
        /** not part of the audio-reactive border lights: logo, LED meters, painted button LEDs */
        const juce::Rectangle<int> lightExclusions[] { { 580, 15, 520, 175 }, { 80, 330, 220, 280 }, { 1225, 330, 215, 280 },
                                                       { 180, 180, 90, 26 }, { 1415, 180, 90, 26 } };
    }

    juce::String dbText (float linear)
    {
        return linear < 1.0e-5f ? juce::String ("-inf") : juce::String (juce::Decibels::gainToDecibels (linear), 1);
    }

    juce::String compactLine (const LaneReport& r)
    {
        juce::StringArray found;
        if (r.clicksPerMin >= 0.5) found.add ("clicks " + juce::String (r.clicksPerMin, 1) + "/min");
        if (r.clipsPerMin >= 0.5)  found.add ("clips " + juce::String ((int) std::lround (r.clipsPerMin)) + "/min");
        const char* names[] = { "", "", "shimmer", "reverb", "bleed", "fizz" };
        for (int s = shimmer; s <= fizz; ++s)
            if (r.removedDb[(size_t) s] >= 0.15f) found.add (juce::String (names[s]) + " " + juce::String (r.removedDb[(size_t) s], 1) + " dB");
        if (r.mudExcessDb >= 1.0f && r.midShare >= 0.05f) found.add ("mud +" + juce::String (r.mudExcessDb, 1) + " dB");
        juce::StringArray picks;
        for (int s = 0; s < kNumStages; ++s)
            if (r.suggest[(size_t) s] > 0) picks.add (stageName (s) + " " + juce::String (r.suggest[(size_t) s]));
        return (found.isEmpty() ? juce::String ("clean") : found.joinIntoString (", "))
             + "   ->   " + (picks.isEmpty() ? juce::String ("nothing to fix") : picks.joinIntoString ("  "));
    }
}

//==============================================================================
// Controller
//==============================================================================
SunoFixController::SunoFixController (UIServices& s) : juce::Thread ("HEM Suno Fix Analysis"), ui (s) {}

SunoFixController::~SunoFixController()
{
    *alive = false;
    stopThread (4000);
}

juce::ValueTree SunoFixController::stateNode (bool create) const
{
    auto& state = ui.engine.getAPVTS().state;
    return create ? state.getOrCreateChildWithName (kStateNode, nullptr) : state.getChildWithName (kStateNode);
}

void SunoFixController::setParam (const juce::String& pidStr, float plain)
{
    if (auto* p = ui.engine.getAPVTS().getParameter (pidStr))
    {
        p->beginChangeGesture();
        p->setValueNotifyingHost (p->convertTo0to1 (plain));
        p->endChangeGesture();
    }
}

float SunoFixController::amount (int lane, int stage) const
{
    auto* v = ui.engine.getAPVTS().getRawParameterValue (id::amount (lane, stage));
    return v != nullptr ? v->load() : 0.0f;
}

int SunoFixController::getSelectedLane() const
{
    auto* v = ui.engine.getAPVTS().getRawParameterValue (id::selected);
    return juce::jlimit (0, kNumLanes - 1, v != nullptr ? (int) std::lround (v->load()) - 1 : 0);
}

void SunoFixController::selectLane (int lane)
{
    setParam (id::selected, (float) (juce::jlimit (0, kNumLanes - 1, lane) + 1));
    sendChangeMessage();
}

void SunoFixController::poll()
{
    auto& sfx = ui.engine.getSunoFix();
    for (int i = 0; i < kNumLanes; ++i)
    {
        auto& t = sfx.telemetry[(size_t) i];
        auto& l = current.lane[(size_t) i];
        l.inL = t.inL.take(); l.inR = t.inR.take(); l.outL = t.outL.take(); l.outR = t.outR.take();
        l.removed = t.removed.take();
        {
            const auto now = juce::Time::getMillisecondCounter();
            if (l.removed >= l.removedHold) { l.removedHold = l.removed; l.holdStamp = now; }
            else if (now - l.holdStamp > 1500)
                l.removedHold = juce::jmax (l.removed, l.removedHold * 0.962f);   // ~20 dB/s at 60 fps
        }
        l.cutDb = t.cutDb.load (std::memory_order_relaxed);
        l.active = t.active.load (std::memory_order_relaxed);
        l.profile = t.profile.load (std::memory_order_relaxed);
        current.clicks[(size_t) i] += t.clicks.exchange (0, std::memory_order_relaxed);
        current.clips[(size_t) i] += t.clips.exchange (0, std::memory_order_relaxed);
    }
    current.engaged = sfx.engagedByParameters();
    const double sr = ui.engine.getTelemetry().sampleRate.load();
    current.latencyMs = sr > 0.0 ? (float) (1000.0 * sfx.getLatencySamples() / sr) : 0.0f;
}

void SunoFixController::startAnalysis()
{
    JUCE_ASSERT_MESSAGE_THREAD
    if (isThreadRunning())
        return;
    bool any = false;
    for (int i = 0; i < kNumLanes; ++i)
    {
        jobSamples[(size_t) i] = ui.engine.getLaneSample (i);   // reference held: the sample stays alive while scanned
        jobNames[(size_t) i] = ui.laneName (i);
        any = any || (jobSamples[(size_t) i] != nullptr && ! jobSamples[(size_t) i]->isEmpty());
    }
    if (! any)
    {
        ui.status ("SUNO FIX: load your Suno WAV or stems first (File > Open), then press ANALYSIS");
        return;
    }
    progress.store (0.0f);
    startThread (juce::Thread::Priority::low);
    ui.status ("SUNO FIX: analysing...");
    sendChangeMessage();
}

void SunoFixController::run()
{
    auto report = Analyzer::analyse (jobSamples, jobNames, &progress, [this] { return threadShouldExit(); });
    if (threadShouldExit())
        return;
    std::weak_ptr<bool> token = alive;
    juce::MessageManager::callAsync ([this, token, report]
    {
        if (auto a = token.lock(); a != nullptr && *a)
        {
            for (auto& s : jobSamples) s = nullptr;   // released on the message thread
            applyReport (report);
        }
    });
}

void SunoFixController::applyReport (const Report& report)
{
    auto node = stateNode (true);
    int fixes = 0, lanes = 0;
    for (int i = 0; i < kNumLanes; ++i)
    {
        const auto& r = report[(size_t) i];
        const juce::Identifier lineId ("line" + juce::String (i)), sugId ("sug" + juce::String (i));
        if (! r.present)
        {
            node.removeProperty (lineId, nullptr);
            node.removeProperty (sugId, nullptr);
            continue;
        }
        ++lanes;
        juce::StringArray sug;
        for (int s = 0; s < kNumStages; ++s)
        {
            sug.add (juce::String (r.suggest[(size_t) s]));
            setParam (id::amount (i, s), (float) r.suggest[(size_t) s]);
            fixes += r.suggest[(size_t) s] > 0 ? 1 : 0;
        }
        node.setProperty (lineId, r.name + "  |  " + compactLine (r), nullptr);
        node.setProperty (sugId, sug.joinIntoString (","), nullptr);
    }
    ui.status ("SUNO FIX: analysed " + juce::String (lanes) + " lane(s), " + juce::String (fixes)
               + " knob(s) set. Listen, adjust, or press RESET to go back to these values.");
    sendChangeMessage();
}

juce::String SunoFixController::getReportLine (int lane) const
{
    return stateNode (false).getProperty ("line" + juce::String (lane)).toString();
}

int SunoFixController::getAnalysedValue (int lane, int stage) const
{
    const auto csv = stateNode (false).getProperty ("sug" + juce::String (lane)).toString();
    if (csv.isEmpty()) return -1;
    const auto parts = juce::StringArray::fromTokens (csv, ",", {});
    return juce::isPositiveAndBelow (stage, parts.size()) ? parts[stage].getIntValue() : -1;
}

void SunoFixController::resetLane (int lane)
{
    for (int s = 0; s < kNumStages; ++s)
        setParam (id::amount (lane, s), (float) juce::jmax (0, getAnalysedValue (lane, s)));
    setParam (id::laneBypass (lane), 0.0f);
    ui.engine.getSunoFix().requestProfileClear (lane);
    current.clicks[(size_t) lane] = current.clips[(size_t) lane] = 0;
    ui.status ("SUNO FIX lane " + juce::String (lane + 1) + ": reset to "
               + (getAnalysedValue (lane, 0) >= 0 ? juce::String ("the analysis values") : juce::String ("0 (no analysis yet)"))
               + ", noise profile cleared");
    sendChangeMessage();
}

void SunoFixController::copyStageToAllLanes (int stage, int fromLane)
{
    const float v = amount (fromLane, stage);
    for (int i = 0; i < kNumLanes; ++i)
        if (i != fromLane && std::abs (amount (i, stage) - v) > 0.01f)
            setParam (id::amount (i, stage), v);
}

void SunoFixController::exportAll()
{
    std::array<juce::String, kNumLanes> names;
    for (int i = 0; i < kNumLanes; ++i) names[(size_t) i] = ui.laneName (i);
    auto status = ui.status;
    StemExportJob::showDialog (ui.engine, names, [status] (bool ok, juce::String msg)
    {
        if (status) status (msg);
        if (! ok)
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Suno Fix - Export All", msg);
    });
}

//==============================================================================
// Editor parts
//==============================================================================
class SunoFixEditor::Canvas final : public juce::Component
{
public:
    explicit Canvas (juce::Image img) : plate (std::move (img)) { setOpaque (true); }
    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colours::black);
        if (plate.isValid())
            g.drawImage (plate, getLocalBounds().toFloat(), juce::RectanglePlacement::stretchToFit);
        else
        {
            g.setColour (colours::red);
            g.drawText (juce::String ("Faceplate not found: Assets/Faceplates/") + kPlateName, getLocalBounds(), juce::Justification::centred);
        }
    }
    juce::Image plate;
};

/** The 13 lanes as lit cells in the plate's lane bar. */
class SunoFixEditor::LaneStrip final : public juce::Component, public juce::TooltipClient
{
public:
    explicit LaneStrip (SunoFixController& c) : controller (c) {}

    juce::Rectangle<float> cell (int i) const
    {
        const auto r = getLocalBounds().toFloat().reduced (4.0f, 5.0f);
        const float w = r.getWidth() / (float) kNumLanes;
        return { r.getX() + w * (float) i, r.getY(), w, r.getHeight() };
    }
    int laneAt (juce::Point<int> p) const
    {
        for (int i = 0; i < kNumLanes; ++i)
            if (cell (i).contains (p.toFloat())) return i;
        return -1;
    }

    void paint (juce::Graphics& g) override
    {
        const int sel = controller.getSelectedLane();
        const auto& f = controller.frame();
        for (int i = 0; i < kNumLanes; ++i)
        {
            auto r = cell (i).reduced (3.0f, 2.0f);
            const bool on = i == sel, audio = controller.laneHasAudio (i);
            bool used = false;
            for (int s = 0; s < kNumStages; ++s) used = used || controller.amount (i, s) > 0.0f;

            parts::drawButton (g, r, on, false, false, colours::cyan);

            auto text = parts::faceOf (r).expanded (0.0f, 1.0f);
            g.setColour (on ? parts::textColour (true, colours::cyan) : (audio ? colours::text : colours::dimText.brighter (0.5f)));
            g.setFont (juce::Font (juce::FontOptions (17.0f, juce::Font::bold)));
            g.drawText (juce::String (i + 1), text.removeFromTop (text.getHeight() * 0.58f), juce::Justification::centred);
            g.setFont (juce::Font (juce::FontOptions (10.0f)));
            g.setColour (on ? parts::textColour (true, colours::cyan) : (audio ? colours::gold : colours::dimText));
            g.drawFittedText (audio ? controller.laneName (i).toUpperCase() : juce::String ("EMPTY"), text.toNearestInt(), juce::Justification::centred, 1, 0.7f);

            // activity: amber = this lane is being repaired, brightness follows what is removed
            if (used)
            {
                const float level = juce::jlimit (0.15f, 1.0f, 0.15f + 2.0f * f.lane[(size_t) i].removedHold);
                g.setColour (colours::amber.withAlpha (level));
                g.fillEllipse (r.getRight() - 9.0f, r.getY() + 4.0f, 5.0f, 5.0f);
            }
        }
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (const int lane = laneAt (e.getPosition()); lane >= 0)
            controller.selectLane (lane);
    }

    juce::String getTooltip() override
    {
        const int lane = laneAt (getMouseXYRelative());
        if (lane < 0) return {};
        return "Lane " + juce::String (lane + 1) + ": " + (controller.laneHasAudio (lane) ? controller.laneName (lane) : juce::String ("empty"));
    }

private:
    SunoFixController& controller;
};

/** Live ANALYSIS list on the plate's big screen. */
class SunoFixEditor::AnalysisList final : public juce::Component
{
public:
    explicit AnalysisList (SunoFixController& c) : controller (c) {}

    juce::Rectangle<float> row (int i) const
    {
        auto r = getLocalBounds().toFloat().reduced (8.0f, 6.0f);
        r.removeFromTop (18.0f);
        const float h = r.getHeight() / (float) kNumLanes;
        return { r.getX(), r.getY() + h * (float) i, r.getWidth(), h };
    }

    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat();
        g.setColour (juce::Colour (0xff03060a).withAlpha (0.9f));
        g.fillRoundedRectangle (r, 6.0f);

        auto head = r.reduced (8.0f, 6.0f).removeFromTop (16.0f);
        g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        g.setColour (colours::gold);
        g.drawText ("ANALYSIS LIST", head, juce::Justification::centredLeft);
        if (controller.isAnalysing())
        {
            const float p = controller.getProgress();
            auto bar = head.removeFromRight (240.0f).reduced (0.0f, 3.0f);
            g.setColour (colours::cyan.withAlpha (0.2f));
            g.fillRoundedRectangle (bar, 3.0f);
            g.setColour (colours::cyan);
            g.fillRoundedRectangle (bar.withWidth (bar.getWidth() * p), 3.0f);
            g.setColour (juce::Colours::white);
            g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
            g.drawText ("ANALYSING  " + juce::String ((int) std::lround (100.0f * p)) + " %", bar, juce::Justification::centred);
        }
        else
        {
            g.setColour (colours::dimText);
            g.setFont (juce::Font (juce::FontOptions (11.0f)));
            g.drawText ("tap a row to select the lane", head, juce::Justification::centredRight);
        }

        const int sel = controller.getSelectedLane();
        const juce::Font mono (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 11.5f, juce::Font::plain));
        for (int i = 0; i < kNumLanes; ++i)
        {
            auto rr = row (i);
            if (i == sel)
            {
                g.setColour (colours::cyan.withAlpha (0.16f));
                g.fillRoundedRectangle (rr, 3.0f);
            }
            g.setFont (mono);
            g.setColour (i == sel ? juce::Colours::white : colours::cyan);
            g.drawText ("L" + juce::String (i + 1).paddedLeft ('0', 2), rr.removeFromLeft (34.0f), juce::Justification::centredLeft);
            const auto line = controller.getReportLine (i);
            juce::String text;
            juce::Colour c = colours::text;
            if (line.isNotEmpty()) { text = line; c = line.contains ("nothing to fix") ? colours::green : colours::amber; }
            else if (controller.laneHasAudio (i)) { text = controller.laneName (i) + "  |  not analysed yet - press ANALYSIS"; c = colours::dimText; }
            else { text = "-"; c = colours::dimText.withAlpha (0.5f); }
            g.setColour (i == sel ? c.brighter (0.3f) : c);
            g.drawFittedText (text, rr.toNearestInt(), juce::Justification::centredLeft, 1, 0.6f);
        }
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        for (int i = 0; i < kNumLanes; ++i)
            if (row (i).contains (e.position)) { controller.selectLane (i); return; }
    }

private:
    SunoFixController& controller;
};

/** Value under a knob (follows the lane the knob is bound to). */
class SunoFixEditor::ValueText final : public juce::Component
{
public:
    ValueText() { setInterceptsMouseClicks (false, false); }
    void setText (const juce::String& t) { if (t != text) { text = t; repaint(); } }
    void paint (juce::Graphics& g) override
    {
        g.setFont (juce::Font (juce::FontOptions (15.0f, juce::Font::bold)));
        g.setColour (juce::Colours::black.withAlpha (0.8f));
        g.drawText (text, getLocalBounds().translated (0, 1), juce::Justification::centred);
        g.setColour (text == "OFF" ? colours::dimText : colours::cyan);
        g.drawText (text, getLocalBounds(), juce::Justification::centred);
    }
private:
    juce::String text;
};

//==============================================================================
// Editor
//==============================================================================
juce::Image SunoFixEditor::loadPlate()
{
   #if JUCE_ANDROID
    return plates::load (kPlateName);
   #else
    auto f = juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                 .getParentDirectory().getChildFile ("Assets").getChildFile ("Faceplates").getChildFile (kPlateName);
   #ifdef HEM_SOURCE_DIR
    if (! f.existsAsFile())
        f = juce::File (HEM_SOURCE_DIR).getChildFile ("Assets").getChildFile ("Faceplates").getChildFile (kPlateName);
   #endif
    return juce::ImageCache::getFromFile (f);
   #endif
}

SunoFixEditor::SunoFixEditor (ControlContext& c, SunoFixController& ctrl, std::function<void()> close)
    : ctx (c), controller (ctrl), onClose (std::move (close))
{
    setOpaque (true);
    auto& apvts = ctx.engine.getAPVTS();
    const auto plate = loadPlate();
    canvas = std::make_unique<Canvas> (plate);
    canvas->setBounds (0, 0, kW, kH);
    addAndMakeVisible (*canvas);

    // audio-reactive border lights + live meters, from the plate's own pixels (masks built at the image's size)
    {
        const float sx = plate.isValid() ? (float) plate.getWidth() / (float) kW : 1.0f;
        const float sy = plate.isValid() ? (float) plate.getHeight() / (float) kH : 1.0f;
        std::vector<juce::Rectangle<int>> ex;
        for (const auto& r : geo::lightExclusions)
            ex.push_back (r.toFloat().transformedBy (juce::AffineTransform::scale (sx, sy)).toNearestInt());
        lights = std::make_unique<LightingOverlay> (plate, ex);
        lights->setBounds (canvas->getLocalBounds());
        canvas->addAndMakeVisible (*lights);
    }
    meterMask = std::make_unique<MeterMaskOverlay> (geo::meters, geo::kMeterSegments);
    meterMask->setBounds (canvas->getLocalBounds());
    canvas->addAndMakeVisible (*meterMask);

    laneStrip = std::make_unique<LaneStrip> (controller);
    laneStrip->setBounds (geo::laneBar);
    canvas->addAndMakeVisible (*laneStrip);

    list = std::make_unique<AnalysisList> (controller);
    list->setBounds (geo::screen);
    canvas->addAndMakeVisible (*list);

    for (int i = 0; i < 3; ++i)
    {
        wells[(size_t) i].setBounds (geo::wells[i]);
        canvas->addAndMakeVisible (wells[(size_t) i]);
    }

    // global switches (APVTS-bound, MIDI-learnable)
    auto overlayToggle = [this] (std::unique_ptr<LearnButton>& b, const juce::String& pidStr, juce::Rectangle<int> area,
                                 juce::Colour accent, const juce::String& tip)
    {
        b = std::make_unique<LearnButton> (ctx, pidStr);
        b->setClickingTogglesState (true);
        b->getProperties().set (props::overlay, true);
        setAccent (*b, accent);
        b->setTooltip (tip);
        b->setBounds (area);
        if (canvas->plate.isValid()) b->getProperties().set (props::words, juce::var (parts::PaintedWords::lift (canvas->plate, area, (float) canvas->plate.getWidth() / (float) kW).get()));
        canvas->addAndMakeVisible (*b);
    };
    overlayToggle (keyListen, id::listen, geo::keyListen, colours::amber, "KEY LISTEN: hear only what SUNO FIX removes, on every lane");
    overlayToggle (laneBypass, id::laneBypass (0), geo::laneBypass, colours::amber, "BYPASS this lane (same timing, untouched audio)");
    overlayToggle (capture, id::capture, geo::capture, colours::cyan,
                   "CAPTURE: turn on while a quiet / noise-only part plays, then off. Every lane with FIZZ up learns its own noise profile.");
    overlayToggle (laneLock, id::laneLock, geo::laneLock, colours::cyan, "LANE LOCK: a knob sets that stage on all 13 lanes");
    overlayToggle (compare, id::compare, geo::compare, colours::amber, "BYPASS ALL: every lane plays its untouched audio (A/B, same timing)");
    keyListenAtt = std::make_unique<ButtonAttachment> (apvts, id::listen, *keyListen);
    captureAtt = std::make_unique<ButtonAttachment> (apvts, id::capture, *capture);
    laneLockAtt = std::make_unique<ButtonAttachment> (apvts, id::laneLock, *laneLock);
    compareAtt = std::make_unique<ButtonAttachment> (apvts, id::compare, *compare);

    auto action = [this] (juce::TextButton& b, juce::Rectangle<int> area, const juce::String& tip, std::function<void()> fn)
    {
        b.getProperties().set (props::overlay, true);
        setAccent (b, colours::cyan);
        b.setTooltip (tip);
        b.onClick = std::move (fn);
        b.setBounds (area);
        if (canvas->plate.isValid()) b.getProperties().set (props::words, juce::var (parts::PaintedWords::lift (canvas->plate, area, (float) canvas->plate.getWidth() / (float) kW).get()));
        canvas->addAndMakeVisible (b);
    };
    action (resetButton, geo::reset, "RESET: this lane's knobs back to the ANALYSIS values (or 0), noise profile and counters cleared",
            [this] { controller.resetLane (controller.getSelectedLane()); });
    action (analysisButton, geo::analysis, "ANALYSIS: scan every loaded lane and set the knobs to suggested values",
            [this] { controller.startAnalysis(); });
    action (exportButton, geo::exportAll, "EXPORT ALL: the mix plus every cleaned lane as its own WAV",
            [this] { controller.exportAll(); });

    // the seven repair knobs (re-bound to the selected lane)
    for (int s = 0; s < kNumStages; ++s)
    {
        auto& k = knobs[(size_t) s];
        k = std::make_unique<Knob> (ctx, id::amount (0, s));
        styleKnob (*k, false);
        setAccent (*k, colours::cyan);
        k->getProperties().set (props::cover, true);
        const auto ctr = geo::knobCentre[s];
        const auto area = juce::Rectangle<int> (ctr.x - geo::kKnobRadius, ctr.y - geo::kKnobRadius, 2 * geo::kKnobRadius, 2 * geo::kKnobRadius);
        // keep the painted caption above the knob visible
        k->getProperties().set (props::exclude, juce::Rectangle<int> (geo::kKnobRadius - 60, 0, 120, 10).toString());
        k->setBounds (area);
        k->setPopupDisplayEnabled (true, true, canvas.get());
        k->onValueChange = [this, s]
        {
            if (! rebinding && laneLock->getToggleState())
                controller.copyStageToAllLanes (s, boundLane);
        };
        canvas->addAndMakeVisible (*k);

        auto& v = values[(size_t) s];
        v = std::make_unique<ValueText>();
        v->setBounds (ctr.x - 40, ctr.y + 58, 80, 18);   // in the open gap at the bottom of the knob's ring
        canvas->addAndMakeVisible (*v);
    }

    laneAtt = std::make_unique<juce::ParameterAttachment> (*apvts.getParameter (id::selected),
                                                          [this] (float lane)   // the new value: the parameter's stored value is only updated after this call
                                                          {
                                                              bindLane (juce::jlimit (0, kNumLanes - 1, juce::roundToInt (lane) - 1));
                                                              laneStrip->repaint(); list->repaint();
                                                          },
                                                          nullptr);
    laneAtt->sendInitialUpdate();
    controller.addChangeListener (this);

    if (kTouchBuild)
    {
        nav.setThumbnail (plate);
        nav.addAction ("Close", [this] { if (onClose) onClose(); });
        addChildComponent (nav);
        pinch.attach (*canvas, kW, kH);
    }
}

SunoFixEditor::~SunoFixEditor()
{
    pinch.detach();
    controller.removeChangeListener (this);
}

void SunoFixEditor::bindLane (int lane)
{
    if (lane == boundLane)
        return;
    rebinding = true;
    auto& apvts = ctx.engine.getAPVTS();
    for (int s = 0; s < kNumStages; ++s)
    {
        knobAtts[(size_t) s].reset();
        knobs[(size_t) s]->setParamId (id::amount (lane, s));
        knobAtts[(size_t) s] = std::make_unique<SliderAttachment> (apvts, id::amount (lane, s), *knobs[(size_t) s]);
    }
    laneBypassAtt.reset();
    laneBypass->setParamId (id::laneBypass (lane));
    laneBypassAtt = std::make_unique<ButtonAttachment> (apvts, id::laneBypass (lane), *laneBypass);
    boundLane = lane;
    rebinding = false;
}

void SunoFixEditor::changeListenerCallback (juce::ChangeBroadcaster*)
{
    list->repaint();
    laneStrip->repaint();
}

void SunoFixEditor::resized()
{
    const auto vl = computeViewLayout (getLocalBounds(), kW, kH, view);
    canvas->setTransform (vl.transform);
    if (kTouchBuild)
    {
        nav.setBounds (vl.navArea);
        nav.setPortrait (vl.portrait);
        nav.setVisible (! vl.navArea.isEmpty());
        nav.toFront (false);
    }
}

void SunoFixEditor::frame()
{
    const auto& f = controller.frame();
    const int sel = controller.getSelectedLane();
    const auto& l = f.lane[(size_t) sel];

    meterMask->setLevels (l.inL, l.inR, l.outL, l.outR);

    wells[0].setLines (f.engaged ? "ON  " + juce::String (f.latencyMs, 1) + " ms" : juce::String ("OFF (knobs at 0)"),
                       "LANE " + juce::String (sel + 1) + (l.active ? "  SPECTRAL" : ""));
    wells[1].setLines ("PEAK " + dbText (l.removedHold) + " dB", "CUT  " + juce::String (l.cutDb, 1) + " dB");
    wells[2].setLines ("CLK " + juce::String (f.clicks[(size_t) sel]) + "  CLIP " + juce::String (f.clips[(size_t) sel]),
                       l.profile ? "NOISE PROFILE OK" : "NO NOISE PROFILE");

    for (int s = 0; s < kNumStages; ++s)
    {
        const float v = controller.amount (sel, s);
        values[(size_t) s]->setText (v < 0.5f ? juce::String ("OFF") : juce::String (juce::roundToInt (v)) + " %");
    }

    // border lights: cyan follows this lane's output, amber what is being removed
    const float outDb = juce::Decibels::gainToDecibels (juce::jmax (l.outL, l.outR), -100.0f);
    const float cT = juce::jlimit (0.0f, 1.0f, (outDb + 42.0f) / 40.0f);
    const float aT = juce::jlimit (0.0f, 1.0f, (juce::Decibels::gainToDecibels (l.removedHold, -100.0f) + 48.0f) / 36.0f);
    cyanDrive = cT > cyanDrive ? cyanDrive + (cT - cyanDrive) * 0.6f : cyanDrive * 0.9f;
    amberDrive = aT > amberDrive ? aT : amberDrive * 0.86f;
    lights->setDrive (cyanDrive, amberDrive);

    if ((++frameTick % 4) == 0) laneStrip->repaint();
    if (controller.isAnalysing()) list->repaint();
}

//==============================================================================
#if JUCE_ANDROID
SunoFixWindow::SunoFixWindow (ControlContext& c, SunoFixController& ctrl, std::function<void()> onClose)
{
    setOpaque (true);
    editor = std::make_unique<SunoFixEditor> (c, ctrl, std::move (onClose));
    addAndMakeVisible (*editor);
}
#else
SunoFixWindow::SunoFixWindow (ControlContext& c, SunoFixController& ctrl, std::function<void()> onClose)
    : juce::DocumentWindow ("HEM  |  SUNO FIX", juce::Colours::black, juce::DocumentWindow::closeButton, true),
      shortcuts (c.shortcuts), onCloseRequested (std::move (onClose))
{
    setUsingNativeTitleBar (true);
    editor = new SunoFixEditor (c, ctrl, [this] { if (onCloseRequested) onCloseRequested(); });
    setContentOwned (editor, false);
    setResizable (true, false);
    if (auto* con = getConstrainer())
        con->setFixedAspectRatio ((double) SunoFixEditor::kW / (double) SunoFixEditor::kH);
    setResizeLimits (836, 470, 3346, 1880);
    centreWithSize (1254, 705);
    openGL.setComponentPaintingEnabled (true);
    openGL.setImageCacheSize (96 * 1024 * 1024);   // faceplate + 3D parts stay on the graphics card
    openGL.attachTo (*editor);
    setVisible (true);
}

SunoFixWindow::~SunoFixWindow()
{
    openGL.detach();
}
#endif

//==============================================================================
// Tab page
//==============================================================================
SunoFixPage::SunoFixPage (SunoFixController& c, std::function<void()> open) : controller (c), openPlate (std::move (open))
{
    for (auto* b : { &openButton, &analysisButton, &exportButton })
    {
        b->getProperties().set (props::panel, true);
        setAccent (*b, colours::cyan);
        addAndMakeVisible (*b);
    }
    openButton.onClick = [this] { if (openPlate) openPlate(); };
    analysisButton.onClick = [this] { controller.startAnalysis(); };
    exportButton.onClick = [this] { controller.exportAll(); };
    hint.setText ("Repair Suno WAVs and stems lane by lane: CLICKS, CLIP, SHIMMER, REVERB, BLEED, FIZZ, MUD. Tap a lane to open its plate.",
                  juce::dontSendNotification);
    hint.setColour (juce::Label::textColourId, colours::dimText);
    hint.setFont (juce::Font (juce::FontOptions (12.0f)));
    addAndMakeVisible (hint);
    controller.addChangeListener (this);
}

SunoFixPage::~SunoFixPage() { controller.removeChangeListener (this); }

void SunoFixPage::resized()
{
    auto r = getLocalBounds().reduced (6);
    auto bottom = r.removeFromBottom (40);
    openButton.setBounds (bottom.removeFromRight (190).reduced (3));
    exportButton.setBounds (bottom.removeFromRight (160).reduced (3));
    analysisButton.setBounds (bottom.removeFromRight (160).reduced (3));
    hint.setBounds (bottom);
}

juce::Rectangle<int> SunoFixPage::rowArea (int lane) const
{
    auto r = getLocalBounds().reduced (6);
    r.removeFromBottom (44);
    r.removeFromTop (22);
    const int h = r.getHeight() / kNumLanes;
    return { r.getX(), r.getY() + h * lane, r.getWidth(), h };
}

void SunoFixPage::paint (juce::Graphics& g)
{
    const auto& f = controller.frame();
    auto head = getLocalBounds().reduced (6).removeFromTop (20);
    const int nameW = 200, stageW = 78;
    g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
    g.setColour (colours::gold);
    g.drawText ("LANE", head.removeFromLeft (nameW), juce::Justification::centredLeft);
    for (int s = 0; s < kNumStages; ++s)
        g.drawText (stageName (s), head.removeFromLeft (stageW), juce::Justification::centred);
    g.drawText ("REMOVED", head, juce::Justification::centred);

    const int sel = controller.getSelectedLane();
    for (int i = 0; i < kNumLanes; ++i)
    {
        auto r = rowArea (i);
        if (i == sel)
        {
            g.setColour (colours::cyan.withAlpha (0.12f));
            g.fillRoundedRectangle (r.toFloat(), 3.0f);
        }
        const bool audio = controller.laneHasAudio (i);
        g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        g.setColour (audio ? colours::text : colours::dimText);
        g.drawFittedText ("L" + juce::String (i + 1) + "  " + (audio ? controller.laneName (i) : juce::String ("-")),
                          r.removeFromLeft (nameW).reduced (4, 0), juce::Justification::centredLeft, 1, 0.7f);
        for (int s = 0; s < kNumStages; ++s)
        {
            auto cell = r.removeFromLeft (stageW).reduced (8, juce::jmax (2, r.getHeight() / 2 - 5)).toFloat();
            const float v = controller.amount (i, s) / 100.0f;
            g.setColour (colours::cyan.withAlpha (0.15f));
            g.fillRoundedRectangle (cell, 2.0f);
            if (v > 0.0f)
            {
                g.setColour (colours::cyan.interpolatedWith (colours::amber, v));
                g.fillRoundedRectangle (cell.withWidth (juce::jmax (2.0f, cell.getWidth() * v)), 2.0f);
            }
        }
        auto meter = r.reduced (10, juce::jmax (2, r.getHeight() / 2 - 4)).toFloat();
        const float rem = juce::jlimit (0.0f, 1.0f, (juce::Decibels::gainToDecibels (f.lane[(size_t) i].removedHold, -100.0f) + 60.0f) / 60.0f);
        g.setColour (colours::amber.withAlpha (0.15f));
        g.fillRoundedRectangle (meter, 2.0f);
        g.setColour (colours::amber);
        g.fillRoundedRectangle (meter.withWidth (meter.getWidth() * rem), 2.0f);
    }
}

void SunoFixPage::mouseUp (const juce::MouseEvent& e)
{
    for (int i = 0; i < kNumLanes; ++i)
        if (rowArea (i).contains (e.getPosition()))
        {
            controller.selectLane (i);
            if (openPlate) openPlate();
            return;
        }
}

void SunoFixPage::poll()
{
    repaint();
}
} // namespace hem
