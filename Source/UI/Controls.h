#pragma once

#include "Engine/HybridEngine.h"
#include "HEMLookAndFeel.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <vector>

namespace hem
{
/** Tracks every APVTS-bound control so MIDI-learn state can be reflected visually. */
class LearnRegistry
{
public:
    void add (juce::Component* c, int paramIndex)      { items.push_back ({ c, paramIndex }); }
    void remove (juce::Component* c)                   { std::erase_if (items, [c] (const auto& it) { return it.first == c; }); }

    /** Message thread. Call when the learn target or mapping table may have changed. */
    void refresh (HybridEngine& engine)
    {
        const int target = engine.getMidiLearnTarget();
        for (auto& [comp, idx] : items)
        {
            comp->getProperties().set (props::learning, idx >= 0 && idx == target);
            comp->getProperties().set (props::mapped, idx >= 0 && engine.findMidiMappingFor (idx) >= 0);
            comp->repaint();
        }
    }

    /** Message thread, per frame: animate the armed control's halo. */
    void repaintLearning()
    {
        for (auto& [comp, idx] : items)
            if ((bool) comp->getProperties()[props::learning])
                comp->repaint();
    }

private:
    std::vector<std::pair<juce::Component*, int>> items;
};

struct ControlContext
{
    HybridEngine& engine;
    LearnRegistry registry;
    std::function<bool (const juce::KeyPress&)> shortcuts;   // the main window's keys, so Space etc. also work with a plugin window in front
};

/** Adds right-click "MIDI Learn / Clear / Reset" to any JUCE control bound to a parameter. */
/** Lets a re-bindable control (band selector) switch the parameter it learns / resets. */
struct LearnableBase
{
    virtual ~LearnableBase() = default;
    virtual void setParamId (const juce::String& id) = 0;
    virtual juce::String learnParamId() const = 0;
};

template <class Base>
class Learnable : public Base, public LearnableBase
{
public:
    Learnable (ControlContext& c, const juce::String& id) : ctx (c), paramID (id)
    {
        paramIndex = ctx.engine.getParameterIndex (paramID);
        jassert (paramIndex >= 0);
        ctx.registry.add (this, paramIndex);
    }

    ~Learnable() override { ctx.registry.remove (this); }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu()) { showLearnMenu(); return; }
        Base::mouseDown (e);
    }
    void mouseDrag (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu()) Base::mouseDrag (e); }
    void mouseUp   (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu()) Base::mouseUp (e); }

    const juce::String& getParamID() const noexcept { return paramID; }
    juce::String learnParamId() const override { return paramID; }

    void setParamId (const juce::String& id) override
    {
        if (id == paramID) return;
        ctx.registry.remove (this);
        paramID = id;
        paramIndex = ctx.engine.getParameterIndex (paramID);
        jassert (paramIndex >= 0);
        ctx.registry.add (this, paramIndex);
        ctx.registry.refresh (ctx.engine);
    }

private:
    void showLearnMenu()
    {
        auto* param = ctx.engine.getAPVTS().getParameter (paramID);
        const int mapping = ctx.engine.findMidiMappingFor (paramIndex);

        juce::PopupMenu m;
        m.addSectionHeader (param != nullptr ? param->getName (64) : paramID);
        m.addItem (1, "MIDI Learn");
        m.addItem (2, "Clear MIDI Mapping", mapping >= 0);
        if (mapping >= 0)
            m.addItem (3, "Mapped: Ch " + juce::String (mapping / 128 + 1) + "  CC " + juce::String (mapping % 128), false);
        m.addSeparator();
        m.addItem (4, "Reset to Default");

        juce::Component::SafePointer<juce::Component> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this), [this, safe, param] (int r)
        {
            if (safe == nullptr) return;
            if (r == 1) ctx.engine.startMidiLearn (paramIndex);
            if (r == 2) ctx.engine.clearMidiMappingsFor (paramIndex);
            if (r == 4 && param != nullptr)
            {
                param->beginChangeGesture();
                param->setValueNotifyingHost (param->getDefaultValue());
                param->endChangeGesture();
            }
            ctx.registry.refresh (ctx.engine);
        });
    }

    ControlContext& ctx;
    juce::String paramID;
    int paramIndex = -1;
};

using Knob        = Learnable<juce::Slider>;
using LearnButton = Learnable<juce::TextButton>;
using LearnCombo  = Learnable<juce::ComboBox>;

using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;
using ComboAttachment  = juce::AudioProcessorValueTreeState::ComboBoxAttachment;

inline void styleKnob (juce::Slider& s, bool showText = true)
{
    s.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    s.setTextBoxStyle (showText ? juce::Slider::TextBoxBelow : juce::Slider::NoTextBox, false, 64, 14);
    s.setRotaryParameters (juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
    s.setDoubleClickReturnValue (false, 0.0); // reset lives in the right-click menu (keeps MIDI-learn clicks clean)
    s.setVelocityBasedMode (false);
}

inline void styleToggle (juce::TextButton& b, juce::Colour accent)
{
    b.setClickingTogglesState (true);
    b.getProperties().set (props::accent, (juce::int64) accent.getARGB());
}

inline void setAccent (juce::Component& c, juce::Colour accent)
{
    c.getProperties().set (props::accent, (juce::int64) accent.getARGB());
}
} // namespace hem
