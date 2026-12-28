#pragma once

#include "Pages.h"
#include "SunoFixEditor.h"
#include "BeatForgePage.h"
#include "SongForgePage.h"
#include "Overlays.h"
#include "Layout.h"
#include "TouchView.h"
#include <juce_opengl/juce_opengl.h>
#include <juce_audio_utils/juce_audio_utils.h>

namespace hem
{
/**
    Root content of the borderless main window.

    Geometry: a fixed 1673x940 "canvas" (the faceplate's native size) is scaled
    uniformly into the window and letterboxed if the aspect differs, so every
    CNC coordinate in Layout.h stays exact.

    Rendering: an OpenGLContext is attached to this component, so the entire
    component tree (faceplate, overlays, visualizer cards) is GPU-composited.
    A VBlankAttachment drives the 60 fps telemetry pull from the audio engine.
*/
class MainComponent final : public juce::Component, public juce::FileDragAndDropTarget
{
public:
    MainComponent (juce::AudioDeviceManager&, HybridEngine&, SampleLoader&, ProjectManager&);
    ~MainComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;

    void setStatus (const juce::String&);
    void showPage (int index);

    // drop projects / audio anywhere on the window (lane strips and sequencer rows take drops for their own lane)
    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int x, int y) override;

private:
    class Canvas final : public juce::Component
    {
    public:
        explicit Canvas (juce::Image img) : faceplate (std::move (img)) { setOpaque (true); }
        void paint (juce::Graphics& g) override
        {
            g.fillAll (juce::Colours::black);
            g.drawImageAt (faceplate, 0, 0);
        }
        juce::Image faceplate;
    };

    void onFrame();
    void applyView();
    void buildChrome();
    void showMenu (int which, juce::Component* target);
    juce::PopupMenu makeFileMenu();
    juce::PopupMenu makeEditMenu();
    juce::PopupMenu makeStudioMenu();
    void handleMenu (int result);
    void openWithChooser();
    void confirmNewProject();
    void showAudioSettings();
    void exportWav();
    void toggleMaximise();
    void openManual();
public:
    /** <exe folder>/Manual/index.html (installed by the setup; copied beside the exe by the build). */
    static juce::File manualFile();
private:
    void resetParameters (const juce::StringArray& prefixes);
    void projectChanged();
    void openModuleWindow (int moduleIndex);
    void openSunoFix();
    void captureModuleFrames();

    juce::AudioDeviceManager& deviceManager;
    HybridEngine& engine;
    SampleLoader& loader;
    ProjectManager& project;

    juce::OpenGLContext openGL;   // desktop only: the Android build paints in software
    ControlContext controls { engine, {}, {} };
    AnalysisHub hub { engine };
    UIServices services { engine, loader, project, controls, hub, {} };

    Canvas canvas;
    LightingOverlay lights;
    MeterMaskOverlay meterMasks;
    ReadoutCard inReadout { "INPUT  (pre-master)" }, outReadout { "OUTPUT" };
    HitZone hamburger { "menu", colours::cyan }, fileMenu { "file", colours::cyan },
            editMenu { "edit", colours::cyan }, studioMenu { "studio", colours::cyan },
            minimise { "min", colours::amber }, maximise { "max", colours::amber }, close { "close", colours::red };
    DragZone dragZone;
    ViewState view;
    TouchNav nav { view, [this] { applyView(); } };
    PinchZoom pinch { *this, view, [this] { applyView(); } };

    juce::OwnedArray<juce::TextButton> tabs;
    juce::Label statusLabel, statusBar;
    juce::uint32 statusBarUntil = 0;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::File lastOpenFolder;

    MixerPage mixer { services };
    SequencerGrid sequencer { services };
    MasterPage master { services };
    AnalyzerPage analyzer { hub };
    TransportBar transport { services };
    PhaseScopeView cornerScope { hub, {} };

    RackPage rackPage { services, [this] (int idx) { openModuleWindow (idx); } };
    SunoFixController sunoFix { services };
    SunoFixPage sunoFixPage { sunoFix, [this] { openSunoFix(); } };
    BeatForgeController beatForge { services };
    BeatForgePage beatForgePage { services, beatForge };
    SongForgePage songForgePage { services };
    static constexpr int kNumPages = 8;
    juce::Component* pages[kNumPages] { &mixer, &sequencer, &master, &analyzer, &rackPage, &sunoFixPage, &beatForgePage, &songForgePage };
    int currentPage = 0;

    std::unique_ptr<juce::VBlankAttachment> vblank;
    juce::TooltipWindow tooltips { this, 600 };

    // UI-side smoothing state
    float cyanDrive = 0.0f, amberDrive = 0.0f;
    float inHoldL = 0, inHoldR = 0, outHoldL = 0, outHoldR = 0, grHold = 0, clipHold = 0;
    juce::uint32 holdStamp = 0;
    int lastLearnTarget = -1;
    juce::uint64 frameCount = 0;
    bool lastPlaying = false;
    void explainSilenceIfNeeded();
   #if HEM_SCREENSHOT_HOOKS
    void runScreenshotHooks();
   #endif

    // insert modules: one snapshot per module per frame, and the open plate windows
    std::array<ModuleFrame, kNumModuleTypes + 1> moduleFrames {};
    std::map<int, std::unique_ptr<ModuleWindow>> moduleWindows;   // declared after `controls` -> destroyed first
    std::unique_ptr<SunoFixWindow> sunoFixWindow;                 // declared after `sunoFix` -> destroyed first

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainComponent)
};
} // namespace hem
