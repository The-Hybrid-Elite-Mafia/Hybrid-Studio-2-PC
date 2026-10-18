// SONG FORGE (ACE-Step client) tests. The reply fixtures below were produced by ACE-Step 1.5's own
// response code (acestep/api/http/query_result_service.py, commit ca1e85f), so the parser is
// checked against what the real server sends, not against a guess.
#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "IO/AceStepClient.h"
#include "Engine/SongForgeParams.h"
#include "Engine/HybridEngine.h"

namespace hem
{
namespace
{
    const char* kRunning = R"({"data": [{"task_id": "TASK-1", "result": "[{\"file\": \"\", \"wave\": \"\", \"status\": 0, \"create_time\": 1760400000, \"env\": \"development\", \"prompt\": \"\", \"lyrics\": \"\", \"metas\": {}, \"progress\": 0.4, \"stage\": \"diffusion\", \"error\": null}]", "status": 0, "progress_text": "Generating: step 3/8"}], "code": 200, "error": null, "timestamp": 1760400000000, "extra": null})";
    const char* kDone = R"({"data": [{"task_id": "TASK-1", "result": "[{\"file\": \"/v1/audio?path=C%3A%5CACE-Step-1.5%5C.cache%5Cacestep%5Ctmp%5Capi_audio%5Ca1b2.wav\", \"wave\": \"\", \"status\": 1, \"create_time\": 1760400000, \"env\": \"development\", \"prompt\": \"dark outlaw country\", \"lyrics\": \"[Verse]\\nline\", \"metas\": {\"bpm\": 92, \"duration\": 30.0, \"genres\": \"country\", \"keyscale\": \"A minor\", \"timesignature\": \"4\"}}, {\"file\": \"/v1/audio?path=C%3A%5CACE-Step-1.5%5C.cache%5Cacestep%5Ctmp%5Capi_audio%5Cc3d4.wav\", \"wave\": \"\", \"status\": 1, \"create_time\": 1760400000, \"env\": \"development\", \"prompt\": \"dark outlaw country\", \"lyrics\": \"[Verse]\\nline\", \"metas\": {\"bpm\": 92, \"duration\": 30.0, \"genres\": \"country\", \"keyscale\": \"A minor\", \"timesignature\": \"4\"}}]", "status": 1, "progress_text": "done"}], "code": 200, "error": null, "timestamp": 1760400000000, "extra": null})";
    const char* kFailed = R"({"data": [{"task_id": "TASK-1", "result": "[{\"file\": \"\", \"wave\": \"\", \"status\": 2, \"create_time\": 1760400000, \"env\": \"development\", \"prompt\": \"\", \"lyrics\": \"\", \"metas\": {}, \"progress\": 0.1, \"stage\": \"failed\", \"error\": \"CUDA out of memory\"}]", "status": 2, "progress_text": ""}], "code": 200, "error": null, "timestamp": 1760400000000, "extra": null})";
    const char* kUnknown = R"({"data": [{"task_id": "NOPE", "result": "[]", "status": 0}], "code": 200, "error": null, "timestamp": 1760400000000, "extra": null})";
    const char* kRelease = R"({"data": {"task_id": "TASK-1", "status": "queued", "queue_position": 1}, "code": 200, "error": null, "timestamp": 1760400000000, "extra": null})";
    const char* kHealth = R"({"data": {"status": "ok", "service": "ACE-Step API", "version": "1.0"}, "code": 200, "error": null, "timestamp": 1760400000000, "extra": null})";

    juce::MemoryBlock testWav (double seconds, double hz)
    {
        juce::AudioBuffer<float> b (2, (int) (seconds * 48000.0));
        for (int i = 0; i < b.getNumSamples(); ++i)
            for (int c = 0; c < 2; ++c)
                b.setSample (c, i, 0.25f * (float) std::sin (juce::MathConstants<double>::twoPi * hz * i / 48000.0));
        juce::MemoryBlock mb;
        {
            std::unique_ptr<juce::OutputStream> os (new juce::MemoryOutputStream (mb, false));
            juce::WavAudioFormat wav;
            auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (48000.0).withNumChannels (2).withBitsPerSample (16));
            w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
        }
        return mb;
    }

    /** Stand-in for ACE-Step's server: answers each route the way the real one does. */
    class FakeAceStep final : public juce::Thread
    {
    public:
        FakeAceStep (int runningPolls, bool fail, juce::String requireKey = {})
            : juce::Thread ("fake ace-step"), polls (runningPolls), failing (fail), key (std::move (requireKey))
        {
            for (int p = 47511; p < 47611 && port == 0; ++p)
                if (server.createListener (p, "127.0.0.1")) port = p;
            wav = testWav (1.0, 220.0);
            startThread();
        }
        ~FakeAceStep() override { signalThreadShouldExit(); server.close(); stopThread (4000); }

        void run() override
        {
            while (! threadShouldExit())
            {
                std::unique_ptr<juce::StreamingSocket> c (server.waitForNextConnection());
                if (c == nullptr) return;
                const auto req = readRequest (*c);
                if (req.isEmpty()) continue;
                const auto line = req.upToFirstOccurrenceOf ("\r\n", false, false);
                const auto method = line.upToFirstOccurrenceOf (" ", false, false);
                const auto path = line.fromFirstOccurrenceOf (" ", false, false).upToFirstOccurrenceOf (" ", false, false);
                const auto body = req.fromFirstOccurrenceOf ("\r\n\r\n", false, false);
                {
                    const juce::ScopedLock sl (lock);
                    log.add (method + " " + path);
                    if (path == "/release_task") { releaseBody = body; releaseHeaders = req.upToFirstOccurrenceOf ("\r\n\r\n", false, false); }
                }
                if (key.isNotEmpty() && ! req.containsIgnoreCase ("authorization: bearer " + key) && path != "/health")
                {
                    reply (*c, 401, "application/json", R"({"detail":"Invalid API key"})");
                    continue;
                }
                if (path == "/health") reply (*c, 200, "application/json", kHealth);
                else if (path == "/release_task") reply (*c, 200, "application/json", kRelease);
                else if (path == "/query_result")
                {
                    const bool done = ++queries > polls;
                    reply (*c, 200, "application/json", ! done ? kRunning : (failing ? kFailed : kDone));
                }
                else if (path.startsWith ("/v1/audio?path="))
                {
                    const juce::ScopedLock sl (lock);
                    audioPaths.add (juce::URL::removeEscapeChars (path.fromFirstOccurrenceOf ("path=", false, false)));
                    replyBinary (*c, wav);
                }
                else reply (*c, 404, "application/json", R"({"detail":"Not Found"})");
            }
        }

        juce::StringArray getLog() { const juce::ScopedLock sl (lock); return log; }

        juce::StreamingSocket server;
        int port = 0, polls;
        std::atomic<int> queries { 0 };
        bool failing;
        juce::String key;
        juce::MemoryBlock wav;
        juce::CriticalSection lock;
        juce::StringArray log, audioPaths;
        juce::String releaseBody, releaseHeaders;

    private:
        static juce::String readRequest (juce::StreamingSocket& c)
        {
            juce::MemoryBlock in;
            char buf[8192];
            int contentLength = -1;
            for (int guard = 0; guard < 200; ++guard)
            {
                if (c.waitUntilReady (true, 50) <= 0)
                {
                    if (headerDone (in) && complete (in, juce::jmax (0, contentLength))) break;
                    continue;
                }
                const int n = c.read (buf, sizeof (buf), false);
                if (n <= 0) break;
                in.append (buf, (size_t) n);
                const auto text = in.toString();
                if (contentLength < 0 && text.contains ("\r\n\r\n"))
                {
                    contentLength = 0;
                    for (auto& l : juce::StringArray::fromLines (text.upToFirstOccurrenceOf ("\r\n\r\n", false, false)))
                        if (l.startsWithIgnoreCase ("content-length:")) contentLength = l.fromFirstOccurrenceOf (":", false, false).trim().getIntValue();
                }
                if (contentLength >= 0 && complete (in, contentLength)) break;
            }
            return in.toString();
        }
        static bool headerDone (const juce::MemoryBlock& in) { return in.toString().contains ("\r\n\r\n"); }
        static bool complete (const juce::MemoryBlock& in, int len)
        {
            const auto t = in.toString();
            const int h = t.indexOf ("\r\n\r\n");
            return h >= 0 && (int) in.getSize() >= h + 4 + len;
        }
        static void reply (juce::StreamingSocket& c, int status, const char* type, const juce::String& body)
        {
            const auto b = body.toStdString();
            juce::String head;
            head << "HTTP/1.1 " << status << (status == 200 ? " OK" : " Error") << "\r\nContent-Type: " << type
                 << "\r\nContent-Length: " << (int) b.size() << "\r\nConnection: close\r\n\r\n";
            const auto all = head.toStdString() + b;
            c.write (all.data(), (int) all.size());
            juce::Thread::sleep (20);
            c.close();
        }
        static void replyBinary (juce::StreamingSocket& c, const juce::MemoryBlock& data)
        {
            juce::String head;
            head << "HTTP/1.1 200 OK\r\nContent-Type: audio/wav\r\nContent-Length: " << (int) data.getSize() << "\r\nConnection: close\r\n\r\n";
            const auto h = head.toStdString();
            c.write (h.data(), (int) h.size());
            c.write (data.getData(), (int) data.getSize());
            juce::Thread::sleep (20);
            c.close();
        }
    };

    struct Waiter
    {
        juce::WaitableEvent done;
        ace::Result result;
        juce::StringArray progress;
        juce::CriticalSection lock;
    };
}

