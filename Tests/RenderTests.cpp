// `HEMTests RENDER` (not part of the HEM suite): renders every built module editor offscreen
// with live audio driven through it, and writes PNGs to HEM_RENDER_DIR for visual review.
#include "UI/ModuleEditor.h"
#include "UI/HEMLookAndFeel.h"
#include "Engine/HybridEngine.h"
#include "IO/PresetManager.h"
#include <juce_audio_formats/juce_audio_formats.h>

using namespace hem;

class RenderTests final : public juce::UnitTest
{
public:
    RenderTests() : juce::UnitTest ("Editor Render", "RENDER") {}
    void runTest() override
    {
        beginTest ("render module editors");
        HEMLookAndFeel lnf;
        juce::LookAndFeel::setDefaultLookAndFeel (&lnf);
        const juce::File outDir (juce::SystemStats::getEnvironmentVariable ("HEM_RENDER_DIR", "renders"));
        outDir.createDirectory();

        HybridEngine engine;
        engine.prepareToPlay (48000.0, 512);
        ControlContext ctx { engine, {}, {} };

        for (const auto& info : moduleRegistry())
        {
            if (! info.create) continue;
            auto& mod = *engine.getRack().getModule (info.index);
            // showcase states for the drawn additions
            if (info.index == 1)
                engine.getAPVTS().getParameter (info.paramId ("bypass"))->setValueNotifyingHost (1.0f);
            if (info.index == 4)
            {
                PresetManager pm (engine.getAPVTS(), info, juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("hem_render_presets"));
                pm.loadFactory (5);   // "Drum Bus Punch"
            }
            if (info.index == 8)
            {
                auto* p = engine.getAPVTS().getParameter (info.paramId ("scHpf"));
                p->setValueNotifyingHost (p->convertTo0to1 (150.0f));
            }
            if (info.index == 14)
            {
                const float widths[] = { 0.0f, 80.0f, 140.0f, 200.0f };
                for (int k = 0; k < 4; ++k)
                {
                    auto* p = engine.getAPVTS().getParameter (info.paramId (("b" + juce::String (k + 1) + "_width").toRawUTF8()));
                    p->setValueNotifyingHost (p->convertTo0to1 (widths[k]));
                }
            }
            if (info.index == 15)
                runReferenceMatch (engine, info, mod);
            {
                ModuleEditor ed (ctx, info, mod, {});
                ed.setSize (1672, 941);
                // drive program-like audio through the module so displays/meters have data
                std::vector<float> l (512), r (512);
                juce::Random rng (7);
                for (int b = 0; b < 200; ++b)
                {
                    for (int i = 0; i < 512; ++i)
                    {
                        const float t = (float) (b * 512 + i) / 48000.0f;
                        const float env = std::exp (-std::fmod (t, 0.25f) * 14.0f);
                        l[(size_t) i] = 0.5f * env * std::sin (6.2831853f * 110.0f * t) + 0.05f * std::sin (6.2831853f * 60.0f * t)
                                        + 0.08f * (rng.nextFloat() - 0.5f) + 0.02f;
                        r[(size_t) i] = 0.45f * env * std::sin (6.2831853f * 165.0f * t) + 0.05f * std::sin (6.2831853f * 60.0f * t)
                                        + 0.08f * (rng.nextFloat() - 0.5f);
                    }
                    mod.run (l.data(), r.data(), 512);
                    if (b % 4 == 0)
                    {
                        ModuleFrame f;
                        auto& t = mod.telemetry;
                        f.inL = t.inL.take(); f.inR = t.inR.take(); f.outL = t.outL.take(); f.outR = t.outR.take();
                        for (size_t c = 0; c < 16; ++c) { f.peak[c] = t.peak[c].take(); f.state[c] = t.state[c].load(); }
                        ed.frame (f);
                        juce::Thread::sleep (2);   // let the FFT job finish
                    }
                }
                ModuleFrame f;
                ed.frame (f);
                const auto img = ed.createComponentSnapshot (ed.getLocalBounds(), true, 1.0f);
                juce::PNGImageFormat png;
                auto file = outDir.getChildFile (juce::String (info.key) + ".png");
                file.deleteFile();
                juce::FileOutputStream os (file);
                expect (os.openedOk() && png.writeImageToStream (img, os));
            }
        }
        juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
    }

private:
    static bool waitStatus (ModuleBase& m, int code)
    {
        for (int i = 0; i < 1500 && (int) std::lround (m.telemetry.state[0].load()) != code; ++i) juce::Thread::sleep (10);
        return (int) std::lround (m.telemetry.state[0].load()) == code;
    }

    /** Real LOAD -> CAPTURE -> MATCH pass: bright reference vs a dull (low-passed) source. */
    void runReferenceMatch (HybridEngine& engine, const ModuleInfo& info, ModuleBase& mod)
    {
        auto setP = [&] (const char* id, float v) { auto* p = engine.getAPVTS().getParameter (info.paramId (id)); p->setValueNotifyingHost (p->convertTo0to1 (v)); };
        const auto ref = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("Reference Master.wav");
        {
            juce::Random rng (3);
            juce::AudioBuffer<float> b (2, 48000 * 4);
            float hp = 0.0f, lp = 0.0f;
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const float x = rng.nextFloat() * 2.0f - 1.0f;
                lp += 0.02f * (x - lp);
                hp = x - lp;
                b.setSample (0, i, 0.2f * (0.6f * lp * 6.0f + 0.4f * hp));
                b.setSample (1, i, b.getSample (0, i));
            }
            ref.deleteFile();
            std::unique_ptr<juce::OutputStream> os = ref.createOutputStream();
            juce::WavAudioFormat wav;
            auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions().withSampleRate (48000.0).withNumChannels (2).withBitsPerSample (24));
            expect (w != nullptr && w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples()));
        }
        mod.prepareBase (48000.0, 512);
        mod.loadFile (ref);
        expect (waitStatus (mod, 2), "reference not loaded");
        setP ("capture", 1.0f);
        juce::Random rng (9);
        std::vector<float> l (512), r (512);
        float y = 0.0f;
        for (int b = 0; b < 300; ++b)
        {
            for (int i = 0; i < 512; ++i) { y += 0.12f * ((rng.nextFloat() * 2.0f - 1.0f) * 0.6f - y); l[(size_t) i] = r[(size_t) i] = y; }
            mod.run (l.data(), r.data(), 512);
            if (b % 20 == 0) juce::Thread::sleep (60);
        }
        setP ("capture", 0.0f);
        mod.run (l.data(), r.data(), 512);
        expect (waitStatus (mod, 4), "capture not finished");
        mod.performAction (1);
        expect (waitStatus (mod, 5), "match not finished");
        if (auto* au = dynamic_cast<juce::AsyncUpdater*> (&mod)) au->handleUpdateNowIfNeeded();
        setP ("smoothing", 35.0f);
    }
};
static RenderTests renderTests;
