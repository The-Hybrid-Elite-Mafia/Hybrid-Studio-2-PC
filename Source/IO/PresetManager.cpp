#include "PresetManager.h"

namespace hem
{
namespace
{
    const juce::Identifier kNameProp ("presetName"), kSourceProp ("presetSource");
    juce::Identifier stateKey (const ModuleInfo& m) { return juce::Identifier (juce::String ("preset_") + m.key); }
}

PresetManager::PresetManager (juce::AudioProcessorValueTreeState& s, const ModuleInfo& m, juce::File r)
    : apvts (s), info (m), root (std::move (r))
{
    restoreSnapshot();
}

juce::File PresetManager::defaultRoot()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
               .getChildFile ("Hybrid Elite Mafia").getChildFile ("Presets");
}

juce::File PresetManager::getFolder() const
{
    return root.getChildFile (juce::File::createLegalFileName (juce::String (info.index).paddedLeft ('0', 2) + " " + info.name));
}

juce::File PresetManager::fileFor (const juce::String& name) const
{
    return getFolder().getChildFile (juce::File::createLegalFileName (name.trim()) + kExtension);
}

juce::RangedAudioParameter* PresetManager::param (const juce::String& local) const
{
    return dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (info.paramId (local.toRawUTF8())));
}

PresetManager::Values PresetManager::currentValues() const
{
    Values v;
    for (const auto& p : info.params)
        if (storable (p))
            if (auto* rp = param (p.id))
                v[p.id] = rp->convertFrom0to1 (rp->getValue());
    return v;
}

PresetManager::Values PresetManager::defaultValues() const
{
    Values v;
    for (const auto& p : info.params)
        if (storable (p))
            if (auto* rp = param (p.id))
                v[p.id] = rp->convertFrom0to1 (rp->getDefaultValue());
    return v;
}

void PresetManager::apply (const Values& values)
{
    for (const auto& p : info.params)
    {
        if (! storable (p)) continue;
        auto* rp = param (p.id);
        if (rp == nullptr) continue;
        const auto it = values.find (p.id);
        const float norm = it != values.end() ? rp->convertTo0to1 (it->second) : rp->getDefaultValue();
        rp->beginChangeGesture();
        rp->setValueNotifyingHost (norm);
        rp->endChangeGesture();
    }
}

void PresetManager::setCurrent (const juce::String& name, const juce::String& source, const Values& snap)
{
    auto tree = apvts.state.getOrCreateChildWithName (stateKey (info), nullptr);
    tree.setProperty (kNameProp, name, nullptr);
    tree.setProperty (kSourceProp, source, nullptr);
    snapshot = snap;
    hasSnapshot = true;
}

void PresetManager::restoreSnapshot()
{
    hasSnapshot = false;
    const auto tree = apvts.state.getChildWithName (stateKey (info));
    const juce::String source = tree.getProperty (kSourceProp, "").toString();
    const juce::String name = tree.getProperty (kNameProp, "").toString();

    if (source == "factory")
    {
        for (const auto& fp : info.factoryPresets)
            if (fp.name == name)
            {
                snapshot = defaultValues();
                for (const auto& [id, v] : fp.values) snapshot[id] = v;
                hasSnapshot = true;
            }
    }
    else if (source.isNotEmpty())
    {
        if (auto xml = juce::XmlDocument::parse (juce::File (source)))
        {
            snapshot = defaultValues();
            for (auto* p : xml->getChildWithTagNameIterator ("PARAM"))
                snapshot[p->getStringAttribute ("id")] = (float) p->getDoubleAttribute ("value");
            hasSnapshot = true;
        }
    }
    else if (currentValues() == defaultValues())
    {
        snapshot = defaultValues();
        hasSnapshot = true;
    }
}

juce::String PresetManager::getCurrentName() const
{
    const auto tree = apvts.state.getChildWithName (stateKey (info));
    const auto name = tree.getProperty (kNameProp, "").toString();
    if (name.isNotEmpty()) return name;
    return hasSnapshot ? "Init" : "Custom";
}

