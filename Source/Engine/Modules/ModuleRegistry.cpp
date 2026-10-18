#include "ModuleRegistry.h"
#include "ModuleMakers.h"
#include "ModuleBase.h"

namespace hem
{
namespace
{
    struct Stub { const char* name; const char* plate; };

    // Stable order = faceplate numbering. NEVER reorder (indices are saved in projects).
    const Stub kAll[kNumModuleTypes] = {
        { "Transient Architect",           "01-Transient-Architect-Original-Faceplate.png" },
        { "Dynamic Resonance Suppressor",  "02-Dynamic-Resonance-Suppressor-Original-Faceplate.png" },
        { "Dynamic EQ Eight",              "03-Dynamic-EQ-Eight-Original-Faceplate.png" },
        { "Multiband Dynamics",            "04-Multiband-Dynamics-Original-Faceplate.png" },
        { "Vocal Rider",                   "05-Vocal-Rider-Original-Faceplate.png" },
        { "Breath & Mouth Control",        "06-Breath-Mouth-Control-Original-Faceplate.png" },
        { "Plosive Control",               "07-Plosive-Control-Original-Faceplate.png" },
        { "Smart Gate / Expander",         "08-Smart-Gate-Expander-Original-Faceplate.png" },
        { "Clip Repair",                   "09-Clip-Repair-Original-Faceplate.png" },
        { "Hum & Buzz Remover",            "10-Hum-Buzz-Remover-Original-Faceplate.png" },
        { "DC / Subsonic Cleaner",         "11-DC-Subsonic-Cleaner-Original-Faceplate.png" },
        { "Stereo Phase Lab",              "12-Stereo-Phase-Lab-Original-Faceplate.png" },
        { "Mid/Side EQ",                   "13-Mid-Side-EQ-Original-Faceplate.png" },
        { "Multiband Imager",              "14-Multiband-Imager-Original-Faceplate.png" },
        { "Reference Match",               "15-Reference-Match-Original-Faceplate.png" },
        { "Drum Replacer",                 "16-Drum-Replacer-Original-Faceplate.png" },
        { "Pitch & Formant Processor",     "17-Pitch-Formant-Processor-Original-Faceplate.png" },
        { "Time & Pitch Stretch",          "18-Time-Pitch-Stretch-Original-Faceplate.png" },
        { "Convolution Reverb",            "19-Convolution-Reverb-Original-Faceplate.png" },
        { "Algorithmic Reverb",            "20-Algorithmic-Reverb-Original-Faceplate.png" },
        { "Multitap Delay",                "21-Multitap-Delay-Original-Faceplate.png" },
        { "Tape Delay",                    "22-Tape-Delay-Original-Faceplate.png" },
        { "Chorus / Flanger / Phaser",     "23-Chorus-Flanger-Phaser-Original-Faceplate.png" },
        { "Rotary / Tremolo / Autopan",    "24-Rotary-Tremolo-Autopan-Original-Faceplate.png" },
        { "Amp & Cabinet Lab",             "25-Amp-Cabinet-Lab-Original-Faceplate.png" },
        { "Parallel Distortion",           "26-Parallel-Distortion-Original-Faceplate.png" },
        { "Exciter",                       "27-Exciter-Original-Faceplate.png" },
        { "Tape Machine",                  "28-Tape-Machine-Original-Faceplate.png" },
        { "Loudness Metering Lab",         "29-Loudness-Metering-Lab-Original-Faceplate.png" },
        { "Spectrum / Spectrogram",        "30-Spectrum-Spectrogram-Original-Faceplate.png" },
        { "Delta Monitor",                 "31-Delta-Monitor-Original-Faceplate.png" } };

