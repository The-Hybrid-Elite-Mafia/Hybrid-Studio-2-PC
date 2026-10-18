#include "ChainPresets.h"

namespace hem
{
namespace
{
using V = std::vector<std::pair<juce::String, float>>;

/* Module numbers (registry indices, stable forever). */
enum Mod
{
    kTransient = 1, kResonance = 2, kDynEq = 3, kMultiband = 4, kRider = 5, kBreath = 6, kPlosive = 7,
    kGate = 8, kClipRepair = 9, kDcSub = 11, kStereoLab = 12, kMsEq = 13, kImager = 14,
    kPlate = 20, kExciter = 27, kTape = 28, kLoudness = 29
};

/* Intensity tiers used across the library: 0 = Light, 1 = Medium, 2 = Strong. */
template <typename T> T tier (int t, T light, T medium, T strong) { return t <= 0 ? light : (t == 1 ? medium : strong); }
const char* tierName (int t) { return t <= 0 ? "Light" : (t == 1 ? "Medium" : "Strong"); }

V operator+ (V a, const V& b) { a.insert (a.end(), b.begin(), b.end()); return a; }

//==============================================================================
// Building blocks. Each returns one rack slot. The numbers come from the research notes in
// docs/SUNO-PRESETS.md (frequency regions of Suno artifacts) and stay inside every parameter's range.

/** Suno exports often peak at 0 dBFS with flattened tops: rebuild short clipped runs first. */
ChainSlot clipRepair (int t)
{
    return { kClipRepair, { { "threshold", tier (t, -0.2f, -0.3f, -0.5f) }, { "interpLength", tier (t, 32.0f, 64.0f, 96.0f) },
                            { "amount", 100.0f }, { "outputGain", 0.0f }, { "algorithm", 1.0f } } };
}

/** DC + subsonic rumble (30-35 Hz is the usual starting point for a full Suno mix). */
ChainSlot subsonic (float cutoffHz, int slope = 2)
{
    return { kDcSub, { { "cutoff", cutoffHz }, { "dcRemove", 1.0f }, { "hpfEnable", 1.0f }, { "slope", (float) slope } } };
}

/** Spectral resonance suppressor. mode: 0 Broad, 1 Vocal, 2 High. */
ChainSlot resonance (int mode, int t, float lowHz, float highHz)
{
    return { kResonance, { { "mode", (float) mode }, { "sensitivity", tier (t, 45.0f, 58.0f, 70.0f) },
                           { "selectivity", tier (t, 65.0f, 60.0f, 55.0f) }, { "maxReduction", tier (t, 4.0f, 7.0f, 10.0f) },
                           { "lowLimit", lowHz }, { "highLimit", highHz }, { "attack", 5.0f },
                           { "release", tier (t, 100.0f, 80.0f, 60.0f) } } };
}

/* Dynamic EQ Eight band helpers (band 1..8). Types: 0 Bell, 1 Low Shelf, 2 High Shelf, 3 Low Cut, 4 High Cut, 5 Notch. */
V eqBand (int b, int type, float freq, float gain, float q)
{
    const juce::String p = "b" + juce::String (b) + "_";
    return { { p + "type", (float) type }, { p + "freq", freq }, { p + "gain", gain }, { p + "q", q }, { p + "on", 1.0f } };
}
V eqDyn (int b, float thr, float range, float att, float rel, int modeUp = 0)
{
    const juce::String p = "b" + juce::String (b) + "_";
    return { { p + "dyn", 1.0f }, { p + "thr", thr }, { p + "range", range }, { p + "att", att }, { p + "rel", rel }, { p + "mode", (float) modeUp } };
}

/** Metallic cymbals / hats: dynamic cuts at 6-9 kHz and 10-14 kHz that act only when they flare up. */
V cymbalBands (int t)
{
    return eqBand (6, 0, 7500.0f, 0.0f, 1.4f) + eqDyn (6, tier (t, -32.0f, -36.0f, -40.0f), tier (t, 3.0f, 5.0f, 7.0f), 3.0f, 90.0f)
         + eqBand (7, 0, 11500.0f, 0.0f, 1.2f) + eqDyn (7, tier (t, -36.0f, -40.0f, -44.0f), tier (t, 2.5f, 4.0f, 6.0f), 2.0f, 80.0f);
}

/** Vocal ring / metallic edge at 2.5-4.5 kHz, dynamic. */
V ringBand (int b, int t, float freq = 3200.0f)
{
    return eqBand (b, 0, freq, 0.0f, 2.0f) + eqDyn (b, tier (t, -28.0f, -32.0f, -36.0f), tier (t, 3.0f, 4.5f, 6.0f), 2.0f, 70.0f);
}

/** Static low-mid mud cut (200-400 Hz region). */
V mudBand (int b, int t, float freq = 300.0f)
{
    return eqBand (b, 0, freq, tier (t, -1.5f, -2.5f, -3.5f), 1.3f);
}

/** Low cut on band 1. */
V lowCut (float freq) { return eqBand (1, 3, freq, 0.0f, 0.71f); }
/** High cut on band 8. */
V highCut (float freq) { return eqBand (8, 4, freq, 0.0f, 0.71f); }

ChainSlot dynEq (V bands) { return { kDynEq, bands }; }

/** Mid/Side EQ: codec swirl and "watery" movement live mostly in the side channel's highs.
    Side band 5 high shelf down; side band 1 low cut keeps the low end centred. */
ChainSlot sideTame (int t, float shelfHz = 8000.0f, float sideLowCut = 120.0f, V extra = {})
{
    V v { { "s5_type", 2.0f }, { "s5_freq", shelfHz }, { "s5_gain", tier (t, -1.5f, -3.0f, -4.5f) }, { "s5_q", 0.7f },
          { "s1_type", 3.0f }, { "s1_freq", sideLowCut }, { "s1_q", 0.7f } };
    return { kMsEq, v + extra };
}

/** Multiband Imager: mono lows, slightly narrower top band (phasey shimmer sits in the side highs). */
ChainSlot imager (int t, float lowWidth = 0.0f, float highWidth = -1.0f, float hiMidWidth = -1.0f)
{
    return { kImager, { { "xover1", 150.0f }, { "xover2", 1500.0f }, { "xover3", 7000.0f },
                        { "b1_width", lowWidth },
                        { "b3_width", hiMidWidth >= 0.0f ? hiMidWidth : tier (t, 100.0f, 95.0f, 88.0f) },
                        { "b4_width", highWidth >= 0.0f ? highWidth : tier (t, 90.0f, 80.0f, 65.0f) } } };
}

ChainSlot monoBass (float freq) { return { kStereoLab, { { "monoBassOn", 1.0f }, { "monoBassFreq", freq } } }; }
ChainSlot monoAll() { return { kStereoLab, { { "mono", 1.0f } } }; }

/** Transient Architect: negative sustain shortens reverb wash / echo tails; positive attack restores smeared hits. */
ChainSlot transient (float attack, float sustain, float recovery = 250.0f, float attackTime = 10.0f)
{
    return { kTransient, { { "attack", attack }, { "sustain", sustain }, { "recovery", recovery }, { "attackTime", attackTime } } };
}

/** Downward expander: pushes the hiss / reverb floor down in quiet passages and between phrases. */
ChainSlot expander (float thr, float range, float ratio = 2.0f, float release = 150.0f, float scHpf = 20.0f)
{
    return { kGate, { { "mode", 1.0f }, { "threshold", thr }, { "ratio", ratio }, { "attack", 1.0f }, { "hold", 30.0f },
                      { "release", release }, { "range", range }, { "lookahead", 2.0f }, { "scHpf", scHpf } } };
}

/** Gate for stem bleed between phrases / hits. */
ChainSlot bleedGate (float thr, float range, float hold, float release, float scHpf, float scLpf = 20000.0f)
{
    return { kGate, { { "mode", 0.0f }, { "threshold", thr }, { "range", range }, { "attack", 0.5f }, { "hold", hold },
                      { "release", release }, { "hysteresis", 4.0f }, { "lookahead", 3.0f }, { "scHpf", scHpf }, { "scLpf", scLpf } } };
}

/** Multiband: bands set to ratio 1 are effectively off. */
V mbBand (int b, float thr, float ratio, float att, float rel, float makeup = 0.0f)
{
    const juce::String p = "b" + juce::String (b) + "_";
    return { { p + "thresh", thr }, { p + "ratio", ratio }, { p + "attack", att }, { p + "release", rel }, { p + "makeup", makeup } };
}
V mbOff (int b) { return mbBand (b, 0.0f, 1.0f, 10.0f, 150.0f); }

/** Fizz / grain above ~6 kHz held down only when it gets loud. */
ChainSlot highBandControl (int t)
{
    return { kMultiband, V { { "xover1", 120.0f }, { "xover2", 1500.0f }, { "xover3", 6000.0f } }
                         + mbOff (1) + mbOff (2)
                         + mbBand (3, tier (t, -26.0f, -28.0f, -30.0f), tier (t, 1.5f, 1.8f, 2.2f), 5.0f, 80.0f)
                         + mbBand (4, tier (t, -28.0f, -31.0f, -34.0f), tier (t, 2.0f, 2.5f, 3.2f), 2.0f, 60.0f) };
}

/** Gentle four-band glue for a whole Suno mix (1-2 dB of control per band). */
ChainSlot mixGlue (int t, float lowThr = -16.0f)
{
    return { kMultiband, V { { "xover1", 120.0f }, { "xover2", 1000.0f }, { "xover3", 6000.0f } }
                         + mbBand (1, lowThr, tier (t, 1.4f, 1.7f, 2.0f), 30.0f, 250.0f)
                         + mbBand (2, -18.0f, tier (t, 1.3f, 1.5f, 1.8f), 25.0f, 200.0f)
                         + mbBand (3, -22.0f, tier (t, 1.4f, 1.7f, 2.0f), 10.0f, 120.0f)
                         + mbBand (4, -26.0f, tier (t, 1.6f, 2.0f, 2.6f), 4.0f, 80.0f) };
}

/** Tape Machine as a masking stage: soft saturation and a little HF loss hide grainy codec highs. */
ChainSlot tapeMask (float drive, float hfLoss, float headBump = 10.0f, float mix = 100.0f)
{
    return { kTape, { { "drive", drive }, { "hfLoss", hfLoss }, { "headBump", headBump }, { "mix", mix }, { "oversampling", 1.0f } } };
}

/** Exciter: only after harshness is controlled. Mid band fills "hollow" mids, high band restores a little air. */
ChainSlot exciter (float midAmount, float highAmount, float midMix = 30.0f, float highMix = 25.0f)
{
    return { kExciter, { { "low_amount", 0.0f }, { "mid_amount", midAmount }, { "mid_mix", midMix },
                         { "high_amount", highAmount }, { "high_mix", highMix }, { "xover1", 300.0f }, { "xover2", 7000.0f } } };
}

ChainSlot breathMouth (float mouthDetect, float mouthReduce, float breathReduce, float breathDetect = 45.0f)
{
    return { kBreath, { { "mouthDetect", mouthDetect }, { "mouthReduce", mouthReduce }, { "mouthLength", 2.5f },
                        { "breathDetect", breathDetect }, { "breathReduce", breathReduce }, { "breathLength", 70.0f },
                        { "highFocus", 3500.0f } } };
}

ChainSlot plosive (float sens = 50.0f) { return { kPlosive, { { "sensitivity", sens }, { "reduction", 10.0f }, { "focus", 160.0f } } }; }

ChainSlot rider (float target, float range = 4.0f)
{
    return { kRider, { { "target", target }, { "maxBoost", range }, { "maxCut", range }, { "sensitivity", -48.0f } } };
}

/** A short, clean plate to replace baked-in reverb after it has been shortened. */
ChainSlot cleanPlate (float mix, float decay = 1.2f)
{
    return { kPlate, { { "algorithm", 2.0f }, { "decay", decay }, { "predelay", 30.0f }, { "size", 45.0f }, { "damping", 55.0f },
                       { "diffusion", 80.0f }, { "modDepth", 20.0f }, { "mix", mix } } };
}

ChainSlot loudness() { return { kLoudness, {} }; }

//==============================================================================
struct Builder
{
    std::vector<ChainPreset> list;
    void add (const char* cat, juce::String name, juce::String info, std::vector<ChainSlot> slots)
    {
        list.push_back ({ cat, std::move (name), std::move (info), std::move (slots) });
    }
};

constexpr const char* kSong   = "Suno Full Song (WAV)";
constexpr const char* kGenre  = "Suno Full Song by Genre";
constexpr const char* kInst   = "Suno Instrumental (2-stem)";
constexpr const char* kLead   = "Suno Stem: Lead Vocal";
constexpr const char* kBack   = "Suno Stem: Backing Vocals";
constexpr const char* kDrums  = "Suno Stem: Drums";
constexpr const char* kPerc   = "Suno Stem: Percussion";
constexpr const char* kBass   = "Suno Stem: Bass";
constexpr const char* kGuitar = "Suno Stem: Guitar";
constexpr const char* kKeys   = "Suno Stem: Keys / Piano";
constexpr const char* kSynth  = "Suno Stem: Synth";
constexpr const char* kStrings= "Suno Stem: Strings";
constexpr const char* kWinds  = "Suno Stem: Brass / Woodwinds";
constexpr const char* kFx     = "Suno Stem: FX / Other";

std::vector<ChainPreset> build()
{
    Builder B;

    //=== Full song, by problem (Light / Medium / Strong) =========================================
    for (int t = 0; t < 3; ++t)
    {
        const juce::String T = juce::String (" (") + tierName (t) + ")";

        B.add (kSong, "Master Clean" + T,
               "Clip repair, rumble cut, shimmer and fizz control, side-high tame, glue, loudness meter.",
               { clipRepair (t), subsonic (30.0f), resonance (2, t, 3000.0f, 16000.0f),
                 dynEq (lowCut (25.0f) + mudBand (3, t) + cymbalBands (t)),
                 sideTame (t), mixGlue (t), loudness() });

        B.add (kSong, "Cymbal Shimmer Fix" + T,
               "Metallic, glassy hats and cymbals: dynamic 6-9 kHz and 10-14 kHz cuts, spectral High mode, narrower top band.",
               { resonance (2, t, 4000.0f, 18000.0f), dynEq (cymbalBands (t)), sideTame (t, 7000.0f), imager (t), loudness() });

        B.add (kSong, "Metallic Vocal Ring Fix" + T,
               "Robotic or tinny ring on the voice: Vocal-mode suppression 800 Hz - 8 kHz plus a dynamic 3.2 kHz cut.",
               { resonance (1, t, 800.0f, 9000.0f), dynEq (ringBand (4, t) + ringBand (5, t, 5200.0f)), loudness() });

        B.add (kSong, "Hiss & Fizz Cleanup" + T,
               "Grainy codec top end and steady hiss: high-band control above 6 kHz, quiet-part expander, tape HF masking.",
               { expander (tier (t, -56.0f, -52.0f, -48.0f), tier (t, -4.0f, -7.0f, -10.0f)), highBandControl (t),
                 resonance (2, t, 6000.0f, 18000.0f), tapeMask (tier (t, 8.0f, 12.0f, 16.0f), tier (t, 10.0f, 18.0f, 28.0f), 0.0f), loudness() });

        B.add (kSong, "Watery / Phasey Stereo Fix" + T,
               "Swirling, underwater movement on pads and sustains: side highs down, narrower high mids and highs, mono lows.",
               { sideTame (t, 5000.0f, 150.0f), imager (t, 0.0f, tier (t, 85.0f, 70.0f, 55.0f), tier (t, 95.0f, 85.0f, 75.0f)),
                 resonance (0, t, 1500.0f, 12000.0f), loudness() });

        B.add (kSong, "Mud & Boom Cleanup" + T,
               "Thick 150-500 Hz build-up and loose low end: rumble cut, static mud dip, dynamic boom control, mono bass.",
               { subsonic (tier (t, 28.0f, 32.0f, 36.0f)),
                 dynEq (lowCut (25.0f) + mudBand (3, t, 320.0f)
                        + eqBand (2, 0, 170.0f, 0.0f, 1.4f) + eqDyn (2, -22.0f, tier (t, 3.0f, 5.0f, 7.0f), 20.0f, 160.0f)),
                 resonance (0, t, 100.0f, 600.0f), monoBass (tier (t, 100.0f, 120.0f, 140.0f)), loudness() });

        B.add (kSong, "Reverb Wash Tamer" + T,
               "Washed-out tails and echoes smearing into the next hit: shorter sustain, quiet-tail expander.",
               { transient (tier (t, 5.0f, 8.0f, 12.0f), tier (t, -15.0f, -28.0f, -42.0f), 300.0f),
                 expander (tier (t, -46.0f, -42.0f, -38.0f), tier (t, -4.0f, -6.0f, -9.0f), 1.6f, 220.0f),
                 sideTame (t, 9000.0f), loudness() });

        B.add (kSong, "Punch Restore" + T,
               "Soft, smeared drum attacks: more attack, a little less sustain, glue that lets transients through.",
               { transient (tier (t, 12.0f, 22.0f, 32.0f), tier (t, -5.0f, -10.0f, -15.0f), 180.0f, 12.0f),
                 dynEq (lowCut (25.0f) + mudBand (3, 0)), mixGlue (0), loudness() });

        B.add (kSong, "Clipped Export Repair" + T,
               "Flat-topped 0 dBFS peaks and crackle: clip repair first, then the harsh distortion edge is softened.",
               { clipRepair (t), resonance (2, t, 2500.0f, 16000.0f), highBandControl (t), loudness() });

        B.add (kSong, "Harsh Chorus Tamer" + T,
               "Choruses that turn painful when everything gets loud: dynamic 2.5-5 kHz and cymbal control, high-band compression.",
               { dynEq (ringBand (4, t, 3000.0f) + ringBand (5, t, 4800.0f) + cymbalBands (t)),
                 highBandControl (t), resonance (1, t, 2000.0f, 9000.0f), loudness() });

        B.add (kSong, "Hollow Mids Fill" + T,
               "Thin vocal and snare body: mild mid harmonics and tape density, mud kept under control.",
               { dynEq (lowCut (25.0f) + mudBand (3, 0, 350.0f)), exciter (tier (t, 12.0f, 20.0f, 30.0f), 0.0f, tier (t, 20.0f, 30.0f, 40.0f)),
                 tapeMask (tier (t, 15.0f, 22.0f, 30.0f), 12.0f, 15.0f), loudness() });
    }

    B.add (kSong, "All-In-One Rescue (Gentle)",
           "Every common Suno problem at a light touch. Start here on a new song.",
           { clipRepair (0), subsonic (30.0f), resonance (2, 0, 3000.0f, 16000.0f),
             dynEq (lowCut (25.0f) + mudBand (3, 0) + ringBand (4, 0) + cymbalBands (0)),
             sideTame (0), transient (5.0f, -10.0f), mixGlue (0), loudness() });
    B.add (kSong, "All-In-One Rescue (Full)",
           "Medium repair of clipping, shimmer, ring, mud, watery sides and reverb wash.",
           { clipRepair (1), subsonic (32.0f), resonance (2, 1, 3000.0f, 16000.0f),
             dynEq (lowCut (28.0f) + mudBand (3, 1) + ringBand (4, 1) + cymbalBands (1)),
             sideTame (1), transient (8.0f, -20.0f), mixGlue (1), loudness() });
    B.add (kSong, "All-In-One Rescue (Max)",
           "Heavy repair for badly damaged exports. Check SOLO DELTA / Delta Monitor so music is not removed.",
           { clipRepair (2), subsonic (35.0f), resonance (0, 2, 1500.0f, 16000.0f),
             dynEq (lowCut (30.0f) + mudBand (3, 2) + ringBand (4, 2) + cymbalBands (2)),
             sideTame (2, 6000.0f), transient (10.0f, -30.0f), highBandControl (2), loudness() });
    B.add (kSong, "Streaming Prep (after repair)",
           "Final polish for a cleaned song: rumble cut, gentle glue, side-high tame, loudness meter. Set the limiter ceiling to -1.0 dB.",
           { subsonic (30.0f), sideTame (0, 10000.0f), mixGlue (0), loudness() });
    B.add (kSong, "Mono Compatibility Check",
           "Folds the mix to mono so phasey Suno sides and cancelling parts can be heard. Monitor only - clear before export.",
           { monoAll(), loudness() });

    //=== Full song by genre (Medium repair, voiced per style) ======================================
    B.add (kGenre, "Trap / Hip-Hop",
           "Big mono 808, tight hats, clear vocal.",
           { clipRepair (1), subsonic (25.0f), resonance (2, 1, 4000.0f, 16000.0f),
             dynEq (lowCut (22.0f) + mudBand (3, 1, 280.0f) + ringBand (4, 1) + cymbalBands (1)),
             monoBass (130.0f), sideTame (1, 8000.0f, 150.0f), mixGlue (1, -14.0f), loudness() });
    B.add (kGenre, "Pop",
           "Bright but smooth vocal-led mix.",
           { clipRepair (1), subsonic (30.0f), resonance (1, 1, 1000.0f, 10000.0f),
             dynEq (lowCut (28.0f) + mudBand (3, 1) + cymbalBands (1)), sideTame (1), mixGlue (1), exciter (0.0f, 8.0f, 0.0f, 15.0f), loudness() });
    B.add (kGenre, "Rock / Metal",
           "Dense guitars and crashes: strong cymbal control, keep the midrange bite.",
           { clipRepair (2), subsonic (35.0f), resonance (2, 2, 3500.0f, 16000.0f),
             dynEq (lowCut (32.0f) + mudBand (3, 1, 250.0f) + cymbalBands (2)), sideTame (1, 7000.0f), mixGlue (1), loudness() });
    B.add (kGenre, "Country / Folk / Acoustic",
           "Natural acoustic tone: gentle shimmer and wash control, warm tape.",
           { clipRepair (0), subsonic (35.0f), resonance (0, 0, 2000.0f, 14000.0f),
             dynEq (lowCut (35.0f) + mudBand (3, 0, 280.0f) + cymbalBands (0)), transient (6.0f, -12.0f),
             sideTame (1), tapeMask (14.0f, 10.0f, 10.0f), loudness() });
    B.add (kGenre, "EDM / Dance",
           "Wide synths, mono kick and bass, controlled fizz.",
           { clipRepair (1), subsonic (25.0f), resonance (2, 1, 5000.0f, 18000.0f), dynEq (lowCut (22.0f) + cymbalBands (1)),
             monoBass (140.0f), highBandControl (1), loudness() });
    B.add (kGenre, "R&B / Soul",
           "Silky vocal, warm low end, smooth highs.",
           { clipRepair (0), subsonic (28.0f), resonance (1, 1, 1500.0f, 9000.0f),
             dynEq (lowCut (25.0f) + mudBand (3, 0, 300.0f) + cymbalBands (0)), monoBass (110.0f), tapeMask (16.0f, 14.0f, 10.0f), loudness() });
    B.add (kGenre, "Gospel / Choir",
           "Large vocal stacks and room: ring control, wash tamer, side highs down.",
           { clipRepair (1), subsonic (32.0f), resonance (1, 1, 800.0f, 9000.0f), dynEq (lowCut (30.0f) + mudBand (3, 1) + ringBand (4, 1)),
             transient (5.0f, -18.0f, 350.0f), sideTame (1), mixGlue (0), loudness() });
    B.add (kGenre, "Lo-Fi / Chill",
           "Hide the digital edge: more tape HF loss, softer highs, gentle wash control.",
           { subsonic (35.0f), highBandControl (1), transient (0.0f, -12.0f), tapeMask (30.0f, 40.0f, 15.0f), loudness() });
    B.add (kGenre, "Cinematic / Orchestral",
           "Strings and big reverbs: watery side fix, wash tamer, keep dynamics.",
           { clipRepair (0), subsonic (28.0f), resonance (0, 0, 1500.0f, 14000.0f),
             sideTame (1, 6000.0f, 100.0f), imager (0, 0.0f, 80.0f, 90.0f), transient (0.0f, -15.0f, 400.0f), loudness() });
    B.add (kGenre, "Spoken Word / Poetry",
           "Voice-first: ring and mouth-click control, reverb wash down, music bed kept steady.",
           { subsonic (60.0f), resonance (1, 1, 800.0f, 9000.0f), dynEq (lowCut (60.0f) + mudBand (3, 1, 280.0f) + ringBand (4, 1)),
             breathMouth (55.0f, 10.0f, 0.0f), transient (0.0f, -20.0f, 300.0f), loudness() });
    B.add (kGenre, "Outlaw Country / Southern Rock",
           "Grit kept, glassy cymbals and fizz removed, warm tape.",
           { clipRepair (1), subsonic (32.0f), resonance (2, 1, 3500.0f, 16000.0f), dynEq (lowCut (30.0f) + mudBand (3, 0) + cymbalBands (1)),
             sideTame (1), tapeMask (22.0f, 14.0f, 12.0f), loudness() });
    B.add (kGenre, "Pop Trap",
           "Clean pop vocal over 808 and hats.",
           { clipRepair (1), subsonic (25.0f), resonance (1, 1, 1500.0f, 10000.0f), dynEq (lowCut (22.0f) + mudBand (3, 1) + cymbalBands (1)),
             monoBass (130.0f), sideTame (1, 8000.0f, 150.0f), mixGlue (1, -14.0f), loudness() });

    //=== Instrumental (2-stem "music" file) =========================================================
    for (int t = 0; t < 3; ++t)
        B.add (kInst, juce::String ("Instrumental Clean (") + tierName (t) + ")",
               "Music-only stem: rumble, shimmer, mud, watery sides and glue.",
               { clipRepair (t), subsonic (30.0f), resonance (2, t, 3000.0f, 16000.0f),
                 dynEq (lowCut (25.0f) + mudBand (3, t) + cymbalBands (t)), sideTame (t), monoBass (120.0f), mixGlue (t), loudness() });
    B.add (kInst, "Instrumental: Vocal Bleed Pocket",
           "Leftover vocal ghosts in the instrumental: dynamic dip at 1-4 kHz when they appear.",
           { dynEq (eqBand (4, 0, 1200.0f, 0.0f, 1.0f) + eqDyn (4, -30.0f, 4.0f, 10.0f, 150.0f)
                    + eqBand (5, 0, 3000.0f, 0.0f, 1.2f) + eqDyn (5, -32.0f, 4.0f, 5.0f, 120.0f)),
             resonance (1, 0, 800.0f, 6000.0f), loudness() });

    //=== Lead vocal stem ===========================================================================
    for (int t = 0; t < 3; ++t)
        B.add (kLead, juce::String ("Vocal Clean (") + tierName (t) + ")",
               "Low cut, metallic ring and sibilant static, clicks and pops, level riding.",
               { dynEq (lowCut (tier (t, 80.0f, 95.0f, 110.0f)) + mudBand (3, t, 280.0f) + ringBand (4, t) + ringBand (5, t, 6500.0f)),
                 resonance (1, t, 800.0f, 10000.0f), breathMouth (tier (t, 45.0f, 55.0f, 65.0f), tier (t, 8.0f, 12.0f, 16.0f), tier (t, 0.0f, 4.0f, 8.0f)),
                 plosive (tier (t, 40.0f, 50.0f, 60.0f)), rider (-18.0f, tier (t, 3.0f, 4.0f, 6.0f)) });
    for (int t = 0; t < 3; ++t)
        B.add (kLead, juce::String ("Vocal De-Reverb (") + tierName (t) + ")",
               "Baked-in reverb and echo on the vocal stem: tails shortened and pushed down between phrases.",
               { dynEq (lowCut (90.0f) + mudBand (3, 0, 300.0f)),
                 transient (0.0f, tier (t, -30.0f, -50.0f, -70.0f), 300.0f),
                 expander (tier (t, -44.0f, -40.0f, -36.0f), tier (t, -8.0f, -14.0f, -20.0f), tier (t, 2.0f, 2.5f, 3.0f), 180.0f, 120.0f),
                 resonance (1, 0, 800.0f, 9000.0f) });
    B.add (kLead, "Vocal De-Reverb + Clean Plate",
           "Strong de-reverb, then a short clean plate so the voice is not bone dry.",
           { dynEq (lowCut (90.0f) + mudBand (3, 0, 300.0f)), transient (0.0f, -60.0f, 300.0f),
             expander (-38.0f, -16.0f, 2.5f, 180.0f, 120.0f), resonance (1, 1, 800.0f, 9000.0f), cleanPlate (12.0f) });
    B.add (kLead, "Vocal Metallic / Robotic Fix",
           "Strong Vocal-mode suppression plus three dynamic ring cuts (2.5, 3.6, 5.2 kHz).",
           { dynEq (lowCut (90.0f) + ringBand (4, 2, 2500.0f) + ringBand (5, 2, 3600.0f) + ringBand (6, 1, 5200.0f)),
             resonance (1, 2, 1000.0f, 9000.0f), tapeMask (10.0f, 12.0f, 0.0f, 60.0f) });
    B.add (kLead, "Vocal Bleed Gate",
           "Instrument bleed between vocal phrases: gate keyed above 150 Hz, gentle closed level.",
           { dynEq (lowCut (100.0f)), bleedGate (-42.0f, -24.0f, 80.0f, 220.0f, 150.0f, 9000.0f), resonance (1, 0, 800.0f, 9000.0f) });
    B.add (kLead, "Vocal Clicks & Crackle",
           "Digital crackle and clicks on consonants: strong mouth-click removal and high-band smoothing.",
           { dynEq (lowCut (90.0f) + ringBand (5, 1, 6500.0f)), breathMouth (70.0f, 18.0f, 0.0f), clipRepair (1), resonance (2, 1, 4000.0f, 14000.0f) });
    B.add (kLead, "Rap Vocal Stem",
           "Upfront rap vocal: tight low cut, ring control, pops and clicks, steady level.",
           { dynEq (lowCut (100.0f) + mudBand (3, 1, 250.0f) + ringBand (4, 1)), resonance (1, 1, 1000.0f, 9000.0f),
             breathMouth (55.0f, 12.0f, 6.0f, 50.0f), plosive (55.0f), transient (8.0f, -25.0f, 200.0f), rider (-16.0f, 5.0f) });
    B.add (kLead, "Sung Ballad Stem",
           "Smooth sung lead: gentle ring control, breaths kept natural, light wash reduction.",
           { dynEq (lowCut (80.0f) + mudBand (3, 0, 300.0f) + ringBand (4, 0)), resonance (1, 0, 800.0f, 9000.0f),
             breathMouth (45.0f, 8.0f, 3.0f, 40.0f), transient (0.0f, -20.0f, 350.0f), rider (-18.0f, 3.0f) });

    //=== Backing vocals =============================================================================
    B.add (kBack, "Backing Vocals Clean",
           "Low cut, ring and sibilance control, slightly wider.",
           { dynEq (lowCut (150.0f) + mudBand (3, 1, 300.0f) + ringBand (4, 1) + ringBand (5, 1, 6500.0f)), resonance (1, 1, 800.0f, 10000.0f),
             imager (0, 0.0f, 110.0f, 120.0f) });
    B.add (kBack, "Backing Vocals De-Reverb",
           "Shorter tails so stacks stop smearing the lead.",
           { dynEq (lowCut (150.0f)), transient (0.0f, -45.0f, 300.0f), expander (-42.0f, -12.0f, 2.0f, 180.0f, 150.0f), resonance (1, 0, 800.0f, 9000.0f) });
    B.add (kBack, "Backing Vocals Tuck",
           "Darker and narrower in the mids so the lead sits on top.",
           { dynEq (lowCut (180.0f) + eqBand (5, 0, 3000.0f, -2.5f, 0.8f) + eqBand (8, 2, 10000.0f, -2.0f, 0.7f)),
             resonance (1, 1, 800.0f, 9000.0f), imager (0, 0.0f, 120.0f, 130.0f) });

    //=== Drums =====================================================================================
    for (int t = 0; t < 3; ++t)
        B.add (kDrums, juce::String ("Drums Cymbal Fix (") + tierName (t) + ")",
               "Metallic hats, rides and crashes on the drum stem.",
               { resonance (2, t, 4000.0f, 18000.0f), dynEq (lowCut (30.0f) + cymbalBands (t)), sideTame (t, 7000.0f, 150.0f), imager (t, 0.0f) });
    B.add (kDrums, "Drums Punch Restore",
           "Soft, smeared kick and snare: more attack, shorter ring, rumble removed.",
           { subsonic (30.0f), transient (30.0f, -20.0f, 150.0f, 12.0f), dynEq (lowCut (28.0f) + mudBand (3, 1, 350.0f) + cymbalBands (0)), monoBass (120.0f) });
    B.add (kDrums, "Drums De-Reverb",
           "Washed drum room and echo: short sustain and an expander between hits.",
           { transient (15.0f, -50.0f, 180.0f, 8.0f), expander (-40.0f, -12.0f, 2.5f, 120.0f, 60.0f), dynEq (lowCut (30.0f) + cymbalBands (0)) });
    B.add (kDrums, "Drums Full Clean",
           "Cymbal fix, punch, wash control and drum glue together.",
           { subsonic (30.0f), resonance (2, 1, 4000.0f, 18000.0f), dynEq (lowCut (28.0f) + mudBand (3, 0, 350.0f) + cymbalBands (1)),
             transient (22.0f, -30.0f, 180.0f, 10.0f), sideTame (1, 7000.0f, 150.0f), monoBass (120.0f),
             { kMultiband, V { { "mix", 70.0f } } + mbBand (1, -22.0f, 3.0f, 25.0f, 120.0f, 1.0f) + mbBand (2, -20.0f, 2.5f, 15.0f, 100.0f, 1.0f)
                           + mbBand (3, -22.0f, 2.0f, 10.0f, 90.0f) + mbBand (4, -26.0f, 2.0f, 3.0f, 70.0f) } });
    B.add (kDrums, "Drums Kick & Snare Focus",
           "Pulls the cymbal wash down and lifts kick and snare body.",
           { dynEq (lowCut (30.0f) + eqBand (2, 0, 60.0f, 2.0f, 1.0f) + eqBand (3, 0, 200.0f, 1.5f, 1.2f) + cymbalBands (2)
                    + eqBand (8, 2, 9000.0f, -2.0f, 0.7f)),
             transient (25.0f, -15.0f, 150.0f), monoBass (150.0f) });

    //=== Percussion ================================================================================
    B.add (kPerc, "Percussion Clean",
           "Low cut, shimmer control, a little more attack.",
           { dynEq (lowCut (100.0f) + cymbalBands (1)), resonance (2, 1, 3000.0f, 18000.0f), transient (15.0f, -15.0f, 150.0f) });
    B.add (kPerc, "Percussion Shimmer Fix",
           "Strong metallic sheen on shakers, tambourines and claps.",
           { dynEq (lowCut (140.0f) + cymbalBands (2)), resonance (2, 2, 3000.0f, 18000.0f), sideTame (2, 6000.0f, 150.0f), imager (1, 0.0f) });

    //=== Bass ======================================================================================
    B.add (kBass, "Bass Clean",
           "Rumble cut, mud dip, fizz and cymbal bleed removed above 5 kHz, mono low end.",
           { subsonic (28.0f, 3), dynEq (mudBand (3, 1, 250.0f) + highCut (5000.0f)), monoBass (200.0f),
             { kMultiband, V { { "xover1", 100.0f }, { "xover2", 400.0f } } + mbBand (1, -20.0f, 2.5f, 30.0f, 200.0f) + mbBand (2, -20.0f, 2.0f, 20.0f, 150.0f)
                           + mbOff (3) + mbOff (4) } });
    B.add (kBass, "Bass Mono & Tight",
           "Fully mono bass with controlled boom.",
           { subsonic (32.0f, 3), monoAll(), dynEq (eqBand (2, 0, 120.0f, 0.0f, 1.2f) + eqDyn (2, -18.0f, 5.0f, 15.0f, 150.0f) + highCut (6000.0f)) });
    B.add (kBass, "Bass Sub Rumble Fix",
           "Inaudible sub energy and DC that eat headroom.",
           { subsonic (38.0f, 3), dynEq (eqBand (1, 0, 45.0f, 0.0f, 1.5f) + eqDyn (1, -16.0f, 6.0f, 20.0f, 200.0f)), monoBass (150.0f) });
    B.add (kBass, "Bass Bleed Remove",
           "Drum and vocal bleed in the bass stem: low-pass at 3 kHz and a gate between notes.",
           { subsonic (28.0f, 3), dynEq (highCut (3000.0f) + eqBand (7, 4, 4000.0f, 0.0f, 0.71f)), bleedGate (-40.0f, -20.0f, 60.0f, 200.0f, 20.0f, 1000.0f), monoBass (200.0f) });

    //=== Guitar ====================================================================================
    B.add (kGuitar, "Guitar Clean",
           "Low cut, mud dip, fizz and shimmer control.",
           { dynEq (lowCut (80.0f) + mudBand (3, 1, 300.0f) + eqBand (7, 0, 9000.0f, 0.0f, 1.0f) + eqDyn (7, -38.0f, 4.0f, 3.0f, 80.0f)),
             resonance (0, 1, 1500.0f, 12000.0f) });
    B.add (kGuitar, "Guitar Underwater / Phasey Fix",
           "Watery, chorus-like smear on strummed or picked guitar.",
           { dynEq (lowCut (80.0f) + mudBand (3, 0, 300.0f)), sideTame (2, 4000.0f, 200.0f), imager (2, 0.0f, 60.0f, 70.0f),
             transient (15.0f, -10.0f, 150.0f), resonance (0, 1, 1500.0f, 12000.0f) });
    B.add (kGuitar, "Guitar Bleed Gate",
           "Vocal or drum bleed between guitar phrases.",
           { dynEq (lowCut (80.0f)), bleedGate (-44.0f, -20.0f, 100.0f, 250.0f, 100.0f), resonance (0, 0, 1500.0f, 12000.0f) });
    B.add (kGuitar, "Acoustic Guitar Sparkle Fix",
           "Glassy string noise and metallic shimmer on acoustic guitar.",
           { dynEq (lowCut (90.0f) + mudBand (3, 1, 250.0f) + cymbalBands (1)), resonance (2, 1, 3000.0f, 16000.0f), tapeMask (10.0f, 14.0f, 0.0f) });
    B.add (kGuitar, "Electric Guitar Fizz Fix",
           "Harsh digital fizz on distorted guitar: 3-8 kHz control, high band smoothing, darker top.",
           { dynEq (lowCut (90.0f) + ringBand (4, 1, 3500.0f) + ringBand (5, 1, 6000.0f) + eqBand (8, 4, 11000.0f, 0.0f, 0.71f)),
             resonance (2, 1, 2500.0f, 12000.0f), highBandControl (1) });

    //=== Keys / Piano ==============================================================================
    B.add (kKeys, "Keys / Piano Clean",
           "Low cut, mud dip, gentle shimmer control.",
           { dynEq (lowCut (60.0f) + mudBand (3, 1, 300.0f)), resonance (0, 0, 1000.0f, 12000.0f), sideTame (0) });
    B.add (kKeys, "Piano Underwater Fix",
           "Watery, warbling piano sustain: side highs down, narrower image, attack restored.",
           { dynEq (lowCut (60.0f) + mudBand (3, 0, 300.0f)), sideTame (2, 3000.0f, 150.0f), imager (2, 0.0f, 60.0f, 65.0f),
             transient (15.0f, -10.0f, 200.0f), resonance (0, 1, 800.0f, 12000.0f) });
    B.add (kKeys, "Keys De-Reverb",
           "Shorter pedal and room wash.",
           { dynEq (lowCut (60.0f)), transient (5.0f, -40.0f, 350.0f), expander (-44.0f, -10.0f, 2.0f, 200.0f, 80.0f) });

    //=== Synth =====================================================================================
    B.add (kSynth, "Synth Clean",
           "Low cut, mud dip, fizz above 6 kHz controlled.",
           { dynEq (lowCut (50.0f) + mudBand (3, 0, 300.0f)), highBandControl (1), resonance (2, 0, 4000.0f, 16000.0f) });
    B.add (kSynth, "Synth Fizz & Grain Fix",
           "Grainy, aliased top end on leads and pads.",
           { dynEq (lowCut (50.0f) + eqBand (8, 2, 10000.0f, -3.0f, 0.7f)), resonance (2, 2, 5000.0f, 18000.0f), highBandControl (2), tapeMask (10.0f, 25.0f, 0.0f) });
    B.add (kSynth, "Synth Stereo Swirl Fix",
           "Phasey, swirling stereo on pads.",
           { sideTame (2, 5000.0f, 200.0f), imager (2, 0.0f, 65.0f, 75.0f), resonance (0, 0, 1000.0f, 12000.0f) });

    //=== Strings ===================================================================================
    B.add (kStrings, "Strings Clean",
           "Low cut, rosin-hiss control, gentle shimmer suppression.",
           { dynEq (lowCut (60.0f) + mudBand (3, 0, 280.0f) + eqBand (7, 0, 9000.0f, 0.0f, 1.0f) + eqDyn (7, -40.0f, 4.0f, 5.0f, 120.0f)),
             resonance (0, 0, 1500.0f, 14000.0f) });
    B.add (kStrings, "Strings Underwater Fix",
           "Watery, vocoder-like strings: side highs down, narrower image, wash reduced.",
           { dynEq (lowCut (60.0f)), sideTame (2, 3500.0f, 150.0f), imager (2, 0.0f, 65.0f, 70.0f), transient (8.0f, -18.0f, 400.0f), resonance (0, 1, 1000.0f, 12000.0f) });

    //=== Brass / Woodwinds =========================================================================
    B.add (kWinds, "Brass / Woodwinds Clean",
           "Low cut, mud dip, gentle ring control.",
           { dynEq (lowCut (80.0f) + mudBand (3, 0, 300.0f) + ringBand (4, 0, 2500.0f)), resonance (1, 0, 800.0f, 9000.0f) });
    B.add (kWinds, "Brass Harsh / Metallic Fix",
           "Buzzy, metallic brass edge at 1.5-5 kHz.",
           { dynEq (lowCut (90.0f) + ringBand (4, 2, 2000.0f) + ringBand (5, 2, 4000.0f)), resonance (1, 2, 1000.0f, 9000.0f), tapeMask (12.0f, 15.0f, 0.0f) });

    //=== FX / Other ================================================================================
    B.add (kFx, "FX / Other Clean",
           "Low cut, hiss expander, shimmer control.",
           { subsonic (40.0f), expander (-50.0f, -10.0f, 2.0f, 200.0f), resonance (2, 1, 3000.0f, 16000.0f) });
    B.add (kFx, "Risers & Sweeps Fizz Fix",
           "Noisy, grainy risers and sweeps.",
           { subsonic (40.0f), highBandControl (2), resonance (2, 2, 4000.0f, 18000.0f), tapeMask (8.0f, 20.0f, 0.0f) });

    return B.list;
}
} // namespace

const std::vector<ChainPreset>& chainPresets()
{
    static const std::vector<ChainPreset> list = build();
    return list;
}

juce::StringArray chainPresetCategories()
{
    juce::StringArray cats;
    for (const auto& p : chainPresets())
        cats.addIfNotAlreadyThere (p.category);
    return cats;
}

namespace
{
    void setPlain (juce::AudioProcessorValueTreeState& apvts, const juce::String& id, float plain)
    {
        if (auto* p = dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (id)))
        {
            p->beginChangeGesture();
            p->setValueNotifyingHost (p->convertTo0to1 (plain));
            p->endChangeGesture();
        }
    }
    void setDefault (juce::AudioProcessorValueTreeState& apvts, const juce::String& id)
    {
        if (auto* p = apvts.getParameter (id))
        {
            p->beginChangeGesture();
            p->setValueNotifyingHost (p->getDefaultValue());
            p->endChangeGesture();
        }
    }
}