juce::File PresetManager::getCurrentUserFile() const
{
    const auto src = apvts.state.getChildWithName (stateKey (info)).getProperty (kSourceProp, "").toString();
    return (src.isNotEmpty() && src != "factory" && juce::File::isAbsolutePath (src)) ? juce::File (src) : juce::File();
}

bool PresetManager::isModified() const
{
    if (! hasSnapshot) return true;
    const auto now = currentValues();
    for (const auto& [id, v] : now)
    {
        const auto it = snapshot.find (id);
        const float ref = it != snapshot.end() ? it->second : v;
        if (std::abs (v - ref) > 1.0e-4f * juce::jmax (1.0f, std::abs (ref)))
            return true;
    }
    return false;
}

juce::Array<juce::File> PresetManager::getUserPresets() const
{
    auto files = getFolder().findChildFiles (juce::File::findFiles, false, juce::String ("*") + kExtension);
    files.sort();
    return files;
}

bool PresetManager::savePreset (const juce::String& rawName, juce::String& error)
{
    const auto name = rawName.trim();
    if (name.isEmpty()) { error = "Preset name is empty."; return false; }

    auto dir = getFolder();
    if (! dir.createDirectory()) { error = "Cannot create " + dir.getFullPathName(); return false; }

    juce::XmlElement xml ("HEMPRESET");
    xml.setAttribute ("module", info.key);
    xml.setAttribute ("moduleName", info.name);
    xml.setAttribute ("name", name);
    xml.setAttribute ("version", 1);
    const auto values = currentValues();
    for (const auto& [id, v] : values)
    {
        auto* p = xml.createNewChildElement ("PARAM");
        p->setAttribute ("id", id);
        p->setAttribute ("value", (double) v);
    }

    const auto file = fileFor (name);
    juce::TemporaryFile temp (file);
    if (! xml.writeTo (temp.getFile()) || ! temp.overwriteTargetFileWithTemporary())
    {
        error = "Could not write " + file.getFullPathName();
        return false;
    }
    setCurrent (name, file.getFullPathName(), values);
    return true;
}

bool PresetManager::loadPreset (const juce::File& file, juce::String& error)
{
    auto xml = juce::XmlDocument::parse (file);
    if (xml == nullptr || ! xml->hasTagName ("HEMPRESET"))
    {
        error = "Not a Hybrid Studio preset: " + file.getFileName();
        return false;
    }
    if (xml->getStringAttribute ("module") != juce::String (info.key))
    {
        error = "That preset belongs to " + xml->getStringAttribute ("moduleName", "another module") + ".";
        return false;
    }
    Values v = defaultValues();
    for (auto* p : xml->getChildWithTagNameIterator ("PARAM"))
    {
        const auto id = p->getStringAttribute ("id");
        if (v.count (id) != 0)
            v[id] = (float) p->getDoubleAttribute ("value");
    }
    apply (v);
    setCurrent (xml->getStringAttribute ("name", file.getFileNameWithoutExtension()), file.getFullPathName(), currentValues());
    return true;
}

void PresetManager::loadFactory (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) info.factoryPresets.size()))
        return;
    const auto& fp = info.factoryPresets[(size_t) index];
    Values v = defaultValues();
    for (const auto& [id, value] : fp.values)
        if (v.count (id) != 0) v[id] = value;
    apply (v);
    setCurrent (fp.name, "factory", currentValues());
}

bool PresetManager::deletePreset (const juce::File& file)
{
    if (! file.isAChildOf (getFolder()) || ! file.hasFileExtension (kExtension))
        return false;
    const bool wasCurrent = file == getCurrentUserFile();
    const bool ok = file.deleteFile();
    if (ok && wasCurrent)
    {
        auto tree = apvts.state.getOrCreateChildWithName (stateKey (info), nullptr);
        tree.setProperty (kNameProp, "Custom", nullptr);
        tree.setProperty (kSourceProp, "", nullptr);
        hasSnapshot = false;
    }
    return ok;
}

void PresetManager::resetToDefaults()
{
    const auto d = defaultValues();
    apply (d);
    setCurrent ("Init", "", currentValues());
}
} // namespace hem
