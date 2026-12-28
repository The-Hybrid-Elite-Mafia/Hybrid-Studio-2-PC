#pragma once

#include "Engine/HybridEngine.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace hem
{
struct ExportOptions
{
    juce::File file;
    juce::URL deliverTo;          // Android: document chosen in the save dialog; the render is copied there
    int bitDepth = 24;            // 16, 24 (PCM) or 32 (IEEE float)
    double sampleRate = 48000.0;
    int bars = 2;                 // used when lengthFromStems == false
    bool lengthFromStems = false; // longest Stem-mode lane instead of bars
    double tailSeconds = 0.0;     // sequencer stops triggering, voices ring out
    bool streaming = false;       // STREAMING switch: -14 LUFS / -2 dBTP / 24-bit, see StreamingExport.h
};

/** Offline renderer: owns a private HybridEngine copy, so the live audio engine
    is never touched from the export thread. */
class OfflineRenderer
{
public:
    /** Message thread: snapshot live state into the private engine. */
    OfflineRenderer (HybridEngine& live, ExportOptions options);

    /** Worker thread. progress(0..1) is optional; shouldCancel() aborts and removes the partial file. */
    bool render (std::function<void (double)> progress, std::function<bool()> shouldCancel, juce::String& error);

    juce::int64 getLengthSamples() const noexcept { return lengthSamples; }

    static juce::int64 computeLengthSamples (HybridEngine& engine, const ExportOptions& o);

private:
    HybridEngine offline;
    ExportOptions options;
    juce::int64 lengthSamples = 0, tailSamples = 0;
};

/** Progress window + cancel button wrapped around OfflineRenderer.
    Self-deleting: create with `new`, call launch(). */
class WavExportJob final : public juce::ThreadWithProgressWindow
{
public:
    WavExportJob (HybridEngine& live, ExportOptions options, std::function<void (bool ok, juce::String message)> onFinished);

    void launch() { launchThread(); }
    void run() override;
    void threadComplete (bool userPressedCancel) override;

    /** Async dialog for options, then a native save chooser, then the job. */
    /** Message thread: true when any STEM-mode lane holds audio (the dialog then defaults to "Longest stem"). */
    static bool hasLoadedStem (HybridEngine& live);
    static void showExportDialog (HybridEngine& live, std::function<void (bool, juce::String)> onFinished);

private:
    WavExportJob (HybridEngine& live, ExportOptions chosen, ExportOptions render, std::function<void (bool, juce::String)> onFinished);

    OfflineRenderer renderer;
    ExportOptions options;
    juce::File streamingRender;     // the full-quality render the level is set on (deleted when done)
    std::function<void (bool, juce::String)> finished;
    bool ok = false;
    juce::String message, details;
};
} // namespace hem
