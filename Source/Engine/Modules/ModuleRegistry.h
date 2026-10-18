#pragma once

#include "ModuleSpec.h"

namespace hem
{
inline constexpr int kNumModuleTypes = 31;
inline constexpr int kRackSlots = 8;

/** All 31 module types in a fixed order (index 1..31). The order never changes:
    rack slot parameters store these indices in projects. Entries without a
    `create` factory are not built yet and behave as an empty slot. */
const std::vector<ModuleInfo>& moduleRegistry();

/** 1-based lookup; nullptr if out of range. */
const ModuleInfo* moduleInfo (int index);

/** Slot choice list: "Empty" followed by the 31 names (stable). */
juce::StringArray rackSlotChoices();

/** Adds every implemented module's parameters (as groups) plus the rack slot params. */
void addModuleParameters (juce::AudioProcessorValueTreeState::ParameterLayout& layout);

juce::String rackSlotParamId (int slot);   // "rack_slot0".."rack_slot7"

/** Text formatting shared by parameters and readouts. */
juce::String formatValue (float value, ParamSpec::Unit unit);
} // namespace hem
