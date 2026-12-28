#include "ProjectManager.h"
#include "IO/PickedFile.h"
#include "Engine/SunoFix/SunoFixParams.h"

namespace hem
{
ProjectManager::ProjectManager (HybridEngine& e, SampleLoader& l) : engine (e), loader (l) { markSaved(); }

juce::File ProjectManager::getDefaultProjectFolder() const
{
    return io::workFolder ("Projects");
}

//==============================================================================
std::array<juce::String, kNumLanes> ProjectManager::currentLaneFiles()
{
    std::array<juce::String, kNumLanes> files;
    for (int lane = 0; lane < kNumLanes; ++lane)
    {
        files[(size_t) lane] = loadingFiles[(size_t) lane];
        if (files[(size_t) lane].isEmpty())
            if (auto s = engine.getLaneSample (lane); s != nullptr && ! s->isEmpty())
                files[(size_t) lane] = s->getFile().getFullPathName();
    }
    return files;
}

juce::String ProjectManager::describeState (const std::array<juce::String, kNumLanes>& laneFiles)
{
    juce::String t;
    t.preallocateBytes (1 << 16);
    for (auto* p : engine.getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (p))
            if (r->getParameterID() != pid::play && r->getParameterID() != sunofix::id::selected)
                t << juce::roundToInt (r->getValue() * 1.0e6f) << ' ';
    for (int lane = 0; lane < kNumLanes; ++lane)
        t << '\n' << juce::String::toHexString ((juce::int64) engine.getLanePattern (lane)) << ' ' << laneFiles[(size_t) lane];

    // everything that is not a parameter: plugin files, song text, MIDI map, Beat Forge pattern
    const auto flat = juce::XmlElement::TextFormat().singleLine().withoutHeader();
    auto add = [&] (const juce::ValueTree& v) { if (auto xml = v.createXml()) t << '\n' << xml->toString (flat); };
    const auto& state = engine.getAPVTS().state;
    for (int i = 0; i < state.getNumProperties(); ++i)
        t << '\n' << state.getPropertyName (i).toString() << '=' << state.getProperty (state.getPropertyName (i)).toString();
    for (const auto& child : state)
        if (! child.hasType ("PARAM")) add (child);
    add (engine.getMidiMapState());
    add (engine.getBeatForge().getState());
    return t;
}

bool ProjectManager::hasUnsavedChanges() { return describeState (currentLaneFiles()) != savedState; }
void ProjectManager::markSaved()         { savedState = describeState (currentLaneFiles()); }

void ProjectManager::saveChangesThen (const juce::String& doing, std::function<void()> next)
{
    if (! hasUnsavedChanges()) { next(); return; }
    if (asking) return;   // the question is already on screen
    asking = true;
    const auto name = currentFile != juce::File() ? currentFile.getFileNameWithoutExtension() : juce::String ("this project");
    juce::AlertWindow::showYesNoCancelBox (juce::MessageBoxIconType::QuestionIcon, "Save your work?",
        "There are changes in " + name + " that are not saved.\nSave before " + doing + "?",
        "Save", "Don't Save", "Cancel", nullptr,
        juce::ModalCallbackFunction::create ([this, next = std::move (next)] (int r)
        {
            asking = false;
            if (r == 2) { next(); return; }
            if (r != 1) return;
            if (currentFile == juce::File()) { saveAsWithChooser (next); return; }
            juce::String error;
            if (saveTo (currentFile, error)) next();
            else juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Save failed", error);
        }));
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
    {
        loader.clearLane (lane);
        loadingFiles[(size_t) lane] = {};
    }

    juce::StringArray missing;
    for (const auto& laneTree : root.getChildWithName ("SAMPLES"))
    {
        const int lane = laneTree["index"];
        if (! juce::isPositiveAndBelow (lane, kNumLanes))
            continue;

        const auto file = resolveSamplePath (laneTree["relative"].toString(), laneTree["absolute"].toString(), projectFile);
        if (file.existsAsFile())
        {
            loadingFiles[(size_t) lane] = file.getFullPathName();
            loader.loadIntoLane (lane, file, [this] (int l, bool ok, const juce::String& msg)
            {
                loadingFiles[(size_t) l] = {};
                if (! ok) status ("Lane " + juce::String (l + 1) + ": " + msg);
                if (onProjectChanged) onProjectChanged();
            });
        }
        else
            missing.add ("Lane " + juce::String (lane + 1) + ": " + laneTree["absolute"].toString());
    }

    // files the plugins use
    const std::pair<const char*, std::pair<const char*, const char*>> pluginFiles[] = {
        { "refmatch_m15", { "referencePath", "Reference Match" } }, { "drumrep_m16", { "slot1", "Drum Replacer slot 1" } },
        { "drumrep_m16", { "slot2", "Drum Replacer slot 2" } },      { "drumrep_m16", { "slot3", "Drum Replacer slot 3" } },
        { "drumrep_m16", { "slot4", "Drum Replacer slot 4" } },      { "stretch_m18", { "clipPath", "Time / Pitch Stretch" } },
        { "convrev_m19", { "irPath", "Convolution Reverb" } },       { "ampcab_m25", { "cabIrPath", "Amp & Cabinet Lab" } } };
    for (const auto& [node, what] : pluginFiles)
    {
        const auto path = engine.getAPVTS().state.getChildWithName (node).getProperty (what.first, "").toString();
        if (path.isNotEmpty() && ! juce::File (path).existsAsFile())
            missing.add (juce::String (what.second) + ": " + path);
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
    markSaved();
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
    markSaved();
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
    {
        loader.clearLane (lane);
        loadingFiles[(size_t) lane] = {};
    }
    // files loaded into plugins (cabinet, drum sounds, reference, reverb, clip) belong to the old project too
    auto& state = engine.getAPVTS().state;
    for (const char* node : { "refmatch_m15", "drumrep_m16", "stretch_m18", "convrev_m19", "ampcab_m25" })
        state.removeChild (state.getChildWithName (node), nullptr);
    engine.reloadPluginFiles();
    currentFile = juce::File();
    markSaved();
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

void ProjectManager::saveAsWithChooser (std::function<void()> onSaved)
{
    auto start = currentFile != juce::File() ? currentFile : getDefaultProjectFolder().getChildFile ("Untitled" + juce::String (kExtension));
    chooser = std::make_unique<juce::FileChooser> ("Save Hybrid Studio Project", start, "*" + juce::String (kExtension));
    chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::warnAboutOverwriting,
                          [this, onSaved = std::move (onSaved)] (const juce::FileChooser& fc)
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
        {
            status ("Saved " + url.getFileName());
            if (onSaved) onSaved();
        }
       #else
        const auto file = fc.getResult();
        if (file == juce::File())
            return;
        juce::String error;
        if (! saveTo (file, error))
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Save failed", error);
        else if (onSaved)
            onSaved();
       #endif
    });
}
} // namespace hem
