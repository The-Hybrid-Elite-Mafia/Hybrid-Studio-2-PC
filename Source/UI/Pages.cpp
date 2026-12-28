#include "Pages.h"
#include "IO/FileRouting.h"
#include "IO/PickedFile.h"
#include "IO/MidiImport.h"
#include "IO/ChainPresets.h"

namespace hem
{
//==============================================================================
void UIServices::loadLaneFile (int lane, const juce::File& file)
{
    loading[(size_t) lane] = true;
    loader.loadIntoLane (lane, file, [this] (int l, bool ok, const juce::String& msg)
    {
        loading[(size_t) l] = false;
        if (! ok)
        {
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                                    "Lane " + juce::String (l + 1) + " - could not load", msg);
            status ("Lane " + juce::String (l + 1) + " failed: " + msg);
        }
        else
        {
            juce::String extra;
            if (auto s = engine.getLaneSample (l); s != nullptr && ! s->isEmpty())
            {
                const double secs = (double) s->getNumFrames() / s->getSourceRate();
                if (routing::shouldAutoStem (secs))
                    if (auto* mode = engine.getAPVTS().getParameter (pid::laneMode (l)))
                    {
                        mode->beginChangeGesture();
                        mode->setValueNotifyingHost (1.0f);   // "Stem": plays through with the transport
                        mode->endChangeGesture();
                        extra = "  (" + juce::String ((int) secs / 60) + ":" + juce::String ((int) secs % 60).paddedLeft ('0', 2)
                              + ", set to STEM - press PLAY)";
                    }
            }
            status ("Lane " + juce::String (l + 1) + " loaded: " + msg + extra);
        }
        if (project.onProjectChanged) project.onProjectChanged();
    });
}

void UIServices::loadLaneWithChooser (int lane, std::unique_ptr<juce::FileChooser>& holder)
{
    holder = std::make_unique<juce::FileChooser> ("Load sample into lane " + juce::String (lane + 1),
                                                  juce::File::getSpecialLocation (juce::File::userMusicDirectory),
                                                  loader.getWildcard());
    holder->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                         [this, lane] (const juce::FileChooser& fc)
    {
        const auto picked = io::pickedFile (fc);
        if (picked.existsAsFile())
            loadLaneFile (lane, picked);
    });
}

bool UIServices::laneHasSample (int lane) const
{
    auto s = engine.getLaneSample (lane);
    return s != nullptr && ! s->isEmpty();
}

void UIServices::openFiles (const juce::Array<juce::File>& files)
{
    std::array<bool, kNumLanes> occupied {};
    for (int i = 0; i < kNumLanes; ++i)
        occupied[(size_t) i] = laneHasSample (i) || loading[(size_t) i];

    const auto p = routing::plan (files, occupied);
    auto names = [] (const juce::Array<juce::File>& fs)
    {
        juce::StringArray n;
        for (auto& f : fs) n.add (f.getFileName());
        return n.joinIntoString (", ");
    };

    if (p.project != juce::File())
    {
        project.saveChangesThen ("opening " + p.project.getFileNameWithoutExtension(),
                                 [this, file = p.project, others = ! p.ignored.isEmpty()]
        {
            juce::String error;
            const bool ok = project.loadFrom (file, error);
            if (error.isNotEmpty())
                juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                                        ok ? "Project loaded with warnings" : "Open failed", error);
            if (ok && others)
                status ("Opened " + file.getFileName() + "  (other selected files were not loaded)");
        });
        return;
    }

    if (p.midi != juce::File())
        importMidiFile (p.midi);

    for (const auto& [lane, file] : p.loads)
        loadLaneFile (lane, file);

    if (! p.loads.empty())
    {
        juce::StringArray lanes;
        for (const auto& l : p.loads) lanes.add (juce::String (l.first + 1));
        status ("Loading " + juce::String ((int) p.loads.size()) + (p.loads.size() == 1 ? " file into lane " : " files into lanes ")
                + lanes.joinIntoString (", ") + "...");
    }

    juce::String problems;
    if (! p.overflow.isEmpty())
        problems << "All " << kNumLanes << " lanes already have a sample, so these were not loaded:\n" << names (p.overflow)
                 << "\n\nUse File > Import Audio to Lane to replace a lane, or Edit > Clear All Samples.\n\n";
    if (! p.ignored.isEmpty())
        problems << "Not an audio file or project:\n" << names (p.ignored)
                 << "\n\nHybrid Studio opens .hemproj projects and WAV, AIFF, FLAC, OGG and MP3 audio.";
    if (problems.isNotEmpty())
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon, "Open", problems.trim());
}

