#include "MainComponent.h"
#include "IO/WavExporter.h"
#include "IO/FileRouting.h"
#ifndef HEM_VERSION_STRING
 #define HEM_VERSION_STRING "2.0.9 Mobile 1"
#endif
#include "IO/PickedFile.h"
#include "UI/PlateImages.h"
#if ! JUCE_ANDROID
 #include "HEMBinaryData.h"
#endif

namespace hem
{
namespace
{
    juce::Image loadFaceplate()
    {
        // ImageCache-backed load of the embedded master faceplate.
       #if JUCE_ANDROID
        auto img = plates::load ("00-Blank-DAW-Template-Original-Faceplate.png");
       #else
        auto img = juce::ImageCache::getFromMemory (HEMBinary::_00BlankDAWTemplateOriginalFaceplate_png,
                                                    HEMBinary::_00BlankDAWTemplateOriginalFaceplate_pngSize);
       #endif
        jassert (img.isValid());
        jassert (img.getWidth() == layout::kRefWidth && img.getHeight() == layout::kRefHeight);
        return img;
    }

    juce::String dbText (float linear)
    {
        if (linear < 1.0e-5f) return " -inf";
        return juce::String (juce::Decibels::gainToDecibels (linear), 1).paddedLeft (' ', 5);
    }

    enum MenuIds
    {
        idNew = 1, idOpen, idSave, idSaveAs, idExport, idAudio, idQuit,
        idClearPattern = 20, idClearSamples, idResetMixer, idResetMaster, idCancelLearn, idClearMappings,
        idPage0 = 40, idPage1, idPage2, idPage3, idPage4, idPage5, idPage6, idPage7, idMaximise, idAbout, idManual,
        idImportMidi = 90,
        idImportLane0 = 100   // ... + kNumLanes - 1
    };
}

//==============================================================================
MainComponent::MainComponent (juce::AudioDeviceManager& dm, HybridEngine& e, SampleLoader& l, ProjectManager& p)
    : deviceManager (dm), engine (e), loader (l), project (p),
      canvas (loadFaceplate()), lights (canvas.faceplate)
{
    setOpaque (true);
    setWantsKeyboardFocus (true);
    services.status = [this] (const juce::String& s) { setStatus (s); };
    controls.shortcuts = [this] (const juce::KeyPress& k) { return keyPressed (k); };   // plugin windows pass their keys on

    addAndMakeVisible (canvas);
    canvas.setBounds (0, 0, layout::kRefWidth, layout::kRefHeight);

    // --- non-interactive overlays on the painted artwork ---
    lights.setBounds (canvas.getLocalBounds());
    canvas.addAndMakeVisible (lights);
    meterMasks.setBounds (canvas.getLocalBounds());
    canvas.addAndMakeVisible (meterMasks);
    inReadout.setBounds (layout::inputReadout);
    outReadout.setBounds (layout::outputReadout);
    canvas.addAndMakeVisible (inReadout);
    canvas.addAndMakeVisible (outReadout);

    buildChrome();

    // --- main glass viewport: tab bar + pages ---
    const auto glass = layout::mainGlass;
    auto tabBar = glass.withHeight (28).reduced (6, 3);
    const char* names[] = { "MIXER", "SEQUENCER", "MASTER", "ANALYZER", "RACK", "SUNO FIX", "BEAT FORGE", "SONG FORGE" };
    for (int i = 0; i < kNumPages; ++i)
    {
        auto* t = tabs.add (new juce::TextButton (names[i]));
        t->setRadioGroupId (0x48454d);
        t->setClickingTogglesState (true);
        setAccent (*t, i >= 6 ? colours::amber : colours::cyan);
        t->onClick = [this, i] { showPage (i); };
        t->setBounds (tabBar.removeFromLeft (i >= 6 ? 110 : 94).reduced (2, 0));
        canvas.addAndMakeVisible (t);
    }
    statusLabel.setBounds (tabBar.reduced (8, 0));
    statusLabel.setJustificationType (juce::Justification::centredRight);
    statusLabel.setColour (juce::Label::textColourId, colours::dimText);
    statusLabel.setFont (juce::Font (juce::FontOptions (12.0f)));
    statusLabel.setMinimumHorizontalScale (0.9f);
    canvas.addAndMakeVisible (statusLabel);

    const auto pageArea = glass.withTrimmedTop (30).reduced (2);
    for (auto* page : pages)
    {
        page->setBounds (pageArea);
        canvas.addChildComponent (page);
    }

    // a message too long for the corner is shown in full for a few seconds, on the frame between the page and the
    // transport so it never covers a control
    statusBar.setBounds (glass.getX() + 6, (glass.getBottom() + layout::bottomStrip.getY()) / 2 - 13, glass.getWidth() - 12, 26);
    statusBar.setJustificationType (juce::Justification::centred);
    statusBar.setFont (juce::Font (juce::FontOptions (13.5f)));
    statusBar.setMinimumHorizontalScale (0.7f);
    statusBar.setColour (juce::Label::textColourId, colours::text);
    statusBar.setColour (juce::Label::backgroundColourId, juce::Colour (0xf0101820));
    statusBar.setColour (juce::Label::outlineColourId, colours::cyan.withAlpha (0.7f));
    statusBar.setInterceptsMouseClicks (false, false);
    canvas.addChildComponent (statusBar);

    // --- secondary viewports ---
    transport.setBounds (layout::bottomStrip);
    transport.onExport = [this] { exportWav(); };
    canvas.addAndMakeVisible (transport);
    cornerScope.setBounds (layout::cornerScope.reduced (4));
    canvas.addAndMakeVisible (cornerScope);

    project.onProjectChanged = [this] { projectChanged(); };
    project.onStatus = [this] (const juce::String& s) { setStatus (s); };

    showPage (0);
    setStatus ("Ready  |  " + juce::String (lights.getLitPixelCount()) + " light pixels mapped");

   #if HEM_SCREENSHOT_HOOKS   // developer builds only: drive the UI for automated manual screenshots
    runScreenshotHooks();
   #endif

   #if ! JUCE_ANDROID
    openGL.setComponentPaintingEnabled (true);
    openGL.setImageCacheSize (96 * 1024 * 1024);   // faceplate + 3D parts stay on the graphics card
    openGL.attachTo (*this);
   #else
    nav.setThumbnail (canvas.faceplate);
    nav.addAction ("Menu", [this] { showMenu (0, nav.getActionButton (0)); });
    addChildComponent (nav);
    pinch.attach (canvas, layout::kRefWidth, layout::kRefHeight);
   #endif

    vblank = std::make_unique<juce::VBlankAttachment> (this, [this] { onFrame(); });
}

MainComponent::~MainComponent()
{
    pinch.detach();
    sunoFixWindow.reset();
    moduleWindows.clear();
    vblank.reset();
    openGL.detach();
    project.onProjectChanged = nullptr;
    project.onStatus = nullptr;
}

void MainComponent::buildChrome()
{
    auto place = [this] (juce::Component& c, juce::Rectangle<int> r) { c.setBounds (r); canvas.addAndMakeVisible (c); };

    place (dragZone, layout::dragZone);
    dragZone.onDoubleClick = [this] { toggleMaximise(); };

    place (hamburger, layout::hamburgerZone);
    place (fileMenu, layout::fileZone);
    place (editMenu, layout::editZone);
    place (studioMenu, layout::studioZone);
    place (minimise, layout::minimiseZone);
    place (maximise, layout::maximiseZone);
    place (close, layout::closeZone);

    hamburger.onClick  = [this] { showMenu (0, &hamburger); };
    fileMenu.onClick   = [this] { showMenu (1, &fileMenu); };
    editMenu.onClick   = [this] { showMenu (2, &editMenu); };
    studioMenu.onClick = [this] { showMenu (3, &studioMenu); };
    minimise.onClick = [this] { if (auto* peer = getPeer()) peer->setMinimised (true); };
    maximise.onClick = [this] { toggleMaximise(); };
    close.onClick = [] { juce::JUCEApplication::getInstance()->systemRequestedQuit(); };

    for (auto* z : { &hamburger, &fileMenu, &editMenu, &studioMenu, &minimise, &maximise, &close })
        z->setMouseCursor (juce::MouseCursor::PointingHandCursor);
    hamburger.setTooltip ("Menu");
    minimise.setTooltip ("Minimise");
    maximise.setTooltip ("Maximise / Restore");
    close.setTooltip ("Quit");
}

//==============================================================================
void MainComponent::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colours::black); // letterbox
}

