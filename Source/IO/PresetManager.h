#pragma once

#include "Engine/Modules/ModuleSpec.h"
#include <map>

namespace hem
{
/**
    Per-module presets (message thread only; never touches the audio thread except
    through ordinary APVTS parameter changes).

    Storage : %APPDATA%\\Hybrid Elite Mafia\\Presets\\<NN Module Name>\\<Preset>.hempreset
              (user settings folder -> survives app upgrades/uninstall, shared across projects)
    Format  : XML  <HEMPRESET module="m04" moduleName=".." name=".." version="1">
                     <PARAM id="b1_thresh" value="-18"/> ...      (plain values)
              Bypass is never stored. On load, parameters missing from the file reset to
              their defaults and unknown ids are ignored, so presets stay valid as modules grow.
    State   : the current preset name is stored on the APVTS state tree ("preset_<key>"),
              so it is saved with the project and restored when the plate is reopened.
*/
class PresetManager
{
public:
    static constexpr const char* kExtension = ".hempreset";

    PresetManager (juce::AudioProcessorValueTreeState&, const ModuleInfo&, juce::File rootFolder = defaultRoot());

    static juce::File defaultRoot();
    juce::File getFolder() const;

    // --- queries ---
    juce::Array<juce::File> getUserPresets() const;
    const std::vector<FactoryPreset>& getFactoryPresets() const noexcept { return info.factoryPresets; }
    juce::String getCurrentName() const;
    juce::File getCurrentUserFile() const;            // empty if current preset is not a user preset
    bool isModified() const;
    juce::File fileFor (const juce::String& presetName) const;

    // --- actions ---
    bool savePreset (const juce::String& name, juce::String& error);   // creates or overwrites
    bool loadPreset (const juce::File&, juce::String& error);
    void loadFactory (int index);
    bool deletePreset (const juce::File&);
    void resetToDefaults();

private:
    using Values = std::map<juce::String, float>;
    Values currentValues() const;
    Values defaultValues() const;
    void apply (const Values&);
    void setCurrent (const juce::String& name, const juce::String& source, const Values& snapshot);
    void restoreSnapshot();
    juce::RangedAudioParameter* param (const juce::String& local) const;
    static bool storable (const ParamSpec& p) { return juce::String (p.id) != "bypass"; }

    juce::AudioProcessorValueTreeState& apvts;
    const ModuleInfo& info;
    juce::File root;
    Values snapshot;
    bool hasSnapshot = false;
};
} // namespace hem
