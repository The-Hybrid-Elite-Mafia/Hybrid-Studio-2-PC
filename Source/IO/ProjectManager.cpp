#include "ProjectManager.h"
#include "IO/PickedFile.h"

namespace hem
{
ProjectManager::ProjectManager (HybridEngine& e, SampleLoader& l) : engine (e), loader (l) {}

juce::File ProjectManager::getDefaultProjectFolder() const
{
    return io::workFolder ("Projects");
}

//==============================================================================
juce::ValueTree ProjectManager::createProjectTree (const juce::File& projectFile)
{
    juce::ValueTree root (kRootTag);
    root.setProperty ("version", kFormatVersion, nullptr);
    root.setProperty ("app", "Hybrid Studio 2.0", nullptr);
    root.appendChild (engine.createStateTree(), nullptr);

    juce::ValueTree samples ("SAMPLES");
    for (int lane = 0; lane < kNumLanes; ++lane)
    {
        auto s = engine.getLaneSample (lane);
        if (s == nullptr || s->isEmpty() || s->getFile() == juce::File())
            continue;

        const auto& f = s->getFile();
        samples.appendChild (juce::ValueTree ("LANE", { { "index", lane },
                                                        { "absolute", f.getFullPathName() },
                                                        { "relative", f.getRelativePathFrom (projectFile.getParentDirectory()) } }),
                             nullptr);
    }
    root.appendChild (samples, nullptr);
    return root;
}

juce::File ProjectManager::resolveSamplePath (const juce::String& relative, const juce::String& absolute, const juce::File& projectFile)
{
    if (relative.isNotEmpty())
    {
        auto rel = projectFile.getParentDirectory().getChildFile (relative);
        if (rel.existsAsFile())
            return rel;
    }
    if (absolute.isNotEmpty() && juce::File::isAbsolutePath (absolute))
    {
        juce::File abs (absolute);
        if (abs.existsAsFile())
            return abs;
    }
    return {};
}

bool ProjectManager::applyProjectTree (const juce::ValueTree& root, const juce::File& projectFile, juce::String& error)
{
    if (! root.hasType (kRootTag))
    {
        error = "Not a Hybrid Studio project.";
        return false;
    }
    if ((int) root["version"] > kFormatVersion)
    {
        error = "Project was saved by a newer version (format " + root["version"].toString() + ").";
        return false;
    }

    if (auto state = root.getChildWithName ("HEMENGINE"); state.isValid())
        engine.restoreStateTree (state);

    // a project saved mid-playback must not auto-start the transport
    engine.getAPVTS().getParameter (pid::play)->setValueNotifyingHost (0.0f);

    for (int lane = 0; lane < kNumLanes; ++lane)
        loader.clearLane (lane);

    juce::StringArray missing;
    for (const auto& laneTree : root.getChildWithName ("SAMPLES"))
    {
        const int lane = laneTree["index"];
        if (! juce::isPositiveAndBelow (lane, kNumLanes))
            continue;

        const auto file = resolveSamplePath (laneTree["relative"].toString(), laneTree["absolute"].toString(), projectFile);
        if (file.existsAsFile())
            loader.loadIntoLane (lane, file, [this] (int l, bool ok, const juce::String& msg)
            {
                if (! ok) status ("Lane " + juce::String (l + 1) + ": " + msg);
                if (onProjectChanged) onProjectChanged();
            });
        else
            missing.add ("Lane " + juce::String (lane + 1) + ": " + laneTree["absolute"].toString());
    }

    if (! missing.isEmpty())
        error = "Missing samples:\n" + missing.joinIntoString ("\n");

    return true;
}

bool ProjectManager::saveTo (const juce::File& target, juce::String& error)
{
    JUCE_ASSERT_MESSAGE_THREAD
    auto file = target.withFileExtension (kExtension);
    auto xml = createProjectTree (file).createXml();
    if (xml == nullptr)
    {
        error = "Could not serialise project.";
        return false;
    }

    // write-then-replace so a failed save never corrupts the previous file
    juce::TemporaryFile temp (file);
    if (! xml->writeTo (temp.getFile()) || ! temp.overwriteTargetFileWithTemporary())
    {
        error = "Could not write " + file.getFullPathName();
        return false;
    }

    currentFile = file;
    status ("Saved " + file.getFileName());
    if (onProjectChanged) onProjectChanged();
    return true;
}

bool ProjectManager::loadFrom (const juce::File& file, juce::String& error)
{
    JUCE_ASSERT_MESSAGE_THREAD
    auto xml = juce::XmlDocument::parse (file);
    if (xml == nullptr)
    {
        error = "Could not parse " + file.getFileName();
        return false;
    }

    juce::String warnings;
    if (! applyProjectTree (juce::ValueTree::fromXml (*xml), file, warnings))
    {
        error = warnings;
        return false;
    }

    currentFile = file;
    error = warnings; // non-fatal (missing samples)
    status ("Loaded " + file.getFileName());
    if (onProjectChanged) onProjectChanged();
    return true;
}

//==============================================================================
void ProjectManager::newProject()
{
    for (auto* p : engine.getParameters())
        p->setValueNotifyingHost (p->getDefaultValue());
    engine.clearPattern();
    engine.getBeatForge().clear();
    engine.setMidiMapState (juce::ValueTree ("MIDIMAP"));
    for (int lane = 0; lane < kNumLanes; ++lane)
        loader.clearLane (lane);
    currentFile = juce::File();
    status ("New project");
    if (onProjectChanged) onProjectChanged();
}

void ProjectManager::openWithChooser()
{
    chooser = std::make_unique<juce::FileChooser> ("Open Hybrid Studio Project",
                                                   currentFile.existsAsFile() ? currentFile : getDefaultProjectFolder(),
                                                   "*" + juce::String (kExtension));
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc)
    {
        const auto file = io::pickedFile (fc);   // Android: a copy of the chosen document in app storage
        if (file == juce::File())
            return;
        juce::String error;
        const bool ok = loadFrom (file, error);
        if (error.isNotEmpty())
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                                    ok ? "Project loaded with warnings" : "Open failed", error);
    });
}

void ProjectManager::save()
{
    if (currentFile == juce::File())
    {
        saveAsWithChooser();
        return;
    }
    juce::String error;
    if (! saveTo (currentFile, error))
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Save failed", error);
}

void ProjectManager::saveAsWithChooser()
{
    auto start = currentFile != juce::File() ? currentFile : getDefaultProjectFolder().getChildFile ("Untitled" + juce::String (kExtension));
    chooser = std::make_unique<juce::FileChooser> ("Save Hybrid Studio Project", start, "*" + juce::String (kExtension));
    chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::warnAboutOverwriting,
                          [this] (const juce::FileChooser& fc)
    {
       #if JUCE_ANDROID
        // the save dialog returns a document URL: write the project in app storage, then copy it into that document
        if (! io::chooserHasResult (fc))
            return;
        const auto url = fc.getURLResult();
        auto stem = juce::File::createLegalFileName (url.getFileName().upToLastOccurrenceOf (".", false, false));
        if (stem.isEmpty()) stem = "Untitled";
        juce::String error;
        const auto local = io::workFolder ("Projects").getChildFile (stem + kExtension);
        if (! saveTo (local, error) || ! io::deliverToChosenUrl (currentFile, url))
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Save failed",
                                                    error.isNotEmpty() ? error : juce::String ("Could not write the chosen location."));
        else
            status ("Saved " + url.getFileName());
       #else
        const auto file = fc.getResult();
        if (file == juce::File())
            return;
        juce::String error;
        if (! saveTo (file, error))
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Save failed", error);
       #endif
    });
}
} // namespace hem
