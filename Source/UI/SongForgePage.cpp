#include "SongForgePage.h"
#include "Engine/SongForgeParams.h"
#include "IO/PickedFile.h"

namespace hem
{
using namespace songforge;

namespace
{
    constexpr const char* kServerKey = "server";
    constexpr const char* kApiKeyKey = "apiKey";
    constexpr const char* kFolderKey = "aceFolder";
    constexpr const char* kDownloadPage = "https://github.com/ACE-Step/ACE-Step-1.5/blob/main/docs/en/INSTALL.md";

    void styleEditor (juce::TextEditor& e, bool multi)
    {
        e.setMultiLine (multi, true);
        e.setReturnKeyStartsNewLine (multi);
        e.setScrollbarsShown (multi);
        e.setColour (juce::TextEditor::backgroundColourId, juce::Colour (0xff0b1016));
        e.setColour (juce::TextEditor::outlineColourId, colours::cyan.withAlpha (0.4f));
        e.setColour (juce::TextEditor::focusedOutlineColourId, colours::cyan);
        e.setColour (juce::TextEditor::textColourId, colours::text);
        e.setFont (juce::Font (juce::FontOptions (13.0f)));
    }

    void styleCaption (juce::Label& l, const juce::String& text)
    {
        l.setText (text, juce::dontSendNotification);
        l.setColour (juce::Label::textColourId, colours::gold);
        l.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
    }
}

//==============================================================================
SongForgePage::SongForgePage (UIServices& u)
    : ui (u),
      seconds (u.controls, id::seconds, "LENGTH s", colours::amber),
      bpm (u.controls, id::bpm, "BPM (0=AUTO)"),
      takeCount (u.controls, id::takes, "TAKES", colours::gold),
      key (u.controls, id::key), timeSig (u.controls, id::timeSig), language (u.controls, id::language),
      smart (u.controls, id::smart), instrumental (u.controls, id::instrumental)
{
    juce::PropertiesFile::Options o;
    o.applicationName = "SongForge";
    o.folderName = "Hybrid Elite Mafia";
    o.filenameSuffix = ".settings";
    o.osxLibrarySubFolder = "Application Support";
    settings = std::make_unique<juce::PropertiesFile> (o);

    auto& ap = ui.engine.getAPVTS();

    engineLabel.setFont (juce::Font (juce::FontOptions (13.0f, juce::Font::bold)));
    addAndMakeVisible (engineLabel);
    startButton.onClick = [this] { startEngine(); };
    startButton.setTooltip ("Starts ACE-Step's own server (start_api_server.bat) in its own window. Keep that window open while you make songs.");
    setAccent (startButton, colours::green);
    setupButton.onClick = [this] { showSetup(); };
    setupButton.setTooltip ("Where ACE-Step is installed, its server address and (optional) API key");
    for (auto* b : { &startButton, &setupButton }) addAndMakeVisible (*b);

    styleCaption (styleLabel, "STYLE  (genre, instruments, mood, voice)");
    styleCaption (lyricsLabel, "LYRICS  (use [Verse] [Chorus] [Bridge] tags; empty = instrumental)");
    styleCaption (takesLabel, "TAKES");
    for (auto* l : { &styleLabel, &lyricsLabel, &takesLabel }) addAndMakeVisible (*l);

    styleEditor (style, true);
    style.setTextToShowWhenEmpty ("e.g. dark outlaw country, slow, baritone male vocal, slide guitar, harmonica, dusty drums", colours::dimText);
    styleEditor (lyrics, true);
    lyrics.setTextToShowWhenEmpty ("[Verse]\nfirst lines...\n\n[Chorus]\nhook...", colours::dimText);
    style.onTextChange = [this] { storeText(); };
    lyrics.onTextChange = [this] { storeText(); };
    addAndMakeVisible (style);
    addAndMakeVisible (lyrics);

    for (auto* k : { &seconds, &bpm, &takeCount }) addAndMakeVisible (*k);
    takeCount.getSlider().setTooltip ("How many versions to make at once. 8 GB graphics cards (RTX 4060 / 5060 laptops): 2 at most.");
    seconds.getSlider().setTooltip ("Song length in seconds (10 - 600)");
    bpm.getSlider().setTooltip ("Tempo; 0 lets ACE-Step pick");
    key.addItemList (keyChoices(), 1);
    timeSig.addItemList (timeSigChoices(), 1);
    language.addItemList (languageChoices(), 1);
    keyAtt = std::make_unique<ComboAttachment> (ap, id::key, key);
    timeSigAtt = std::make_unique<ComboAttachment> (ap, id::timeSig, timeSig);
    languageAtt = std::make_unique<ComboAttachment> (ap, id::language, language);
    key.setTooltip ("Key (Auto lets ACE-Step pick)");
    timeSig.setTooltip ("Time signature (Auto lets ACE-Step pick)");
    language.setTooltip ("Language of the lyrics");
    for (auto* c : { &key, &timeSig, &language }) addAndMakeVisible (*c);

    smart.setButtonText ("SMART");
    styleToggle (smart, colours::cyan);
    smart.setTooltip ("ACE-Step's planner writes the song structure first: better songs, slower. Needs more than 6 GB of graphics memory.");
    instrumental.setButtonText ("INSTRUMENTAL");
    styleToggle (instrumental, colours::gold);
    instrumental.setTooltip ("No vocals: the lyrics are ignored");
    smartAtt = std::make_unique<ButtonAttachment> (ap, id::smart, smart);
    instrumentalAtt = std::make_unique<ButtonAttachment> (ap, id::instrumental, instrumental);
    addAndMakeVisible (smart);
    addAndMakeVisible (instrumental);

    generateButton.onClick = [this] { generate(); };
    generateButton.setTooltip ("Make the song with ACE-Step on this computer");
    setAccent (generateButton, colours::amber);
    cancelButton.onClick = [this] { cancel(); };
    loadButton.onClick = [this] { loadTake (takeList.getSelectedRow() >= 0 ? takeList.getSelectedRow() : 0); };
    loadButton.setTooltip ("Put the selected take into the next free lane (STEM mode), ready for SUNO FIX, the Rack and the mixer");
    folderButton.onClick = [this] { if (takesFolder.isDirectory()) takesFolder.revealToUser(); };
    for (auto* b : { &generateButton, &cancelButton, &loadButton, &folderButton }) addAndMakeVisible (*b);

    progressLabel.setFont (juce::Font (juce::FontOptions (12.5f)));
    progressLabel.setColour (juce::Label::textColourId, colours::text);
    progressLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (progressLabel);

    takeList.setModel (this);
    takeList.setRowHeight (26);
    takeList.setColour (juce::ListBox::backgroundColourId, juce::Colour (0xff0b1016));
    takeList.setColour (juce::ListBox::outlineColourId, colours::cyan.withAlpha (0.3f));
    takeList.setOutlineThickness (1);
    addAndMakeVisible (takeList);

    health.setServer (server(), apiKey());
    reloadText();
    startTimerHz (4);
    timerCallback();
}

SongForgePage::~SongForgePage()
{
    stopTimer();
    job.reset();
    takeList.setModel (nullptr);
}

juce::String SongForgePage::server() const { return settings->getValue (kServerKey, ace::kDefaultServer); }
juce::String SongForgePage::apiKey() const { return settings->getValue (kApiKeyKey); }
juce::File SongForgePage::aceFolder() const { return juce::File (settings->getValue (kFolderKey)); }

void SongForgePage::reloadText()
{
    auto& st = ui.engine.getAPVTS().state;
    style.setText (st.getProperty (kStyleProp).toString(), false);
    lyrics.setText (st.getProperty (kLyricsProp).toString(), false);
}

void SongForgePage::storeText()
{
    auto& st = ui.engine.getAPVTS().state;
    st.setProperty (kStyleProp, style.getText(), nullptr);
    st.setProperty (kLyricsProp, lyrics.getText(), nullptr);
}

void SongForgePage::setServer (const juce::String& url)
{
    settings->setValue (kServerKey, url);
    health.setServer (server(), apiKey());
    engineLabel.setText ({}, juce::dontSendNotification);
}

void SongForgePage::setTexts (const juce::String& s, const juce::String& l)
{
    style.setText (s, true);
    lyrics.setText (l, true);
}

//==============================================================================
void SongForgePage::resized()
{
    auto r = getLocalBounds().reduced (6);
    auto top = r.removeFromTop (30);
    setupButton.setBounds (top.removeFromRight (80).reduced (2));
    startButton.setBounds (top.removeFromRight (124).reduced (2));
    top.removeFromLeft (20);
    engineLabel.setBounds (top);
    r.removeFromTop (4);

    auto right = r.removeFromRight (400);
    r.removeFromRight (8);
    // left: style + lyrics
    styleLabel.setBounds (r.removeFromTop (18));
    style.setBounds (r.removeFromTop (54));
    r.removeFromTop (4);
    lyricsLabel.setBounds (r.removeFromTop (18));
    lyrics.setBounds (r);

    // right: settings, GENERATE, takes
    auto knobs = right.removeFromTop (82);
    const int kw = knobs.getWidth() / 3;
    seconds.setBounds (knobs.removeFromLeft (kw));
    bpm.setBounds (knobs.removeFromLeft (kw));
    takeCount.setBounds (knobs);
    auto row = right.removeFromTop (28);
    const int cw = row.getWidth() / 3;
    key.setBounds (row.removeFromLeft (cw).reduced (2));
    timeSig.setBounds (row.removeFromLeft (cw).reduced (2));
    language.setBounds (row.reduced (2));
    right.removeFromTop (4);
    row = right.removeFromTop (28);
    smart.setBounds (row.removeFromLeft (row.getWidth() / 2).reduced (2));
    instrumental.setBounds (row.reduced (2));
    right.removeFromTop (6);
    row = right.removeFromTop (40);
    cancelButton.setBounds (row.removeFromRight (90).reduced (2));
    generateButton.setBounds (row.reduced (2));
    progressLabel.setBounds (right.removeFromTop (36));
    auto bottom = right.removeFromBottom (30);
    folderButton.setBounds (bottom.removeFromRight (120).reduced (2));
    loadButton.setBounds (bottom.reduced (2));
    takesLabel.setBounds (right.removeFromTop (18));
    takeList.setBounds (right.reduced (0, 2));
}

void SongForgePage::paint (juce::Graphics& g)
{
    // engine light
    const auto c = engineLabel.getBounds();
    const auto led = juce::Rectangle<float> ((float) c.getX() - 16.0f, (float) c.getCentreY() - 6.0f, 12.0f, 12.0f);
    g.setColour ((engineUp ? colours::green : colours::red).withAlpha (0.9f));
    g.fillEllipse (led);
    g.setColour (juce::Colours::white.withAlpha (0.4f));
    g.drawEllipse (led, 1.0f);
}

void SongForgePage::timerCallback()
{
    const bool up = health.isUp();
    if (up != engineUp || engineLabel.getText().isEmpty())
    {
        engineUp = up;
        if (up)
            engineLabel.setText ("ACE-STEP ENGINE READY  (" + server() + ")", juce::dontSendNotification);
        else if (engineStartedAt != 0 && juce::Time::getMillisecondCounter() - engineStartedAt < 15u * 60u * 1000u)
            engineLabel.setText ("ACE-STEP ENGINE STARTING... (the first start downloads the model: several GB, can take a while)", juce::dontSendNotification);
        else
            engineLabel.setText ("ACE-STEP ENGINE NOT RUNNING  - press START ENGINE (or SET UP the first time)", juce::dontSendNotification);
        engineLabel.setColour (juce::Label::textColourId, up ? colours::green : colours::text);
        repaint();
    }
    generateButton.setEnabled (job == nullptr);
    cancelButton.setEnabled (job != nullptr);
    loadButton.setEnabled (! takes.isEmpty());
    folderButton.setEnabled (takesFolder.isDirectory());
    lyrics.setEnabled (! instrumental.getToggleState());
}

//==============================================================================
ace::Request SongForgePage::makeRequest() const
{
    auto& ap = ui.engine.getAPVTS();
    auto get = [&ap] (const char* p) { return ap.getRawParameterValue (p)->load(); };
    ace::Request r;
    r.style = style.getText();
    r.lyrics = lyrics.getText();
    r.instrumental = get (id::instrumental) > 0.5f;
    r.seconds = get (id::seconds);
    r.bpm = juce::roundToInt (get (id::bpm));
    const int k = juce::roundToInt (get (id::key));
    r.key = k > 0 ? keyChoices()[k] : juce::String();
    r.timeSignature = timeSigValue (juce::roundToInt (get (id::timeSig)));
    r.language = languages()[(size_t) juce::jlimit (0, (int) languages().size() - 1, juce::roundToInt (get (id::language)))].first;
    r.takes = juce::roundToInt (get (id::takes));
    r.smart = get (id::smart) > 0.5f;
    return r;
}

void SongForgePage::generate()
{
    if (job != nullptr) return;
    const auto req = makeRequest();
    if (req.style.trim().isEmpty())
    {
        progressLabel.setText ("Type a STYLE first (genre, instruments, mood, voice).", juce::dontSendNotification);
        return;
    }
    if (! engineUp)
        progressLabel.setText ("The engine does not answer yet - trying anyway...", juce::dontSendNotification);
    takesFolder = io::workFolder ("Song Forge").getChildFile (juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H-%M-%S"));
    jobStart = juce::Time::getMillisecondCounterHiRes();
    juce::Component::SafePointer<SongForgePage> safe (this);
    job = std::make_unique<ace::Job> (req, server(), apiKey(), takesFolder,
                                      [safe] (const juce::String& text) { if (safe != nullptr) safe->progressLabel.setText (text, juce::dontSendNotification); },
                                      [safe] (ace::Result r) { if (safe != nullptr) safe->finished (std::move (r)); });
    job->start();
    ui.status ("SONG FORGE: making " + juce::String (req.takes) + " take(s), " + juce::String ((int) req.seconds) + " s each...");
    timerCallback();
}

void SongForgePage::cancel()
{
    if (job != nullptr) job->cancel();
}

void SongForgePage::finished (ace::Result r)
{
    // the worker thread has ended (it posted this as its last act); join it before freeing
    job.reset();
    if (! r.ok)
    {
        progressLabel.setText ((r.cancelled ? juce::String ("Cancelled.") : "Could not make the song: " + r.error), juce::dontSendNotification);
        ui.status ("SONG FORGE: " + (r.cancelled ? juce::String ("cancelled") : r.error));
        timerCallback();
        return;
    }
    takes = r.takes;
    takeList.updateContent();
    takeList.selectRow (0);
    takeList.repaint();
    const int secs = juce::roundToInt (r.secondsTaken);
    progressLabel.setText (juce::String (takes.size()) + " take(s) ready in " + juce::String (secs / 60) + ":" + juce::String (secs % 60).paddedLeft ('0', 2)
                               + ". Pick one and press LOAD TO LANE (or double-click it).", juce::dontSendNotification);
    ui.status ("SONG FORGE: " + juce::String (takes.size()) + " take(s) saved in " + takesFolder.getFullPathName());
    timerCallback();
}

int SongForgePage::loadTake (int index)
{
    if (index < 0 || index >= takes.size()) return -1;
    const auto& t = takes.getReference (index);
    if (! t.file.existsAsFile())
    {
        ui.status ("SONG FORGE: the take file is gone (" + t.file.getFullPathName() + ")");
        return -1;
    }
    for (int lane = 0; lane < kNumLanes; ++lane)
        if (! ui.laneHasSample (lane) && ! ui.loading[(size_t) lane])
        {
            if (auto* p = ui.engine.getAPVTS().getParameter (pid::laneMode (lane)))
                p->setValueNotifyingHost (p->convertTo0to1 (1.0f));        // STEM: plays with the transport
            ui.loadLaneFile (lane, t.file);
            ui.status ("SONG FORGE: take " + juce::String (index + 1) + " is in lane " + juce::String (lane + 1) + " - press PLAY");
            return lane;
        }
    ui.status ("SONG FORGE: every lane is in use - clear a lane first");
    return -1;
}

void SongForgePage::paintListBoxItem (int row, juce::Graphics& g, int w, int h, bool selected)
{
    if (row < 0 || row >= takes.size()) return;
    const auto& t = takes.getReference (row);
    g.setColour (selected ? colours::cyan.withAlpha (0.25f) : (row % 2 ? juce::Colour (0xff0d141b) : juce::Colour (0xff0b1016)));
    g.fillRect (0, 0, w, h);
    g.setColour (colours::gold);
    g.setFont (juce::Font (juce::FontOptions (13.0f, juce::Font::bold)));
    g.drawText ("TAKE " + juce::String (row + 1), 8, 0, 70, h, juce::Justification::centredLeft);
    g.setColour (colours::text);
    g.setFont (juce::Font (juce::FontOptions (12.5f)));
    juce::String info;
    const int secs = juce::roundToInt (t.seconds);
    if (secs > 0) info << secs / 60 << ":" << juce::String (secs % 60).paddedLeft ('0', 2) << "   ";
    if (t.bpm > 0.0) info << juce::roundToInt (t.bpm) << " BPM   ";
    if (t.key.isNotEmpty()) info << t.key;
    g.drawText (info, 80, 0, w - 86, h, juce::Justification::centredLeft);
}

//==============================================================================
void SongForgePage::showSetup()
{
    auto* aw = new juce::AlertWindow ("SONG FORGE - set up ACE-Step",
        "SONG FORGE uses ACE-Step 1.5 (free, MIT license) running on THIS computer. Nothing is sent anywhere else.\n\n"
        "1. Press GET ACE-STEP and download the Windows portable package (ACE-Step-1.5.7z, needs an NVIDIA graphics card).\n"
        "2. Unpack it to a folder, e.g. C:\\ACE-Step-1.5\n"
        "3. Pick that folder below, press SAVE, then START ENGINE. The first start downloads the model (several GB).",
        juce::MessageBoxIconType::NoIcon);
    aw->addTextEditor ("folder", aceFolder().getFullPathName(), "ACE-Step folder (the one with start_api_server.bat)");
    aw->addTextEditor ("server", server(), "Server address");
    aw->addTextEditor ("key", apiKey(), "API key (leave empty unless you set one in ACE-Step)");
    aw->addButton ("SAVE", 1, juce::KeyPress (juce::KeyPress::returnKey));
    aw->addButton ("BROWSE...", 2);
    aw->addButton ("GET ACE-STEP", 3);
    aw->addButton ("CANCEL", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    juce::Component::SafePointer<SongForgePage> safe (this);
    aw->enterModalState (true, juce::ModalCallbackFunction::create ([safe, aw] (int result)
    {
        std::unique_ptr<juce::AlertWindow> owner (aw);
        if (safe == nullptr) return;
        if (result == 3) { juce::URL (kDownloadPage).launchInDefaultBrowser(); return; }
        if (result == 2)
        {
            auto chooser = std::make_shared<juce::FileChooser> ("Pick the ACE-Step folder (the one with start_api_server.bat)", safe->aceFolder());
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                                  [safe, chooser] (const juce::FileChooser& fc)
                                  {
                                      if (safe == nullptr || fc.getResult() == juce::File()) return;
                                      safe->settings->setValue (kFolderKey, fc.getResult().getFullPathName());
                                      safe->settings->saveIfNeeded();
                                      safe->showSetup();
                                  });
            return;
        }
        if (result != 1) return;
        auto s = aw->getTextEditorContents ("server").trim();
        if (s.isEmpty()) s = ace::kDefaultServer;
        if (! s.startsWithIgnoreCase ("http")) s = "http://" + s;
        safe->settings->setValue (kServerKey, s);
        safe->settings->setValue (kApiKeyKey, aw->getTextEditorContents ("key").trim());
        safe->settings->setValue (kFolderKey, aw->getTextEditorContents ("folder").trim().unquoted());
        safe->settings->saveIfNeeded();
        safe->health.setServer (safe->server(), safe->apiKey());
        safe->engineLabel.setText ({}, juce::dontSendNotification);
        safe->timerCallback();
        const auto bat = safe->aceFolder().getChildFile ("start_api_server.bat");
        safe->ui.status (bat.existsAsFile() ? juce::String ("SONG FORGE: ACE-Step found - press START ENGINE")
                                            : "SONG FORGE: start_api_server.bat is not in " + safe->aceFolder().getFullPathName());
    }), false);
}

void SongForgePage::startEngine()
{
    if (engineUp) { ui.status ("SONG FORGE: the engine is already running"); return; }
    const auto folder = aceFolder();
    const auto bat = folder.getChildFile ("start_api_server.bat");
    if (! bat.existsAsFile())
    {
        ui.status ("SONG FORGE: tell me where ACE-Step is first (SET UP)");
        showSetup();
        return;
    }
   #if JUCE_WINDOWS
    // its own console window, started in the ACE-Step folder (the .bat expects that); it keeps
    // running when Hybrid Studio closes, like any server you started yourself
    juce::ChildProcess launcher;
    const bool ok = launcher.start (juce::StringArray { "cmd.exe", "/c", "start", "ACE-Step engine", "/D", folder.getFullPathName(),
                                                        bat.getFileName() }, 0);
   #else
    const bool ok = bat.startAsProcess();
   #endif
    engineStartedAt = juce::Time::getMillisecondCounter();
    engineLabel.setText ({}, juce::dontSendNotification);
    timerCallback();
    ui.status (ok ? juce::String ("SONG FORGE: starting ACE-Step in its own window - the light turns green when it is ready")
                  : juce::String ("SONG FORGE: could not start ") + bat.getFullPathName());
}
} // namespace hem
