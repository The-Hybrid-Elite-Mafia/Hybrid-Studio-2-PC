#pragma once

#include "Pages.h"
#include "IO/AceStepClient.h"

namespace hem
{
/** SONG FORGE tab: write a style + lyrics, ACE-Step 1.5 (running on this computer) makes the song,
    the takes land in lanes. Message thread only; the audio engine only ever sees the loaded WAVs. */
class SongForgePage final : public juce::Component, private juce::Timer, private juce::ListBoxModel
{
public:
    explicit SongForgePage (UIServices&);
    ~SongForgePage() override;

    void resized() override;
    void paint (juce::Graphics&) override;

    /** After a project is opened / a new one started: show that project's style + lyrics. */
    void reloadText();

    void generate();
    void cancel();
    bool isWorking() const noexcept { return job != nullptr; }
    void showSetup();
    void startEngine();
    /** Loads take `index` into the next free lane (STEM mode). Returns the lane or -1. */
    int loadTake (int index);

    // screenshots / tests
    void setTexts (const juce::String& style, const juce::String& lyrics);
    void setServer (const juce::String& url);

private:
    void timerCallback() override;
    int getNumRows() override { return takes.size(); }
    void paintListBoxItem (int row, juce::Graphics&, int w, int h, bool selected) override;
    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override { loadTake (row); }
    void finished (ace::Result);
    void storeText();
    juce::String server() const;
    juce::String apiKey() const;
    juce::File aceFolder() const;
    ace::Request makeRequest() const;

    UIServices& ui;
    std::unique_ptr<juce::PropertiesFile> settings;

    juce::Label engineLabel, styleLabel, lyricsLabel, progressLabel, takesLabel;
    juce::TextButton startButton { "START ENGINE" }, setupButton { "SET UP" },
                     generateButton { "GENERATE" }, cancelButton { "CANCEL" },
                     loadButton { "LOAD TO LANE" }, folderButton { "OPEN FOLDER" };
    juce::TextEditor style, lyrics;
    LabeledKnob seconds, bpm, takeCount;
    LearnCombo key, timeSig, language;
    std::unique_ptr<ComboAttachment> keyAtt, timeSigAtt, languageAtt;
    LearnButton smart, instrumental;
    std::unique_ptr<ButtonAttachment> smartAtt, instrumentalAtt;
    juce::ListBox takeList;

    ace::HealthWatch health;
    std::unique_ptr<ace::Job> job;
    juce::Array<ace::Take> takes;
    juce::File takesFolder;
    bool engineUp = false;
    double jobStart = 0.0;
    juce::String lastProgress;
    juce::uint32 engineStartedAt = 0;
};
} // namespace hem
