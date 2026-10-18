#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <functional>
#include <memory>
#include <vector>

namespace hem
{
class ModuleBase;

/** Parameter declaration. The full APVTS id is "<moduleKey>_<id>", e.g. "m01_attack". */
struct ParamSpec
{
    enum class Type { floating, boolean, choice };
    enum class Unit { none, db, hz, ms, percent, ratio, semitones, samples, seconds };

    const char* id = "";
    juce::String name;
    Type type = Type::floating;
    float min = 0.0f, max = 1.0f, def = 0.0f;
    float centre = 0.0f;       // > 0: skew so this value sits at the knob's 12 o'clock
    Unit unit = Unit::none;
    juce::StringArray choices;
    float step = 0.0f;         // > 0: quantised (e.g. 1 for integer counts)
    bool offAtMin = false;     // display "OFF" at the minimum (stage switched out there)
    bool offAtMax = false;     // display "OFF" at the maximum
    bool hidden = false;       // state parameter with no plate control (e.g. a stored match curve)
};

namespace prm
{
    inline ParamSpec f (const char* id, const juce::String& name, float lo, float hi, float def,
                        ParamSpec::Unit u = ParamSpec::Unit::none, float centre = 0.0f, float step = 0.0f)
    {
        ParamSpec p; p.id = id; p.name = name; p.type = ParamSpec::Type::floating;
        p.min = lo; p.max = hi; p.def = def; p.unit = u; p.centre = centre; p.step = step; return p;
    }
    inline ParamSpec hide (ParamSpec p) { p.hidden = true; return p; }
    inline ParamSpec offAt (ParamSpec p, bool atMin) { (atMin ? p.offAtMin : p.offAtMax) = true; return p; }
    inline ParamSpec b_ (const char* id, const juce::String& name, bool def)
    {
        ParamSpec p; p.id = id; p.name = name; p.type = ParamSpec::Type::boolean; p.def = def ? 1.0f : 0.0f; return p;
    }
    inline ParamSpec c (const char* id, const juce::String& name, juce::StringArray choices, int def)
    {
        ParamSpec p; p.id = id; p.name = name; p.type = ParamSpec::Type::choice; p.choices = std::move (choices);
        p.def = (float) def; p.min = 0.0f; p.max = (float) (p.choices.size() - 1); return p;
    }
    inline ParamSpec c_ (const char* id, const juce::String& name, juce::StringArray choices, int def)
    {
        return c (id, name, std::move (choices), def);
    }
    using U = ParamSpec::Unit;
}

/** Visual/interaction element mounted on the faceplate (coordinates in plate pixels). */
struct ControlSpec
{
    enum class Kind
    {
        knob,        // rotary over a painted knob: centre + cover radius, optional value box
        toggle,      // overlay button bound to a bool param
        radio,       // overlay button selecting one option of a choice param
        combo,       // opaque combo over a painted dropdown
        stepper,     // up/down hit zones nudging a choice/float param, value box
        display,     // opaque live display over a painted (fake) graph
        meter,       // re-darkening mask over painted LED columns
        led,         // status LED (covers painted LED)
        readout,     // telemetry text in an empty box
        close,       // closes the module window
        presets,     // preset menu (factory / user / save / delete / reset) on a painted PRESETS button
        // ---- parts DRAWN into empty plate space (no painted socket exists) ----
        label,       // engraved titanium caption (text)
        panelToggle, // titanium-bezel neon button bound to a bool param (text)
        presetName,  // glass display showing the current preset name
        action,      // overlay on a painted button: one-shot module action (option = action id)
        panelAction, // drawn titanium button in an empty well: one-shot action (option = id; kOpenFile = file chooser)
        fader,       // vertical slider over a painted fader slot (area = slot, covers the painted cap)
        presetStep,  // painted < / > button: previous (option -1) / next (option +1) preset
        presetSave   // painted SAVE button: save the current settings as a preset
    };
    static constexpr int kOpenFile = -1;
    /** Action id for the LOAD button of file slot n (0-based): opens a chooser for that slot. */
    static constexpr int openFileSlot (int n) { return -1 - n; }