//==============================================================================
class SongForgeTests final : public juce::UnitTest
{
public:
    SongForgeTests() : juce::UnitTest ("Song Forge", "HEM") {}

    void runTest() override
    {
        beginTest ("request body: what ACE-Step's /release_task expects");
        {
            ace::Request r;
            r.style = "  dark outlaw country, baritone  ";
            r.lyrics = "[Verse]\nline one";
            r.seconds = 95.0; r.bpm = 92; r.key = "A minor"; r.timeSignature = "4"; r.language = "en"; r.takes = 2; r.smart = true;
            const auto v = juce::JSON::parse (ace::buildReleaseBody (r));
            expectEquals (v["prompt"].toString(), juce::String ("dark outlaw country, baritone"));
            expectEquals (v["lyrics"].toString(), juce::String ("[Verse]\nline one"));
            expectEquals (v["audio_format"].toString(), juce::String ("wav"));
            expectEquals ((double) v["audio_duration"], 95.0);
            expectEquals ((int) v["bpm"], 92);
            expectEquals (v["key_scale"].toString(), juce::String ("A minor"));
            expectEquals (v["time_signature"].toString(), juce::String ("4"));
            expectEquals (v["vocal_language"].toString(), juce::String ("en"));
            expectEquals ((int) v["batch_size"], 2);
            expect ((bool) v["thinking"]);
            expect ((bool) v["use_random_seed"]);

            ace::Request auto_;
            auto_.style = "trap"; auto_.instrumental = true; auto_.lyrics = "ignored"; auto_.seconds = 2.0; auto_.takes = 9;
            const auto w = juce::JSON::parse (ace::buildReleaseBody (auto_));
            expectEquals (w["lyrics"].toString(), juce::String ("[Instrumental]"));
            expect (! w.hasProperty ("bpm"), "BPM 0 = let the model decide");
            expect (! w.hasProperty ("key_scale"));
            expect (! w.hasProperty ("time_signature"));
            expectEquals ((double) w["audio_duration"], 10.0);
            expectEquals ((int) w["batch_size"], 4);
            ace::Request empty; empty.style = "x";
            expectEquals (juce::JSON::parse (ace::buildReleaseBody (empty))["lyrics"].toString(), juce::String ("[Instrumental]"));
            ace::Request seeded; seeded.style = "x"; seeded.seed = 1234;
            const auto s = juce::JSON::parse (ace::buildReleaseBody (seeded));
            expect (! (bool) s["use_random_seed"]);
            expectEquals ((int) s["seed"], 1234);
        }

        beginTest ("replies from ACE-Step's own code are understood");
        {
            juce::String id, err;
            expect (ace::parseRelease (kRelease, id, err));
            expectEquals (id, juce::String ("TASK-1"));
            expect (! ace::parseRelease (R"({"data": null, "code": 500, "error": "queue full"})", id, err));
            expectEquals (err, juce::String ("queue full"));
            expect (! ace::parseRelease ("not json", id, err));

            auto p = ace::parseQuery (kRunning, "TASK-1");
            expectEquals (p.status, 0);
            expectEquals (p.progress, juce::String ("Generating: step 3/8"));
            expect (p.takes.isEmpty());

            p = ace::parseQuery (kDone, "TASK-1");
            expectEquals (p.status, 1);
            expectEquals (p.takes.size(), 2);
            expect (p.takes[0].url.startsWith ("/v1/audio?path="));
            expectEquals (p.takes[0].bpm, 92.0);
            expectEquals (p.takes[0].seconds, 30.0);
            expectEquals (p.takes[0].key, juce::String ("A minor"));
            expectEquals (p.takes[1].caption, juce::String ("dark outlaw country"));

            p = ace::parseQuery (kFailed, "TASK-1");
            expectEquals (p.status, 2);
            expectEquals (p.error, juce::String ("CUDA out of memory"));

            p = ace::parseQuery (kUnknown, "TASK-1");
            expectEquals (p.status, -1);
            p = ace::parseQuery ("garbage", "TASK-1");
            expectEquals (p.status, -1);

            expect (ace::errorFrom ({}, 0).contains ("not running"));
            expect (ace::errorFrom (R"({"detail":"Invalid API key"})", 401).contains ("Invalid API key"));
            expect (ace::errorFrom ({}, 403).contains ("API key"));
        }

        const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("hem-songforge-test");

        beginTest ("full run: release, poll, download every take");
        {
            folder.deleteRecursively();
            FakeAceStep fake (2, false);
            expect (fake.port > 0, "no free local port");
            Waiter w;
            ace::Request r; r.style = "dark outlaw country"; r.lyrics = "[Verse]\nline"; r.seconds = 30; r.takes = 2;
            {
                ace::Job job (r, "http://127.0.0.1:" + juce::String (fake.port) + "/", {}, folder,
                              [&w] (const juce::String& t) { const juce::ScopedLock sl (w.lock); w.progress.add (t); },
                              [&w] (ace::Result res) { w.result = std::move (res); w.done.signal(); }, false);
                job.start();
                expect (w.done.wait (60000), "no result within 60 s");
            }
            expect (w.result.ok, w.result.error);
            expectEquals (w.result.takes.size(), 2);
            for (auto& t : w.result.takes)
            {
                expect (t.file.existsAsFile(), t.file.getFullPathName());
                juce::AudioFormatManager fm; fm.registerBasicFormats();
                std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (t.file));
                expect (rd != nullptr, "take is a readable WAV");
                if (rd != nullptr) expectEquals ((int) rd->lengthInSamples, 48000);
            }
            expect (folder.getChildFile ("SF Take 1.wav").existsAsFile());
            expect (folder.getChildFile ("SF Take 2.wav").existsAsFile());
            expect (! folder.getChildFile ("SF Take 1.wav.part").exists(), "no half-written files left");
            expect (folder.getChildFile ("Song Forge request.txt").loadFileAsString().contains ("dark outlaw country"));
            const auto log = fake.getLog();
            expect (log.contains ("POST /release_task"));
            expectGreaterOrEqual (log.joinIntoString ("\n").indexOf ("POST /query_result"), 0);
            expectEquals (fake.audioPaths.size(), 2);
            expect (fake.audioPaths[0].contains ("api_audio"), "asked for the path ACE-Step gave: " + fake.audioPaths[0]);
            const auto body = juce::JSON::parse (fake.releaseBody);
            expectEquals (body["prompt"].toString(), juce::String ("dark outlaw country"));
            expect (fake.releaseHeaders.containsIgnoreCase ("content-type: application/json"));
            const juce::ScopedLock sl (w.lock);
            expect (w.progress.joinIntoString ("|").contains ("Generating: step 3/8"), "ACE-Step's progress line is shown");
        }

