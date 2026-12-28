#pragma once

#include "Pages.h"
#include "Overlays.h"
#include "TouchView.h"
#include "Engine/SunoFix/SunoFixAnalysis.h"
#include <juce_opengl/juce_opengl.h>

namespace hem
{
/** One UI-frame snapshot of SUNO FIX telemetry (each PeakCell taken exactly once, in SunoFixController::poll). */
struct SunoFixFrame
{
    struct Lane { float inL = 0, inR = 0, outL = 0, outR = 0, removed = 0, cutDb = 0; bool active = false, profile = false;
                 float removedHold = 0;            // peak of `removed`, held 1.5 s then falling 20 dB/s (clicks are only ms long)
                 juce::uint32 holdStamp = 0; };
    std::array<Lane, kNumLanes> lane {};
    std::array<int, kNumLanes> clicks {}, clips {};   // repairs since the last RESET of that lane
    bool engaged = false;
    float latencyMs = 0.0f;
};

/**
    Message-thread owner of everything SUNO FIX needs outside the audio thread:
      - ANALYSIS: a worker thread scans the loaded lanes (sunofix::Analyzer); the results come back to the
        message thread, are written as ordinary APVTS gestures (saved, undoable, MIDI-visible) and stored
        on the state tree so the list and RESET survive save / load.
      - telemetry polling, repair counters, RESET, LANE LOCK.
*/
class SunoFixController final : public juce::ChangeBroadcaster, private juce::Thread
{
public:
    explicit SunoFixController (UIServices&);
    ~SunoFixController() override;

    void poll();                                    // once per UI frame (MainComponent)
    const SunoFixFrame& frame() const noexcept { return current; }

    void startAnalysis();
    bool isAnalysing() const noexcept { return isThreadRunning(); }
    float getProgress() const noexcept { return progress.load(); }

    int getSelectedLane() const;                    // 0-based
    void selectLane (int lane);
    void resetLane (int lane);                      // knobs back to the analysis values (or 0), noise profile + counters cleared
    /** LANE LOCK: copy one stage's value from `fromLane` to every other lane. */
    void copyStageToAllLanes (int stage, int fromLane);
    void exportAll();

    /** Analysis line for the list (empty: not analysed), and the stored suggestion for RESET. */
    juce::String getReportLine (int lane) const;
    int getAnalysedValue (int lane, int stage) const;   // -1 = no analysis for that lane
    juce::String laneName (int lane) const { return ui.laneName (lane); }
    bool laneHasAudio (int lane) const { return ui.laneHasSample (lane); }
    float amount (int lane, int stage) const;

    UIServices& services() noexcept { return ui; }

private:
    void run() override;
    void applyReport (const sunofix::Report&);
    juce::ValueTree stateNode (bool create) const;
    void setParam (const juce::String& id, float plainValue);

    UIServices& ui;
    SunoFixFrame current;
    std::atomic<float> progress { 0.0f };
    std::array<SampleData::Ptr, kNumLanes> jobSamples;
    std::array<juce::String, kNumLanes> jobNames;
    std::shared_ptr<bool> alive = std::make_shared<bool> (true);
};

//==============================================================================
/** The SUNO FIX faceplate (32-Suno-Fix-Faceplate): every live part mounted over the plate's sockets. */
class SunoFixEditor final : public juce::Component, private juce::ChangeListener
{
public:
    static constexpr int kW = 1673, kH = 940;   // plate coordinate space (the 2x PNG is drawn scaled)

    SunoFixEditor (ControlContext&, SunoFixController&, std::function<void()> onClose);
    ~SunoFixEditor() override;

    void resized() override;
    void paint (juce::Graphics& g) override { g.fillAll (juce::Colours::black); }
    void frame();   // per UI frame

    static juce::Image loadPlate();

private:
    class Canvas;
    class LaneStrip;
    class AnalysisList;
    class ValueText;

    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void bindLane (int lane);

    ControlContext& ctx;
    SunoFixController& controller;
    std::function<void()> onClose;

    std::unique_ptr<Canvas> canvas;
    std::unique_ptr<LightingOverlay> lights;
    std::unique_ptr<MeterMaskOverlay> meterMask;
    std::unique_ptr<LaneStrip> laneStrip;
    std::unique_ptr<AnalysisList> list;
    std::array<std::unique_ptr<Knob>, sunofix::kNumStages> knobs;
    std::array<std::unique_ptr<SliderAttachment>, sunofix::kNumStages> knobAtts;
    std::array<std::unique_ptr<ValueText>, sunofix::kNumStages> values;
    std::unique_ptr<LearnButton> keyListen, laneBypass, capture, laneLock, compare;
    std::unique_ptr<ButtonAttachment> keyListenAtt, laneBypassAtt, captureAtt, laneLockAtt, compareAtt;
    juce::TextButton resetButton, analysisButton, exportButton;
    std::array<ReadoutCard, 3> wells { ReadoutCard ("SUNO FIX"), ReadoutCard ("REMOVED"), ReadoutCard ("REPAIRS") };
    std::unique_ptr<juce::ParameterAttachment> laneAtt;
    int boundLane = -1;
    bool rebinding = false;
    float cyanDrive = 0.0f, amberDrive = 0.0f;
    int frameTick = 0;

    ViewState view;
    TouchNav nav { view, [this] { resized(); } };
    PinchZoom pinch { *this, view, [this] { resized(); } };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SunoFixEditor)
};

#if JUCE_ANDROID
class SunoFixWindow final : public juce::Component
{
public:
    SunoFixWindow (ControlContext&, SunoFixController&, std::function<void()> onCloseRequested);
    void paint (juce::Graphics& g) override { g.fillAll (juce::Colours::black); }
    void resized() override { editor->setBounds (getLocalBounds()); }
    SunoFixEditor& getEditor() noexcept { return *editor; }
private:
    std::unique_ptr<SunoFixEditor> editor;
};
#else
class SunoFixWindow final : public juce::DocumentWindow
{
public:
    SunoFixWindow (ControlContext&, SunoFixController&, std::function<void()> onCloseRequested);
    ~SunoFixWindow() override;
    void closeButtonPressed() override { if (onCloseRequested) onCloseRequested(); }
    bool keyPressed (const juce::KeyPress& k) override { return shortcuts != nullptr && shortcuts (k); }
    SunoFixEditor& getEditor() noexcept { return *editor; }
private:
    std::function<bool (const juce::KeyPress&)> shortcuts;
    std::function<void()> onCloseRequested;
    SunoFixEditor* editor = nullptr;
    juce::OpenGLContext openGL;
};
#endif

//==============================================================================
/** SUNO FIX tab in the main glass: every lane at a glance; a row opens the plate on that lane. */
class SunoFixPage final : public juce::Component, private juce::ChangeListener
{
public:
    SunoFixPage (SunoFixController&, std::function<void()> openPlate);
    ~SunoFixPage() override;
    void resized() override;
    void paint (juce::Graphics&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void poll();   // per UI frame while visible

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override { repaint(); }
    juce::Rectangle<int> rowArea (int lane) const;

    SunoFixController& controller;
    std::function<void()> openPlate;
    juce::TextButton openButton { "OPEN SUNO FIX" }, analysisButton { "ANALYSIS" }, exportButton { "EXPORT ALL" };
    juce::Label hint;
};
} // namespace hem
