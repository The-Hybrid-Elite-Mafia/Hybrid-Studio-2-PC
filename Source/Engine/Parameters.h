#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "Modules/ModuleRegistry.h"
#include "SunoFix/SunoFixParams.h"
#include "BeatForge/BeatForgeParams.h"
#include "SongForgeParams.h"

namespace hem
{
inline constexpr int kNumLanes = 13;
inline constexpr int kNumSteps = 32;
inline constexpr int kParamVersion = 1;

namespace pid
{
    inline juce::String lane (int lane, const char* name) { return "lane" + juce::String (lane) + "_" + name; }

    inline juce::String laneGain  (int i) { return lane (i, "gain"); }
    inline juce::String lanePan   (int i) { return lane (i, "pan"); }
    inline juce::String laneTune  (int i) { return lane (i, "tune"); }
    inline juce::String laneMute  (int i) { return lane (i, "mute"); }
    inline juce::String laneSolo  (int i) { return lane (i, "solo"); }
    inline juce::String laneChoke (int i) { return lane (i, "choke"); }
    inline juce::String laneMode  (int i) { return lane (i, "mode"); }

    inline constexpr const char* play  = "transport_play";
    inline constexpr const char* bpm   = "transport_bpm";
    inline constexpr const char* swing = "transport_swing";
    inline constexpr const char* loop  = "transport_loop";

    inline constexpr const char* eqLowFreq   = "eq_low_freq";
    inline constexpr const char* eqLowGain   = "eq_low_gain";
    inline constexpr const char* eqMid1Freq  = "eq_mid1_freq";
    inline constexpr const char* eqMid1Gain  = "eq_mid1_gain";
    inline constexpr const char* eqMid1Q     = "eq_mid1_q";
    inline constexpr const char* eqMid2Freq  = "eq_mid2_freq";
    inline constexpr const char* eqMid2Gain  = "eq_mid2_gain";
    inline constexpr const char* eqMid2Q     = "eq_mid2_q";
    inline constexpr const char* eqHighFreq  = "eq_high_freq";
    inline constexpr const char* eqHighGain  = "eq_high_gain";
    inline constexpr const char* eqBypass    = "eq_bypass";

    inline constexpr const char* compThresh  = "comp_threshold";
    inline constexpr const char* compRatio   = "comp_ratio";
    inline constexpr const char* compAttack  = "comp_attack";
    inline constexpr const char* compRelease = "comp_release";
    inline constexpr const char* compKnee    = "comp_knee";
    inline constexpr const char* compMakeup  = "comp_makeup";
    inline constexpr const char* compMix     = "comp_mix";
    inline constexpr const char* compBypass  = "comp_bypass";

    inline constexpr const char* masterDrive = "master_drive";
    inline constexpr const char* limCeiling  = "lim_ceiling";
    inline constexpr const char* limRelease  = "lim_release";
    inline constexpr const char* limBypass   = "lim_bypass";