void MainComponent::resized()
{
    applyView();
}

void MainComponent::applyView()
{
    const auto vl = computeViewLayout (getLocalBounds(), layout::kRefWidth, layout::kRefHeight, view);
    canvas.setTransform (vl.transform);
    if (kTouchBuild)
    {
        nav.setBounds (vl.navArea);
        nav.setPortrait (vl.portrait);
        nav.setVisible (! vl.navArea.isEmpty());
        nav.toFront (false);
        for (auto& [idx, win] : moduleWindows)
            win->setBounds (getLocalBounds());
       #if JUCE_ANDROID
        if (sunoFixWindow != nullptr)
            sunoFixWindow->setBounds (getLocalBounds());
       #endif
    }
}

void MainComponent::showPage (int index)
{
    currentPage = juce::jlimit (0, kNumPages - 1, index);
    for (int i = 0; i < kNumPages; ++i)
    {
        pages[i]->setVisible (i == currentPage);
        tabs[i]->setToggleState (i == currentPage, juce::dontSendNotification);
    }
}

void MainComponent::setStatus (const juce::String& s)
{
    statusLabel.setText (s, juce::dontSendNotification);
    statusLabel.setTooltip (s);
    const bool fits = juce::GlyphArrangement::getStringWidth (statusLabel.getFont(), s) <= (float) statusLabel.getWidth() - 12.0f;
    statusBar.setText (s, juce::dontSendNotification);
    statusBar.setVisible (! fits);
    statusBarUntil = juce::Time::getMillisecondCounter() + 9000;
}