        beginTest ("ACE-Step says it failed: the reason reaches the user");
        {
            FakeAceStep fake (0, true);
            Waiter w;
            ace::Request r; r.style = "x";
            {
                ace::Job job (r, "http://127.0.0.1:" + juce::String (fake.port), {}, folder, {},
                              [&w] (ace::Result res) { w.result = std::move (res); w.done.signal(); }, false);
                job.start();
                expect (w.done.wait (30000));
            }
            expect (! w.result.ok);
            expectEquals (w.result.error, juce::String ("CUDA out of memory"));
        }

        beginTest ("API key: sent as Bearer; a wrong one is reported");
        {
            FakeAceStep fake (0, false, "sk-local-1");
            {
                Waiter w;
                ace::Request r; r.style = "x"; r.takes = 1;
                ace::Job job (r, "http://127.0.0.1:" + juce::String (fake.port), "sk-local-1", folder.getChildFile ("k"), {},
                              [&w] (ace::Result res) { w.result = std::move (res); w.done.signal(); }, false);
                job.start();
                expect (w.done.wait (30000));
                expect (w.result.ok, w.result.error);
            }
            {
                Waiter w;
                ace::Request r; r.style = "x";
                ace::Job job (r, "http://127.0.0.1:" + juce::String (fake.port), "wrong", folder.getChildFile ("k2"), {},
                              [&w] (ace::Result res) { w.result = std::move (res); w.done.signal(); }, false);
                job.start();
                expect (w.done.wait (30000));
                expect (! w.result.ok);
                expect (w.result.error.contains ("Invalid API key"), w.result.error);
            }
        }