void UIServices::importMidiFile (const juce::File& file)
{
    const auto r = midiimport::convertFile (file);
    if (! r.ok)
    {
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Import MIDI", r.error);
        return;
    }
    for (int lane = 0; lane < kNumLanes; ++lane)
        engine.setLanePattern (lane, r.patterns[(size_t) lane]);

    juce::String msg = "MIDI " + file.getFileName() + ": " + juce::String (r.notesUsed) + " notes on "
                       + juce::String ((int) r.laneOfPitch.size()) + " lanes";
    if (r.bpm > 0.0)
    {
        auto* p = engine.getAPVTS().getParameter (pid::bpm);
        const auto range = engine.getAPVTS().getParameterRange (pid::bpm);
        const float bpm = juce::jlimit (range.start, range.end, (float) r.bpm);
        p->beginChangeGesture();
        p->setValueNotifyingHost (p->convertTo0to1 (bpm));
        p->endChangeGesture();
        msg << ", " << juce::String (bpm, 1) << " BPM";
    }
    status (msg);

    juce::String notes;
    if (r.notesBeyondTwoBars > 0)
        notes << juce::String (r.notesBeyondTwoBars) << " notes after the first 2 bars were left out (the sequencer is 32 steps).\n";
    if (r.notesUnmapped > 0)
        notes << juce::String (r.notesUnmapped) << " notes used more than 13 different pitches; the extra pitches were left out.\n";
    if (! r.usedDrumMap)
        notes << "The notes weren't on the drum map (36-48), so pitches were placed on lanes lowest-first.";
    if (notes.isNotEmpty())
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon, "Imported " + file.getFileName(), notes.trim());
    if (project.onProjectChanged) project.onProjectChanged();
}

juce::String UIServices::laneName (int lane) const
{
    auto s = engine.getLaneSample (lane);
    if (s == nullptr || s->isEmpty())
        return "LANE " + juce::String (lane + 1);
    return s->getFile().getFileNameWithoutExtension();
}

static bool isAudioFile (const juce::String& path)
{
    return routing::classify (juce::File (path)) == routing::Kind::audio;
}

//==============================================================================
LabeledKnob::LabeledKnob (ControlContext& ctx, const juce::String& paramID, const juce::String& text, juce::Colour accent, bool vertical)
    : knob (ctx, paramID), isFader (vertical)
{
    if (vertical)
    {
        knob.setSliderStyle (juce::Slider::LinearVertical);
        knob.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 64, 14);
    }
    else
    {
        styleKnob (knob);
    }
    setAccent (knob, accent);
    attachment = std::make_unique<SliderAttachment> (ctx.engine.getAPVTS(), paramID, knob);
    addAndMakeVisible (knob);

    caption.setText (text, juce::dontSendNotification);
    caption.setJustificationType (juce::Justification::centred);
    caption.setFont (juce::Font (juce::FontOptions (10.0f, juce::Font::bold)));
    caption.setColour (juce::Label::textColourId, colours::dimText);
    caption.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (caption);
}

void LabeledKnob::resized()
{
    auto r = getLocalBounds();
    caption.setBounds (r.removeFromTop (12));
    knob.setBounds (r);
}

//==============================================================================
LaneStrip::LaneStrip (UIServices& u, int l)
    : ui (u), lane (l),
      modeBox (u.controls, pid::laneMode (l)), chokeBox (u.controls, pid::laneChoke (l)),
      tune (u.controls, pid::laneTune (l), "TUNE", colours::gold),
      pan (u.controls, pid::lanePan (l), "PAN"),
      fader (u.controls, pid::laneGain (l), "GAIN", colours::cyan, true),
      mute (u.controls, pid::laneMute (l)), solo (u.controls, pid::laneSolo (l))
{
    auto& apvts = ui.engine.getAPVTS();

    nameButton.onClick = [this] { showLaneMenu(); };
    nameButton.setTooltip ("Click: load / clear / audition. Drop audio files here.");
    addAndMakeVisible (nameButton);

    modeBox.addItemList ({ "SEQ", "STEM" }, 1);
    modeAtt = std::make_unique<ComboAttachment> (apvts, pid::laneMode (l), modeBox);
    chokeBox.addItemList ({ "CHOKE -", "CHOKE 1", "CHOKE 2", "CHOKE 3", "CHOKE 4" }, 1);
    chokeAtt = std::make_unique<ComboAttachment> (apvts, pid::laneChoke (l), chokeBox);
    setAccent (chokeBox, colours::amber);
    addAndMakeVisible (modeBox);
    addAndMakeVisible (chokeBox);

    addAndMakeVisible (tune);
    addAndMakeVisible (pan);
    addAndMakeVisible (fader);
    addAndMakeVisible (meter);

    mute.setButtonText ("M");
    solo.setButtonText ("S");
    styleToggle (mute, colours::red);
    styleToggle (solo, colours::gold);
    muteAtt = std::make_unique<ButtonAttachment> (apvts, pid::laneMute (l), mute);
    soloAtt = std::make_unique<ButtonAttachment> (apvts, pid::laneSolo (l), solo);
    addAndMakeVisible (mute);
    addAndMakeVisible (solo);

    refresh();
}

void LaneStrip::refresh()
{
    nameButton.setButtonText (ui.laneName (lane));
}