void MainComponent::projectChanged()
{
    mixer.refreshNames();
    sequencer.refreshNames();
    songForgePage.reloadText();
    controls.registry.refresh (engine);
    if (auto* w = dynamic_cast<juce::DocumentWindow*> (getTopLevelComponent()))
    {
        const auto f = project.getCurrentFile();
        w->setName ("Hybrid Studio 2.0" + (f.existsAsFile() ? " - " + f.getFileNameWithoutExtension() : juce::String()));
    }
}

//==============================================================================
// 60 fps telemetry loop (message thread). The audio thread is only ever read
// through atomics; every PeakCell is consumed exactly once here.
//==============================================================================
void MainComponent::explainSilenceIfNeeded()
{
    juce::StringArray silentSeq;
    bool anyAudible = false, anyLoaded = false;
    if (engine.getAPVTS().getRawParameterValue (beatforge::id::on)->load() > 0.5f && ! engine.getBeatForge().getPattern().isEmpty())
        anyAudible = anyLoaded = true;   // Beat Forge is playing
    for (int i = 0; i < kNumLanes; ++i)
    {
        if (! services.laneHasSample (i)) continue;
        anyLoaded = true;
        const bool stem = engine.getAPVTS().getRawParameterValue (pid::laneMode (i))->load() > 0.5f;
        if (stem || engine.getLanePattern (i) != 0) anyAudible = true;
        else silentSeq.add (juce::String (i + 1));
    }
    if (! anyLoaded)
        setStatus ("Nothing loaded yet - File > Open (Ctrl+O) to add WAV / MP3 files, or make a beat on the BEAT FORGE page");
    else if (! anyAudible)
        setStatus ("Silent: lane " + silentSeq.joinIntoString (", ")
                   + " is in SEQ mode with no steps lit. Set it to STEM (Mixer page) or light steps on the Sequencer page.");
}

void MainComponent::onFrame()
{
    ++frameCount;
    {
        const bool playing = engine.getAPVTS().getRawParameterValue (pid::play)->load() > 0.5f;
        if (playing && ! lastPlaying) explainSilenceIfNeeded();
        lastPlaying = playing;
    }
    if (statusBar.isVisible() && juce::Time::getMillisecondCounter() > statusBarUntil)
        statusBar.setVisible (false);
    auto& t = engine.getTelemetry();

    UiFrame f;
    for (int i = 0; i < kNumLanes; ++i)
        f.lanePeak[(size_t) i] = t.lanePeak[(size_t) i].take();
    f.inL = t.inPeakL.take();   f.inR = t.inPeakR.take();
    f.outL = t.outPeakL.take(); f.outR = t.outPeakR.take();
    f.outRms = t.outRms.take();
    f.compGr = t.compGrDb.take();
    f.limGr = t.limGrDb.take();
    f.clip = t.clipDb.take();
    f.trigger = t.triggerFlash.take();
    f.step = t.playStep.load();

    engine.dispatchMidiParameterChanges();

    const int learn = engine.getMidiLearnTarget();
    if (learn != lastLearnTarget)
    {
        lastLearnTarget = learn;
        controls.registry.refresh (engine);
        setStatus (learn >= 0 ? "MIDI Learn: move a hardware control..." : "MIDI mapping updated");
    }
    else if (learn >= 0)
    {
        controls.registry.repaintLearning();
    }

    const bool newSpectrum = hub.update();

    captureModuleFrames();
    rackPage.poll (moduleFrames);
    for (auto& [idx, win] : moduleWindows)
        win->getEditor().frame (moduleFrames[(size_t) idx]);

    sunoFix.poll();
    if (sunoFixWindow != nullptr)
        sunoFixWindow->getEditor().frame();
    if (currentPage == 5 && (frameCount % 3) == 0)
        sunoFixPage.poll();
    if (currentPage == 6)
        beatForgePage.poll();

    // pages
    mixer.updateMeters (f);
    sequencer.poll();
    if (currentPage == 2) master.poll (f);
    if (currentPage == 3)
    {
        if (newSpectrum) analyzer.onNewSpectrum();
        analyzer.repaintLive();
    }
    transport.repaintLive();
    cornerScope.repaint();

    // painted LED meters + readouts
    meterMasks.setLevels (f.inL, f.inR, f.outL, f.outR);

    const auto now = juce::Time::getMillisecondCounter();
    if (now - holdStamp > 800)
    {
        holdStamp = now;
        inHoldL = inHoldR = outHoldL = outHoldR = grHold = clipHold = 0.0f;
    }
    inHoldL = juce::jmax (inHoldL, f.inL);   inHoldR = juce::jmax (inHoldR, f.inR);
    outHoldL = juce::jmax (outHoldL, f.outL); outHoldR = juce::jmax (outHoldR, f.outR);
    grHold = juce::jmax (grHold, f.limGr);
    inReadout.setLines ("L" + dbText (inHoldL) + "   R" + dbText (inHoldR), "dBFS peak");
    clipHold = juce::jmax (clipHold, f.clip);
    outReadout.setLines ("L" + dbText (outHoldL) + "   R" + dbText (outHoldR),
                         "LIM " + juce::String (grHold, 1) + "  CLIP " + juce::String (clipHold, 1) + " dB");

    // audio-reactive border lights
    const float rmsDb = juce::Decibels::gainToDecibels (f.outRms, -100.0f);
    const float cyanTarget = juce::jlimit (0.0f, 1.0f, (rmsDb + 42.0f) / 36.0f);
    const float amberTarget = juce::jlimit (0.0f, 1.0f, juce::jmax (f.trigger * 0.9f, juce::jmax (f.limGr, f.clip) / 6.0f));
    cyanDrive  = cyanTarget  > cyanDrive  ? cyanDrive  + (cyanTarget  - cyanDrive)  * 0.6f : cyanDrive  * 0.90f;
    amberDrive = amberTarget > amberDrive ? amberTarget : amberDrive * 0.84f;
    lights.setDrive (cyanDrive, amberDrive);

    if (frameCount % 60 == 0)
        engine.collectGarbage();
}

