#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <array>

/**
    BEAT FORGE parameters: 8 synthesized tracks (no samples), each with level / pan / mute / solo /
    lock / reverb + delay sends and five sound knobs; melodic tracks also have a sound type.
    Composer settings (genre, key, scale, bars, density, variation, humanize) are parameters too, so
    every control on the page is APVTS-bound, saved with the project and MIDI-learnable.
*/
namespace hem::beatforge
{
inline constexpr int kTracks = 8;
inline constexpr int kKnobs = 5;
enum Track { kick = 0, snare, hats, perc, bass, keys, lead, pad };

inline bool isDrum (int t) noexcept { return t <= perc; }

inline const char* trackKey (int t)
{
    static constexpr const char* k[kTracks] = { "kick", "snare", "hats", "perc", "bass", "keys", "lead", "pad" };
    return k[juce::jlimit (0, kTracks - 1, t)];
}

inline juce::String trackName (int t)
{
    static constexpr const char* n[kTracks] = { "KICK", "SNARE", "HATS", "PERC", "BASS", "KEYS", "LEAD", "PAD" };
    return n[juce::jlimit (0, kTracks - 1, t)];
}

struct KnobSpec
{
    const char* key;
    const char* name;
    float lo, hi, def;
    float centre;        // skew centre (0 = linear)
    const char* unit;
};

/** The five sound knobs of each track, left to right. */
inline const std::array<KnobSpec, kKnobs>& knobSpecs (int t)
{
    static const std::array<std::array<KnobSpec, kKnobs>, kTracks> specs {{
        {{ { "tune", "Tune", -12, 12, 0, 0, "st" },   { "decay", "Decay", 50, 1500, 450, 300, "ms" }, { "punch", "Punch", 0, 100, 55, 0, "%" },
           { "click", "Click", 0, 100, 30, 0, "%" },   { "drive", "Drive", 0, 100, 20, 0, "%" } }},
        {{ { "tune", "Tune", -12, 12, 0, 0, "st" },   { "decay", "Decay", 40, 800, 240, 160, "ms" },  { "tone", "Tone", 0, 100, 55, 0, "%" },
           { "snap", "Snap", 0, 100, 60, 0, "%" },     { "drive", "Drive", 0, 100, 10, 0, "%" } }},
        {{ { "tune", "Tune", -12, 12, 0, 0, "st" },   { "decay", "Closed", 10, 300, 60, 50, "ms" },   { "open", "Open", 80, 1500, 380, 350, "ms" },
           { "tone", "Tone", 0, 100, 60, 0, "%" },     { "width", "Width", 0, 100, 30, 0, "%" } }},
        {{ { "tune", "Tune", -12, 12, 0, 0, "st" },   { "length", "Length", 25, 400, 100, 100, "%" }, { "tone", "Tone", 0, 100, 50, 0, "%" },
           { "drive", "Drive", 0, 100, 0, 0, "%" },    { "width", "Width", 0, 100, 40, 0, "%" } }},
        {{ { "decay", "Decay", 50, 4000, 900, 700, "ms" }, { "glide", "Glide", 0, 400, 60, 80, "ms" }, { "drive", "Drive", 0, 100, 35, 0, "%" },
           { "tone", "Tone", 0, 100, 55, 0, "%" },     { "punch", "Punch", 0, 100, 40, 0, "%" } }},
        {{ { "tone", "Tone", 0, 100, 50, 0, "%" },     { "decay", "Decay", 100, 6000, 1800, 1200, "ms" }, { "release", "Release", 10, 3000, 350, 300, "ms" },
           { "width", "Width", 0, 100, 40, 0, "%" },   { "drive", "Drive", 0, 100, 0, 0, "%" } }},
        {{ { "cutoff", "Cutoff", 0, 100, 60, 0, "%" }, { "reso", "Reso", 0, 100, 25, 0, "%" },        { "env", "Env", 0, 100, 40, 0, "%" },
           { "glide", "Glide", 0, 400, 30, 80, "ms" }, { "release", "Release", 10, 2000, 200, 250, "ms" } }},
        {{ { "cutoff", "Cutoff", 0, 100, 45, 0, "%" }, { "attack", "Attack", 5, 4000, 600, 500, "ms" }, { "release", "Release", 50, 8000, 1800, 1500, "ms" },
           { "width", "Width", 0, 100, 70, 0, "%" },   { "motion", "Motion", 0, 100, 30, 0, "%" } }},
    }};
    return specs[(size_t) juce::jlimit (0, kTracks - 1, t)];
}

/** Sound types of the melodic tracks (drums have none). */
inline juce::StringArray typeChoices (int t)
{
    switch (t)
    {
        case bass: return { "808", "Reese", "Pluck", "Upright" };
        case keys: return { "E-Piano", "Bell", "Organ", "Guitar" };
        case lead: return { "Saw", "Square", "Supersaw", "Flute" };
        case pad:  return { "Warm", "Strings", "Choir", "Glass" };
        default:   return {};
    }
}

inline juce::StringArray genreChoices()  { return { "Trap", "Pop Trap", "Drill", "Boom Bap", "Outlaw Country", "Folk", "Gospel", "Cinematic" }; }
inline juce::StringArray keyChoices()    { return { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" }; }
inline juce::StringArray scaleChoices()  { return { "Major", "Minor", "Harmonic Minor", "Dorian", "Mixolydian", "Phrygian",
                                                    "Minor Pentatonic", "Major Pentatonic", "Blues" }; }
inline juce::StringArray barsChoices()   { return { "1", "2", "4", "8" }; }
inline int barsFromIndex (int i) noexcept { static constexpr int b[4] = { 1, 2, 4, 8 }; return b[juce::jlimit (0, 3, i)]; }
inline juce::StringArray delayChoices()  { return { "1/16", "1/8", "1/8 D", "1/4", "1/4 D", "1/2" }; }
inline double delaySteps (int i) noexcept { static constexpr double s[6] = { 1, 2, 3, 4, 6, 8 }; return s[juce::jlimit (0, 5, i)]; }   // in 16ths

namespace id
{
    inline juce::String track (int t, const char* what) { return juce::String ("bf_") + trackKey (t) + "_" + what; }
    inline juce::String level (int t)  { return track (t, "level"); }
    inline juce::String pan (int t)    { return track (t, "pan"); }
    inline juce::String mute (int t)   { return track (t, "mute"); }
    inline juce::String solo (int t)   { return track (t, "solo"); }
    inline juce::String lock (int t)   { return track (t, "lock"); }
    inline juce::String rev (int t)    { return track (t, "rev"); }
    inline juce::String dly (int t)    { return track (t, "dly"); }
    inline juce::String type (int t)   { return track (t, "type"); }
    inline juce::String knob (int t, int k) { return track (t, knobSpecs (t)[(size_t) juce::jlimit (0, kKnobs - 1, k)].key); }

    inline constexpr const char* on        = "bf_on";
    inline constexpr const char* master    = "bf_master";
    inline constexpr const char* revSize   = "bf_rev_size";
    inline constexpr const char* revTone   = "bf_rev_tone";
    inline constexpr const char* dlyTime   = "bf_dly_time";
    inline constexpr const char* dlyFb     = "bf_dly_fb";
    inline constexpr const char* genre     = "bf_genre";
    inline constexpr const char* key       = "bf_key";
    inline constexpr const char* scale     = "bf_scale";
    inline constexpr const char* bars      = "bf_bars";
    inline constexpr const char* density   = "bf_density";
    inline constexpr const char* variation = "bf_variation";
    inline constexpr const char* humanize  = "bf_humanize";
    inline constexpr const char* setTempo  = "bf_set_tempo";
}

inline float defaultLevelDb (int t) noexcept
{
    static constexpr float d[kTracks] = { -1.0f, -1.0f, -5.0f, -7.0f, -3.0f, -9.0f, -10.0f, -13.0f };
    return d[juce::jlimit (0, kTracks - 1, t)];
}

inline void addParameters (juce::AudioProcessorValueTreeState::ParameterLayout& layout, int version)
{
    using namespace juce;
    auto pidv = [version] (const String& s) { return ParameterID { s, version }; };
    auto pct = AudioParameterFloatAttributes().withLabel ("%");
    auto db = AudioParameterFloatAttributes().withLabel ("dB");

    static constexpr float panDef[kTracks]  = { 0.0f, 0.0f, 0.15f, -0.2f, 0.0f, -0.1f, 0.1f, 0.0f };
    static constexpr float revDef[kTracks]  = { 0, 12, 0, 15, 0, 25, 20, 35 };
    static constexpr float dlyDef[kTracks]  = { 0, 0, 0, 0, 0, 10, 15, 0 };

    for (int t = 0; t < kTracks; ++t)
    {
        auto group = std::make_unique<AudioProcessorParameterGroup> (String ("bf_") + trackKey (t), "Beat Forge " + trackName (t), "|");
        group->addChild (std::make_unique<AudioParameterFloat> (pidv (id::level (t)), "BF " + trackName (t) + " Level",
                                                                NormalisableRange<float> (-60.0f, 6.0f, 0.01f, 2.5f), defaultLevelDb (t), db));
        group->addChild (std::make_unique<AudioParameterFloat> (pidv (id::pan (t)), "BF " + trackName (t) + " Pan",
                                                                NormalisableRange<float> (-1.0f, 1.0f, 0.001f), panDef[t]));
        group->addChild (std::make_unique<AudioParameterBool> (pidv (id::mute (t)), "BF " + trackName (t) + " Mute", false));
        group->addChild (std::make_unique<AudioParameterBool> (pidv (id::solo (t)), "BF " + trackName (t) + " Solo", false));
        group->addChild (std::make_unique<AudioParameterBool> (pidv (id::lock (t)), "BF " + trackName (t) + " Lock", false));
        group->addChild (std::make_unique<AudioParameterFloat> (pidv (id::rev (t)), "BF " + trackName (t) + " Reverb Send",
                                                                NormalisableRange<float> (0.0f, 100.0f, 0.1f), revDef[t], pct));
        group->addChild (std::make_unique<AudioParameterFloat> (pidv (id::dly (t)), "BF " + trackName (t) + " Delay Send",
                                                                NormalisableRange<float> (0.0f, 100.0f, 0.1f), dlyDef[t], pct));
        if (const auto types = typeChoices (t); ! types.isEmpty())
            group->addChild (std::make_unique<AudioParameterChoice> (pidv (id::type (t)), "BF " + trackName (t) + " Sound", types, 0));
        for (int k = 0; k < kKnobs; ++k)
        {
            const auto& s = knobSpecs (t)[(size_t) k];
            NormalisableRange<float> r (s.lo, s.hi, 0.01f);
            if (s.centre > 0.0f) r.setSkewForCentre (s.centre);
            group->addChild (std::make_unique<AudioParameterFloat> (pidv (id::knob (t, k)), "BF " + trackName (t) + " " + s.name, r, s.def,
                                                                    AudioParameterFloatAttributes().withLabel (s.unit)));
        }
        layout.add (std::move (group));
    }

    auto g = std::make_unique<AudioProcessorParameterGroup> ("bf_global", "Beat Forge", "|");
    g->addChild (std::make_unique<AudioParameterBool> (pidv (id::on), "BF On", true));
    g->addChild (std::make_unique<AudioParameterFloat> (pidv (id::master), "BF Master Level", NormalisableRange<float> (-60.0f, 6.0f, 0.01f, 2.5f), 0.0f, db));
    g->addChild (std::make_unique<AudioParameterFloat> (pidv (id::revSize), "BF Reverb Size", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 55.0f, pct));
    g->addChild (std::make_unique<AudioParameterFloat> (pidv (id::revTone), "BF Reverb Tone", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 50.0f, pct));
    g->addChild (std::make_unique<AudioParameterChoice> (pidv (id::dlyTime), "BF Delay Time", delayChoices(), 2));
    g->addChild (std::make_unique<AudioParameterFloat> (pidv (id::dlyFb), "BF Delay Feedback", NormalisableRange<float> (0.0f, 95.0f, 0.1f), 35.0f, pct));
    g->addChild (std::make_unique<AudioParameterChoice> (pidv (id::genre), "BF Genre", genreChoices(), 0));
    g->addChild (std::make_unique<AudioParameterChoice> (pidv (id::key), "BF Key", keyChoices(), 9));     // A
    g->addChild (std::make_unique<AudioParameterChoice> (pidv (id::scale), "BF Scale", scaleChoices(), 1)); // Minor
    g->addChild (std::make_unique<AudioParameterChoice> (pidv (id::bars), "BF Bars", barsChoices(), 2));    // 4
    g->addChild (std::make_unique<AudioParameterFloat> (pidv (id::density), "BF Density", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 55.0f, pct));
    g->addChild (std::make_unique<AudioParameterFloat> (pidv (id::variation), "BF Variation", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 40.0f, pct));
    g->addChild (std::make_unique<AudioParameterFloat> (pidv (id::humanize), "BF Humanize", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 30.0f, pct));
    g->addChild (std::make_unique<AudioParameterBool> (pidv (id::setTempo), "BF Genre Tempo", true));
    layout.add (std::move (g));
}
} // namespace hem::beatforge
