#pragma once

#include "Engine/HybridEngine.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace hem
{
/** SUNO FIX "EXPORT ALL": one offline pass that writes the master mix plus every loaded lane as its own WAV.
    Stems are taken after SUNO FIX and before the lane fader / pan / mute (the cleaned stem itself);
    the mix goes through the whole master chain exactly like File > Export WAV. */
struct StemExportOptions
{
    juce::File folder;                  // desktop: where the files go. Android: a temporary work folder
    juce::URL deliverZip;               // Android: document picked in the save dialog; everything is zipped there
    juce::String baseName = "HEM";
    int bitDepth = 24;                  // 16 (TPDF dither), 24, 32 float
    double sampleRate = 48000.0;
    std::array<juce::String, kNumLanes> laneNames {};   // message thread snapshot, used for file names
};

class StemExportJob final : public juce::ThreadWithProgressWindow
{
public:
    /** Message thread: snapshots the live engine into a private offline copy. */
    StemExportJob (HybridEngine& live, StemExportOptions, std::function<void (bool ok, juce::String message)> onFinished);

    void launch() { launchThread(); }
    void run() override;
    void threadComplete (bool userPressedCancel) override;

    /** Worker thread body, also used by the tests. Returns the written files (empty + error on failure). */
    static juce::Array<juce::File> render (HybridEngine& offline, const StemExportOptions&, juce::String& error,
                                           std::function<void (double)> progress = {}, std::function<bool()> cancel = {});

    /** Options dialog, then folder chooser (desktop) or save dialog for a .zip (Android), then the job. */
    static void showDialog (HybridEngine& live, std::array<juce::String, kNumLanes> laneNames,
                            std::function<void (bool, juce::String)> onFinished);

private:
    HybridEngine offline;
    StemExportOptions options;
    std::function<void (bool, juce::String)> finished;
    bool ok = false;
    juce::String message;
};
} // namespace hem