//==============================================================================
void MainComponent::captureModuleFrames()
{
    auto& rack = engine.getRack();
    for (int i = 1; i <= kNumModuleTypes; ++i)
    {
        auto* m = rack.getModule (i);
        if (m == nullptr) continue;
        auto& f = moduleFrames[(size_t) i];
        auto& t = m->telemetry;
        f.inL = t.inL.take(); f.inR = t.inR.take(); f.outL = t.outL.take(); f.outR = t.outR.take();
        for (size_t c = 0; c < f.peak.size(); ++c)
        {
            f.peak[c] = t.peak[c].take();
            f.state[c] = t.state[c].load (std::memory_order_relaxed);
        }
    }
}

void MainComponent::openModuleWindow (int idx)
{
    if (auto it = moduleWindows.find (idx); it != moduleWindows.end())
    {
        it->second->toFront (true);
        return;
    }
    const auto* info = moduleInfo (idx);
    auto* module = engine.getRack().getModule (idx);
    if (info == nullptr || module == nullptr)
        return;

    juce::Component::SafePointer<MainComponent> safe (this);
    moduleWindows[idx] = std::make_unique<ModuleWindow> (controls, *info, *module, [safe, idx]
    {
        // defer: the window must not be deleted from inside its own callback
        juce::MessageManager::callAsync ([safe, idx] { if (safe != nullptr) safe->moduleWindows.erase (idx); });
    });
   #if JUCE_ANDROID
    addAndMakeVisible (*moduleWindows[idx]);   // phone: the plate is a full-screen overlay, not a second window
    moduleWindows[idx]->setBounds (getLocalBounds());
    moduleWindows[idx]->toFront (true);
   #endif
}

void MainComponent::openSunoFix()
{
    if (sunoFixWindow != nullptr)
    {
        sunoFixWindow->toFront (true);
        return;
    }
    juce::Component::SafePointer<MainComponent> safe (this);
    sunoFixWindow = std::make_unique<SunoFixWindow> (controls, sunoFix, [safe]
    {
        juce::MessageManager::callAsync ([safe] { if (safe != nullptr) safe->sunoFixWindow.reset(); });
    });
   #if JUCE_ANDROID
    addAndMakeVisible (*sunoFixWindow);
    sunoFixWindow->setBounds (getLocalBounds());
    sunoFixWindow->toFront (true);
   #endif
}

//==============================================================================
juce::PopupMenu MainComponent::makeFileMenu()
{
    juce::PopupMenu m;
    m.addItem (idNew, "New Project  (Ctrl+N)");
    m.addItem (idOpen, "Open...  audio, MIDI or project  (Ctrl+O)");
    juce::PopupMenu lanes;
    for (int i = 0; i < kNumLanes; ++i)
        lanes.addItem (idImportLane0 + i, "Lane " + juce::String (i + 1)
                                          + (services.laneHasSample (i) ? "   (replace " + services.laneName (i) + ")" : juce::String()));
    m.addSubMenu ("Import Audio to Lane", lanes);
    m.addItem (idImportMidi, "Import MIDI Pattern...");
    m.addItem (idSave, "Save  (Ctrl+S)");
    m.addItem (idSaveAs, "Save As...  (Ctrl+Shift+S)");
    m.addSeparator();
    m.addItem (idExport, "Export WAV...  (Ctrl+E)");
    m.addSeparator();
    m.addItem (idAudio, "Audio / MIDI Settings...");
    m.addSeparator();
    m.addItem (idQuit, "Quit");
    return m;
}

juce::PopupMenu MainComponent::makeEditMenu()
{
    juce::PopupMenu m;
    m.addItem (idClearPattern, "Clear Pattern");
    m.addItem (idClearSamples, "Clear All Samples");
    m.addSeparator();
    m.addItem (idResetMixer, "Reset Mixer");
    m.addItem (idResetMaster, "Reset Master Bus");
    m.addSeparator();
    m.addItem (idCancelLearn, "Cancel MIDI Learn", engine.getMidiLearnTarget() >= 0);
    m.addItem (idClearMappings, "Clear All MIDI Mappings");
    return m;
}