void LaneStrip::showLaneMenu()
{
    juce::PopupMenu m;
    m.addSectionHeader ("Lane " + juce::String (lane + 1));
    m.addItem (1, "Load Sample...");
    m.addItem (2, "Clear Sample");
    m.addItem (3, "Audition");
    juce::Component::SafePointer<LaneStrip> safe (this);
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&nameButton), [safe] (int r)
    {
        if (safe == nullptr) return;
        if (r == 1) safe->ui.loadLaneWithChooser (safe->lane, safe->chooser);
        if (r == 2) { safe->ui.loader.clearLane (safe->lane); safe->refresh(); }
        if (r == 3) safe->ui.engine.triggerLaneFromUI (safe->lane);
    });
}

bool LaneStrip::isInterestedInFileDrag (const juce::StringArray& files)
{
    return files.size() > 0 && isAudioFile (files[0]);
}

void LaneStrip::filesDropped (const juce::StringArray& files, int, int)
{
    dragHover = false;
    repaint();
    if (files.size() > 0)
        ui.loadLaneFile (lane, juce::File (files[0]));
}

void LaneStrip::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (1.5f);
    g.setColour (juce::Colours::black.withAlpha (dragHover ? 0.55f : 0.30f));
    g.fillRoundedRectangle (r, 5.0f);
    g.setColour ((dragHover ? colours::amber : colours::cyan).withAlpha (dragHover ? 0.9f : 0.18f));
    g.drawRoundedRectangle (r, 5.0f, 1.0f);

    g.setColour (colours::gold);
    g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
    g.drawText (juce::String (lane + 1).paddedLeft ('0', 2), getLocalBounds().removeFromTop (16), juce::Justification::centred);
}

void LaneStrip::resized()
{
    auto r = getLocalBounds().reduced (4, 3);
    r.removeFromTop (14);
    nameButton.setBounds (r.removeFromTop (24));
    r.removeFromTop (3);
    modeBox.setBounds (r.removeFromTop (18));
    r.removeFromTop (2);
    chokeBox.setBounds (r.removeFromTop (18));
    r.removeFromTop (2);
    tune.setBounds (r.removeFromTop (66));
    pan.setBounds (r.removeFromTop (66));
    auto buttons = r.removeFromBottom (22);
    mute.setBounds (buttons.removeFromLeft (buttons.getWidth() / 2).reduced (1, 0));
    solo.setBounds (buttons.reduced (1, 0));
    r.removeFromBottom (3);
    meter.setBounds (r.removeFromRight (6).withTrimmedTop (14).withTrimmedBottom (16));
    fader.setBounds (r);
}

//==============================================================================
MixerPage::MixerPage (UIServices& u) : ui (u)
{
    for (int i = 0; i < kNumLanes; ++i)
        addAndMakeVisible (strips.add (new LaneStrip (ui, i)));
}

void MixerPage::resized()
{
    auto r = getLocalBounds().reduced (4, 2);
    const float w = (float) r.getWidth() / (float) kNumLanes;
    for (int i = 0; i < kNumLanes; ++i)
        strips[i]->setBounds (r.getX() + (int) std::round ((float) i * w), r.getY(), (int) std::round (w), r.getHeight());
}

void MixerPage::updateMeters (const UiFrame& f)
{
    for (int i = 0; i < kNumLanes; ++i)
        strips[i]->setMeter (f.lanePeak[(size_t) i]);
}

void MixerPage::refreshNames()
{
    for (auto* s : strips) s->refresh();
}

//==============================================================================
SequencerGrid::SequencerGrid (UIServices& u) : ui (u)
{
    shownPattern.fill (0xffffffffu); // force first paint
}

juce::Rectangle<float> SequencerGrid::cellBounds (int lane, int step) const
{
    const float gridW = (float) (getWidth() - kLabelWidth);
    const float cw = gridW / (float) kNumSteps, ch = (float) getHeight() / (float) kNumLanes;
    return { (float) kLabelWidth + (float) step * cw, (float) lane * ch, cw, ch };
}

int SequencerGrid::laneAt (float y) const { return juce::jlimit (0, kNumLanes - 1, (int) (y / ((float) getHeight() / (float) kNumLanes))); }
int SequencerGrid::stepAt (float x) const
{
    return juce::jlimit (0, kNumSteps - 1, (int) ((x - (float) kLabelWidth) / ((float) (getWidth() - kLabelWidth) / (float) kNumSteps)));
}

void SequencerGrid::poll()
{
    bool dirty = false;
    for (int i = 0; i < kNumLanes; ++i)
    {
        const auto p = ui.engine.getLanePattern (i);
        dirty = dirty || p != shownPattern[(size_t) i];
        shownPattern[(size_t) i] = p;
    }
    const int step = ui.engine.getTelemetry().playStep.load();
    dirty = dirty || step != shownStep;
    shownStep = step;
    if (dirty)
        repaint();
}

