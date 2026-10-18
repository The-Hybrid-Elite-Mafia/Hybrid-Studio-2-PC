#pragma once

#include "Controls.h"
#include "Visualizers.h"
#include "IO/SampleLoader.h"
#include "IO/ProjectManager.h"
#include "ModuleEditor.h"

namespace hem
{
/** One telemetry snapshot per UI frame: every PeakCell is take()n exactly once
    (in MainComponent) and the values are fanned out from here. */
struct UiFrame
{
    std::array<float, kNumLanes> lanePeak {};
    float inL = 0, inR = 0, outL = 0, outR = 0, outRms = 0, compGr = 0, limGr = 0, clip = 0, trigger = 0;
    int step = -1;
};

struct UIServices
{
    HybridEngine& engine;
    SampleLoader& loader;
    ProjectManager& project;
    ControlContext& controls;
    AnalysisHub& hub;
    std::function<void (const juce::String&)> status;

    void loadLaneWithChooser (int lane, std::unique_ptr<juce::FileChooser>& holder);
    void loadLaneFile (int lane, const juce::File& file);
    juce::String laneName (int lane) const;

    /** Open / drop: a .hemproj opens the project; audio files fill the next free lanes. */
    void openFiles (const juce::Array<juce::File>& files);
    bool laneHasSample (int lane) const;
    /** MIDI file -> 13 x 32 step pattern (+ tempo). Replaces the current pattern. */
    void importMidiFile (const juce::File& file);

    std::array<bool, kNumLanes> loading {};   // lanes with a decode in flight (message thread)
};

/** Knob + caption, APVTS-bound. */
class LabeledKnob final : public juce::Component
{
public:
    LabeledKnob (ControlContext&, const juce::String& paramID, const juce::String& caption,
                 juce::Colour accent = colours::cyan, bool vertical = false);
    void resized() override;
    juce::Slider& getSlider() noexcept { return knob; }
private:
    Knob knob;
    juce::Label caption;
    std::unique_ptr<SliderAttachment> attachment;
    bool isFader;
};

//==============================================================================
class LaneStrip final : public juce::Component, public juce::FileDragAndDropTarget
{
public:
    LaneStrip (UIServices&, int lane);
    void resized() override;
    void paint (juce::Graphics&) override;
    void refresh();                     // sample name
    void setMeter (float linearPeak) { meter.setLevel (linearPeak); }

    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray&, int, int) override;
    void fileDragEnter (const juce::StringArray&, int, int) override { dragHover = true; repaint(); }
    void fileDragExit (const juce::StringArray&) override { dragHover = false; repaint(); }

private:
    void showLaneMenu();

    UIServices& ui;
    const int lane;
    juce::TextButton nameButton;
    LearnCombo modeBox, chokeBox;
    LabeledKnob tune, pan, fader;
    LearnButton mute, solo;
    LevelBar meter;
    std::unique_ptr<ComboAttachment> modeAtt, chokeAtt;
    std::unique_ptr<ButtonAttachment> muteAtt, soloAtt;
    std::unique_ptr<juce::FileChooser> chooser;
    bool dragHover = false;
};

class MixerPage final : public juce::Component
{
public:
    explicit MixerPage (UIServices&);
    void resized() override;
    void updateMeters (const UiFrame&);
    void refreshNames();
private:
    UIServices& ui;
    juce::OwnedArray<LaneStrip> strips;
};

//==============================================================================
class SequencerGrid final : public juce::Component, public juce::FileDragAndDropTarget
{
public:
    explicit SequencerGrid (UIServices&);
    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void poll();          // per frame: playhead + external pattern changes
    void refreshNames() { repaint(); }

    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray&, int x, int y) override;

    static constexpr int kLabelWidth = 120;

private:
    juce::Rectangle<float> cellBounds (int lane, int step) const;
    int laneAt (float y) const;
    int stepAt (float x) const;
    void showRowMenu (int lane);

    UIServices& ui;
    std::array<juce::uint32, kNumLanes> shownPattern {};
    int shownStep = -1;
    bool paintValue = true;
    int lastPaintLane = -1, lastPaintStep = -1;
    std::unique_ptr<juce::FileChooser> chooser;
};

//==============================================================================
class MasterPage final : public juce::Component
{
public:
    explicit MasterPage (UIServices&);
    void resized() override;
    void paint (juce::Graphics&) override;
    void poll (const UiFrame&);
private:
    void layoutClipper();
    UIServices& ui;
    EqCurveView curve;
    juce::OwnedArray<LabeledKnob> eqKnobs, compKnobs, limKnobs;
    LearnButton eqBypass, compBypass, limBypass;
    std::unique_ptr<ButtonAttachment> eqBypassAtt, compBypassAtt, limBypassAtt;
    LevelBar compGr { true }, limGr { true }, clipGr { true };
    juce::Rectangle<int> eqArea, compArea, limArea, clipArea;

    // 1Fs micro-clipper
    LearnButton clipOn;
    LearnCombo clipMode, clipOs;
    LabeledKnob clipDrive, clipCeiling;
    std::unique_ptr<ButtonAttachment> clipOnAtt;
    std::unique_ptr<ComboAttachment> clipModeAtt, clipOsAtt;
};

//==============================================================================
class AnalyzerPage final : public juce::Component
{
public:
    explicit AnalyzerPage (AnalysisHub&);
    void resized() override;
    void onNewSpectrum();
    void repaintLive();
private:
    SpectrumView spectrum;
    SpectrogramView spectrogram;
    WaveformView waveform;
    PhaseScopeView phase;
    CorrelationMeter correlation;
};

//==============================================================================
/** Master insert rack: 8 slots in signal order (before Master EQ). */
class RackPage final : public juce::Component
{
public:
    RackPage (UIServices&, std::function<void (int moduleIndex)> openModule);
    void resized() override;
    void paint (juce::Graphics&) override;
    void poll (const std::array<ModuleFrame, kNumModuleTypes + 1>& frames);

private:
    struct Row
    {
        juce::Label number;
        std::unique_ptr<LearnCombo> combo;
        std::unique_ptr<ComboAttachment> comboAtt;
        juce::TextButton open { "OPEN" };
        std::unique_ptr<LearnButton> bypass;
        std::unique_ptr<ButtonAttachment> bypassAtt;
        LevelBar inMeter, outMeter;
        juce::Label info;
        int bound = -1;
    };
    void rebind (int slot, int moduleIndex);
    void showChainMenu();

    UIServices& ui;
    std::function<void (int)> openModule;
    juce::OwnedArray<Row> rows;
    juce::Label header, chainInfo;
    juce::TextButton chainButton { "SUNO REPAIR / CHAIN PRESETS" }, clearButton { "CLEAR RACK" };
};

//==============================================================================
/** Lives in the bottom glass strip: transport + live waveform/correlation telemetry. */
class TransportBar final : public juce::Component
{
public:
    explicit TransportBar (UIServices&);
    void resized() override;
    void repaintLive();
    std::function<void()> onExport;
private:
    UIServices& ui;
    LearnButton play, loop;
    juce::TextButton stop { "STOP" }, exportButton { "EXPORT" };
    std::unique_ptr<ButtonAttachment> playAtt, loopAtt;
    LabeledKnob bpm, swing;
    WaveformView waveform;
    CorrelationMeter correlation;
};
} // namespace hem