    enum class Display { waveCompare, gateActivity, grHistory, spectrum, spectrumHarmonics,
                         curveWithSpectrumMid, curveWithSpectrumSide, goniometer, correlation, dcSignal,
                         bandGoniometer,   // option = band: aux channels 2*band, 2*band+1
                         referenceMatch,   // source / reference / match curves + live spectrum
                         tapTimeline,      // multitap: one stem per tap (time x level)
                         lfoCurves,        // module curveDb (0 / 1, t) = left / right modulation, -1..1
                         decayCurve,       // reverb: curveDb (0, t) = level dB, curveDb (1, 0) = window s; + output envelope
                         scopeCompare,     // input (cyan) vs output (amber) waveform, triggered
                         loudnessGraph,    // scrolling trace of state cell `option` (LUFS), window `scale` seconds
                         loudnessHistory,  // momentary (cyan fill, cell 0) + short-term (amber line, cell 1), `scale` seconds
                         fftSpectrum,      // editor spectrum analyser (size / window / channel / averaging params)
                         spectrogram,      // editor spectrogram (flat heat map or depth waterfall)
                         deltaView,        // aux pair 0 = dry / processed, pair 1 = delta (mono)
                         correlationCell,  // vertical -1..+1 bar from state cell `option`
                         detectHistory,    // state 0 (cyan fill) and state 1 (amber spikes), both 0..1
                         riderTrace,       // state 0 = level dB (cyan, -60..0), state 1 = gain dB (amber, +/- scale)
                         reductionCurve,   // module curveDb (0, f) = reduction dB (>= 0) per frequency, 0..`scale` dB
                         impulseView,      // IR: curveDb (1) = seconds, (2, t) = envelope 0..1, (3) = used fraction
                         responseCurves,   // curveDb (0, f) cyan and (1, f) amber, -36..+12 dB
                         pitchTrack,       // state 0 / 1 = input / output pitch in MIDI notes (0 = none), scrolling
                         clipView };       // offline clip: curveDb (10, t) source, (11, t) result envelopes; (12) = result / source length

    enum class MeterSource { inL, inR, outL, outR, peakCell,
                             stateCell };   // linear level in state[cell]; option > 0: hold marker from state[option - 1]

    Kind kind = Kind::knob;
    const char* param = "";            // local param id
    juce::Rectangle<int> area;         // knob: square around centre with side 2*coverRadius
    juce::Rectangle<int> valueBox;     // optional
    int option = 0;                    // radio option index / stepper step / display arg / peak cell index
    Display display = Display::waveCompare;
    MeterSource meter = MeterSource::inL;
    bool topDown = false;              // meter: gain-reduction style (lights from the top)
    int cell = 0;                      // telemetry cell index (state or peak)
    const char* format = "";           // readout format: "db", "gr", "dc", "hz", "corr"
    float scale = 1.0f;                // led: brightness = clamp(value * scale); loudness displays: window seconds
    const char* text = "";             // label / panelToggle caption
    bool drawnBox = false;             // knob value box has no painted frame: draw a glass box
    juce::Colour accent { 0xff2ec8ff };
    /** Non-empty: `param` is a template whose '#' is replaced by (value of this choice param + 1),
        and the control re-binds whenever that selection changes (e.g. "b#_thr" -> "b3_thr"). */
    const char* selector = "";

