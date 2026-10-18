#pragma once

#include "Engine/Modules/ModuleRegistry.h"

namespace hem
{
/**
    Rack chain presets: a complete Master Rack set-up in one click (which plugin sits in
    which slot, plus the settings of every plugin used).

    The built-in library targets the known problems of Suno exports and Suno stems
    (metallic / shimmering cymbals, codec fizz and hiss, watery stereo, baked-in reverb
    wash, smeared transients, clipped 0 dBFS exports, muddy low mids, stem bleed).

    Thread safety: applyChainPreset() runs on the message thread and only writes APVTS
    parameters (setValueNotifyingHost). The audio thread sees the new slot choices through
    the same atomics as a manual slot change, and ModuleRack crossfades the swap. Nothing is
    allocated or locked on the audio thread.
*/
struct ChainSlot
{
    int module = 0;                                          // 1..31 (registry index)
    std::vector<std::pair<juce::String, float>> values;      // local param id -> plain value; unlisted = default
};

struct ChainPreset
{
    juce::String category;     // menu group, e.g. "Suno Full Song (WAV)"
    juce::String name;         // menu entry
    juce::String info;         // one line shown after loading
    std::vector<ChainSlot> slots;   // in signal order, at most kRackSlots
};

/** The built-in library (built once, message thread). */
const std::vector<ChainPreset>& chainPresets();

/** Category names in menu order. */
juce::StringArray chainPresetCategories();

/** Replaces the whole rack: slots, then every used plugin reset to defaults plus the preset
    values, bypass off. Plugins not used by the preset keep their settings. Message thread. */
void applyChainPreset (juce::AudioProcessorValueTreeState&, const ChainPreset&);

/** Empties all eight slots. Message thread. */
void clearRack (juce::AudioProcessorValueTreeState&);
} // namespace hem
