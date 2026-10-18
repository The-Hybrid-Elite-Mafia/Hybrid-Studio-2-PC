#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

/** SONG FORGE settings (the ACE-Step song maker tab). Message-thread only: nothing on the audio
    thread reads these; they live in the APVTS so they are MIDI-learnable and saved with the project. */
namespace hem::songforge
{
namespace id
{
    inline constexpr const char* seconds      = "song_seconds";
    inline constexpr const char* bpm          = "song_bpm";
    inline constexpr const char* key          = "song_key";
    inline constexpr const char* timeSig      = "song_timesig";
    inline constexpr const char* language     = "song_language";
    inline constexpr const char* takes        = "song_takes";
    inline constexpr const char* smart        = "song_smart";
    inline constexpr const char* instrumental = "song_instrumental";
}

/** Text the user typed (state-tree properties, not parameters). */
inline constexpr const char* kStyleProp  = "songStyle";
inline constexpr const char* kLyricsProp = "songLyrics";

inline juce::StringArray keyChoices()
{
    juce::StringArray k { "Auto" };
    for (auto* n : { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" })
    {
        k.add (juce::String (n) + " major");
        k.add (juce::String (n) + " minor");
    }
    return k;
}
inline juce::StringArray timeSigChoices() { return { "Auto", "4/4", "3/4", "6/8", "2/4" }; }
inline juce::String timeSigValue (int i) { static const char* v[] = { "", "4", "3", "6", "2" }; return v[juce::jlimit (0, 4, i)]; }

/** ACE-Step vocal_language codes with plain names. */
inline const std::vector<std::pair<const char*, const char*>>& languages()
{
    static const std::vector<std::pair<const char*, const char*>> l {
        { "en", "English" }, { "es", "Spanish" }, { "fr", "French" }, { "de", "German" }, { "it", "Italian" },
        { "pt", "Portuguese" }, { "ja", "Japanese" }, { "ko", "Korean" }, { "zh", "Chinese" }, { "ru", "Russian" } };
    return l;
}
inline juce::StringArray languageChoices()
{
    juce::StringArray s;
    for (auto& [code, name] : languages()) s.add (name);
    return s;
}

inline void addParameters (juce::AudioProcessorValueTreeState::ParameterLayout& layout, int version)
{
    using namespace juce;
    auto pidv = [version] (const String& s) { return ParameterID { s, version }; };
    auto group = std::make_unique<AudioProcessorParameterGroup> ("songforge", "Song Forge", "|");
    group->addChild (std::make_unique<AudioParameterFloat> (pidv (id::seconds), "Song Length",
                                                            NormalisableRange<float> (10.0f, 600.0f, 1.0f), 180.0f,
                                                            AudioParameterFloatAttributes().withLabel ("s")));
    group->addChild (std::make_unique<AudioParameterFloat> (pidv (id::bpm), "Song BPM (0 = auto)",
                                                            NormalisableRange<float> (0.0f, 300.0f, 1.0f), 0.0f));
    group->addChild (std::make_unique<AudioParameterChoice> (pidv (id::key), "Song Key", keyChoices(), 0));
    group->addChild (std::make_unique<AudioParameterChoice> (pidv (id::timeSig), "Song Time Signature", timeSigChoices(), 0));
    group->addChild (std::make_unique<AudioParameterChoice> (pidv (id::language), "Song Language", languageChoices(), 0));
    group->addChild (std::make_unique<AudioParameterInt> (pidv (id::takes), "Song Takes", 1, 4, 2));
    group->addChild (std::make_unique<AudioParameterBool> (pidv (id::smart), "Song Smart Mode", true));
    group->addChild (std::make_unique<AudioParameterBool> (pidv (id::instrumental), "Song Instrumental", false));
    layout.add (std::move (group));
}
} // namespace hem::songforge