void SequencerGrid::paint (juce::Graphics& g)
{
    const auto& apvts = ui.engine.getAPVTS();
    for (int lane = 0; lane < kNumLanes; ++lane)
    {
        const auto rowCell = cellBounds (lane, 0);
        const bool stem = apvts.getRawParameterValue (pid::laneMode (lane))->load() > 0.5f;

        auto label = juce::Rectangle<float> (0.0f, rowCell.getY(), (float) kLabelWidth - 6.0f, rowCell.getHeight()).reduced (2.0f, 1.5f);
        g.setColour (juce::Colours::black.withAlpha (0.4f));
        g.fillRoundedRectangle (label, 3.0f);
        g.setColour (colours::cyan.withAlpha (0.3f));
        g.drawRoundedRectangle (label, 3.0f, 1.0f);
        g.setColour (stem ? colours::dimText : colours::text);
        g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        g.drawFittedText (juce::String (lane + 1).paddedLeft ('0', 2) + "  " + ui.laneName (lane) + (stem ? "  [STEM]" : ""),
                          label.reduced (5.0f, 0.0f).toNearestInt(), juce::Justification::centredLeft, 1, 0.7f);

        for (int step = 0; step < kNumSteps; ++step)
        {
            auto c = cellBounds (lane, step).reduced (1.5f);
            const bool on = (shownPattern[(size_t) lane] >> step) & 1u;
            const bool beat = (step / 4) % 2 == 0;
            const bool head = step == shownStep;

            g.setColour (beat ? juce::Colour (0xff141b22) : juce::Colour (0xff0d1217));
            g.fillRoundedRectangle (c, 2.5f);

            if (on)
            {
                const auto colour = stem ? colours::dimText : (step % 4 == 0 ? colours::amber : colours::cyan);
                g.setColour (colour.withAlpha (0.35f));
                g.fillRoundedRectangle (c.expanded (1.0f), 3.0f);
                g.setColour (colour);
                g.fillRoundedRectangle (c.reduced (1.5f), 2.0f);
            }
            if (head)
            {
                g.setColour (juce::Colours::white.withAlpha (on ? 0.6f : 0.18f));
                g.drawRoundedRectangle (c, 2.5f, 1.4f);
            }
        }
    }
}

void SequencerGrid::mouseDown (const juce::MouseEvent& e)
{
    const int lane = laneAt (e.position.y);
    if (e.position.x < (float) kLabelWidth)
    {
        if (e.mods.isPopupMenu()) showRowMenu (lane);
        else ui.engine.triggerLaneFromUI (lane);
        return;
    }
    const int step = stepAt (e.position.x);
    paintValue = ! ui.engine.getStep (lane, step);
    ui.engine.setStep (lane, step, paintValue);
    lastPaintLane = lane;
    lastPaintStep = step;
    poll();
}

void SequencerGrid::mouseDrag (const juce::MouseEvent& e)
{
    if (e.mouseDownPosition.x < (float) kLabelWidth || e.mods.isPopupMenu())
        return;
    const int lane = laneAt (e.position.y), step = stepAt (e.position.x);
    if (lane == lastPaintLane && step == lastPaintStep)
        return;
    ui.engine.setStep (lane, step, paintValue);   // drag-paint
    lastPaintLane = lane;
    lastPaintStep = step;
    poll();
}

void SequencerGrid::showRowMenu (int lane)
{
    juce::PopupMenu m;
    m.addSectionHeader ("Lane " + juce::String (lane + 1));
    m.addItem (1, "Load Sample...");
    m.addItem (2, "Clear Sample");
    m.addSeparator();
    m.addItem (3, "Clear Steps");
    m.addItem (4, "Fill Every 4");
    m.addItem (5, "Fill Every 2");
    m.addItem (6, "Fill All");
    m.addItem (7, "Invert");
    juce::Component::SafePointer<SequencerGrid> safe (this);
    m.showMenuAsync (juce::PopupMenu::Options(), [safe, lane] (int r)
    {
        if (safe == nullptr) return;
        auto& e = safe->ui.engine;
        switch (r)
        {
            case 1: safe->ui.loadLaneWithChooser (lane, safe->chooser); break;
            case 2: safe->ui.loader.clearLane (lane); break;
            case 3: e.setLanePattern (lane, 0u); break;
            case 4: e.setLanePattern (lane, 0x11111111u); break;
            case 5: e.setLanePattern (lane, 0x55555555u); break;
            case 6: e.setLanePattern (lane, 0xffffffffu); break;
            case 7: e.setLanePattern (lane, ~e.getLanePattern (lane)); break;
            default: break;
        }
        safe->repaint();
    });
}

bool SequencerGrid::isInterestedInFileDrag (const juce::StringArray& files) { return files.size() > 0 && isAudioFile (files[0]); }

void SequencerGrid::filesDropped (const juce::StringArray& files, int, int y)
{
    if (files.size() > 0)
        ui.loadLaneFile (laneAt ((float) y), juce::File (files[0]));
}