void applyChainPreset (juce::AudioProcessorValueTreeState& apvts, const ChainPreset& preset)
{
    // 1. settings of every plugin the chain uses: defaults, then the preset values, bypass off
    for (const auto& slot : preset.slots)
    {
        const auto* info = moduleInfo (slot.module);
        if (info == nullptr || ! info->create) continue;
        for (const auto& p : info->params)
            setDefault (apvts, info->paramId (p.id));
        for (const auto& [id, v] : slot.values)
            setPlain (apvts, info->paramId (id.toRawUTF8()), v);
        setPlain (apvts, info->paramId ("bypass"), 0.0f);

        // the plugin's own preset label no longer applies
        auto tree = apvts.state.getOrCreateChildWithName (juce::Identifier (juce::String ("preset_") + info->key), nullptr);
        tree.setProperty ("presetName", "Chain: " + preset.name, nullptr);
        tree.setProperty ("presetSource", "", nullptr);
    }

    // 2. the slots (the rack crossfades the swap on the audio thread)
    for (int s = 0; s < kRackSlots; ++s)
        setPlain (apvts, rackSlotParamId (s), s < (int) preset.slots.size() ? (float) preset.slots[(size_t) s].module : 0.0f);
}

void clearRack (juce::AudioProcessorValueTreeState& apvts)
{
    for (int s = 0; s < kRackSlots; ++s)
        setPlain (apvts, rackSlotParamId (s), 0.0f);
}
} // namespace hem
