#pragma once

#include "Controls.h"
#include "Engine/Modules/ModuleRegistry.h"
#include "Engine/Modules/ModuleBase.h"
#include "IO/PresetManager.h"
#include "TouchView.h"
#include <juce_dsp/juce_dsp.h>
#include <juce_opengl/juce_opengl.h>
#include <mutex>

namespace hem
{
class ValueLabel;
/** One telemetry snapshot per module per UI frame (each PeakCell taken once, centrally). */
struct ModuleFrame
{
    float inL = 0, inR = 0, outL = 0, outR = 0;
    std::array<float, 16> peak {};
    std::array<float, 16> state {};
};

/** Message-thread analysis of one module's in/out FIFO; FFT runs on a ThreadPool job. */
class ModuleAnalysis
{
public:
    static constexpr int kHistory = 1 << 14;
    static constexpr int kFftOrder = 12, kFftSize = 1 << kFftOrder, kBins = kFftSize / 2;
    static constexpr int kColumns = 600, kSamplesPerColumn = 128;
    enum Spectrum { inMono = 0, outMono, outMid, outSide, numSpectra };

    explicit ModuleAnalysis (ModuleBase&);
    ~ModuleAnalysis();

    bool update();   // per frame; true when new spectra arrived

    struct Column { float min = 0, max = 0, mean = 0; };
    const std::array<Column, kColumns>& columns (bool output) const noexcept { return output ? outCols : inCols; }
    int columnWrite() const noexcept { return colWrite; }
    const std::array<float, kBins>& spectrum (Spectrum s) const noexcept { return view[(size_t) s]; }
    float correlation() const noexcept { return corr; }
    double sampleRate() const noexcept { return module.getSampleRate(); }
    void recentOut (float* l, float* r, int n) const noexcept;
    void recentIn (float* l, float* r, int n) const noexcept;
    /** Most recent n frames of aux channel pair (2*pair, 2*pair+1); false if the module has none. */
    bool recentAux (int pair, float* l, float* r, int n) const noexcept;

private:
    struct FftJob;
    ModuleBase& module;
    std::vector<float> hist[4];      // in L, in R, out L, out R
    std::vector<float> scratch[4];
    static constexpr int kAuxHistory = 4096;
    std::vector<std::vector<float>> auxHist, auxScratch;
    std::vector<float*> auxPtrs;
    int auxWrite = 0;
    int write = 0, colFill = 0;
    std::array<Column, kColumns> inCols {}, outCols {};
    Column accIn, accOut;
    int colWrite = 0;
    double sLR = 0, sLL = 0, sRR = 0;
    float corr = 0.0f;

    juce::ThreadPool pool { juce::ThreadPoolOptions{}.withThreadName ("HEM Module FFT").withNumberOfThreads (1) };
    std::unique_ptr<FftJob> job;
    std::mutex lock;
    std::array<std::array<float, kBins>, numSpectra> fresh {}, view {};
    std::atomic<bool> ready { false };
};

/** Mounts one faceplate and builds every live part from the module's ControlSpec table. */
class ModuleEditor final : public juce::Component
{
public:
    ModuleEditor (ControlContext&, const ModuleInfo&, ModuleBase&, std::function<void()> onClose);
    ~ModuleEditor() override;

    void resized() override;
    void paint (juce::Graphics&) override;
    void frame (const ModuleFrame&);   // called by MainComponent once per vblank

    const ModuleInfo& getInfo() const noexcept { return info; }

    static juce::File faceplateFile (const ModuleInfo&);

private:
    class Canvas;
    class Display;
    class LedMeter;
    class Led;
    class Readout;
    class PresetDisplay;
    class SpectrumLab;
    struct RadioGroup;

    void build();
    void chooseFile (int slot = 0);
    void showPresetMenu (juce::Component* target);
    void savePresetAs();
    void stepPreset (int direction);
    void rebindSelected();
    juce::RangedAudioParameter* param (const char* local) const;
    juce::RangedAudioParameter* param (const juce::String& local) const;
    juce::String localParam (const ControlSpec&) const;   // resolves '#' templates against their selector