//==============================================================================
MasterPage::MasterPage (UIServices& u)
    : ui (u), curve (u.engine.getAPVTS()),
      eqBypass (u.controls, pid::eqBypass), compBypass (u.controls, pid::compBypass), limBypass (u.controls, pid::limBypass),
      clipOn (u.controls, pid::clipEnable), clipMode (u.controls, pid::clipMode), clipOs (u.controls, pid::clipOversampling),
      clipDrive (u.controls, pid::clipDrive, "DRIVE", colours::red),
      clipCeiling (u.controls, pid::clipCeiling, "CEILING", colours::red)
{
    auto& c = ui.controls;
    addAndMakeVisible (curve);

    const std::pair<const char*, const char*> eq[] = {
        { pid::eqLowFreq, "LOW HZ" }, { pid::eqLowGain, "LOW dB" },
        { pid::eqMid1Freq, "MID1 HZ" }, { pid::eqMid1Gain, "MID1 dB" }, { pid::eqMid1Q, "MID1 Q" },
        { pid::eqMid2Freq, "MID2 HZ" }, { pid::eqMid2Gain, "MID2 dB" }, { pid::eqMid2Q, "MID2 Q" },
        { pid::eqHighFreq, "HIGH HZ" }, { pid::eqHighGain, "HIGH dB" } };
    for (auto& [id, name] : eq)
        addAndMakeVisible (eqKnobs.add (new LabeledKnob (c, id, name, colours::amber)));

    const std::pair<const char*, const char*> comp[] = {
        { pid::compThresh, "THRESH" }, { pid::compRatio, "RATIO" }, { pid::compAttack, "ATTACK" },
        { pid::compRelease, "RELEASE" }, { pid::compKnee, "KNEE" }, { pid::compMakeup, "MAKEUP" }, { pid::compMix, "MIX" } };
    for (auto& [id, name] : comp)
        addAndMakeVisible (compKnobs.add (new LabeledKnob (c, id, name)));

    const std::pair<const char*, const char*> lim[] = {
        { pid::masterDrive, "DRIVE" }, { pid::limCeiling, "CEILING" }, { pid::limRelease, "RELEASE" } };
    for (auto& [id, name] : lim)
        addAndMakeVisible (limKnobs.add (new LabeledKnob (c, id, name, colours::gold)));

    auto& apvts = ui.engine.getAPVTS();
    for (auto* b : { &eqBypass, &compBypass, &limBypass })
    {
        b->setButtonText ("BYPASS");
        styleToggle (*b, colours::red);
        addAndMakeVisible (*b);
    }
    eqBypassAtt   = std::make_unique<ButtonAttachment> (apvts, pid::eqBypass, eqBypass);
    compBypassAtt = std::make_unique<ButtonAttachment> (apvts, pid::compBypass, compBypass);
    limBypassAtt  = std::make_unique<ButtonAttachment> (apvts, pid::limBypass, limBypass);

    addAndMakeVisible (compGr);
    addAndMakeVisible (limGr);

    clipOn.setButtonText ("ON");
    styleToggle (clipOn, colours::green);
    clipOnAtt = std::make_unique<ButtonAttachment> (apvts, pid::clipEnable, clipOn);
    clipMode.addItemList (clipModeChoices(), 1);
    clipModeAtt = std::make_unique<ComboAttachment> (apvts, pid::clipMode, clipMode);
    clipOs.addItemList ({ "1x  (zero delay)", "2x  IIR", "4x  IIR" }, 1);
    clipOsAtt = std::make_unique<ComboAttachment> (apvts, pid::clipOversampling, clipOs);
    setAccent (clipMode, colours::red);
    setAccent (clipOs, colours::red);
    clipOs.setTooltip ("Oversampling for the clip curve. IIR: no buffering; ~3-4.5 samples frequency-dependent group delay.");
    for (juce::Component* clipComp : std::initializer_list<juce::Component*> { &clipOn, &clipMode, &clipOs, &clipDrive, &clipCeiling, &clipGr })
        addAndMakeVisible (clipComp);
}

void MasterPage::paint (juce::Graphics& g)
{
    auto section = [&] (juce::Rectangle<int> r, const juce::String& title)
    {
        g.setColour (juce::Colours::black.withAlpha (0.3f));
        g.fillRoundedRectangle (r.toFloat(), 6.0f);
        g.setColour (colours::cyan.withAlpha (0.22f));
        g.drawRoundedRectangle (r.toFloat(), 6.0f, 1.0f);
        g.setColour (colours::gold);
        g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        g.drawText (title, r.reduced (10, 4).removeFromTop (16), juce::Justification::centredLeft);
    };
    section (eqArea, "PARAMETRIC EQ");
    section (compArea, "BUS COMPRESSOR");
    section (limArea, "BRICKWALL LIMITER");
    section (clipArea, "1Fs MICRO-CLIPPER");
}