        beginTest ("no server: a clear message, quickly");
        {
            Waiter w;
            ace::Request r; r.style = "x";
            const auto t0 = juce::Time::getMillisecondCounter();
            {
                ace::Job job (r, "http://127.0.0.1:1", {}, folder, {},
                              [&w] (ace::Result res) { w.result = std::move (res); w.done.signal(); }, false);
                job.start();
                expect (w.done.wait (30000));
            }
            expect (! w.result.ok);
            expect (w.result.error.contains ("not running"), w.result.error);
            expectLessThan ((int) (juce::Time::getMillisecondCounter() - t0), 20000);
        }

        beginTest ("cancel while ACE-Step is still working");
        {
            FakeAceStep fake (1000, false);
            Waiter w;
            ace::Request r; r.style = "x";
            {
                ace::Job job (r, "http://127.0.0.1:" + juce::String (fake.port), {}, folder.getChildFile ("c"), {},
                              [&w] (ace::Result res) { w.result = std::move (res); w.done.signal(); }, false);
                job.start();
                juce::Thread::sleep (2500);
                job.cancel();
                expect (w.done.wait (10000), "cancel returns");
            }
            expect (w.result.cancelled);
            expect (! folder.getChildFile ("c").getChildFile ("SF Take 1.wav").exists());
        }