    inline constexpr const char* clipEnable  = "clip_enable";
    inline constexpr const char* clipMode    = "clip_mode";
    inline constexpr const char* clipDrive   = "clip_drive";
    inline constexpr const char* clipCeiling = "clip_ceiling";
    inline constexpr const char* clipOversampling = "clip_os";
}

inline juce::StringArray chokeChoices() { return { "Off", "1", "2", "3", "4" }; }
inline juce::StringArray modeChoices()  { return { "Sequencer", "Stem" }; }
inline juce::StringArray clipModeChoices() { return { "Hard", "Soft" }; }
inline juce::StringArray clipOsChoices()   { return { "1x", "2x", "4x" }; }

inline juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout()
{
    using namespace juce;
    AudioProcessorValueTreeState::ParameterLayout layout;

    auto pidv = [] (const String& id) { return ParameterID { id, kParamVersion }; };

    auto freqRange = [] (float lo, float hi)
    {
        NormalisableRange<float> r (lo, hi);
        r.setSkewForCentre (std::sqrt (lo * hi));
        return r;
    };

    auto dbAttr  = AudioParameterFloatAttributes().withLabel ("dB");
    auto hzAttr  = AudioParameterFloatAttributes().withLabel ("Hz")
                       .withStringFromValueFunction ([] (float v, int) -> String
                       {
                           return v >= 1000.0f ? String (v / 1000.0f, 2) + " kHz" : (v < 100.0f ? String (v, 1) : String (roundToInt (v))) + " Hz";
                       });
    auto msAttr  = AudioParameterFloatAttributes().withLabel ("ms");
    auto pctAttr = AudioParameterFloatAttributes().withLabel ("%");

    for (int i = 0; i < kNumLanes; ++i)
    {
        auto group = std::make_unique<AudioProcessorParameterGroup> ("lane" + String (i), "Lane " + String (i + 1), "|");
        group->addChild (std::make_unique<AudioParameterFloat> (pidv (pid::laneGain (i)), "Lane " + String (i + 1) + " Gain",
                                                                NormalisableRange<float> (-60.0f, 12.0f, 0.01f, 2.5f), 0.0f, dbAttr));
        group->addChild (std::make_unique<AudioParameterFloat> (pidv (pid::lanePan (i)), "Lane " + String (i + 1) + " Pan",
                                                                NormalisableRange<float> (-1.0f, 1.0f, 0.001f), 0.0f));
        group->addChild (std::make_unique<AudioParameterFloat> (pidv (pid::laneTune (i)), "Lane " + String (i + 1) + " Tune",
                                                                NormalisableRange<float> (-24.0f, 24.0f, 0.01f), 0.0f,
                                                                AudioParameterFloatAttributes().withLabel ("st")));
        group->addChild (std::make_unique<AudioParameterBool> (pidv (pid::laneMute (i)), "Lane " + String (i + 1) + " Mute", false));
        group->addChild (std::make_unique<AudioParameterBool> (pidv (pid::laneSolo (i)), "Lane " + String (i + 1) + " Solo", false));
        group->addChild (std::make_unique<AudioParameterChoice> (pidv (pid::laneChoke (i)), "Lane " + String (i + 1) + " Choke", chokeChoices(), 0));
        group->addChild (std::make_unique<AudioParameterChoice> (pidv (pid::laneMode (i)), "Lane " + String (i + 1) + " Mode", modeChoices(), 0));
        layout.add (std::move (group));
    }

    layout.add (std::make_unique<AudioParameterBool>  (pidv (pid::play), "Play", false));
    layout.add (std::make_unique<AudioParameterBool>  (pidv (pid::loop), "Loop", false));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::bpm), "Tempo", NormalisableRange<float> (40.0f, 240.0f, 0.01f), 120.0f,
                                                       AudioParameterFloatAttributes().withLabel ("BPM")));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::swing), "Swing", NormalisableRange<float> (50.0f, 75.0f, 0.1f), 50.0f, pctAttr));

    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::eqLowFreq),  "EQ Low Freq",  freqRange (20.0f, 500.0f), 80.0f, hzAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::eqLowGain),  "EQ Low Gain",  NormalisableRange<float> (-18.0f, 18.0f, 0.01f), 0.0f, dbAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::eqMid1Freq), "EQ Mid1 Freq", freqRange (60.0f, 4000.0f), 400.0f, hzAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::eqMid1Gain), "EQ Mid1 Gain", NormalisableRange<float> (-18.0f, 18.0f, 0.01f), 0.0f, dbAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::eqMid1Q),    "EQ Mid1 Q",    NormalisableRange<float> (0.2f, 10.0f, 0.001f, 0.5f), 0.707f));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::eqMid2Freq), "EQ Mid2 Freq", freqRange (500.0f, 16000.0f), 3000.0f, hzAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::eqMid2Gain), "EQ Mid2 Gain", NormalisableRange<float> (-18.0f, 18.0f, 0.01f), 0.0f, dbAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::eqMid2Q),    "EQ Mid2 Q",    NormalisableRange<float> (0.2f, 10.0f, 0.001f, 0.5f), 0.707f));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::eqHighFreq), "EQ High Freq", freqRange (2000.0f, 20000.0f), 10000.0f, hzAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::eqHighGain), "EQ High Gain", NormalisableRange<float> (-18.0f, 18.0f, 0.01f), 0.0f, dbAttr));
    layout.add (std::make_unique<AudioParameterBool>  (pidv (pid::eqBypass),   "EQ Bypass", false));

    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::compThresh),  "Comp Threshold", NormalisableRange<float> (-60.0f, 0.0f, 0.01f), -12.0f, dbAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::compRatio),   "Comp Ratio",     NormalisableRange<float> (1.0f, 20.0f, 0.01f, 0.4f), 2.0f,
                                                       AudioParameterFloatAttributes().withLabel (":1")));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::compAttack),  "Comp Attack",    NormalisableRange<float> (0.1f, 100.0f, 0.01f, 0.4f), 10.0f, msAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::compRelease), "Comp Release",   NormalisableRange<float> (10.0f, 1000.0f, 0.1f, 0.4f), 120.0f, msAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::compKnee),    "Comp Knee",      NormalisableRange<float> (0.0f, 24.0f, 0.01f), 6.0f, dbAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::compMakeup),  "Comp Makeup",    NormalisableRange<float> (0.0f, 24.0f, 0.01f), 0.0f, dbAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::compMix),     "Comp Mix",       NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f, pctAttr));
    layout.add (std::make_unique<AudioParameterBool>  (pidv (pid::compBypass),  "Comp Bypass", false));

    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::masterDrive), "Master Drive",  NormalisableRange<float> (-12.0f, 24.0f, 0.01f), 0.0f, dbAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::limCeiling),  "Limiter Ceiling", NormalisableRange<float> (-12.0f, 0.0f, 0.01f), -0.3f, dbAttr));
    layout.add (std::make_unique<AudioParameterFloat> (pidv (pid::limRelease),  "Limiter Release", NormalisableRange<float> (1.0f, 1000.0f, 0.1f, 0.4f), 80.0f, msAttr));
    layout.add (std::make_unique<AudioParameterBool>  (pidv (pid::limBypass),   "Limiter Bypass", false));

    layout.add (std::make_unique<AudioParameterBool>   (pidv (pid::clipEnable),  "Micro-Clipper On", false));
    layout.add (std::make_unique<AudioParameterChoice> (pidv (pid::clipMode),    "Micro-Clipper Curve", clipModeChoices(), 1));
    layout.add (std::make_unique<AudioParameterFloat>  (pidv (pid::clipDrive),   "Micro-Clipper Drive", NormalisableRange<float> (0.0f, 12.0f, 0.01f), 0.0f, dbAttr));
    layout.add (std::make_unique<AudioParameterFloat>  (pidv (pid::clipCeiling), "Micro-Clipper Ceiling", NormalisableRange<float> (-6.0f, 0.0f, 0.01f), -0.1f, dbAttr));
    layout.add (std::make_unique<AudioParameterChoice> (pidv (pid::clipOversampling), "Micro-Clipper Oversampling", clipOsChoices(), 1));

    addModuleParameters (layout);   // master rack slots + every implemented insert module
    sunofix::addParameters (layout, kParamVersion);   // SUNO FIX: 7 repair amounts + bypass per lane, global switches
    beatforge::addParameters (layout, kParamVersion); // BEAT FORGE: 8 synth tracks + composer settings
    songforge::addParameters (layout, kParamVersion); // SONG FORGE: ACE-Step song maker settings (message thread only)

    return layout;
}
} // namespace hem
