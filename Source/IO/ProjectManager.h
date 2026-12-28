#pragma once

#include "Engine/HybridEngine.h"
#include "IO/SampleLoader.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace hem
{
/** .hemproj save/load. Runs entirely on the message thread; the audio thread only
    ever sees the resulting parameter atomics, pattern atomics and sample handoffs. */
class ProjectManager
{
public:
    static constexpr const char* kExtension = ".hemproj";
    static constexpr const char* kRootTag = "HEMPROJ";
    static constexpr int kFormatVersion = 1;

    ProjectManager (HybridEngine& engine, SampleLoader& loader);

    // --- UI entry points (async native choosers) ---
    void newProject();
    void openWithChooser();
    void save();                 // Save As when no file yet
    void saveAsWithChooser (std::function<void()> onSaved = {});

    /** Anything changed since the last save / load / New Project? (Play and the picked SUNO FIX lane do not count.) */
    bool hasUnsavedChanges();
    /** Takes the present state as "saved". */
    void markSaved();
    /** Runs `next` straight away when nothing is unsaved; else asks Save / Don't Save / Cancel first. */
    void saveChangesThen (const juce::String& doing, std::function<void()> next);

    // --- direct (used by choosers, command line and tests) ---
    bool saveTo (const juce::File& file, juce::String& error);
    bool loadFrom (const juce::File& file, juce::String& error);

    juce::ValueTree createProjectTree (const juce::File& projectFile);
    bool applyProjectTree (const juce::ValueTree& tree, const juce::File& projectFile, juce::String& error);

    /** Relative path first (portable project folders), then absolute. */
    static juce::File resolveSamplePath (const juce::String& relative, const juce::String& absolute, const juce::File& projectFile);

    const juce::File& getCurrentFile() const noexcept { return currentFile; }
    juce::File getDefaultProjectFolder() const;

    std::function<void()> onProjectChanged;                      // title/UI refresh
    std::function<void (const juce::String&)> onStatus;          // status line messages

private:
    void status (const juce::String& s) { if (onStatus) onStatus (s); }

    /** Text form of everything a project stores; two equal ones = nothing to save. */
    juce::String describeState (const std::array<juce::String, kNumLanes>& laneFiles);
    std::array<juce::String, kNumLanes> currentLaneFiles();

    HybridEngine& engine;
    SampleLoader& loader;
    juce::String savedState;
    std::array<juce::String, kNumLanes> loadingFiles;   // files a project is still loading: they count as loaded
    bool asking = false;
    juce::File currentFile;
    std::unique_ptr<juce::FileChooser> chooser;

    JUCE_DECLARE_NON_COPYABLE (ProjectManager)
};
} // namespace hem