juce::PopupMenu MainComponent::makeStudioMenu()
{
    juce::PopupMenu m;
    const char* names[] = { "Mixer", "Sequencer", "Master Bus", "Analyzer", "Insert Rack", "Suno Fix", "Beat Forge", "Song Forge" };
    for (int i = 0; i < kNumPages; ++i)
        m.addItem (idPage0 + i, names[i], true, currentPage == i);
    m.addSeparator();
    m.addItem (idMaximise, "Maximise / Restore");
    m.addItem (idManual, "User Manual  (F1)");
    m.addItem (idAbout, "About Hybrid Studio 2.0");
    return m;
}

void MainComponent::showMenu (int which, juce::Component* target)
{
    juce::PopupMenu m;
    if (which == 0)
    {
        m.addSubMenu ("File", makeFileMenu());
        m.addSubMenu ("Edit", makeEditMenu());
        m.addSubMenu ("Studio", makeStudioMenu());
    }
    else
    {
        m = which == 1 ? makeFileMenu() : (which == 2 ? makeEditMenu() : makeStudioMenu());
    }

    juce::Component::SafePointer<MainComponent> safe (this);
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (target),
                     [safe] (int r) { if (safe != nullptr && r != 0) safe->handleMenu (r); });
}

void MainComponent::resetParameters (const juce::StringArray& prefixes)
{
    for (auto* p : engine.getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (p))
            for (auto& prefix : prefixes)
                if (r->getParameterID().startsWith (prefix))
                {
                    r->beginChangeGesture();
                    r->setValueNotifyingHost (r->getDefaultValue());
                    r->endChangeGesture();
                }
}

void MainComponent::handleMenu (int r)
{
    switch (r)
    {
        case idNew:     confirmNewProject(); break;
        case idOpen:    openWithChooser(); break;
        case idSave:    project.save(); break;
        case idSaveAs:  project.saveAsWithChooser(); break;
        case idExport:  exportWav(); break;
        case idAudio:   showAudioSettings(); break;
        case idQuit:    juce::JUCEApplication::getInstance()->systemRequestedQuit(); break;

        case idClearPattern: engine.clearPattern(); setStatus ("Pattern cleared"); break;
        case idClearSamples:
            for (int i = 0; i < kNumLanes; ++i) loader.clearLane (i);
            projectChanged();
            break;
        case idResetMixer:  resetParameters ({ "lane" }); break;
        case idResetMaster: resetParameters ({ "eq_", "comp_", "lim_", "master_" }); break;
        case idCancelLearn: engine.cancelMidiLearn(); break;
        case idClearMappings:
            engine.setMidiMapState (juce::ValueTree ("MIDIMAP"));
            controls.registry.refresh (engine);
            break;

        case idPage0: case idPage1: case idPage2: case idPage3: case idPage4: case idPage5: case idPage6: case idPage7: showPage (r - idPage0); break;
        case idMaximise: toggleMaximise(); break;
        case idManual: openManual(); break;
        case idAbout:
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::NoIcon, "Hybrid Studio 2.0",
                "Hybrid Elite Mafia Studio Suite\nVersion " + juce::String (HEM_VERSION_STRING)
                + "\n" + juce::SystemStats::getJUCEVersion()
                + "\n\nMIDI: notes 36-48 trigger lanes 1-13. Right-click any control for MIDI Learn."
                + "\n\n(c) 2026 Steven Reliford / Hybrid Elite Mafia. All rights reserved."
                + "\nFree software: free to use, not for resale or redistribution."
                + "\nMusic you make with it is yours. Full terms: License.txt in the install folder.");
            break;
        case idImportMidi:
        {
            chooser = std::make_unique<juce::FileChooser> ("Import a MIDI file as the step pattern",
                lastOpenFolder.isDirectory() ? lastOpenFolder : juce::File::getSpecialLocation (juce::File::userMusicDirectory),
                "*.mid;*.midi;*.smf");
            juce::Component::SafePointer<MainComponent> safe (this);
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                  [safe] (const juce::FileChooser& fc)
            {
                const auto picked = io::pickedFile (fc);
                if (safe == nullptr || ! picked.existsAsFile()) return;
                safe->lastOpenFolder = picked.getParentDirectory();
                safe->services.importMidiFile (picked);
            });
            break;
        }
        default:
            if (r >= idImportLane0 && r < idImportLane0 + kNumLanes)
                services.loadLaneWithChooser (r - idImportLane0, chooser);
            break;
    }
}

void MainComponent::openWithChooser()
{
    auto start = lastOpenFolder.isDirectory() ? lastOpenFolder
                                              : juce::File::getSpecialLocation (juce::File::userMusicDirectory);
    chooser = std::make_unique<juce::FileChooser> ("Open audio, MIDI or a project", start, routing::openWildcard());
    juce::Component::SafePointer<MainComponent> safe (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::canSelectMultipleItems,
                          [safe] (const juce::FileChooser& fc)
    {
        const auto picked = io::pickedFiles (fc);
        if (safe == nullptr || picked.isEmpty()) return;
        safe->lastOpenFolder = picked.getFirst().getParentDirectory();
        safe->services.openFiles (picked);
    });
}

