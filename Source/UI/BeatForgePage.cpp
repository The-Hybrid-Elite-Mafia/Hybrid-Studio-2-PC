#include "BeatForgePage.h"
#include "IO/PickedFile.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace hem
{
using namespace beatforge;

namespace
{
    juce::Colour trackColour (int t)
    {
        static const juce::Colour c[kTracks] = { juce::Colour (0xffff8a1e), juce::Colour (0xfff5c44a), juce::Colour (0xffe8f070), juce::Colour (0xffd9a05b),
                                                 juce::Colour (0xff2ec8ff), juce::Colour (0xff6fe3c1), juce::Colour (0xffb58cff), juce::Colour (0xff7fa8ff) };
        return c[juce::jlimit (0, kTracks - 1, t)];
    }

    juce::String drumName (int pitch)
    {
        switch (pitch)
        {
            case drum::kick: return "KICK";        case drum::rim: return "RIM";       case drum::snare: return "SNARE";
            case drum::clap: return "CLAP";        case drum::snare2: return "SN+CLP"; case drum::hatClosed: return "CLOSED";
            case drum::hatPedal: return "PEDAL";   case drum::hatOpen: return "OPEN";  case drum::tomLow: return "TOM L";
            case drum::tomMid: return "TOM M";     case drum::tomHigh: return "TOM H"; case drum::crash: return "CRASH";
            case drum::tamb: return "TAMB";        case drum::cowbell: return "COWBELL"; case drum::shaker: return "SHAKER";
            case drum::clave: return "CLAVE";      default: return juce::String (pitch);
        }
    }

    juce::String noteName (int pitch) { return juce::MidiMessage::getMidiNoteName (pitch, true, true, 4); }

    std::unique_ptr<juce::AudioFormatWriter> wavWriter (const juce::File& f, double rate)
    {
        f.deleteFile();
        auto fos = std::make_unique<juce::FileOutputStream> (f);
        if (! fos->openedOk()) return {};
        std::unique_ptr<juce::OutputStream> stream (std::move (fos));
        const auto opts = juce::AudioFormatWriterOptions{}.withSampleRate (rate).withNumChannels (2).withBitsPerSample (24);
        juce::WavAudioFormat wav;
        return wav.createWriterFor (stream, opts);
    }

    /** Renders each chosen track alone (with its own reverb / delay sends) to a 24-bit WAV, off the audio thread. */
    class PrintJob final : public juce::ThreadWithProgressWindow
    {
    public:
        PrintJob (HybridEngine& live, const Pattern& p, std::vector<int> trackList, int barsToPrint, double sampleRate, juce::File dir,
                  std::function<void (bool, juce::String, std::vector<juce::File>)> onDone)
            : juce::ThreadWithProgressWindow ("Beat Forge - printing tracks to lanes", true, true, 10000, "Cancel"),
              tracks (std::move (trackList)), bars (barsToPrint), rate (sampleRate), folder (std::move (dir)), done (std::move (onDone))
        {
            JUCE_ASSERT_MESSAGE_THREAD
            auto& ap = live.getAPVTS();
            bpm = ap.getRawParameterValue (pid::bpm)->load();
            swing = ap.getRawParameterValue (pid::swing)->load();
            bf.bind (ap);            // reads the live knob values (atomics); never writes them
            bf.setPattern (p);
        }

        void run() override
        {
            folder.createDirectory();
            const double stepLen = BeatForgeEngine::stepSamples (rate, bpm);
            const auto length = (juce::int64) std::ceil (bars * 16 * stepLen + 2.5 * rate);   // + reverb / delay tail
            constexpr int block = 1024;
            juce::AudioBuffer<float> buf (2, block);
            for (size_t k = 0; k < tracks.size() && ! threadShouldExit(); ++k)
            {
                const int t = tracks[k];
                setStatusMessage ("Printing " + trackName (t) + "...");
                bf.prepare (rate, block);   // fresh voices + effects for each track
                bf.setIsolatedTrack (t);
                const auto file = folder.getChildFile ("BF " + trackName (t).toLowerCase().replaceSection (0, 1, trackName (t).substring (0, 1)) + ".wav");
                auto w = wavWriter (file, rate);
                if (w == nullptr) { error = "Cannot write " + file.getFullPathName(); return; }
                for (juce::int64 pos = 0; pos < length && ! threadShouldExit(); pos += block)
                {
                    const int n = (int) juce::jmin ((juce::int64) block, length - pos);
                    buf.clear();
                    // notes stop at the printed length; the tail rings out
                    bf.process (buf.getWritePointer (0), buf.getWritePointer (1), n, pos < (juce::int64) (bars * 16 * stepLen), pos, bpm, swing);
                    if (! w->writeFromAudioSampleBuffer (buf, 0, n)) { error = "Disk write failed."; return; }
                    setProgress (((double) k + (double) pos / (double) length) / (double) tracks.size());
                }
                w.reset();
                files.push_back (file);
            }
        }

        void threadComplete (bool cancelled) override
        {
            if (cancelled || threadShouldExit()) { for (auto& f : files) f.deleteFile(); done (false, "Print cancelled.", {}); }
            else if (error.isNotEmpty()) done (false, error, {});
            else done (true, {}, files);
            delete this;
        }

    private:
        BeatForgeEngine bf;
        std::vector<int> tracks;
        int bars;
        double rate, bpm = 120.0, swing = 50.0;
        juce::File folder;
        std::function<void (bool, juce::String, std::vector<juce::File>)> done;
        std::vector<juce::File> files;
        juce::String error;
    };
}

//==============================================================================
// Controller
//==============================================================================
BeatForgeController::BeatForgeController (UIServices& u) : ui (u) {}
BeatForgeController::~BeatForgeController() { job.reset(); }

void BeatForgeController::select (int track)
{
    selected = juce::jlimit (0, kTracks - 1, track);
    sendChangeMessage();
}

void BeatForgeController::setParam (const juce::String& id, float plain)
{
    if (auto* p = ui.engine.getAPVTS().getParameter (id))
    {
        p->beginChangeGesture();
        p->setValueNotifyingHost (p->convertTo0to1 (plain));
        p->endChangeGesture();
    }
}

uint32_t BeatForgeController::newSeed() { return (uint32_t) random.nextInt() ^ (uint32_t) juce::Time::getMillisecondCounter(); }

ComposeSettings BeatForgeController::settingsFromParams() const
{
    auto& ap = ui.engine.getAPVTS();
    auto v = [&ap] (const juce::String& id) { return ap.getRawParameterValue (id)->load(); };
    ComposeSettings s;
    s.genre = (int) v (id::genre);
    s.key = (int) v (id::key);
    s.scale = (int) v (id::scale);
    s.bars = barsFromIndex ((int) v (id::bars));
    s.density = v (id::density) * 0.01f;
    s.variation = v (id::variation) * 0.01f;
    s.humanize = v (id::humanize) * 0.01f;
    const auto& meta = const_cast<BeatForgeController*> (this)->ui.engine.getBeatForge().meta();
    s.harmonySeed = (uint32_t) (juce::int64) meta.getProperty ("harmonySeed", 1);
    for (int t = 0; t < kTracks; ++t)
    {
        s.trackSeed[(size_t) t] = (uint32_t) (juce::int64) meta.getProperty ("seed" + juce::String (t), t + 1);
        s.locked[(size_t) t] = v (id::lock (t)) > 0.5f;
    }
    return s;
}

bool BeatForgeController::stemsLoaded() const
{
    for (int i = 0; i < kNumLanes; ++i)
        if (ui.laneHasSample (i) && ui.engine.getAPVTS().getRawParameterValue (pid::laneMode (i))->load() > 0.5f)
            return true;
    return false;
}

void BeatForgeController::rememberUndo()
{
    undoPattern = std::make_unique<Pattern> (pattern());
}

void BeatForgeController::applyResult (const Pattern& p, double bpm, const std::array<int, kTracks>& sounds, const juce::String& chords, bool setTempo)
{
    auto& ap = ui.engine.getAPVTS();
    engine().setPattern (p);
    for (int t = bass; t <= pad; ++t)
        if (sounds[(size_t) t] >= 0 && ap.getRawParameterValue (id::lock (t))->load() < 0.5f)
            setParam (id::type (t), (float) sounds[(size_t) t]);
    juce::String tempoNote;
    if (setTempo && bpm > 0.0)
    {
        if (stemsLoaded())
            tempoNote = "  (tempo kept: stems are loaded)";
        else
        {
            setParam (pid::bpm, (float) bpm);
            setParam (pid::swing, (float) Composer::genreSwing ((int) ap.getRawParameterValue (id::genre)->load()));
        }
    }
    if (ap.getRawParameterValue (id::on)->load() < 0.5f) setParam (id::on, 1.0f);
    engine().meta().setProperty ("chords", chords, nullptr);
    sendChangeMessage();
    ui.status ("BEAT FORGE: " + (chords.isNotEmpty() ? chords : juce::String ("new beat")) + tempoNote + "  -  press PLAY");
}

void BeatForgeController::generate()
{
    auto s = settingsFromParams();
    s.harmonySeed = newSeed();
    for (auto& ts : s.trackSeed) ts = newSeed();
    auto& meta = engine().meta();
    meta.setProperty ("harmonySeed", (juce::int64) s.harmonySeed, nullptr);
    for (int t = 0; t < kTracks; ++t) meta.setProperty ("seed" + juce::String (t), (juce::int64) s.trackSeed[(size_t) t], nullptr);

    rememberUndo();
    auto r = std::make_unique<ComposeResult>();
    Composer::compose (s, pattern(), *r);
    std::array<int, kTracks> sounds = r->soundType;
    for (int t = 0; t < kTracks; ++t) if (isDrum (t)) sounds[(size_t) t] = -1;
    const bool setTempo = ui.engine.getAPVTS().getRawParameterValue (id::setTempo)->load() > 0.5f;
    applyResult (r->pattern, r->bpm, sounds, r->chordNames, setTempo);
}

void BeatForgeController::reroll (int track)
{
    if (! engine().meta().hasProperty ("harmonySeed")) { generate(); return; }
    auto s = settingsFromParams();
    s.trackSeed[(size_t) track] = newSeed();
    engine().meta().setProperty ("seed" + juce::String (track), (juce::int64) s.trackSeed[(size_t) track], nullptr);
    for (int t = 0; t < kTracks; ++t) s.locked[(size_t) t] = t != track;
    rememberUndo();
    auto r = std::make_unique<ComposeResult>();
    Composer::compose (s, pattern(), *r);
    engine().setPattern (r->pattern);
    sendChangeMessage();
    ui.status ("BEAT FORGE: new " + trackName (track) + " part (UNDO brings the old one back)");
}

void BeatForgeController::undo()
{
    if (undoPattern == nullptr) return;
    auto back = std::move (undoPattern);
    engine().setPattern (*back);
    sendChangeMessage();
    ui.status ("BEAT FORGE: undone");
}

void BeatForgeController::edit (const std::function<void (Pattern&)>& fn)
{
    auto p = std::make_unique<Pattern> (pattern());
    fn (*p);
    engine().setPattern (*p);
    sendChangeMessage();
}

void BeatForgeController::clearTrack (int track)
{
    rememberUndo();
    edit ([track] (Pattern& p) { p.tracks[(size_t) track].clear(); });
}

juce::String BeatForgeController::getChords() const
{
    return const_cast<BeatForgeController*> (this)->engine().meta().getProperty ("chords").toString();
}

//==============================================================================
void BeatForgeController::askClaude (const juce::String& text, bool editCurrent)
{
    if (job != nullptr) { ui.status ("ASK CLAUDE: still waiting for the last answer..."); return; }
    if (! ai.hasKey())
    {
        ui.status ("ASK CLAUDE needs your own Claude API key first - press AI KEY");
        showKeyDialog();
        return;
    }
    auto& ap = ui.engine.getAPVTS();
    auto v = [&ap] (const juce::String& id) { return ap.getRawParameterValue (id)->load(); };
    ai::Request r;
    r.userText = text;
    r.genre = genreChoices()[(int) v (id::genre)];
    r.key = keyChoices()[(int) v (id::key)];
    r.scale = scaleChoices()[(int) v (id::scale)];
    r.bars = barsFromIndex ((int) v (id::bars));
    r.bpm = v (pid::bpm);
    r.density = v (id::density) * 0.01f;
    r.current = editCurrent && ! pattern().isEmpty() ? &pattern() : nullptr;
    for (int t = 0; t < kTracks; ++t) r.locked[(size_t) t] = v (id::lock (t)) > 0.5f;
    r.model = ai.getModel();
    const int model = r.model;
    engine().meta().setProperty ("lastPrompt", text, nullptr);

    job = std::make_unique<ai::Job> (r, ai.getKey(), [this, model] (std::unique_ptr<ai::Reply> reply)
    {
        job.reset();
        if (reply == nullptr) return;
        if (reply->inputTokens + reply->outputTokens > 0)
            ai.addUsage (model, reply->inputTokens, reply->outputTokens);
        if (! reply->ok)
        {
            ui.status ("ASK CLAUDE: " + reply->error);
            sendChangeMessage();
            return;
        }
        // locked tracks are kept exactly as they were
        auto& ap2 = ui.engine.getAPVTS();
        for (int t = 0; t < kTracks; ++t)
            if (ap2.getRawParameterValue (id::lock (t))->load() > 0.5f)
                reply->pattern.tracks[(size_t) t] = pattern().tracks[(size_t) t];
        rememberUndo();
        setParam (id::bars, (float) (reply->pattern.bars == 1 ? 0 : reply->pattern.bars == 2 ? 1 : reply->pattern.bars == 4 ? 2 : 3));
        const bool setTempo = ap2.getRawParameterValue (id::setTempo)->load() > 0.5f;
        applyResult (reply->pattern, reply->bpm, reply->sound, reply->chords, setTempo);
        const auto u = ai.getUsage();
        ui.status ("ASK CLAUDE: done (about $" + juce::String (ai::estimateCost (model, reply->inputTokens, reply->outputTokens), 3)
                   + ", this month $" + juce::String (u.dollars, 2) + " in " + juce::String (u.requests) + " requests)  -  UNDO to go back");
    });
    job->start();
    sendChangeMessage();
    ui.status ("ASK CLAUDE: writing your beat with " + ai::modelName (model) + " (usually 20 - 60 seconds)...");
}

void BeatForgeController::showKeyDialog()
{
    auto* aw = new juce::AlertWindow ("AI KEY - your own Claude API key",
        "ASK CLAUDE uses YOUR Claude API key, billed to your own Claude account. Nobody else's key is in this app, "
        "and your key never leaves this device except to talk to Claude.\n\n"
        "Get a key at platform.claude.com (Claude Console > API keys). A Max plan includes monthly API credits "
        "once a Console organization is linked in claude.ai > Settings > Billing.\n\n" + ai::AiSettings::storageDescription(),
        juce::MessageBoxIconType::NoIcon);
    aw->addTextEditor ("key", {}, ai.hasKey() ? "New key (now: " + ai.keyHint() + ")" : juce::String ("API key"), true);
    aw->addComboBox ("model", { ai::modelName (ai::sonnet) + "  (about 4 cents a beat)", ai::modelName (ai::opus) + "  (about 7 cents a beat)" }, "Model");
    aw->getComboBoxComponent ("model")->setSelectedItemIndex (ai.getModel());
    const auto u = ai.getUsage();
    aw->addTextBlock ("This month: " + juce::String (u.requests) + " requests, about $" + juce::String (u.dollars, 2)
                      + " (estimate at list prices; monthly plan credits are used first).");
    aw->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    aw->addButton ("Get a key", 3);
    if (ai.hasKey()) aw->addButton ("Forget key", 2);
    aw->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    aw->enterModalState (true, juce::ModalCallbackFunction::create ([this, aw] (int result)
    {
        std::unique_ptr<juce::AlertWindow> owner (aw);
        if (result == 3) { juce::URL (ai::kKeysPage).launchInDefaultBrowser(); return; }
        if (result == 2) { ai.setKey ({}); ui.status ("AI KEY: key removed from this device"); sendChangeMessage(); return; }
        if (result != 1) return;
        ai.setModel (aw->getComboBoxComponent ("model")->getSelectedItemIndex());
        const auto k = aw->getTextEditorContents ("key").trim();
        if (k.isNotEmpty())
        {
            if (! k.startsWith ("sk-ant-"))
                ui.status ("AI KEY: saved - note that Claude API keys usually start with sk-ant-");
            else
                ui.status ("AI KEY: saved (" + ai::modelName (ai.getModel()) + ")");
            ai.setKey (k);
        }
        else
            ui.status ("AI KEY: model set to " + ai::modelName (ai.getModel()));
        sendChangeMessage();
    }), false);
}

//==============================================================================
void BeatForgeController::printToLanes()
{
    if (pattern().isEmpty()) { ui.status ("PRINT TO LANES: nothing to print yet - press GENERATE first"); return; }
    std::vector<int> tracks, freeLanes;
    printPlan (tracks, freeLanes);
    if (freeLanes.empty()) { ui.status ("PRINT TO LANES: every lane is in use - clear some lanes first"); return; }

    const int loop = pattern().lengthSteps() / 16;
    auto* aw = new juce::AlertWindow ("Print Beat Forge to lanes",
        "Each playing Beat Forge track is rendered to its own WAV and loaded into a free lane (STEM mode), "
        "so you can mix, fix and export it with everything else. Beat Forge is then switched off so nothing plays twice.\n\n"
        + juce::String ((int) tracks.size()) + " track(s), " + juce::String ((int) freeLanes.size()) + " free lane(s).",
        juce::MessageBoxIconType::NoIcon);
    juce::StringArray lens;
    juce::Array<int> barsFor;
    for (int b : { 8, 16, 32, 64, 128 })
        if (b >= loop) { lens.add (juce::String (b) + " bars"); barsFor.add (b); }
    aw->addComboBox ("len", lens, "Length");
    aw->getComboBoxComponent ("len")->setSelectedItemIndex (juce::jmin (2, lens.size() - 1));
    aw->addButton ("Print", 1, juce::KeyPress (juce::KeyPress::returnKey));
    aw->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    aw->enterModalState (true, juce::ModalCallbackFunction::create ([this, aw, tracks, freeLanes, barsFor] (int result)
    {
        std::unique_ptr<juce::AlertWindow> owner (aw);
        if (result == 1)
            startPrint (tracks, freeLanes, barsFor[aw->getComboBoxComponent ("len")->getSelectedItemIndex()]);
    }), false);
}

void BeatForgeController::printPlan (std::vector<int>& tracks, std::vector<int>& freeLanes) const
{
    auto& ap = ui.engine.getAPVTS();
    bool anySolo = false;
    for (int t = 0; t < kTracks; ++t) anySolo = anySolo || ap.getRawParameterValue (id::solo (t))->load() > 0.5f;
    for (int t = 0; t < kTracks; ++t)
    {
        const bool audible = ap.getRawParameterValue (id::mute (t))->load() < 0.5f && (! anySolo || ap.getRawParameterValue (id::solo (t))->load() > 0.5f);
        if (audible && pattern().tracks[(size_t) t].count > 0) tracks.push_back (t);
    }
    for (int i = 0; i < kNumLanes; ++i)
        if (! ui.laneHasSample (i) && ! ui.loading[(size_t) i]) freeLanes.push_back (i);
}

void BeatForgeController::startPrint (std::vector<int> tracks, std::vector<int> freeLanes, int bars)
{
    if (tracks.size() > freeLanes.size())
    {
        ui.status ("PRINT TO LANES: only " + juce::String ((int) freeLanes.size()) + " free lanes - printing the first "
                   + juce::String ((int) freeLanes.size()) + " tracks");
        tracks.resize (freeLanes.size());
    }
    const double rate = juce::jmax (44100.0, ui.engine.getTelemetry().sampleRate.load());
    const auto folder = io::workFolder ("Beat Forge").getChildFile (juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H-%M-%S"));
    (new PrintJob (ui.engine, pattern(), tracks, bars, rate, folder,
                   [this, freeLanes] (bool ok, juce::String msg, std::vector<juce::File> files)
    {
        if (! ok) { ui.status ("PRINT TO LANES: " + msg); return; }
        juce::StringArray used;
        for (size_t k = 0; k < files.size() && k < freeLanes.size(); ++k)
        {
            const int lane = freeLanes[k];
            setParam (pid::laneMode (lane), 1.0f);   // STEM: plays with the transport
            ui.loadLaneFile (lane, files[k]);
            used.add (juce::String (lane + 1));
        }
        setParam (id::on, 0.0f);
        ui.status ("PRINT TO LANES: " + juce::String ((int) files.size()) + " tracks now in lanes " + used.joinIntoString (", ")
                   + ". Beat Forge switched off (turn it ON to hear the synths again).");
    }))->launchThread();
}

//==============================================================================
// Note grid
//==============================================================================
NoteGrid::NoteGrid (BeatForgeController& c) : ctrl (c) { setOpaque (false); }

std::vector<int> NoteGrid::rowsFor (int track)
{
    switch (track)
    {
        case kick:  return { 43, 40, 38, 36, 33, 31 };
        case snare: return { drum::snare2, drum::clap, drum::snare, drum::rim };
        case hats:  return { drum::hatOpen, drum::hatPedal, drum::hatClosed };
        case perc:  return { drum::crash, drum::clave, drum::shaker, drum::cowbell, drum::tamb, drum::tomHigh, drum::tomMid, drum::tomLow };
        default: break;
    }
    int lo = 48, hi = 84;
    if (track == bass) { lo = 24; hi = 55; }
    if (track == lead) { lo = 55; hi = 91; }
    std::vector<int> r;
    for (int p = hi; p >= lo; --p) r.push_back (p);
    return r;
}

juce::Rectangle<float> NoteGrid::gridArea() const { return getLocalBounds().toFloat().withTrimmedLeft (54.0f).reduced (0.0f, 2.0f); }

int NoteGrid::rowAt (float y) const
{
    const auto rows = rowsFor (ctrl.selected);
    const auto g = gridArea();
    const int i = (int) std::floor ((y - g.getY()) / (g.getHeight() / (float) rows.size()));
    return juce::isPositiveAndBelow (i, (int) rows.size()) ? rows[(size_t) i] : -1;
}

float NoteGrid::stepAt (float x) const
{
    const auto g = gridArea();
    return (x - g.getX()) / g.getWidth() * (float) ctrl.pattern().lengthSteps();
}

void NoteGrid::setPlayhead (float step)
{
    if (std::abs (step - playhead) > 0.05f || (step < 0.0f) != (playhead < 0.0f)) { playhead = step; repaint(); }
}

void NoteGrid::paint (juce::Graphics& g)
{
    const int t = ctrl.selected;
    const auto& p = ctrl.pattern();
    const auto rows = rowsFor (t);
    const auto area = gridArea();
    const int steps = p.lengthSteps();
    const float rh = area.getHeight() / (float) rows.size(), sw = area.getWidth() / (float) steps;
    const auto col = trackColour (t);

    g.setColour (juce::Colour (0xc0080b10));
    g.fillRoundedRectangle (getLocalBounds().toFloat(), 4.0f);

    for (size_t i = 0; i < rows.size(); ++i)
    {
        const float y = area.getY() + rh * (float) i;
        const int pitch = rows[i];
        const bool black = ! isDrum (t) && juce::MidiMessage::isMidiNoteBlack (pitch);
        g.setColour (black ? juce::Colour (0x40000000) : juce::Colour (0x10ffffff));
        g.fillRect (area.getX(), y, area.getWidth(), rh - 0.5f);
        const bool label = isDrum (t) || pitch % 12 == 0 || rows.size() < 14;
        if (label && rh >= 5.0f)
        {
            g.setColour (isDrum (t) ? colours::text : colours::dimText);
            g.setFont (juce::Font (juce::FontOptions (juce::jlimit (8.0f, 11.0f, rh * 0.9f), juce::Font::bold)));
            g.drawText (isDrum (t) ? drumName (pitch) : noteName (pitch), juce::Rectangle<float> (2.0f, y, 50.0f, rh).toNearestInt(),
                        juce::Justification::centredLeft);
        }
    }
    for (int s = 0; s <= steps; ++s)
    {
        const float x = area.getX() + sw * (float) s;
        if (s % 16 == 0) g.setColour (colours::cyan.withAlpha (0.55f));
        else if (s % 4 == 0) g.setColour (juce::Colour (0x40ffffff));
        else if (sw >= 6.0f) g.setColour (juce::Colour (0x14ffffff));
        else continue;
        g.drawVerticalLine ((int) x, area.getY(), area.getBottom());
    }

    const auto& tn = p.tracks[(size_t) t];
    for (int i = 0; i < tn.count; ++i)
    {
        const auto& n = tn.notes[(size_t) i];
        const auto it = std::find (rows.begin(), rows.end(), (int) n.pitch);
        if (it == rows.end()) continue;
        const float y = area.getY() + rh * (float) (it - rows.begin());
        const float x = area.getX() + sw * n.start;
        const float w = isDrum (t) ? juce::jmax (2.0f, juce::jmin (sw * 0.85f, sw * n.length)) : juce::jmax (2.0f, sw * n.length - 1.0f);
        auto r = juce::Rectangle<float> (x, y + 1.0f, w, juce::jmax (2.0f, rh - 2.0f));
        g.setColour (col.withAlpha (0.35f + 0.65f * (float) n.velocity / 127.0f));
        g.fillRoundedRectangle (r, juce::jmin (3.0f, rh * 0.3f));
        g.setColour (col.brighter (0.4f));
        g.drawRoundedRectangle (r, juce::jmin (3.0f, rh * 0.3f), 0.8f);
    }

    if (playhead >= 0.0f)
    {
        g.setColour (colours::amber);
        const float x = area.getX() + sw * playhead;
        g.fillRect (x - 1.0f, area.getY(), 2.0f, area.getHeight());
    }
    if (tn.count == 0)
    {
        g.setColour (colours::dimText);
        g.setFont (juce::Font (juce::FontOptions (13.0f)));
        g.drawText (isDrum (t) ? "Click a box to add a hit - or press GENERATE" : "Click to add a note, drag right to make it longer - or press GENERATE",
                    area.toNearestInt(), juce::Justification::centred);
    }
}

void NoteGrid::mouseDown (const juce::MouseEvent& e)
{
    dragNote = -1;
    const int pitch = rowAt ((float) e.y);
    const float step = stepAt ((float) e.x);
    if (pitch < 0 || step < 0.0f || step >= (float) ctrl.pattern().lengthSteps()) return;
    const int t = ctrl.selected;
    const auto& tn = ctrl.pattern().tracks[(size_t) t];

    // a click on an existing note removes it
    for (int i = 0; i < tn.count; ++i)
    {
        const auto& n = tn.notes[(size_t) i];
        const float end = n.start + (isDrum (t) ? juce::jmax (0.5f, juce::jmin (1.0f, n.length)) : n.length);
        if (n.pitch == pitch && step >= n.start - 0.05f && step < end)
        {
            ctrl.edit ([t, i] (Pattern& p) { p.tracks[(size_t) t].removeAt (i); });
            return;
        }
    }
    Note n;
    n.start = std::floor (step);
    n.length = isDrum (t) ? 1.0f : 1.0f;
    n.pitch = (unsigned char) pitch;
    n.velocity = 100;
    ctrl.edit ([t, n] (Pattern& p) { p.tracks[(size_t) t].add (n); p.tracks[(size_t) t].sort(); });
    ctrl.engine().audition (t, pitch, 100);
    if (! isDrum (t)) { dragNote = pitch; dragStart = n.start; }
}

void NoteGrid::mouseDrag (const juce::MouseEvent& e)
{
    if (dragNote < 0) return;
    const float end = juce::jmax (dragStart + 1.0f, std::floor (stepAt ((float) e.x)) + 1.0f);
    const int t = ctrl.selected, pitch = dragNote;
    const float start = dragStart;
    ctrl.edit ([t, pitch, start, end] (Pattern& p)
    {
        auto& tn = p.tracks[(size_t) t];
        for (int i = 0; i < tn.count; ++i)
            if (tn.notes[(size_t) i].pitch == pitch && std::abs (tn.notes[(size_t) i].start - start) < 0.01f)
                tn.notes[(size_t) i].length = juce::jmin (end, (float) p.lengthSteps()) - start;
    });
}

void NoteGrid::mouseUp (const juce::MouseEvent&) { dragNote = -1; }

//==============================================================================
// Track row / knob
//==============================================================================
TrackRow::TrackRow (BeatForgeController& c, ControlContext& ctx, int t)
    : ctrl (c), track (t), lock (ctx, id::lock (t)), mute (ctx, id::mute (t)), solo (ctx, id::solo (t)), level (ctx, id::level (t))
{
    auto& ap = ctx.engine.getAPVTS();
    name.setButtonText (trackName (t));
    name.onClick = [this] { ctrl.select (track); };
    name.setTooltip ("Show " + trackName (t) + " in the editor");
    setAccent (name, trackColour (t));
    addAndMakeVisible (name);

    dice.onClick = [this] { ctrl.reroll (track); };
    dice.setTooltip ("New " + trackName (t) + " part, same chords and groove");
    setAccent (dice, colours::cyan);
    addAndMakeVisible (dice);

    lock.setButtonText ("LOCK");  styleToggle (lock, colours::gold);  lock.setTooltip ("Locked tracks are kept when you GENERATE or ASK CLAUDE");
    mute.setButtonText ("M");     styleToggle (mute, colours::red);
    solo.setButtonText ("S");     styleToggle (solo, colours::gold);
    lockAtt = std::make_unique<ButtonAttachment> (ap, id::lock (t), lock);
    muteAtt = std::make_unique<ButtonAttachment> (ap, id::mute (t), mute);
    soloAtt = std::make_unique<ButtonAttachment> (ap, id::solo (t), solo);
    for (auto* b : { &lock, &mute, &solo }) addAndMakeVisible (*b);

    level.setSliderStyle (juce::Slider::LinearHorizontal);
    level.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    setAccent (level, trackColour (t));
    level.setTooltip (trackName (t) + " level");
    levelAtt = std::make_unique<SliderAttachment> (ap, id::level (t), level);
    addAndMakeVisible (level);
}

void TrackRow::resized()
{
    auto r = getLocalBounds().reduced (1, 2);
    name.setBounds (r.removeFromLeft (72));
    r.removeFromLeft (3);
    lock.setBounds (r.removeFromLeft (44)); r.removeFromLeft (2);
    dice.setBounds (r.removeFromLeft (42)); r.removeFromLeft (2);
    mute.setBounds (r.removeFromLeft (26)); r.removeFromLeft (2);
    solo.setBounds (r.removeFromLeft (26)); r.removeFromLeft (4);
    level.setBounds (r);
}

void TrackRow::paint (juce::Graphics& g)
{
    if (ctrl.selected == track)
    {
        g.setColour (trackColour (track).withAlpha (0.16f));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 4.0f);
    }
    if (glow > 0.02f)
    {
        g.setColour (trackColour (track).withAlpha (0.55f * glow));
        g.fillRoundedRectangle (getLocalBounds().toFloat().removeFromLeft (74.0f).reduced (0.0f, 1.0f), 4.0f);
    }
}

TrackKnob::TrackKnob (ControlContext& c, juce::Colour accent) : ctx (c), knob (c, id::knob (0, 0))
{
    styleKnob (knob);
    setAccent (knob, accent);
    addAndMakeVisible (knob);
    caption.setJustificationType (juce::Justification::centred);
    caption.setFont (juce::Font (juce::FontOptions (10.0f, juce::Font::bold)));
    caption.setColour (juce::Label::textColourId, colours::dimText);
    caption.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (caption);
}

void TrackKnob::bind (const juce::String& paramID, const juce::String& text)
{
    att.reset();
    knob.setParamId (paramID);
    att = std::make_unique<SliderAttachment> (ctx.engine.getAPVTS(), paramID, knob);
    caption.setText (text.toUpperCase(), juce::dontSendNotification);
}

void TrackKnob::resized()
{
    auto r = getLocalBounds();
    caption.setBounds (r.removeFromTop (12));
    knob.setBounds (r);
}

//==============================================================================
// Page
//==============================================================================
BeatForgePage::BeatForgePage (UIServices& u, BeatForgeController& c)
    : ui (u), ctrl (c),
      genre (u.controls, id::genre), key (u.controls, id::key), scale (u.controls, id::scale), bars (u.controls, id::bars),
      density (u.controls, id::density, "DENSITY"), variation (u.controls, id::variation, "VARIATION", colours::gold),
      humanize (u.controls, id::humanize, "HUMANIZE", colours::gold),
      setTempo (u.controls, id::setTempo), power (u.controls, id::on),
      master (u.controls, id::master, "LEVEL", colours::amber),
      grid (c), type (u.controls, id::type (bass)),
      pan (u.controls, colours::cyan), rev (u.controls, colours::cyan), dly (u.controls, colours::cyan),
      revSize (u.controls, id::revSize, "REV SIZE"), revTone (u.controls, id::revTone, "REV TONE"),
      dlyFb (u.controls, id::dlyFb, "DLY FDBK"), dlyTime (u.controls, id::dlyTime)
{
    auto& ap = ui.engine.getAPVTS();

    generateButton.onClick = [this] { ctrl.generate(); };
    generateButton.setTooltip ("Write a new beat: chords, bass, drums, keys, pad and melody for the genre, key and scale (locked tracks stay)");
    setAccent (generateButton, colours::amber);
    undoButton.onClick = [this] { ctrl.undo(); };
    undoButton.setTooltip ("Back to the beat before the last GENERATE / DICE / ASK CLAUDE");
    for (auto* b : { &generateButton, &undoButton }) addAndMakeVisible (*b);

    genre.addItemList (genreChoices(), 1);
    key.addItemList (keyChoices(), 1);
    scale.addItemList (scaleChoices(), 1);
    bars.addItemList ({ "1 BAR", "2 BARS", "4 BARS", "8 BARS" }, 1);
    genreAtt = std::make_unique<ComboAttachment> (ap, id::genre, genre);
    keyAtt = std::make_unique<ComboAttachment> (ap, id::key, key);
    scaleAtt = std::make_unique<ComboAttachment> (ap, id::scale, scale);
    barsAtt = std::make_unique<ComboAttachment> (ap, id::bars, bars);
    genre.setTooltip ("Genre the composer writes in");
    key.setTooltip ("Key");
    scale.setTooltip ("Scale");
    bars.setTooltip ("Loop length");
    for (auto* cb : { &genre, &key, &scale, &bars }) addAndMakeVisible (*cb);

    for (auto* k : { &density, &variation, &humanize, &master }) addAndMakeVisible (*k);
    setTempo.setButtonText ("GENRE TEMPO");
    styleToggle (setTempo, colours::cyan);
    setTempo.setTooltip ("GENERATE also sets the tempo and swing for the genre (never while stems are loaded)");
    power.setButtonText ("BEAT FORGE ON");
    styleToggle (power, colours::green);
    power.getProperties().set (props::power, true);
    setTempoAtt = std::make_unique<ButtonAttachment> (ap, id::setTempo, setTempo);
    powerAtt = std::make_unique<ButtonAttachment> (ap, id::on, power);
    addAndMakeVisible (setTempo);
    addAndMakeVisible (power);

    prompt.setTextToShowWhenEmpty ("Tell Claude what to make, e.g. \"dark outlaw country, slow, harmonica answers\"", colours::dimText);
    prompt.setMultiLine (false);
    prompt.setReturnKeyStartsNewLine (false);
    prompt.onReturnKey = [this] { ctrl.askClaude (prompt.getText(), editCurrent.getToggleState()); };
    prompt.setText (ctrl.engine().meta().getProperty ("lastPrompt").toString(), false);
    prompt.setColour (juce::TextEditor::backgroundColourId, juce::Colour (0xff0b1016));
    prompt.setColour (juce::TextEditor::outlineColourId, colours::cyan.withAlpha (0.4f));
    prompt.setColour (juce::TextEditor::textColourId, colours::text);
    prompt.setFont (juce::Font (juce::FontOptions (13.0f)));
    addAndMakeVisible (prompt);
    askButton.onClick = [this] { ctrl.askClaude (prompt.getText(), editCurrent.getToggleState()); };
    askButton.setTooltip ("Claude writes the notes from your description, using your own API key; Beat Forge plays them");
    setAccent (askButton, colours::amber);
    keyButton.onClick = [this] { ctrl.showKeyDialog(); };
    keyButton.setTooltip ("Paste your own Claude API key, pick the model, see this month's cost");
    setAccent (keyButton, colours::cyan);
    editCurrent.setToggleState (true, juce::dontSendNotification);
    editCurrent.setTooltip ("On: Claude changes the current beat. Off: Claude starts from scratch.");
    editCurrent.setColour (juce::ToggleButton::textColourId, colours::dimText);
    editCurrent.setColour (juce::ToggleButton::tickColourId, colours::cyan);
    aiInfo.setFont (juce::Font (juce::FontOptions (10.0f)));
    aiInfo.setColour (juce::Label::textColourId, colours::dimText);
    aiInfo.setJustificationType (juce::Justification::centredRight);
    for (auto* comp : std::initializer_list<juce::Component*> { &askButton, &keyButton, &editCurrent, &aiInfo }) addAndMakeVisible (comp);

    for (int t = 0; t < kTracks; ++t)
        addAndMakeVisible (rows.add (new TrackRow (ctrl, ui.controls, t)));
    addAndMakeVisible (grid);

    soundTitle.setFont (juce::Font (juce::FontOptions (13.0f, juce::Font::bold)));
    soundTitle.setColour (juce::Label::textColourId, colours::gold);
    addAndMakeVisible (soundTitle);
    addChildComponent (type);
    for (auto& k : knobs) { k = std::make_unique<TrackKnob> (ui.controls, colours::gold); addAndMakeVisible (*k); }
    for (auto* k : { &pan, &rev, &dly }) addAndMakeVisible (*k);
    clearButton.onClick = [this] { ctrl.clearTrack (ctrl.selected); };
    clearButton.setTooltip ("Remove every note of the selected track (UNDO brings them back)");
    printButton.onClick = [this] { ctrl.printToLanes(); };
    printButton.setTooltip ("Render each Beat Forge track to a WAV in a free lane, to mix, repair and export with the rest");
    setAccent (clearButton, colours::red);
    setAccent (printButton, colours::amber);
    addAndMakeVisible (clearButton);
    addAndMakeVisible (printButton);

    dlyTime.addItemList (delayChoices(), 1);
    dlyTimeAtt = std::make_unique<ComboAttachment> (ap, id::dlyTime, dlyTime);
    dlyTime.setTooltip ("Delay time (follows the tempo)");
    for (auto* comp : std::initializer_list<juce::Component*> { &revSize, &revTone, &dlyFb, &dlyTime }) addAndMakeVisible (comp);
    chordsLabel.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
    chordsLabel.setColour (juce::Label::textColourId, colours::cyan);
    chordsLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (chordsLabel);

    ctrl.addChangeListener (this);
    rebindTrack();
}

BeatForgePage::~BeatForgePage() { ctrl.removeChangeListener (this); }

void BeatForgePage::rebindTrack()
{
    const int t = ctrl.selected;
    if (t != bound)
    {
        bound = t;
        auto& ap = ui.engine.getAPVTS();
        typeAtt.reset();
        type.clear (juce::dontSendNotification);
        const auto types = typeChoices (t);
        type.setVisible (! types.isEmpty());
        if (! types.isEmpty())
        {
            type.setParamId (id::type (t));
            type.addItemList (types, 1);
            typeAtt = std::make_unique<ComboAttachment> (ap, id::type (t), type);
        }
        for (int k = 0; k < kKnobs; ++k)
            knobs[(size_t) k]->bind (id::knob (t, k), knobSpecs (t)[(size_t) k].name);
        pan.bind (id::pan (t), "Pan");
        rev.bind (id::rev (t), "Reverb");
        dly.bind (id::dly (t), "Delay");
        soundTitle.setText (trackName (t) + "  SOUND", juce::dontSendNotification);
        for (auto* r : rows) r->repaint();
    }
    const auto chords = ctrl.getChords();
    chordsLabel.setText (chords.isNotEmpty() ? "CHORDS  " + chords : juce::String(), juce::dontSendNotification);
    askButton.setButtonText (ctrl.isAsking() ? "WAITING..." : "ASK CLAUDE");
    askButton.setEnabled (! ctrl.isAsking());
    undoButton.setEnabled (ctrl.canUndo());
    auto& aiS = ctrl.aiSettings();
    const auto u = aiS.getUsage();
    aiInfo.setText (aiS.hasKey() ? ai::modelName (aiS.getModel()).fromFirstOccurrenceOf ("Claude ", false, false) + "  $" + juce::String (u.dollars, 2) + " this month"
                                 : juce::String ("no key yet"), juce::dontSendNotification);
    grid.repaint();
}

void BeatForgePage::resized()
{
    auto r = getLocalBounds().reduced (6, 4);

    // row A: composer
    auto a = r.removeFromTop (58);
    generateButton.setBounds (a.removeFromLeft (112).reduced (2, 8));
    undoButton.setBounds (a.removeFromLeft (58).reduced (2, 12));
    a.removeFromLeft (6);
    auto combos = a.removeFromLeft (300);
    auto c1 = combos.removeFromTop (29), c2 = combos;
    genre.setBounds (c1.removeFromLeft (176).reduced (2, 3));
    key.setBounds (c1.reduced (2, 3));
    scale.setBounds (c2.removeFromLeft (176).reduced (2, 3));
    bars.setBounds (c2.reduced (2, 3));
    a.removeFromLeft (6);
    for (auto* k : { &density, &variation, &humanize }) k->setBounds (a.removeFromLeft (64));
    a.removeFromLeft (6);
    auto toggles = a.removeFromLeft (120);
    setTempo.setBounds (toggles.removeFromTop (29).reduced (2, 3));
    power.setBounds (toggles.reduced (2, 3));
    master.setBounds (a.removeFromLeft (64));

    // row B: ask Claude
    auto b = r.removeFromTop (30);
    keyButton.setBounds (b.removeFromRight (72).reduced (2, 2));
    aiInfo.setBounds (b.removeFromRight (128));
    askButton.setBounds (b.removeFromRight (112).reduced (2, 2));
    editCurrent.setBounds (b.removeFromRight (118));
    prompt.setBounds (b.reduced (2, 3));
    r.removeFromTop (4);

    // bottom: sound panel + effects
    auto d = r.removeFromBottom (96);
    auto titleRow = d.removeFromTop (22);
    soundTitle.setBounds (titleRow.removeFromLeft (130));
    type.setBounds (titleRow.removeFromLeft (130).reduced (2, 1));
    printButton.setBounds (titleRow.removeFromRight (140).reduced (2, 1));
    clearButton.setBounds (titleRow.removeFromRight (110).reduced (2, 1));
    chordsLabel.setBounds (titleRow.reduced (8, 0));
    for (auto& k : knobs) k->setBounds (d.removeFromLeft (62));
    d.removeFromLeft (4);
    for (auto* k : { &pan, &rev, &dly }) k->setBounds (d.removeFromLeft (62));
    d.removeFromLeft (10);
    revSize.setBounds (d.removeFromLeft (62));
    revTone.setBounds (d.removeFromLeft (62));
    auto dt = d.removeFromLeft (80);
    dlyTime.setBounds (dt.withSizeKeepingCentre (76, 24));
    dlyFb.setBounds (d.removeFromLeft (62));

    // middle: track list + editor
    r.removeFromBottom (4);
    auto list = r.removeFromLeft (318);
    const int rh = list.getHeight() / kTracks;
    for (auto* row : rows) row->setBounds (list.removeFromTop (rh));
    r.removeFromLeft (6);
    grid.setBounds (r);
}

void BeatForgePage::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().reduced (6, 4);
    g.setColour (juce::Colour (0x40000000));
    g.fillRoundedRectangle (r.removeFromBottom (96).toFloat(), 6.0f);
}

void BeatForgePage::poll()
{
    auto& bf = ctrl.engine();
    grid.setPlayhead (bf.playStep.load (std::memory_order_relaxed));
    for (int t = 0; t < kTracks; ++t)
    {
        const int h = bf.trackHit[(size_t) t].load (std::memory_order_relaxed);
        const float pk = bf.trackPeak[(size_t) t].take();
        if (h != lastHits[(size_t) t]) { lastHits[(size_t) t] = h; rows[t]->flash (juce::jlimit (0.3f, 1.0f, pk * 3.0f + 0.3f)); }
        else rows[t]->decay();
    }
}
} // namespace hem
