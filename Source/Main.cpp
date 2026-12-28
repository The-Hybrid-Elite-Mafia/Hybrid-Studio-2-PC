#include "Engine/HybridEngine.h"
#include "IO/SampleLoader.h"
#include "IO/ProjectManager.h"
#include "UI/MainComponent.h"
#include "UI/HEMLookAndFeel.h"

#ifndef HEM_VERSION_STRING
 #define HEM_VERSION_STRING "2.0.9 Mobile 1"
#endif

#include <juce_audio_utils/juce_audio_utils.h>

namespace hem
{
/** Owns the audio graph. Destruction order matters: the player is detached from
    the device before the engine is destroyed. */
struct AppCore
{
    AppCore()
    {
        juce::PropertiesFile::Options opts;
        opts.applicationName = "HybridStudio2";
        opts.folderName = "Hybrid Elite Mafia";          // %APPDATA%\Hybrid Elite Mafia (kept across upgrades)
        opts.filenameSuffix = ".settings";
        opts.osxLibrarySubFolder = "Application Support";
        settings.setStorageParameters (opts);
    }

    juce::ApplicationProperties settings;
    juce::AudioDeviceManager deviceManager;
    HybridEngine engine;
    juce::AudioProcessorPlayer player;
    SampleLoader loader { engine };
    ProjectManager project { engine, loader };
};

class MainWindow final : public juce::DocumentWindow
{
public:
    MainWindow (AppCore& core)
        : juce::DocumentWindow ("Hybrid Studio 2.0", juce::Colours::black, 0, true)
    {
        setUsingNativeTitleBar (false);
        setTitleBarHeight (0);                       // the faceplate is the chrome
        setContentOwned (new MainComponent (core.deviceManager, core.engine, core.loader, core.project), false);

       #if JUCE_ANDROID
        // phone: one full-screen window; the content fits / zooms the 16:9 faceplate itself (portrait or landscape)
        setResizable (false, false);
        setFullScreen (true);
       #else
        setResizable (true, false);
        if (auto* c = getConstrainer())
            c->setFixedAspectRatio ((double) layout::kRefWidth / (double) layout::kRefHeight);
        setResizeLimits (960, 540, 7680, 4320);

        const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
        const int w = juce::jmin ((int) (area.getWidth() * 0.9), (int) (area.getHeight() * 0.9 * layout::kRefWidth / layout::kRefHeight));
        centreWithSize (w, (int) std::round (w * (double) layout::kRefHeight / layout::kRefWidth));
       #endif

        setVisible (true);
        if (auto* content = getContentComponent())
            content->grabKeyboardFocus();
    }

    void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainWindow)
};

#if HEM_SCREENSHOT_HOOKS
struct FakeAudio final : private juce::Thread
{
    explicit FakeAudio (HybridEngine& e) : juce::Thread ("fake audio"), engine (e)
    {
        engine.setRateAndBufferSizeDetails (48000.0, 512);
        engine.prepareToPlay (48000.0, 512);
        startThread (juce::Thread::Priority::highest);
    }
    ~FakeAudio() override { stopThread (2000); engine.releaseResources(); }
    void run() override
    {
        juce::AudioBuffer<float> buf (2, 512);
        juce::MidiBuffer midi;
        auto next = juce::Time::getMillisecondCounterHiRes();
        while (! threadShouldExit())
        {
            buf.clear();
            midi.clear();
            engine.processBlock (buf, midi);
            next += 512.0 * 1000.0 / 48000.0;
            const auto wait = next - juce::Time::getMillisecondCounterHiRes();
            if (wait > 0) juce::Thread::sleep ((int) wait);
        }
    }
    HybridEngine& engine;
};
#endif