void MasterPage::resized()
{
    auto r = getLocalBounds().reduced (6, 4);
    eqArea = r.removeFromTop ((int) (r.getHeight() * 0.56f));
    r.removeFromTop (6);
    const int full = r.getWidth();
    compArea = r.removeFromLeft ((int) (full * 0.44f));
    r.removeFromLeft (6);
    limArea = r.removeFromLeft ((int) (full * 0.24f));
    r.removeFromLeft (6);
    clipArea = r;

    {
        auto a = eqArea.reduced (10, 6);
        auto header = a.removeFromTop (18);
        eqBypass.setBounds (header.removeFromRight (70));
        auto knobs = a.removeFromBottom (80);
        curve.setBounds (a.reduced (0, 2));
        const int w = knobs.getWidth() / eqKnobs.size();
        for (auto* k : eqKnobs) k->setBounds (knobs.removeFromLeft (w));
    }
    {
        auto a = compArea.reduced (10, 6);
        auto header = a.removeFromTop (18);
        compBypass.setBounds (header.removeFromRight (70));
        a.removeFromTop (4);
        compGr.setBounds (a.removeFromRight (10));
        a.removeFromRight (6);
        const int w = a.getWidth() / compKnobs.size();
        for (auto* k : compKnobs) k->setBounds (a.removeFromLeft (w).withSizeKeepingCentre (w, juce::jmin (a.getHeight(), 92)));
    }
    {
        auto a = limArea.reduced (10, 6);
        auto header = a.removeFromTop (18);
        limBypass.setBounds (header.removeFromRight (70));
        a.removeFromTop (4);
        limGr.setBounds (a.removeFromRight (10));
        a.removeFromRight (6);
        const int w = a.getWidth() / limKnobs.size();
        for (auto* k : limKnobs) k->setBounds (a.removeFromLeft (w).withSizeKeepingCentre (w, juce::jmin (a.getHeight(), 92)));
    }
    layoutClipper();
}

void MasterPage::layoutClipper()
{
    auto a = clipArea.reduced (10, 6);
    auto header = a.removeFromTop (18);
    clipOn.setBounds (header.removeFromRight (50));
    a.removeFromTop (4);
    clipGr.setBounds (a.removeFromRight (10));
    a.removeFromRight (6);
    auto combos = a.removeFromLeft (juce::jmax (90, a.getWidth() / 3));
    const int ch = 22;
    combos = combos.withSizeKeepingCentre (combos.getWidth(), ch * 2 + 8);
    clipMode.setBounds (combos.removeFromTop (ch));
    combos.removeFromTop (8);
    clipOs.setBounds (combos.removeFromTop (ch));
    a.removeFromLeft (6);
    const int w = a.getWidth() / 2;
    clipDrive.setBounds (a.removeFromLeft (w).withSizeKeepingCentre (w, juce::jmin (a.getHeight(), 92)));
    clipCeiling.setBounds (a.withSizeKeepingCentre (a.getWidth(), juce::jmin (a.getHeight(), 92)));
}

void MasterPage::poll (const UiFrame& f)
{
    clipGr.setLevel (f.clip);
    curve.poll();
    compGr.setLevel (f.compGr);
    limGr.setLevel (f.limGr);
}

//==============================================================================
AnalyzerPage::AnalyzerPage (AnalysisHub& hub)
    : spectrum (hub), spectrogram (hub), waveform (hub), phase (hub), correlation (hub)
{
    for (juce::Component* c : std::initializer_list<juce::Component*> { &spectrum, &spectrogram, &waveform, &phase, &correlation })
        addAndMakeVisible (c);
}

void AnalyzerPage::resized()
{
    auto r = getLocalBounds().reduced (6, 4);
    auto top = r.removeFromTop ((int) (r.getHeight() * 0.58f));
    spectrum.setBounds (top.removeFromLeft (top.getWidth() / 2).reduced (3));
    spectrogram.setBounds (top.reduced (3));
    auto right = r.removeFromRight (r.getHeight());
    phase.setBounds (right.reduced (3));
    correlation.setBounds (r.removeFromBottom (30).reduced (3));
    waveform.setBounds (r.reduced (3));
}

void AnalyzerPage::onNewSpectrum()
{
    spectrum.repaint();
    spectrogram.pushColumn();
}

void AnalyzerPage::repaintLive()
{
    waveform.repaint();
    phase.repaint();
    correlation.repaint();
}

//==============================================================================
TransportBar::TransportBar (UIServices& u)
    : ui (u), play (u.controls, pid::play), loop (u.controls, pid::loop),
      bpm (u.controls, pid::bpm, "BPM", colours::amber),
      swing (u.controls, pid::swing, "SWING", colours::gold),
      waveform (u.hub, "MASTER OUT"), correlation (u.hub)
{
    play.setButtonText ("PLAY");
    styleToggle (play, colours::green);
    playAtt = std::make_unique<ButtonAttachment> (ui.engine.getAPVTS(), pid::play, play);
    addAndMakeVisible (play);

    loop.setButtonText ("LOOP");
    loop.setTooltip ("Loop the song: when the longest stem ends, playback jumps back to the start");
    styleToggle (loop, colours::cyan);
    loopAtt = std::make_unique<ButtonAttachment> (ui.engine.getAPVTS(), pid::loop, loop);
    addAndMakeVisible (loop);

    stop.onClick = [this]
    {
        auto* p = ui.engine.getAPVTS().getParameter (pid::play);
        p->beginChangeGesture();
        p->setValueNotifyingHost (0.0f);
        p->endChangeGesture();
        ui.engine.stopAuditions();   // a lane being auditioned stops too
    };
    setAccent (stop, colours::red);
    addAndMakeVisible (stop);

    exportButton.onClick = [this] { if (onExport) onExport(); };
    setAccent (exportButton, colours::amber);
    addAndMakeVisible (exportButton);

    for (juce::Button* b : std::initializer_list<juce::Button*> { &play, &loop, &stop, &exportButton })   // one light brushed-aluminium style for all four
        b->getProperties().set (props::silver, true);

    addAndMakeVisible (bpm);
    addAndMakeVisible (swing);
    addAndMakeVisible (waveform);
    addAndMakeVisible (correlation);
}