void MainComponent::confirmNewProject()
{
    bool hasWork = project.getCurrentFile() != juce::File();
    for (int i = 0; i < kNumLanes; ++i)
        hasWork = hasWork || services.laneHasSample (i) || engine.getLanePattern (i) != 0;

    auto doNew = [this]
    {
        project.newProject();
        setStatus ("New project - all lanes, pattern and settings cleared");
    };
    if (project.hasUnsavedChanges()) { project.saveChangesThen ("starting a new project", doNew); return; }
    if (! hasWork) { doNew(); return; }

    juce::Component::SafePointer<MainComponent> safe (this);
    juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "New Project",
        "Start a new project? Samples, the pattern and all settings are cleared.\nThis one is saved.",
        "New Project", "Cancel", nullptr,
        juce::ModalCallbackFunction::create ([safe, doNew] (int ok) { if (ok == 1 && safe != nullptr) doNew(); }));
}

bool MainComponent::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (auto& f : files)
        if (routing::classify (juce::File (f)) != routing::Kind::other) return true;
    return false;
}

void MainComponent::filesDropped (const juce::StringArray& files, int, int)
{
    juce::Array<juce::File> fs;
    for (auto& f : files) fs.add (juce::File (f));
    services.openFiles (fs);
}

void MainComponent::showAudioSettings()
{
    juce::DialogWindow::LaunchOptions o;
    auto* selector = new juce::AudioDeviceSelectorComponent (deviceManager, 0, 0, 2, 2, true, false, true, false);
    const auto screen = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userArea;
    selector->setSize (juce::jmin (560, screen.getWidth() - 24), juce::jmin (480, screen.getHeight() - 80));
    o.content.setOwned (selector);
    o.dialogTitle = "Audio / MIDI Settings";
    o.dialogBackgroundColour = juce::Colour (0xff0a0e13);
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = ! kTouchBuild;
    o.resizable = false;
    o.launchAsync();
}

void MainComponent::exportWav()
{
    juce::Component::SafePointer<MainComponent> safe (this);
    WavExportJob::showExportDialog (engine, [safe] (bool ok, juce::String msg)
    {
        if (safe == nullptr) return;
        safe->setStatus (msg);
        if (! ok && msg != "Export cancelled.")
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Export failed", msg);
    });
}

juce::File MainComponent::manualFile()
{
    return juce::File::getSpecialLocation (juce::File::currentExecutableFile)
               .getParentDirectory().getChildFile ("Manual").getChildFile ("index.html");
}

void MainComponent::openManual()
{
   #if JUCE_ANDROID
    juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon, "User Manual",
        "The illustrated manual is part of the Windows version.\n\nOn the phone: tap Menu for pages, projects and export. "
        "Pinch with two fingers to zoom, and drag with two fingers to move around. You can also use + / - and drag the blue box on the small map. Fit resets the view. "
        "Tap any plugin in the RACK page to open it full screen; tap Close to return.");
    return;
   #endif
    const auto f = manualFile();
    if (f.existsAsFile() && f.startAsProcess())   // opens in the default web browser
    {
        setStatus ("User manual opened in your web browser");
        return;
    }
    juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "User Manual",
        "The manual could not be opened.\nExpected at: " + f.getFullPathName()
        + "\n\nReinstalling Hybrid Studio puts it back.");
}

void MainComponent::toggleMaximise()
{
    if (auto* w = dynamic_cast<juce::ResizableWindow*> (getTopLevelComponent()))
        w->setFullScreen (! w->isFullScreen());
}

bool MainComponent::keyPressed (const juce::KeyPress& k)
{
    const auto mods = k.getModifiers();
    if (k == juce::KeyPress::F1Key)
    {
        openManual();
        return true;
    }
    if (k == juce::KeyPress::spaceKey)
    {
        auto* p = engine.getAPVTS().getParameter (pid::play);
        p->beginChangeGesture();
        p->setValueNotifyingHost (p->getValue() > 0.5f ? 0.0f : 1.0f);
        p->endChangeGesture();
        return true;
    }
    if (mods.isCommandDown())
    {
        const auto c = juce::CharacterFunctions::toLowerCase (k.getTextCharacter() != 0 ? k.getTextCharacter() : (juce::juce_wchar) k.getKeyCode());
        if (c == 's') { mods.isShiftDown() ? project.saveAsWithChooser() : project.save(); return true; }
        if (c == 'o') { openWithChooser(); return true; }
        if (c == 'n') { confirmNewProject(); return true; }
        if (c == 'e') { exportWav(); return true; }
    }
    if (k.getKeyCode() >= '1' && k.getKeyCode() <= '0' + kNumPages && ! mods.isAnyModifierKeyDown())
    {
        showPage (k.getKeyCode() - '1');
        return true;
    }
    if (k == juce::KeyPress::escapeKey && engine.getMidiLearnTarget() >= 0)
    {
        engine.cancelMidiLearn();
        return true;
    }
    return false;
}

