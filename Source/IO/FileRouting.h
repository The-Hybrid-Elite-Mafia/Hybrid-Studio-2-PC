#pragma once

#include "Engine/Parameters.h"
#include <juce_core/juce_core.h>
#include <array>
#include <vector>

namespace hem::routing
{
/** Audio formats the loader decodes (WAV/AIFF/FLAC/OGG built in, MP3 via JUCE_USE_MP3AUDIOFORMAT). */
inline constexpr const char* kAudioExtensions = "wav;wave;aif;aiff;flac;ogg;mp3";
inline constexpr const char* kProjectExtension = ".hemproj";
inline constexpr const char* kMidiExtensions = "mid;midi;smf";

enum class Kind { project, audio, midi, other };

/** Audio longer than this is a stem / loop / full track, not a one-shot: loading it from the UI
    puts its lane in STEM mode (plays straight through with the transport) instead of SEQ mode
    (plays only on lit sequencer steps, so an untouched pattern would be silent). */
inline constexpr double kAutoStemSeconds = 8.0;

inline bool shouldAutoStem (double lengthSeconds) noexcept { return lengthSeconds > kAutoStemSeconds; }

inline Kind classify (const juce::File& f)
{
    if (f.hasFileExtension (kProjectExtension)) return Kind::project;
    if (f.hasFileExtension (kAudioExtensions))  return Kind::audio;
    if (f.hasFileExtension (kMidiExtensions))   return Kind::midi;
    return Kind::other;
}

/** File-chooser / drop wildcard: projects and every supported audio type. */
inline juce::String openWildcard()
{
    juce::String w = "*" + juce::String (kProjectExtension);
    for (auto* list : { kAudioExtensions, kMidiExtensions })
        for (auto& e : juce::StringArray::fromTokens (list, ";", {}))
            w << ";*." << e;
    return w;
}

/** What an Open / drop of `files` should do, given which lanes already hold (or are loading) a sample.
      - a project in the selection wins: it is opened, everything else is ignored
      - otherwise the first MIDI file becomes the step pattern (further MIDI files are ignored)
      - and audio files go, in the order given, into the free lanes from lane 1 upward
      - audio that doesn't fit (all lanes taken) is returned as overflow; other types as ignored */
struct Plan
{
    juce::File project, midi;
    std::vector<std::pair<int, juce::File>> loads;   // lane index -> file
    juce::Array<juce::File> overflow, ignored;
};

inline Plan plan (const juce::Array<juce::File>& files, const std::array<bool, kNumLanes>& occupied)
{
    Plan p;
    for (const auto& f : files)
        if (classify (f) == Kind::project) { p.project = f; break; }

    if (p.project != juce::File())
    {
        for (const auto& f : files)
            if (f != p.project) p.ignored.add (f);
        return p;
    }

    auto taken = occupied;
    for (const auto& f : files)
    {
        const auto kind = classify (f);
        if (kind == Kind::midi && p.midi == juce::File()) { p.midi = f; continue; }
        if (kind != Kind::audio) { p.ignored.add (f); continue; }
        int lane = -1;
        for (int i = 0; i < kNumLanes && lane < 0; ++i)
            if (! taken[(size_t) i]) lane = i;
        if (lane < 0) { p.overflow.add (f); continue; }
        taken[(size_t) lane] = true;
        p.loads.emplace_back (lane, f);
    }
    return p;
}
} // namespace hem::routing