    std::vector<ModuleInfo> build()
    {
        std::vector<ModuleInfo> all;
        all.reserve (kNumModuleTypes);
        static std::array<std::string, kNumModuleTypes> keys;
        for (int i = 0; i < kNumModuleTypes; ++i)
        {
            ModuleInfo m;
            m.index = i + 1;
            keys[(size_t) i] = juce::String::formatted ("m%02d", i + 1).toStdString();
            m.key = keys[(size_t) i].c_str();
            m.name = kAll[i].name;
            m.plate = kAll[i].plate;
            all.push_back (std::move (m));
        }

        for (auto&& built : { makeTransientArchitect(), makeMultibandDynamics(), makeSmartGate(), makeHumBuzzRemover(),
                              makeDcSubsonicCleaner(), makeStereoPhaseLab(), makeMidSideEq(), makeMultibandImager(),
                              makeReferenceMatch(), makeAlgorithmicReverb(), makeMultitapDelay(), makeTapeDelay(), makeChorusFlangerPhaser(),
                              makeRotaryTremoloAutopan(), makeParallelDistortion(), makeExciter(), makeTapeMachine(),
                              makeLoudnessMeteringLab(), makeSpectrumSpectrogram(), makeDeltaMonitor(),
                              makeDynamicResonanceSuppressor(), makeDynamicEqEight(), makeVocalRider(), makeBreathMouthControl(),
                              makePlosiveControl(), makeClipRepair(),
                              makeDrumReplacer(), makePitchFormant(), makeTimePitchStretch(), makeConvolutionReverb(), makeAmpCabinetLab() })
        {
            jassert (built.index >= 1 && built.index <= kNumModuleTypes);
            jassert (juce::String (built.key) == juce::String (all[(size_t) built.index - 1].key));
            jassert (juce::String (built.plate) == juce::String (all[(size_t) built.index - 1].plate));
            auto key = all[(size_t) built.index - 1].key;
            all[(size_t) built.index - 1] = built;
            all[(size_t) built.index - 1].key = key;   // keep the stable storage
        }
        return all;
    }
}

const std::vector<ModuleInfo>& moduleRegistry()
{
    static const std::vector<ModuleInfo> registry = build();
    return registry;
}

const ModuleInfo* moduleInfo (int index)
{
    const auto& r = moduleRegistry();
    return (index >= 1 && index <= (int) r.size()) ? &r[(size_t) index - 1] : nullptr;
}

juce::StringArray rackSlotChoices()
{
    juce::StringArray s { "Empty" };
    for (const auto& m : moduleRegistry())
        s.add (m.name);
    return s;
}

juce::String rackSlotParamId (int slot) { return "rack_slot" + juce::String (slot); }

namespace
{
    /** juce::String (float, 0) means "default precision" (e.g. 30.5339), not "no decimals": round explicitly. */
    juce::String fixedText (float v, int decimals)
    {
        return decimals <= 0 ? juce::String (juce::roundToInt (v)) : juce::String (v, decimals);
    }
}

juce::String formatValue (float v, ParamSpec::Unit unit)
{
    using U = ParamSpec::Unit;
    switch (unit)
    {
        case U::db:        if (std::abs (v) < 0.05f) return "0.0 dB";   // never "-0.0 dB"
                           return (v > 0.0f ? "+" : "") + juce::String (v, 1) + " dB";
        case U::hz:        return std::abs (v) >= 1000.0f ? juce::String (v / 1000.0f, 2) + " kHz"
                                                          : fixedText (v, std::abs (v) < 100.0f ? 1 : 0) + " Hz";
        case U::ms:        return v < 10.0f ? juce::String (v, 2) + " ms" : fixedText (v, v < 100.0f ? 1 : 0) + " ms";
        case U::percent:   return fixedText (v, 0) + " %";
        case U::ratio:     return juce::String (v, 1) + " : 1";
        case U::semitones: return juce::String (v, 2) + " st";
        case U::samples:   return juce::String ((int) v) + " smp";
        case U::seconds:   return juce::String (v, 2) + " s";
        case U::none:      break;
    }
    return fixedText (v, std::abs (v - std::round (v)) < 1.0e-4f ? 0 : 2);
}

void addModuleParameters (juce::AudioProcessorValueTreeState::ParameterLayout& layout)
{
    using namespace juce;
    const auto slotChoices = rackSlotChoices();
    auto rack = std::make_unique<AudioProcessorParameterGroup> ("rack", "Master Rack", "|");
    for (int s = 0; s < kRackSlots; ++s)
        rack->addChild (std::make_unique<AudioParameterChoice> (ParameterID { rackSlotParamId (s), 1 },
                                                                "Rack Slot " + String (s + 1), slotChoices, 0));
    layout.add (std::move (rack));

    for (const auto& m : moduleRegistry())
    {
        if (! m.create)
            continue;
        auto group = std::make_unique<AudioProcessorParameterGroup> (m.key, m.name, "|");
        for (const auto& p : m.params)
        {
            const ParameterID id { m.paramId (p.id), 1 };
            const String name = String (m.name) + " " + p.name;
            switch (p.type)
            {
                case ParamSpec::Type::floating:
                {
                    NormalisableRange<float> range (p.min, p.max, p.step);
                    if (p.centre > p.min && p.centre < p.max)
                        range.setSkewForCentre (p.centre);
                    const auto unit = p.unit;
                    const float lo = p.min, hi = p.max;
                    const bool offMin = p.offAtMin, offMax = p.offAtMax;
                    auto attrs = AudioParameterFloatAttributes()
                                     .withStringFromValueFunction ([=] (float v, int) -> String
                                     {
                                         const float eps = (hi - lo) * 1.0e-4f;
                                         if ((offMin && v <= lo + eps) || (offMax && v >= hi - eps)) return "OFF";
                                         return formatValue (v, unit);
                                     });
                    group->addChild (std::make_unique<AudioParameterFloat> (id, name, range, p.def, attrs));
                    break;
                }
                case ParamSpec::Type::boolean:
                    group->addChild (std::make_unique<AudioParameterBool> (id, name, p.def > 0.5f));
                    break;
                case ParamSpec::Type::choice:
                    group->addChild (std::make_unique<AudioParameterChoice> (id, name, p.choices, (int) p.def));
                    break;
            }
        }
        layout.add (std::move (group));
    }
}
} // namespace hem