class HybridStudioApplication final : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override    { return "Hybrid Studio 2.0"; }
    const juce::String getApplicationVersion() override { return HEM_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override          { return false; }

    void initialise (const juce::String& commandLine) override
    {
        juce::LookAndFeel::setDefaultLookAndFeel (&lookAndFeel);
       #if JUCE_ANDROID
        juce::Desktop::getInstance().setOrientationsEnabled (juce::Desktop::allOrientations);   // portrait and landscape
       #endif
        core = std::make_unique<AppCore>();

        auto* props = core->settings.getUserSettings();
        auto savedAudio = props->getXmlValue ("audioDeviceState");
        const auto err = core->deviceManager.initialise (0, 2, savedAudio.get(), true);
        if (err.isNotEmpty())
            juce::Logger::writeToLog ("Audio device init: " + err);

        // first run: enable every MIDI input; afterwards the saved device state wins
        if (savedAudio == nullptr)
            for (const auto& dev : juce::MidiInput::getAvailableDevices())
                core->deviceManager.setMidiInputDeviceEnabled (dev.identifier, true);

        core->player.setProcessor (&core->engine);
        core->deviceManager.addAudioCallback (&core->player);
        core->deviceManager.addMidiInputDeviceCallback ({}, &core->player);

       #if HEM_SCREENSHOT_HOOKS
        // developer builds only: a headless machine has no sound card, so drive the engine from a
        // plain thread at real-time pace (same call pattern as a device callback) for live meters.
        if (juce::SystemStats::getEnvironmentVariable ("HEM_FAKE_AUDIO", {}).isNotEmpty())
        {
            core->deviceManager.removeAudioCallback (&core->player);
            fakeAudio = std::make_unique<FakeAudio> (core->engine);
        }
       #endif

        mainWindow = std::make_unique<MainWindow> (*core);

        // file association / command line: open a .hemproj
        openFromCommandLine (commandLine);
        if (commandLine.trim().isEmpty())
        {
            const juce::File last (props->getValue ("lastProject"));
            if (last.existsAsFile())
            {
                juce::String warn;
                const bool ok = core->project.loadFrom (last, warn);
                if (warn.isNotEmpty())   // say it: a lane would otherwise just stay silent
                    juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                                            ok ? "Project loaded with warnings" : "Open failed", warn);
            }
        }
    }

    void shutdown() override
    {
        if (core != nullptr)
        {
            auto* props = core->settings.getUserSettings();
            if (auto state = core->deviceManager.createStateXml())
                props->setValue ("audioDeviceState", state.get());
            props->setValue ("lastProject", core->project.getCurrentFile().getFullPathName());
            core->settings.saveIfNeeded();
        }

        mainWindow = nullptr;   // UI first (detaches OpenGL, stops VBlank)
       #if HEM_SCREENSHOT_HOOKS
        fakeAudio = nullptr;
       #endif

        if (core != nullptr)
        {
            core->deviceManager.removeMidiInputDeviceCallback ({}, &core->player);
            core->deviceManager.removeAudioCallback (&core->player);
            core->player.setProcessor (nullptr);
            core->deviceManager.closeAudioDevice();
            core = nullptr;
        }
        juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
    }

    /** Window X, File > Quit, Alt+F4 and Windows shutting down all come through here. */
    void systemRequestedQuit() override
    {
        if (core == nullptr) { quit(); return; }
        core->project.saveChangesThen ("closing", [] { juce::JUCEApplication::getInstance()->quit(); });
    }

    void anotherInstanceStarted (const juce::String& commandLine) override { openFromCommandLine (commandLine); }

private:
    void openFromCommandLine (const juce::String& commandLine)
    {
        const auto path = commandLine.trim().unquoted();
        if (path.isEmpty() || core == nullptr)
            return;
        const juce::File f (path);
        if (f.existsAsFile() && f.hasFileExtension (ProjectManager::kExtension))
        {
            core->project.saveChangesThen ("opening " + f.getFileNameWithoutExtension(), [this, f]
            {
                juce::String warn;
                if (! core->project.loadFrom (f, warn) || warn.isNotEmpty())
                    juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Open project", warn);
            });
        }
    }

    HEMLookAndFeel lookAndFeel;
    std::unique_ptr<AppCore> core;
    std::unique_ptr<MainWindow> mainWindow;
   #if HEM_SCREENSHOT_HOOKS
    std::unique_ptr<FakeAudio> fakeAudio;
   #endif
};
} // namespace hem

START_JUCE_APPLICATION (hem::HybridStudioApplication)
