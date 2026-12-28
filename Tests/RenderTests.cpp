// `HEMTests RENDER` (not part of the HEM suite): renders every built module editor offscreen
// with live audio driven through it, and writes PNGs to HEM_RENDER_DIR for visual review.
#include "UI/ModuleEditor.h"
#include "UI/HEMLookAndFeel.h"
#include "UI/PartsArt.h"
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

//==============================================================================
/** Steven's 3D parts: the light tells the truth and the words can be read. */
class PartsArtTests final : public juce::UnitTest
{
public:
    PartsArtTests() : juce::UnitTest ("3D knobs and buttons", "HEM") {}

    static double lum (juce::Colour c)
    {
        auto f = [] (float v) { return v <= 0.03928f ? v / 12.92 : std::pow ((v + 0.055) / 1.055, 2.4); };
        return 0.2126 * f (c.getFloatRed()) + 0.7152 * f (c.getFloatGreen()) + 0.0722 * f (c.getFloatBlue());
    }

    void runTest() override
    {
        beginTest ("Words read on every button, lit and unlit, at 100 to 200 % zoom (contrast 4.5 or more)");
        const juce::Colour accents[] = { colours::cyan, colours::amber, colours::green, colours::gold, colours::red, juce::Colour (0xffb388ff), colours::dimText };
        double worst = 100.0;
        for (float zoom : { 1.0f, 1.25f, 1.5f, 2.0f })
            for (auto size : { juce::Point<int> (24, 18), { 60, 22 }, { 96, 64 }, { 230, 54 } })
                for (auto accent : accents)
                    for (bool on : { false, true })
                    {
                        juce::Image img (juce::Image::ARGB, juce::roundToInt ((float) size.x * zoom), juce::roundToInt ((float) size.y * zoom), true);
                        const auto r = juce::Rectangle<int> (size.x, size.y).toFloat();
                        {
                            juce::Graphics g (img);   // finished before the pixels are read (Windows draws when it closes)
                            g.addTransform (juce::AffineTransform::scale (zoom));
                            parts::drawButton (g, r, on, false, false, accent);
                        }
                        const double t = lum (parts::textColour (on, accent));
                        const auto face = (parts::faceOf (r).reduced (3.0f) * zoom).toNearestInt();
                        double here = 100.0, sum = 0.0; int n = 0;
                        for (int y = face.getY(); y < face.getBottom(); ++y)
                            for (int x = face.getX(); x < face.getRight(); ++x)
                            {
                                const double l = lum (img.getPixelAt (x, y)), c = (juce::jmax (l, t) + 0.05) / (juce::jmin (l, t) + 0.05);
                                here = juce::jmin (here, c); sum += c; ++n;
                            }
                        worst = juce::jmin (worst, here);
                        if (here < 4.5) logMessage (accent.toString() + (on ? " on " : " off ") + juce::String (size.x) + "x" + juce::String (size.y) + " lowest " + juce::String (here, 1) + " mean " + juce::String (sum / juce::jmax (1, n), 1));
                        expectGreaterOrEqual (here, 4.5);
                    }
        logMessage ("lowest contrast anywhere on a button face: " + juce::String (worst, 1) + " : 1");

        beginTest ("Sequencer steps: bright when the lane plays them, clearly dim on a STEM lane");
        for (float zoom : { 1.0f, 1.5f, 2.0f })
        {
            const auto r = juce::Rectangle<float> (24.0f, 30.0f);
            auto shine = [&] (std::function<void (juce::Graphics&)> draw)
            {
                juce::Image img (juce::Image::ARGB, juce::roundToInt (24.0f * zoom), juce::roundToInt (30.0f * zoom), true);
                { juce::Graphics g (img); g.addTransform (juce::AffineTransform::scale (zoom)); draw (g); }
                double sum = 0.0; int n = 0;
                const auto face = (parts::faceOf (r) * zoom).toNearestInt();
                for (int y = face.getY(); y < face.getBottom(); ++y)
                    for (int x = face.getX(); x < face.getRight(); ++x) { sum += lum (img.getPixelAt (x, y)); ++n; }
                return sum / juce::jmax (1, n);
            };
            for (auto accent : { colours::cyan, colours::amber })
            {
                auto step = [&] (bool on, bool plays) { return shine ([&] (juce::Graphics& g) { parts::drawStep (g, r, on, plays, false, accent); }); };
                const double litSeq = step (true, true), litStem = step (true, false), offStem = step (false, false), offSeq = step (false, true);
                logMessage ("step light: SEQ on " + juce::String (litSeq, 3) + ", STEM on " + juce::String (litStem, 3) + ", SEQ off " + juce::String (offSeq, 3) + ", STEM off " + juce::String (offStem, 3));
                expectLessThan (litStem, litSeq * 0.2);          // clearly dim
                expectGreaterThan (litStem, offStem * 1.8);      // but you can still see which steps are set
                expectLessThan (offStem, offSeq);
            }
            juce::Colour seqText, stemText;
            const double nameSeq = shine ([&] (juce::Graphics& g) { seqText = parts::drawLaneName (g, r, true); });
            const double nameStem = shine ([&] (juce::Graphics& g) { stemText = parts::drawLaneName (g, r, false); });
            expectLessThan (nameStem, nameSeq);
            expectLessThan (lum (stemText), lum (seqText) * 0.4);
            expectGreaterThan ((lum (stemText) + 0.05) / (nameStem + 0.05), 4.0);   // dim, still readable
        }

        beginTest ("The light ring ends at the value and the pointer points at it");
        for (float zoom : { 1.0f, 1.5f, 2.0f })
            for (float d : { 38.0f, 72.0f, 150.0f })
                for (float v : { 0.0f, 0.1f, 0.35f, 0.5f, 0.8f, 1.0f })
                {
                    const float a0 = -0.75f * juce::MathConstants<float>::pi, a1 = -a0, a = a0 + v * (a1 - a0);
                    const int px = juce::roundToInt (d * zoom);
                    auto draw = [&] (float from, float angle)
                    {
                        juce::Image img (juce::Image::ARGB, px, px, true);
                        juce::Graphics g (img);
                        g.addTransform (juce::AffineTransform::scale (zoom));
                        parts::drawKnob (g, { d * 0.5f, d * 0.5f }, d, a0, a1, from, angle, parts::KnobLight::cyan, false);
                        return img;
                    };
                    const auto lit = draw (a0, a), dark = draw (a, a);
                    // ring: compare with the same knob unlit, all the way round
                    int wrong = 0, seen = 0;
                    for (float q = 0.02f; q < 1.0f; q += 0.01f)
                    {
                        if (std::abs (q - v) < 0.035f) continue;
                        const float at = a0 + q * (a1 - a0);
                        float diff = 0.0f;
                        for (float rr = 0.37f; rr < 0.44f; rr += 0.01f)
                        {
                            const auto p = juce::Point<float> ((float) px * 0.5f, (float) px * 0.5f).getPointOnCircumference (rr * (float) px, at).toInt();
                            diff = juce::jmax (diff, lit.getPixelAt (p.x, p.y).getBrightness() - dark.getPixelAt (p.x, p.y).getBrightness());
                        }
                        ++seen;
                        const bool shouldBeLit = q < v;
                        if (! shouldBeLit && diff > 0.03f) ++wrong;       // light past the value would be a lie
                        if (shouldBeLit && diff > 0.03f) --seen;          // (his ring has dark gaps between segments, so count lit ones apart)
                    }
                    expectEquals (wrong, 0, "ring lit past the value");
                    if (v > 0.05f) expectLessThan (seen, 98 - (int) (v * 45.0f), "ring not lit up to the value");
                    // pointer: brightest direction half way out
                    float best = -1.0f, bestAngle = 0.0f;
                    for (float t = -3.14f; t < 3.14f; t += 0.02f)
                    {
                        float s = 0.0f;
                        for (float rr = 0.20f; rr < 0.27f; rr += 0.01f)
                        {
                            const auto p = juce::Point<float> ((float) px * 0.5f, (float) px * 0.5f).getPointOnCircumference (rr * (float) px, t).toInt();
                            const auto c = dark.getPixelAt (p.x, p.y);
                            s += c.getBrightness() * c.getSaturation();
                        }
                        if (s > best) { best = s; bestAngle = t; }
                    }
                    expectWithinAbsoluteError (bestAngle, a, d < 50.0f ? 0.20f : 0.12f, "pointer off at " + juce::String (v));
                }
    }
};
static PartsArtTests partsArtTests;