#if HEM_SCREENSHOT_HOOKS
//==============================================================================
// Developer builds only (-DHEM_SCREENSHOT_HOOKS=1): environment variables drive the UI so the
// manual's pictures can be captured headless. HEM_DUMP writes every visible control's screen
// rectangle + parameter id as JSON so the callout numbers land on the right control.
namespace
{
    juce::String envStr (const char* n) { return juce::SystemStats::getEnvironmentVariable (n, {}); }

    void dumpComponent (juce::Component& c, juce::Array<juce::var>& out, int depth)
    {
        if (! c.isShowing()) return;
        auto* o = new juce::DynamicObject();
        const auto r = c.getScreenBounds();
        o->setProperty ("x", r.getX()); o->setProperty ("y", r.getY());
        o->setProperty ("w", r.getWidth()); o->setProperty ("h", r.getHeight());
        o->setProperty ("depth", depth);
        o->setProperty ("type", juce::String (typeid (c).name()));
        if (c.getName().isNotEmpty()) o->setProperty ("name", c.getName());
        if (auto* b = dynamic_cast<juce::Button*> (&c))     o->setProperty ("text", b->getButtonText());
        if (auto* l = dynamic_cast<juce::Label*> (&c))      o->setProperty ("text", l->getText());
        if (auto* cb = dynamic_cast<juce::ComboBox*> (&c))  o->setProperty ("text", cb->getText());
        if (auto* lb = dynamic_cast<LearnableBase*> (&c))  o->setProperty ("param", lb->learnParamId());
        out.add (juce::var (o));
        for (auto* ch : c.getChildren())
            dumpComponent (*ch, out, depth + 1);
    }
}

