#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace hem::sunofix
{
/** SUNO FIX: a fixed-order repair stage on every lane, before the mixer.
    Seven amounts per lane (0..100 %, 0 = stage off) plus lane bypass, and a few global switches. */
inline constexpr int kLanes = 13;   // must equal hem::kNumLanes (checked in SunoFixEngine.cpp)
inline constexpr int kNumStages = 7;

enum Stage { clicks = 0, clip, shimmer, reverb, bleed, fizz, mud };

inline const char* stageKey (int s)
{
    static constexpr const char* keys[kNumStages] = { "clicks", "clip", "shimmer", "reverb", "bleed", "fizz", "mud" };
    return keys[juce::jlimit (0, kNumStages - 1, s)];
}

inline juce::String stageName (int s)
{
    static const char* names[kNumStages] = { "CLICKS", "CLIP", "SHIMMER", "REVERB", "BLEED", "FIZZ", "MUD" };
    return names[juce::jlimit (0, kNumStages - 1, s)];
}

namespace id
{
    /** e.g. "sfx3_shimmer" = lane 4 SHIMMER amount (lanes are 0-based in ids). */
    inline juce::String amount (int lane, int stage) { return "sfx" + juce::String (lane) + "_" + stageKey (stage); }
    inline juce::String laneBypass (int lane)        { return "sfx" + juce::String (lane) + "_bypass"; }

    inline constexpr const char* compare  = "sfx_compare";    // BYPASS (right column): every lane plays its untouched audio, same timing
    inline constexpr const char* listen   = "sfx_listen";     // KEY LISTEN: hear only what is being removed
    inline constexpr const char* capture  = "sfx_capture";    // CAPTURE: while on, every lane learns its noise profile for FIZZ
    inline constexpr const char* laneLock = "sfx_lanelock";   // LANE LOCK: a knob moves that stage on all lanes
    inline constexpr const char* selected = "sfx_lane";       // lane shown on the plate (1..13)
}

inline void addParameters (juce::AudioProcessorValueTreeState::ParameterLayout& layout, int paramVersion)
{
    using namespace juce;
    auto pidv = [paramVersion] (const String& s) { return ParameterID { s, paramVersion }; };
    auto pct = AudioParameterFloatAttributes().withLabel ("%")
                   .withStringFromValueFunction ([] (float v, int) { return v < 0.5f ? String ("OFF") : String (roundToInt (v)) + " %"; });

    auto group = std::make_unique<AudioProcessorParameterGroup> ("sunofix", "Suno Fix", "|");
    for (int lane = 0; lane < kLanes; ++lane)
    {
        for (int s = 0; s < kNumStages; ++s)
            group->addChild (std::make_unique<AudioParameterFloat> (pidv (id::amount (lane, s)),
                                                                    "Suno Fix L" + String (lane + 1) + " " + stageName (s),
                                                                    NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pct));
        group->addChild (std::make_unique<AudioParameterBool> (pidv (id::laneBypass (lane)), "Suno Fix L" + String (lane + 1) + " Bypass", false));
    }
    group->addChild (std::make_unique<AudioParameterBool> (pidv (id::compare),  "Suno Fix Bypass All", false));
    group->addChild (std::make_unique<AudioParameterBool> (pidv (id::listen),   "Suno Fix Key Listen", false));
    group->addChild (std::make_unique<AudioParameterBool> (pidv (id::capture),  "Suno Fix Capture", false));
    group->addChild (std::make_unique<AudioParameterBool> (pidv (id::laneLock), "Suno Fix Lane Lock", false));
    group->addChild (std::make_unique<AudioParameterInt>  (pidv (id::selected), "Suno Fix Lane", 1, kLanes, 1));
    layout.add (std::move (group));
}
} // namespace hem::sunofix