void TransportBar::resized()
{
    auto r = getLocalBounds().reduced (8, 6);
    auto buttons = r.removeFromLeft (150);
    auto row1 = buttons.removeFromTop (buttons.getHeight() / 2).reduced (2);
    play.setBounds (row1.removeFromLeft (row1.getWidth() / 2).reduced (2, 0));
    stop.setBounds (row1.reduced (2, 0));
    auto row2 = buttons.reduced (2);
    loop.setBounds (row2.removeFromLeft (row2.getWidth() / 2).reduced (2, 2));
    exportButton.setBounds (row2.reduced (2, 2));
    r.removeFromLeft (6);
    bpm.setBounds (r.removeFromLeft (84));
    swing.setBounds (r.removeFromLeft (84));
    r.removeFromLeft (10);
    correlation.setBounds (r.removeFromBottom (26));
    waveform.setBounds (r);
}

void TransportBar::repaintLive()
{
    waveform.repaint();
    correlation.repaint();
}
} // namespace hem

//==============================================================================
namespace hem
{
RackPage::RackPage (UIServices& u, std::function<void (int)> open) : ui (u), openModule (std::move (open))
{
    header.setText ("MASTER INSERT RACK   -   slot 1 to 8, then Master EQ, Compressor, Limiter, Clipper",
                    juce::dontSendNotification);
    header.setColour (juce::Label::textColourId, colours::gold);
    header.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
    addAndMakeVisible (header);

    setAccent (chainButton, colours::gold);
    chainButton.setTooltip ("Load a complete rack set-up: Suno artifact repair for full songs and every stem type");
    chainButton.onClick = [this] { showChainMenu(); };
    addAndMakeVisible (chainButton);
    setAccent (clearButton, colours::red);
    clearButton.onClick = [this] { clearRack (ui.engine.getAPVTS()); chainInfo.setText ("Rack cleared.", juce::dontSendNotification); };
    addAndMakeVisible (clearButton);
    chainInfo.setColour (juce::Label::textColourId, colours::cyan);
    chainInfo.setFont (juce::Font (juce::FontOptions (11.5f)));
    chainInfo.setText ("Suno song or stem? Press SUNO REPAIR / CHAIN PRESETS and pick the closest match. Loading replaces the rack.",
                       juce::dontSendNotification);
    addAndMakeVisible (chainInfo);

    auto& apvts = ui.engine.getAPVTS();
    const auto& reg = moduleRegistry();
    for (int s = 0; s < kRackSlots; ++s)
    {
        auto* row = rows.add (new Row());
        row->number.setText ("SLOT " + juce::String (s + 1), juce::dontSendNotification);
        row->number.setColour (juce::Label::textColourId, colours::cyan);
        row->number.setFont (juce::Font (juce::FontOptions (13.0f, juce::Font::bold)));
        addAndMakeVisible (row->number);

        row->combo = std::make_unique<LearnCombo> (ui.controls, rackSlotParamId (s));
        row->combo->addItem ("-  Empty  -", 1);
        for (const auto& m : reg)
        {
            row->combo->addItem (juce::String (m.index).paddedLeft ('0', 2) + "  " + m.name + (m.create ? "" : "   (coming soon)"), m.index + 1);
            row->combo->setItemEnabled (m.index + 1, (bool) m.create);
        }
        row->comboAtt = std::make_unique<ComboAttachment> (apvts, rackSlotParamId (s), *row->combo);
        // picking a module that sits in another slot moves it here
        row->combo->onChange = [this, s]
        {
            const int chosen = rows[s]->combo->getSelectedItemIndex();
            if (chosen <= 0) return;
            for (int o = 0; o < kRackSlots; ++o)
                if (o != s && rows[o]->combo->getSelectedItemIndex() == chosen)
                    if (auto* p = ui.engine.getAPVTS().getParameter (rackSlotParamId (o)))
                    {
                        p->beginChangeGesture(); p->setValueNotifyingHost (0.0f); p->endChangeGesture();
                    }
        };
        addAndMakeVisible (*row->combo);

        setAccent (row->open, colours::cyan);
        row->open.onClick = [this, s] { const int idx = ui.engine.getRack().getSlotModule (s); if (idx > 0 && openModule) openModule (idx); };
        addAndMakeVisible (row->open);

        row->info.setColour (juce::Label::textColourId, colours::dimText);
        row->info.setFont (juce::Font (juce::FontOptions (11.0f)));
        addAndMakeVisible (row->info);
        addAndMakeVisible (row->inMeter);
        addAndMakeVisible (row->outMeter);
    }
}

void RackPage::showChainMenu()
{
    const auto& list = chainPresets();
    juce::PopupMenu menu;
    menu.addSectionHeader ("Replaces all 8 slots and the settings of the plugins it uses");
    for (const auto& cat : chainPresetCategories())
    {
        juce::PopupMenu sub;
        for (int i = 0; i < (int) list.size(); ++i)
            if (list[(size_t) i].category == cat)
                sub.addItem (i + 1, list[(size_t) i].name);
        menu.addSubMenu (cat, sub);
    }
    juce::Component::SafePointer<RackPage> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&chainButton), [safe] (int r)
    {
        if (safe == nullptr || r <= 0) return;
        const auto& p = chainPresets()[(size_t) (r - 1)];
        applyChainPreset (safe->ui.engine.getAPVTS(), p);
        safe->chainInfo.setText ("Loaded " + p.name + ":  " + p.info, juce::dontSendNotification);
    });
}