void MainComponent::runScreenshotHooks()
{
    auto& apvts = engine.getAPVTS();
    auto setParam = [&apvts] (const juce::String& id, float plain)
    {
        if (auto* p = apvts.getParameter (id))
            p->setValueNotifyingHost (p->convertTo0to1 (plain));
    };

    if (const auto page = envStr ("HEM_PAGE"); page.isNotEmpty()) showPage (page.getIntValue());
    if (const auto sel = envStr ("HEM_SELECT"); sel.isNotEmpty()) beatForge.select (sel.getIntValue());
    if (const auto genre = envStr ("HEM_GENRE"); genre.isNotEmpty()) setParam (beatforge::id::genre, (float) genre.getIntValue());
    if (envStr ("HEM_GENERATE").isNotEmpty())
        juce::Timer::callAfterDelay (300, [this] { beatForge.generate(); });
    if (const auto locks = envStr ("HEM_LOCK"); locks.isNotEmpty())              // e.g. "0,4"
        juce::Timer::callAfterDelay (500, [locks, setParam]
        {
            for (auto& t : juce::StringArray::fromTokens (locks, ",", {}))
                setParam (beatforge::id::lock (t.getIntValue()), 1.0f);
        });
    if (const auto text = envStr ("HEM_PROMPT"); text.isNotEmpty())
        beatForgePage.setPromptText (text);
    if (const auto srv = envStr ("HEM_SONG_SERVER"); srv.isNotEmpty()) songForgePage.setServer (srv);
    if (const auto txt = envStr ("HEM_SONG_TEXT"); txt.isNotEmpty())      // "style|lyrics" (\n = new line)
        songForgePage.setTexts (txt.upToFirstOccurrenceOf ("|", false, false), txt.fromFirstOccurrenceOf ("|", false, false).replace ("\\n", "\n"));
    if (const auto at = envStr ("HEM_SONG_GENERATE_AT"); at.isNotEmpty())
        juce::Timer::callAfterDelay (at.getIntValue(), [this] { songForgePage.generate(); });
    if (const auto at = envStr ("HEM_SONG_LOAD_AT"); at.isNotEmpty())
        juce::Timer::callAfterDelay (at.getIntValue(), [this] { songForgePage.loadTake (0); });
    if (const auto pg = envStr ("HEM_PAGE_LATER"); pg.isNotEmpty())           // "ms,page"
        juce::Timer::callAfterDelay (pg.upToFirstOccurrenceOf (",", false, false).getIntValue(),
                                     [this, p = pg.fromFirstOccurrenceOf (",", false, false).getIntValue()] { showPage (p); });
    if (envStr ("HEM_PRINT").isNotEmpty())
        juce::Timer::callAfterDelay (800, [this]
        {
            std::vector<int> tracks, lanes;
            beatForge.printPlan (tracks, lanes);
            beatForge.startPrint (tracks, lanes, 8);
        });
    if (const auto mod = envStr ("HEM_MODULE"); mod.isNotEmpty())               // 1..31: insert in slot 1 + open
    {
        setParam (rackSlotParamId (0), (float) mod.getIntValue());
        juce::Timer::callAfterDelay (1500, [this, m = mod.getIntValue()] { openModuleWindow (m); });
    }
    if (const auto rack = envStr ("HEM_RACK"); rack.isNotEmpty())              // e.g. "9,2,28": fill slots 1..n
    {
        const auto ids = juce::StringArray::fromTokens (rack, ",", {});
        for (int s = 0; s < ids.size() && s < kRackSlots; ++s)
            setParam (rackSlotParamId (s), (float) ids[s].getIntValue());
    }
    if (const auto steps = envStr ("HEM_STEPS"); steps.isNotEmpty())            // "lane:step,step;lane:..." (0-based)
        for (auto& lane : juce::StringArray::fromTokens (steps, ";", {}))
            for (auto& st : juce::StringArray::fromTokens (lane.fromFirstOccurrenceOf (":", false, false), ",", {}))
                engine.setStep (lane.upToFirstOccurrenceOf (":", false, false).getIntValue(), st.getIntValue(), true);
    if (const auto at = envStr ("HEM_PLAY_AT"); at.isNotEmpty())
        juce::Timer::callAfterDelay (at.getIntValue(), [setParam] { setParam (pid::loop, 1.0f); setParam (pid::play, 1.0f); });
    if (const auto at = envStr ("HEM_ANALYSE_AT"); at.isNotEmpty())
        juce::Timer::callAfterDelay (at.getIntValue(), [this] { sunoFix.startAnalysis(); });
    if (envStr ("HEM_SUNOFIX").isNotEmpty())
        juce::Timer::callAfterDelay (envStr ("HEM_SUNOFIX").getIntValue() > 1 ? envStr ("HEM_SUNOFIX").getIntValue() : 1500,
                                     [this]
        {
            if (const auto lane = envStr ("HEM_SF_LANE"); lane.isNotEmpty()) sunoFix.selectLane (lane.getIntValue());
            openSunoFix();
        });
    if (const auto dlg = envStr ("HEM_DIALOG"); dlg.isNotEmpty())
        juce::Timer::callAfterDelay (envStr ("HEM_DIALOG_AT").getIntValue() > 0 ? envStr ("HEM_DIALOG_AT").getIntValue() : 2000,
                                     [this, dlg]
        {
            if (dlg == "audio")       showAudioSettings();
            else if (dlg == "aikey")  beatForge.showKeyDialog();
            else if (dlg == "print")  beatForge.printToLanes();
            else if (dlg == "export") exportWav();
            else if (dlg == "songsetup") songForgePage.showSetup();
            else if (dlg.startsWith ("menu"))
            {
                const int w = dlg.getLastCharacters (1).getIntValue();
                juce::Component* t[] = { &hamburger, &fileMenu, &editMenu, &studioMenu };
                showMenu (w, t[juce::jlimit (0, 3, w)]);
            }
        });
    if (const auto file = envStr ("HEM_DUMP_MODULES"); file.isNotEmpty())       // every plugin's control table
    {
        juce::Array<juce::var> mods;
        for (int i = 1; i <= kNumModuleTypes; ++i)
            if (const auto* info = moduleInfo (i))
            {
                auto* m = new juce::DynamicObject();
                m->setProperty ("index", i); m->setProperty ("name", juce::String (info->name));
                m->setProperty ("plate", juce::String (info->plate));
                juce::Array<juce::var> cs;
                for (const auto& c : info->controls)
                {
                    auto* o = new juce::DynamicObject();
                    o->setProperty ("kind", (int) c.kind);
                    o->setProperty ("param", juce::String (c.param));
                    o->setProperty ("text", juce::String (c.text));
                    o->setProperty ("option", c.option);
                    o->setProperty ("display", (int) c.display);
                    o->setProperty ("meter", (int) c.meter);
                    o->setProperty ("format", juce::String (c.format));
                    o->setProperty ("selector", juce::String (c.selector));
                    const auto local = juce::String (c.param).replace ("#", "1");
                    for (const auto& p : info->params)
                        if (local == p.id)
                        {
                            o->setProperty ("pname", p.name);
                            o->setProperty ("choices", p.choices.joinIntoString (" / "));
                        }
                    o->setProperty ("area", juce::Array<juce::var> { c.area.getX(), c.area.getY(), c.area.getWidth(), c.area.getHeight() });
                    o->setProperty ("box", juce::Array<juce::var> { c.valueBox.getX(), c.valueBox.getY(), c.valueBox.getWidth(), c.valueBox.getHeight() });
                    cs.add (juce::var (o));
                }
                m->setProperty ("controls", cs);
                mods.add (juce::var (m));
            }
        juce::File (file).replaceWithText (juce::JSON::toString (juce::var (mods), true));
    }
    if (const auto file = envStr ("HEM_DUMP"); file.isNotEmpty())
        juce::Timer::callAfterDelay (envStr ("HEM_DUMP_AT").getIntValue() > 0 ? envStr ("HEM_DUMP_AT").getIntValue() : 7000,
                                     [file]
        {
            juce::Array<juce::var> all;
            auto& desk = juce::Desktop::getInstance();
            for (int i = 0; i < desk.getNumComponents(); ++i)
                if (auto* top = desk.getComponent (i))
                    dumpComponent (*top, all, 0);
            juce::File (file).replaceWithText (juce::JSON::toString (juce::var (all), true));
        });
}
#endif

} // namespace hem
