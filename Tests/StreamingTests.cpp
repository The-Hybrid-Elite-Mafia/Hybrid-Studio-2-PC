#include "IO/StreamingExport.h"
#include "IO/SampleLoader.h"
#include <juce_audio_formats/juce_audio_formats.h>

using namespace hem;

/** STREAMING switch of the export window: -14 LUFS, true peak -2 dBTP or lower, never more than 3 dB of limiting. */
class StreamingTests final : public juce::UnitTest
{
public:
    StreamingTests() : juce::UnitTest ("Streaming export", "HEM") {}

    using Buffer = juce::AudioBuffer<float>;
    static constexpr double fs = 44100.0;

    static Buffer make (double seconds, double rate, std::function<double (double t, int ch)> f)
    {
        Buffer b (2, (int) (seconds * rate));
        for (int c = 0; c < 2; ++c) for (int i = 0; i < b.getNumSamples(); ++i) b.setSample (c, i, (float) f (i / rate, c));
        return b;
    }
    static double tone (double t, double hz) { return std::sin (juce::MathConstants<double>::twoPi * hz * t); }
    /** a steady little song: bass, mid and high tones with a beat */
    static double music (double t, int c)
    {
        const double beat = 0.6 + 0.4 * std::exp (-6.0 * std::fmod (t, 0.5));
        return beat * (0.5 * tone (t, 98.0) + 0.3 * tone (t, 440.0 + 3.0 * c) + 0.2 * tone (t, 2500.0 + 7.0 * c));
    }
    static void write (const juce::File& f, const Buffer& b, double rate)
    {
        f.deleteFile();
        std::unique_ptr<juce::OutputStream> os (f.createOutputStream().release());
        juce::WavAudioFormat wav;
        auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (rate).withNumChannels (2).withBitsPerSample (32)
                                             .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
        w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
    }
    static Buffer read (const juce::File& f, double* rate = nullptr, int* bits = nullptr)
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatReader> r (wav.createReaderFor (f.createInputStream().release(), true));
        if (r == nullptr) return {};
        Buffer b ((int) r->numChannels, (int) r->lengthInSamples);
        r->read (&b, 0, b.getNumSamples(), 0, true, true);
        if (rate != nullptr) *rate = r->sampleRate;
        if (bits != nullptr) *bits = (int) r->bitsPerSample;
        return b;
    }

    void runTest() override
    {
        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("hem_streaming_test");
        dir.deleteRecursively();
        dir.createDirectory();
        const auto in = dir.getChildFile ("in.wav"), out = dir.getChildFile ("out.wav");

        beginTest ("Meter: the EBU reference tones, the gates, and a peak between samples");
        for (double rate : { 44100.0, 48000.0, 96000.0 })
        {
            auto run = [&] (std::function<double (double, int)> f, double sec) { ProgramMeter m (rate); auto b = make (sec, rate, f); m.process (b.getReadPointer (0), b.getReadPointer (1), b.getNumSamples()); return m; };
            const double a23 = std::pow (10.0, -23.0 / 20.0), a36 = std::pow (10.0, -36.0 / 20.0), a72 = std::pow (10.0, -72.0 / 20.0);
            expectWithinAbsoluteError (run ([&] (double t, int) { return a23 * tone (t, 1000.0); }, 20.0).lufs(), -23.0, 0.1);              // Tech 3341 case 1
            expectWithinAbsoluteError (run ([&] (double t, int) { return (t < 10.0 || t >= 40.0 ? a36 : a23) * tone (t, 1000.0); }, 50.0).lufs(), -23.0, 0.1);   // case 3
            expectWithinAbsoluteError (run ([&] (double t, int) { return (t < 5.0 ? a72 : a23) * tone (t, 1000.0); }, 25.0).lufs(), -23.0, 0.1);
            // a quarter-rate sine whose samples all miss the top by 3 dB
            expectWithinAbsoluteError (run ([&] (double t, int) { return 0.5 * std::sin (juce::MathConstants<double>::halfPi * t * rate + juce::MathConstants<double>::pi / 4.0); }, 1.0).truePeakDb(), -6.02, 0.15);
        }

        const auto finishIt = [&] (const Buffer& b, double rate, StreamingResult& r, juce::String& e) { write (in, b, rate); out.deleteFile(); return streaming::finish (in, out, r, e); };
        const auto checkFile = [&] (const StreamingResult& r, const Buffer& b, double rate)
        {
            double l = 0.0, p = 0.0, fileRate = 0.0; int bits = 0;
            expect (streaming::measure (out, l, p));
            expectEquals (l, r.lufs); expectEquals (p, r.truePeakDb);           // the numbers shown are the file's own
            expectLessOrEqual (p, -2.0);
            expectLessOrEqual (r.limiterDb, 3.0);
            const auto back = read (out, &fileRate, &bits);
            expectEquals (bits, 24); expectEquals (fileRate, rate); expectEquals (back.getNumChannels(), 2); expectEquals (back.getNumSamples(), b.getNumSamples());
            return back;
        };

        beginTest ("Too loud: only turned down, nothing else is touched");
        {
            auto b = make (12.0, fs, [] (double t, int c) { return 0.95 * std::tanh (3.0 * music (t, c)); });
            StreamingResult r; juce::String e;
            expect (finishIt (b, fs, r, e), e);
            const auto back = checkFile (r, b, fs);
            expectWithinAbsoluteError (r.lufs, -14.0, 0.1);
            expectLessThan (r.gainDb, -3.0);
            expectEquals (r.limiterDb, 0.0);
            const double g = std::pow (10.0, r.gainDb / 20.0); double worst = 0.0;
            for (int i = 0; i < b.getNumSamples(); ++i) worst = juce::jmax (worst, std::abs (back.getSample (0, i) - g * b.getSample (0, i)));
            expectLessThan (worst, 3.0e-7);                                     // 24-bit rounding only
            expect (r.report().contains ("turned down") && r.report().contains ("not needed"));
        }

        beginTest ("Too quiet: turned up; limiter only as much as needed, at 44.1, 48 and 96 kHz");
        for (double rate : { 44100.0, 48000.0, 96000.0 })
        {
            auto b = make (10.0, rate, [] (double t, int c) { return 0.02 * std::tanh (1.5 * music (t, c)); });
            StreamingResult r; juce::String e;
            expect (finishIt (b, rate, r, e), e);
            checkFile (r, b, rate);
            expectWithinAbsoluteError (r.lufs, -14.0, 0.1);
            expectGreaterThan (r.gainDb, 6.0);
            expect (! r.quieterThanTarget);
        }
        {
            // needs a little limiting: a few hits 2 dB over the line
            auto b = make (12.0, fs, [] (double t, int c) { return 0.05 * std::tanh (1.2 * music (t, c)) + 0.075 * std::exp (-60.0 * std::fmod (t, 2.0)) * tone (t, 180.0); });
            StreamingResult r; juce::String e;
            expect (finishIt (b, fs, r, e), e);
            checkFile (r, b, fs);
            logMessage ("hits: " + r.report().replace ("\n", " | "));
            expectWithinAbsoluteError (r.lufs, -14.0, 0.5);
            expectGreaterThan (r.limiterDb, 0.0);
            expect (! r.quieterThanTarget);
        }

        beginTest ("Very dynamic: stops at 3 dB of limiting, comes out quieter and says why");
        {
            auto b = make (12.0, fs, [] (double t, int c) { return 0.01 * music (t, c) + 0.9 * std::exp (-200.0 * std::fmod (t, 3.0)) * tone (t, 1200.0); });
            StreamingResult r; juce::String e;
            expect (finishIt (b, fs, r, e), e);
            checkFile (r, b, fs);
            logMessage ("dynamic: " + r.report().replace ("\n", " | "));
            expectLessThan (r.lufs, -14.5);
            expectGreaterThan (r.limiterDb, 2.7);
            expect (r.quieterThanTarget);
            expect (r.report().contains ("quieter than -14 LUFS") && r.report().contains ("stopped at 3 dB"));
        }

        beginTest ("The reason never names less than the 3 dB it stopped at");
        {
            StreamingResult r;
            r.quieterThanTarget = true; r.limiterDb = 3.0;
            r.limiterNeededDb = 2.5;  expect (r.report().contains ("would take more than 3 dB of limiting"), r.report());
            r.limiterNeededDb = 18.6; expect (r.report().contains ("would take at least 18.6 dB of limiting"), r.report());
            r.quieterThanTarget = false; expect (! r.report().contains ("would take"));
        }

        beginTest ("Silent, nearly silent, too short, broken: says so, writes nothing, leaves an old file alone");
        {
            const juce::String old ("an older file");
            const auto refuse = [&] (const Buffer& b, const juce::String& word)
            {
                write (in, b, fs); out.replaceWithText (old);
                StreamingResult r; juce::String e;
                expect (! streaming::finish (in, out, r, e));
                expect (e.contains (word), e);
                expectEquals (out.loadFileAsString(), old);
            };
            refuse (make (5.0, fs, [] (double, int) { return 0.0; }), "silent");
            refuse (make (5.0, fs, [] (double t, int) { return 1.0e-5 * tone (t, 500.0); }), "almost silent");
            refuse (make (0.3, fs, [] (double t, int) { return 0.5 * tone (t, 500.0); }), "too short");
            refuse (make (2.0, fs, [] (double t, int) { return t > 1.0 ? std::numeric_limits<double>::quiet_NaN() : 0.1; }), "can't be measured");
            expectEquals (dir.getNumberOfChildFiles (juce::File::findFiles), 2);   // no left-over temporary files
        }

        beginTest ("Cancel removes everything");
        {
            write (in, make (5.0, fs, music), fs); out.deleteFile();
            for (int stopAt : { 10, 70, 125 })                                  // while measuring, writing, and checking the finished file
            {
                StreamingResult r; juce::String e; int calls = 0;
                expect (! streaming::finish (in, out, r, e, {}, [&] { return ++calls > stopAt; }));
                expectEquals (e, juce::String ("Export cancelled."));
                expectEquals (dir.getNumberOfChildFiles (juce::File::findFiles), 1);
            }
        }

        beginTest ("From the engine: whole song at the song's own rate; the switch never changes the normal render");
        {
            HybridEngine live;
            auto stem = make (7.0, 44100.0, music), shorter = make (3.0, 48000.0, music);
            const auto put = [&] (int lane, Buffer& b, double rate)
            {
                write (in, b, rate);
                juce::AudioFormatManager fm; fm.registerBasicFormats(); juce::String e;
                auto s = SampleLoader::decode (fm, in, e);
                expect (s != nullptr, e);
                live.setLaneSample (lane, s);
                live.getAPVTS().getParameter (pid::laneMode (lane))->setValueNotifyingHost (1.0f);
            };
            expectEquals (streaming::songSampleRate (live, 0.0), 0.0);
            put (0, shorter, 48000.0); put (1, stem, 44100.0);
            expectEquals (streaming::songSampleRate (live, 48000.0), 44100.0);

            ExportOptions o;
            o.file = dir.getChildFile ("off.wav"); o.bitDepth = 24; o.sampleRate = 48000.0; o.lengthFromStems = true;
            juce::String e;
            { OfflineRenderer x (live, o); expect (x.render ({}, {}, e), e); }
            juce::MemoryBlock off, on;
            o.file.loadFileAsData (off);
            o.streaming = true;
            { OfflineRenderer x (live, o); expect (x.render ({}, {}, e), e); }
            o.file.loadFileAsData (on);
            expect (off == on);

            o.bitDepth = 16; o.lengthFromStems = false;                         // whatever the window said, streaming takes the whole song
            const auto ro = streaming::renderOptions (live, o);
            expectEquals (ro.sampleRate, 44100.0); expectEquals (ro.bitDepth, 32); expect (ro.lengthFromStems);
            OfflineRenderer x (live, ro);
            expect (x.render ({}, {}, e), e);
            StreamingResult r;
            expect (streaming::finish (ro.file, out, r, e), e);
            ro.file.deleteFile();
            expectWithinAbsoluteError (r.lufs, -14.0, 0.5);
            expectWithinAbsoluteError (r.seconds, 7.0, 0.1);
            double rate = 0.0; read (out, &rate); expectEquals (rate, 44100.0);
        }
        dir.deleteRecursively();
    }
};
static StreamingTests streamingTests;