    /** A control whose parameter follows a band selector: re-attached when the selection changes. */
    struct SelectedBinding
    {
        ControlSpec spec;
        juce::Component* comp = nullptr;
        ValueLabel* label = nullptr;
        std::unique_ptr<SliderAttachment> slider;
        std::unique_ptr<ButtonAttachment> button;
        std::unique_ptr<ComboAttachment> combo;
    };
    std::vector<std::unique_ptr<SelectedBinding>> selectedBindings;
    juce::OwnedArray<juce::ParameterAttachment> selectorAtts;

    ControlContext& ctx;
    const ModuleInfo& info;
    ModuleBase& module;
    std::function<void()> onClose;
    ModuleAnalysis analysis;
    std::unique_ptr<PresetManager> presets;
    juce::Array<PresetDisplay*> presetDisplays;

    std::unique_ptr<Canvas> canvas;
    ViewState view;                                  // phone zoom / pan (unused on desktop)
    TouchNav nav { view, [this] { resized(); } };    // phone navigation strip (only added on Android)
    PinchZoom pinch { *this, view, [this] { resized(); } };   // two-finger zoom / pan (Android only)
    juce::OwnedArray<juce::Component> parts;
    juce::OwnedArray<SliderAttachment> sliderAtts;
    juce::OwnedArray<ButtonAttachment> buttonAtts;
    juce::OwnedArray<ComboAttachment> comboAtts;
    juce::OwnedArray<juce::ParameterAttachment> paramAtts;
    juce::OwnedArray<RadioGroup> radios;
    juce::Array<Display*> displays;
    std::unique_ptr<SpectrumLab> spectrumLab;      // created only for analyser displays
    std::array<juce::String, 4> displayText;      // display-computed text for "dtext" readouts
    juce::Array<LedMeter*> meters;
    juce::Array<Led*> leds;
    juce::Array<Readout*> readouts;
    std::unique_ptr<juce::FileChooser> chooser;
    std::array<std::vector<float>, 4> grHistory;   // per-frame history for GR / gate displays
    std::vector<float> gateHistory;
    int historyWrite = 0;
    ModuleFrame last;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ModuleEditor)
};

#if JUCE_ANDROID
/** Phone build: the plate is a full-screen overlay inside the main window (one native window only). */
class ModuleWindow final : public juce::Component
{
public:
    ModuleWindow (ControlContext&, const ModuleInfo&, ModuleBase&, std::function<void()> onCloseRequested);
    ~ModuleWindow() override;
    void paint (juce::Graphics& g) override { g.fillAll (juce::Colours::black); }
    void resized() override { if (editor != nullptr) editor->setBounds (getLocalBounds()); }
    ModuleEditor& getEditor() noexcept { return *editor; }
private:
    std::unique_ptr<ModuleEditor> editor;
};
#else
/** Native-titled window hosting one module editor (fixed 1672:941 aspect). */
class ModuleWindow final : public juce::DocumentWindow
{
public:
    ModuleWindow (ControlContext&, const ModuleInfo&, ModuleBase&, std::function<void()> onCloseRequested);
    ~ModuleWindow() override;
    void closeButtonPressed() override { if (onCloseRequested) onCloseRequested(); }
    bool keyPressed (const juce::KeyPress& k) override { return shortcuts != nullptr && shortcuts (k); }
    ModuleEditor& getEditor() noexcept { return *editor; }
private:
    std::function<bool (const juce::KeyPress&)> shortcuts;
    std::function<void()> onCloseRequested;
    ModuleEditor* editor = nullptr;
    // GPU compositing, same as the main window: each frame (plate + every overlay) is presented
    // whole. Without it the Windows renderer can show the plate before the overlays are drawn
    // on top, which reads as the plugin "blinking" at the 60 fps telemetry rate.
    juce::OpenGLContext openGL;
};
#endif
} // namespace hem