    juce::String paramFor (int selection) const
    {
        return juce::String (param).replace ("#", juce::String (selection + 1));
    }
};

/** Builder helpers keep the per-module tables readable. */
namespace ctl
{
    inline ControlSpec knob (const char* p, int cx, int cy, int coverR, juce::Rectangle<int> box = {})
    {
        ControlSpec c; c.kind = ControlSpec::Kind::knob; c.param = p;
        c.area = { cx - coverR, cy - coverR, coverR * 2, coverR * 2 }; c.valueBox = box; return c;
    }
    inline ControlSpec toggle (const char* p, juce::Rectangle<int> r, juce::Colour a = juce::Colour (0xff2ec8ff))
    {
        ControlSpec c; c.kind = ControlSpec::Kind::toggle; c.param = p; c.area = r; c.accent = a; return c;
    }
    /** Toggle whose painted state word ("OFF") sits in valueBox: it gets covered with live ON/OFF text. */
    inline ControlSpec toggleWithState (const char* p, juce::Rectangle<int> r, juce::Rectangle<int> stateBox)
    {
        auto c = toggle (p, r); c.valueBox = stateBox; return c;
    }
    inline ControlSpec radio (const char* p, int option, juce::Rectangle<int> r, juce::Colour a = juce::Colour (0xffff8a1e))
    {
        ControlSpec c; c.kind = ControlSpec::Kind::radio; c.param = p; c.option = option; c.area = r; c.accent = a; return c;
    }
    inline ControlSpec combo (const char* p, juce::Rectangle<int> r)
    {
        ControlSpec c; c.kind = ControlSpec::Kind::combo; c.param = p; c.area = r; return c;
    }
    inline ControlSpec stepper (const char* p, juce::Rectangle<int> up, juce::Rectangle<int> down, juce::Rectangle<int> box)
    {
        ControlSpec c; c.kind = ControlSpec::Kind::stepper; c.param = p; c.area = up.getUnion (down);
        c.valueBox = box; c.option = up.getY() < down.getY() ? 1 : -1; return c;
    }
    inline ControlSpec display (ControlSpec::Display d, juce::Rectangle<int> r, int arg = 0, float scale = 1.0f)
    {
        ControlSpec c; c.kind = ControlSpec::Kind::display; c.display = d; c.area = r; c.option = arg; c.scale = scale; return c;
    }
    inline ControlSpec meter (ControlSpec::MeterSource s, juce::Rectangle<int> r, int cell = 0, bool topDown = false)
    {
        ControlSpec c; c.kind = ControlSpec::Kind::meter; c.meter = s; c.area = r; c.cell = cell; c.topDown = topDown; return c;
    }
    /** LED column fed by a module state cell (linear level), with an optional hold marker cell. */
    inline ControlSpec meterState (int levelCell, juce::Rectangle<int> r, int holdCell = -1)
    {
        ControlSpec c; c.kind = ControlSpec::Kind::meter; c.meter = ControlSpec::MeterSource::stateCell; c.area = r;
        c.cell = levelCell; c.option = holdCell + 1; return c;
    }
    inline ControlSpec led (int stateCell, int cx, int cy, int r, juce::Colour a = juce::Colour (0xff2ec8ff), float scale = 1.0f)
    {
        ControlSpec c; c.kind = ControlSpec::Kind::led; c.cell = stateCell; c.area = { cx - r, cy - r, r * 2, r * 2 };
        c.accent = a; c.scale = scale; return c;
    }
    inline ControlSpec readout (int cell, const char* format, juce::Rectangle<int> r)
    {
        ControlSpec c; c.kind = ControlSpec::Kind::readout; c.cell = cell; c.format = format; c.area = r; return c;
    }
    /** Knob whose painted value box shows module text (e.g. "350 ms" or "1/8 D" when synced):
        pair it with readout (cell, "mtext", box). The box is still excluded from the knob cover. */
    inline ControlSpec knobTextBox (const char* p, int cx, int cy, int coverR, juce::Rectangle<int> box)
    {
        auto c = knob (p, cx, cy, coverR, box); c.format = "nolabel"; return c;
    }
    /** Knob placed in empty plate space: drawn value box + engraved caption. */
    inline ControlSpec panelKnob (const char* p, int cx, int cy, int r, juce::Rectangle<int> box)
    {
        auto c = knob (p, cx, cy, r, box); c.drawnBox = true; return c;
    }
    inline ControlSpec label (const char* text, juce::Rectangle<int> r)
    {
        ControlSpec c; c.kind = ControlSpec::Kind::label; c.text = text; c.area = r; return c;
    }
    inline ControlSpec panelToggle (const char* p, const char* text, juce::Rectangle<int> r, juce::Colour a)
    {
        ControlSpec c; c.kind = ControlSpec::Kind::panelToggle; c.param = p; c.text = text; c.area = r; c.accent = a; return c;
    }
    inline ControlSpec presetName (juce::Rectangle<int> r) { ControlSpec c; c.kind = ControlSpec::Kind::presetName; c.area = r; return c; }
    inline ControlSpec action (int id, juce::Rectangle<int> r, juce::Colour a = juce::Colour (0xff2ec8ff))
    {
        ControlSpec c; c.kind = ControlSpec::Kind::action; c.option = id; c.area = r; c.accent = a; return c;
    }
    inline ControlSpec panelAction (int id, const char* text, juce::Rectangle<int> r, juce::Colour a = juce::Colour (0xff2ec8ff))
    {
        ControlSpec c; c.kind = ControlSpec::Kind::panelAction; c.option = id; c.text = text; c.area = r; c.accent = a; return c;
    }
    inline ControlSpec fader (const char* p, juce::Rectangle<int> slot, juce::Rectangle<int> box = {})
    {
        ControlSpec c; c.kind = ControlSpec::Kind::fader; c.param = p; c.area = slot; c.valueBox = box; return c;
    }
    inline ControlSpec presetStep (int dir, juce::Rectangle<int> r) { ControlSpec c; c.kind = ControlSpec::Kind::presetStep; c.option = dir; c.area = r; return c; }
    inline ControlSpec presetSave (juce::Rectangle<int> r) { ControlSpec c; c.kind = ControlSpec::Kind::presetSave; c.area = r; return c; }
    /** Any control bound to the band chosen by `selectorParam` ('#' in p = band number). */
    inline ControlSpec selected (ControlSpec c, const char* selectorParam) { c.selector = selectorParam; return c; }
    inline ControlSpec closeZone (juce::Rectangle<int> r) { ControlSpec c; c.kind = ControlSpec::Kind::close; c.area = r; return c; }
    inline ControlSpec presetsZone (juce::Rectangle<int> r) { ControlSpec c; c.kind = ControlSpec::Kind::presets; c.area = r; return c; }
}

/** Built-in starting point; params not listed take their defaults. */
struct FactoryPreset
{
    juce::String name;
    std::vector<std::pair<juce::String, float>> values;   // local param id -> plain value
};

/** Static description of one module type. */
struct ModuleInfo
{
    int index = 0;                    // 1..31, stable forever (slot param choice index)
    const char* key = "";             // "m01"
    const char* name = "";
    const char* plate = "";           // faceplate file in Assets/Faceplates
    std::vector<ParamSpec> params;
    std::vector<ControlSpec> controls;
    std::vector<FactoryPreset> factoryPresets;
    std::function<std::unique_ptr<ModuleBase>()> create;   // null = not built yet

    juce::String paramId (const char* local) const { return juce::String (key) + "_" + local; }
};
} // namespace hem