        beginTest ("health light");
        {
            FakeAceStep fake (0, false);
            ace::HealthWatch h;
            h.setServer ("http://127.0.0.1:" + juce::String (fake.port), {});
            const int start = h.checks();
            for (int i = 0; i < 100 && (h.checks() < start + 2 || ! h.isUp()); ++i) juce::Thread::sleep (50);
            expect (h.isUp(), "running server = green");
            h.setServer ("http://127.0.0.1:1", {});
            const int c2 = h.checks();
            for (int i = 0; i < 120 && (h.checks() < c2 + 2 || h.isUp()); ++i) juce::Thread::sleep (50);
            expect (! h.isUp(), "nothing there = red");
        }

        beginTest ("settings are parameters (saved with the project, MIDI-learnable) and the text is in the state");
        {
            HybridEngine e;
            auto& ap = e.getAPVTS();
            for (auto* p : { songforge::id::seconds, songforge::id::bpm, songforge::id::key, songforge::id::timeSig,
                             songforge::id::language, songforge::id::takes, songforge::id::smart, songforge::id::instrumental })
                expect (ap.getRawParameterValue (p) != nullptr, p);
            expectEquals (ap.getRawParameterValue (songforge::id::seconds)->load(), 180.0f);
            expectEquals (ap.getRawParameterValue (songforge::id::takes)->load(), 2.0f);
            expectEquals (songforge::keyChoices().size(), 25);
            expectEquals (songforge::keyChoices()[19], juce::String ("A major"));
            ap.state.setProperty (songforge::kStyleProp, "gospel choir", nullptr);
            ap.state.setProperty (songforge::kLyricsProp, "[Chorus]\nhallelujah", nullptr);
            juce::MemoryBlock mb;
            e.getStateInformation (mb);
            HybridEngine e2;
            e2.setStateInformation (mb.getData(), (int) mb.getSize());
            expectEquals (e2.getAPVTS().state.getProperty (songforge::kStyleProp).toString(), juce::String ("gospel choir"));
            expectEquals (e2.getAPVTS().state.getProperty (songforge::kLyricsProp).toString(), juce::String ("[Chorus]\nhallelujah"));
        }
        folder.deleteRecursively();
    }
};

static SongForgeTests songForgeTests;
} // namespace hem
