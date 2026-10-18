#pragma once

#include "Pages.h"
#include "Engine/BeatForge/Composer.h"
#include "IO/AiComposer.h"

namespace hem
{
/**
    Message-thread brain of the BEAT FORGE tab: GENERATE / re-roll / undo, ASK CLAUDE, note edits,
    PRINT TO LANES. Patterns reach the audio thread only through BeatForgeEngine::setPattern().
*/
class BeatForgeController final : public juce::ChangeBroadcaster
{
public:
    explicit BeatForgeController (UIServices&);
    ~BeatForgeController() override;

    beatforge::BeatForgeEngine& engine() noexcept { return ui.engine.getBeatForge(); }
    const beatforge::Pattern& pattern() const noexcept { return ui.engine.getBeatForge().getPattern(); }
    UIServices& services() noexcept { return ui; }

    int selected = beatforge::kick;
    void select (int track);

    void generate();                         // every unlocked track
    void reroll (int track);                 // one track, same chords
    void undo();
    bool canUndo() const noexcept { return undoPattern != nullptr; }
    void clearTrack (int track);

    /** Message thread: change the pattern (one undo step is kept for GENERATE / AI only). */
    void edit (const std::function<void (beatforge::Pattern&)>& fn);

    void askClaude (const juce::String& text, bool editCurrent);
    bool isAsking() const noexcept { return job != nullptr; }
    void showKeyDialog();
    ai::AiSettings& aiSettings() noexcept { return ai; }

    void printToLanes();                     // asks for the length, then startPrint()
    void printPlan (std::vector<int>& tracks, std::vector<int>& freeLanes) const;
    void startPrint (std::vector<int> tracks, std::vector<int> freeLanes, int bars);

    juce::String getChords() const;

private:
    beatforge::ComposeSettings settingsFromParams() const;
    void applyResult (const beatforge::Pattern&, double bpm, const std::array<int, beatforge::kTracks>& sounds,
                      const juce::String& chords, bool setTempo);
    void setParam (const juce::String& id, float plain);
    void rememberUndo();
    bool stemsLoaded() const;
    uint32_t newSeed();

    UIServices& ui;
    ai::AiSettings ai;
    std::unique_ptr<beatforge::Pattern> undoPattern;
    std::unique_ptr<ai::Job> job;
    juce::Random random;
};

//==============================================================================
/** Step grid (drum tracks) or piano roll (melodic tracks) for the selected track. */
class NoteGrid final : public juce::Component
{
public:
    explicit NoteGrid (BeatForgeController&);
    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void setPlayhead (float step);

    /** Rows shown for a track: drum sounds, or a pitch range (top row = highest). */
    static std::vector<int> rowsFor (int track);

private:
    juce::Rectangle<float> gridArea() const;
    int rowAt (float y) const;
    float stepAt (float x) const;

    BeatForgeController& ctrl;
    float playhead = -1.0f;
    int dragNote = -1;           // index of the note being stretched
    float dragStart = 0.0f;
};

/** One row of the track list: select, lock, re-roll, mute, solo, level. */
class TrackRow final : public juce::Component
{
public:
    TrackRow (BeatForgeController&, ControlContext&, int track);
    void resized() override;
    void paint (juce::Graphics&) override;
    void flash (float amount) { glow = juce::jmax (glow * 0.82f, amount); repaint(); }
    void decay() { if (glow > 0.01f) { glow *= 0.82f; repaint(); } }

private:
    BeatForgeController& ctrl;
    const int track;
    juce::TextButton name, dice { "DICE" };
    LearnButton lock, mute, solo;
    Knob level;
    std::unique_ptr<ButtonAttachment> lockAtt, muteAtt, soloAtt;
    std::unique_ptr<SliderAttachment> levelAtt;
    float glow = 0.0f;
};

/** Knob whose parameter follows the selected track. */
class TrackKnob final : public juce::Component
{
public:
    explicit TrackKnob (ControlContext&, juce::Colour accent);
    void bind (const juce::String& paramID, const juce::String& caption);
    void resized() override;
private:
    ControlContext& ctx;
    Knob knob;
    juce::Label caption;
    std::unique_ptr<SliderAttachment> att;
};

//==============================================================================
class BeatForgePage final : public juce::Component, private juce::ChangeListener
{
public:
    BeatForgePage (UIServices&, BeatForgeController&);
    ~BeatForgePage() override;
    void resized() override;
    void paint (juce::Graphics&) override;
    void poll();   // per UI frame while visible
    void setPromptText (const juce::String& t) { prompt.setText (t, false); }

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override { rebindTrack(); }
    void rebindTrack();

    UIServices& ui;
    BeatForgeController& ctrl;

    // composer
    juce::TextButton generateButton { "GENERATE" }, undoButton { "UNDO" };
    LearnCombo genre, key, scale, bars;
    std::unique_ptr<ComboAttachment> genreAtt, keyAtt, scaleAtt, barsAtt;
    LabeledKnob density, variation, humanize;
    LearnButton setTempo, power;
    std::unique_ptr<ButtonAttachment> setTempoAtt, powerAtt;
    LabeledKnob master;

    // AI
    juce::TextEditor prompt;
    juce::TextButton askButton { "ASK CLAUDE" }, keyButton { "AI KEY" };
    juce::ToggleButton editCurrent { "edit this beat" };
    juce::Label aiInfo;

    // tracks + editor
    juce::OwnedArray<TrackRow> rows;
    NoteGrid grid;
    std::array<int, beatforge::kTracks> lastHits {};

    // selected track sound
    juce::Label soundTitle;
    LearnCombo type;
    std::unique_ptr<ComboAttachment> typeAtt;
    std::array<std::unique_ptr<TrackKnob>, beatforge::kKnobs> knobs;
    TrackKnob pan, rev, dly;
    juce::TextButton clearButton { "CLEAR TRACK" }, printButton { "PRINT TO LANES" };

    // send effects
    LabeledKnob revSize, revTone, dlyFb;
    LearnCombo dlyTime;
    std::unique_ptr<ComboAttachment> dlyTimeAtt;
    juce::Label chordsLabel;

    int bound = -1;
};
} // namespace hem