void RackPage::rebind (int slot, int idx)
{
    auto* row = rows[slot];
    row->bypassAtt.reset();
    row->bypass.reset();
    row->bound = idx;
    row->open.setEnabled (idx > 0);
    if (idx <= 0)
    {
        row->info.setText ("", juce::dontSendNotification);
        resized();
        return;
    }
    const auto* info = moduleInfo (idx);
    row->bypass = std::make_unique<LearnButton> (ui.controls, info->paramId ("bypass"));
    row->bypass->setButtonText ("BYPASS");
    styleToggle (*row->bypass, colours::red);
    row->bypassAtt = std::make_unique<ButtonAttachment> (ui.engine.getAPVTS(), info->paramId ("bypass"), *row->bypass);
    addAndMakeVisible (*row->bypass);
    resized();
}

void RackPage::paint (juce::Graphics& g)
{
    for (int s = 0; s < rows.size(); ++s)
    {
        auto r = rows[s]->number.getBounds().getUnion (rows[s]->info.getBounds()).getUnion (rows[s]->outMeter.getBounds())
                     .expanded (6, 3).toFloat();
        g.setColour (juce::Colours::black.withAlpha (0.35f));
        g.fillRoundedRectangle (r, 5.0f);
        g.setColour ((rows[s]->bound > 0 ? colours::cyan : colours::dimText).withAlpha (0.3f));
        g.drawRoundedRectangle (r, 5.0f, 1.0f);
    }
}

void RackPage::resized()
{
    auto r = getLocalBounds().reduced (10, 4);
    auto top = r.removeFromTop (24);
    clearButton.setBounds (top.removeFromRight (100).reduced (0, 1));
    top.removeFromRight (8);
    chainButton.setBounds (top.removeFromRight (240).reduced (0, 1));
    top.removeFromRight (10);
    header.setBounds (top);
    chainInfo.setBounds (r.removeFromTop (18));
    r.removeFromTop (4);
    const int h = r.getHeight() / kRackSlots;
    for (auto* row : rows)
    {
        auto line = r.removeFromTop (h).reduced (6, 5);
        row->number.setBounds (line.removeFromLeft (70));
        row->combo->setBounds (line.removeFromLeft (330).reduced (0, 6));
        line.removeFromLeft (10);
        row->open.setBounds (line.removeFromLeft (80).reduced (0, 6));
        line.removeFromLeft (8);
        auto by = line.removeFromLeft (90).reduced (0, 6);
        if (row->bypass != nullptr) row->bypass->setBounds (by);
        line.removeFromLeft (12);
        row->outMeter.setBounds (line.removeFromRight (8));
        line.removeFromRight (3);
        row->inMeter.setBounds (line.removeFromRight (8));
        line.removeFromRight (10);
        row->info.setBounds (line);
    }
}

void RackPage::poll (const std::array<ModuleFrame, kNumModuleTypes + 1>& frames)
{
    for (int s = 0; s < kRackSlots; ++s)
    {
        auto* row = rows[s];
        const int idx = ui.engine.getRack().getSlotModule (s);
        if (idx != row->bound)
            rebind (s, idx);
        if (idx > 0)
        {
            const auto& f = frames[(size_t) idx];
            row->inMeter.setLevel (juce::jmax (f.inL, f.inR));
            row->outMeter.setLevel (juce::jmax (f.outL, f.outR));
            const int lat = ui.engine.getRack().getModule (idx)->getLatency();
            const juce::String txt = "in / out" + (lat > 0 ? "    latency " + juce::String (lat) + " smp" : juce::String());
            if (row->info.getText() != txt) row->info.setText (txt, juce::dontSendNotification);
        }
        else
        {
            row->inMeter.setLevel (0.0f);
            row->outMeter.setLevel (0.0f);
        }
    }
}
} // namespace hem
