#if defined (_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
 #include <wincrypt.h>
 #include <dpapi.h>
 #if defined (_MSC_VER)
  #pragma comment (lib, "crypt32.lib")
 #endif
#endif

#include "AiComposer.h"

namespace hem::ai
{
using namespace beatforge;

juce::String modelId (int model)   { return model == opus ? "claude-opus-5-5" : "claude-sonnet-5-5"; }
juce::String modelName (int model) { return model == opus ? "Claude Opus 5.5" : "Claude Sonnet 5.5"; }

double estimateCost (int model, int inputTokens, int outputTokens)
{
    // USD per million tokens (platform.claude.com pricing, October 2026)
    const double in = model == opus ? 4.0 : 2.0, out = model == opus ? 20.0 : 10.0;
    return (inputTokens * in + outputTokens * out) / 1.0e6;
}

//==============================================================================
namespace
{
    juce::String protectKey (const juce::String& plain)
    {
        if (plain.isEmpty()) return {};
       #if defined (_WIN32)
        const auto utf8 = plain.toStdString();
        DATA_BLOB in { (DWORD) utf8.size(), (BYTE*) const_cast<char*> (utf8.data()) }, out {};
        if (CryptProtectData (&in, L"HEM Beat Forge", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        {
            juce::MemoryBlock mb (out.pbData, out.cbData);
            LocalFree (out.pbData);
            return "dpapi:" + mb.toBase64Encoding();
        }
        return {};
       #else
        return "local:" + juce::Base64::toBase64 (plain);   // app-private storage (only this app can read it)
       #endif
    }

    juce::String unprotectKey (const juce::String& stored)
    {
       #if defined (_WIN32)
        if (stored.startsWith ("dpapi:"))
        {
            juce::MemoryBlock mb;
            if (! mb.fromBase64Encoding (stored.fromFirstOccurrenceOf ("dpapi:", false, false))) return {};
            DATA_BLOB in { (DWORD) mb.getSize(), (BYTE*) mb.getData() }, out {};
            if (! CryptUnprotectData (&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
            juce::String s = juce::String::fromUTF8 ((const char*) out.pbData, (int) out.cbData);
            SecureZeroMemory (out.pbData, out.cbData);
            LocalFree (out.pbData);
            return s;
        }
       #endif
        if (stored.startsWith ("local:"))
        {
            juce::MemoryOutputStream mo;
            if (juce::Base64::convertFromBase64 (mo, stored.fromFirstOccurrenceOf ("local:", false, false)))
                return mo.toString();
        }
        return {};
    }

    juce::String thisMonth() { return juce::Time::getCurrentTime().formatted ("%Y-%m"); }
}

AiSettings::AiSettings()
{
    juce::PropertiesFile::Options o;
    o.applicationName = "HybridStudio2-AI";
    o.folderName = "Hybrid Elite Mafia";   // next to HybridStudio2.settings, kept across upgrades
    o.filenameSuffix = ".settings";
    o.osxLibrarySubFolder = "Application Support";
    o.millisecondsBeforeSaving = 0;
    props = std::make_unique<juce::PropertiesFile> (o);
}

AiSettings::AiSettings (const juce::File& file)
{
    props = std::make_unique<juce::PropertiesFile> (file, juce::PropertiesFile::Options());
}

AiSettings::~AiSettings() { if (props != nullptr) props->saveIfNeeded(); }

bool AiSettings::hasKey() const { return getKey().isNotEmpty(); }
juce::String AiSettings::getKey() const { return unprotectKey (props->getValue ("apiKey")); }

void AiSettings::setKey (const juce::String& k)
{
    const auto t = k.trim();
    if (t.isEmpty()) props->removeValue ("apiKey");
    else props->setValue ("apiKey", protectKey (t));
    props->saveIfNeeded();
}

juce::String AiSettings::keyHint() const
{
    const auto k = getKey();
    if (k.isEmpty()) return "no key";
    return k.substring (0, juce::jmin (7, k.length())) + "..." + k.getLastCharacters (4);
}

int AiSettings::getModel() const { return juce::jlimit (0, 1, props->getIntValue ("model", sonnet)); }
void AiSettings::setModel (int m) { props->setValue ("model", juce::jlimit (0, 1, m)); props->saveIfNeeded(); }

AiSettings::Usage AiSettings::getUsage() const
{
    Usage u;
    u.month = thisMonth();
    if (props->getValue ("usageMonth") != u.month) return u;
    u.requests = props->getIntValue ("usageRequests");
    u.dollars = props->getDoubleValue ("usageDollars");
    u.inputTokens = props->getValue ("usageIn").getLargeIntValue();
    u.outputTokens = props->getValue ("usageOut").getLargeIntValue();
    return u;
}

void AiSettings::addUsage (int model, int inputTokens, int outputTokens)
{
    auto u = getUsage();
    ++u.requests;
    u.dollars += estimateCost (model, inputTokens, outputTokens);
    u.inputTokens += inputTokens;
    u.outputTokens += outputTokens;
    props->setValue ("usageMonth", u.month);
    props->setValue ("usageRequests", u.requests);
    props->setValue ("usageDollars", u.dollars);
    props->setValue ("usageIn", juce::String (u.inputTokens));
    props->setValue ("usageOut", juce::String (u.outputTokens));
    props->saveIfNeeded();
}

juce::String AiSettings::storageDescription()
{
   #if defined (_WIN32)
    return "Saved on this PC only, encrypted with your Windows account (DPAPI).";
   #else
    return "Saved on this device only, in the app's private storage.";
   #endif
}

//==============================================================================
juce::String systemPrompt()
{
    return R"(You are a music producer writing parts for BEAT FORGE, a synthesizer beat maker. Reply with ONE JSON object and nothing else.

Format:
{"bpm": 60-200, "bars": 1|2|4|8, "chords": "Am | F | C | G",
 "sounds": {"bass": "808|Reese|Pluck|Upright", "keys": "E-Piano|Bell|Organ|Guitar", "lead": "Saw|Square|Supersaw|Flute", "pad": "Warm|Strings|Choir|Glass"},
 "tracks": {"kick": [[start, length, pitch, velocity], ...], "snare": [...], "hats": [...], "perc": [...], "bass": [...], "keys": [...], "lead": [...], "pad": [...]}}

Time is in 16th-note steps from the start of the loop, from 0 up to (not including) bars*16. One bar = 16 steps, one beat = 4 steps. Fractions are allowed (0.5 = a 32nd note, 1.333 = a triplet). length is in steps. velocity is 1-127.
Drum pitches - kick track: 36 (31-43 retunes it); snare track: 38 snare, 39 clap, 37 rim, 40 snare+clap; hats track: 42 closed, 44 pedal, 46 open; perc track: 45 / 47 / 50 low / mid / high tom, 49 crash, 54 tambourine, 56 cowbell, 70 shaker, 75 clave.
Melodic pitches are MIDI note numbers: bass 28-55, keys and pad 48-84 (a chord = several notes with the same start), lead 55-91.
Rules: stay in the given key unless the request says otherwise; lock the bass rhythm to the kick; make the loop repeat seamlessly; give a track [] when the style does not use it; at most 200 notes per track; if a current beat is given, change what the request asks for and keep the rest.)";
}

namespace
{
    juce::var notesVar (const TrackNotes& tn)
    {
        juce::Array<juce::var> arr;
        for (int i = 0; i < tn.count; ++i)
        {
            const auto& n = tn.notes[(size_t) i];
            arr.add (juce::Array<juce::var> { std::round (n.start * 1000.0f) / 1000.0f, std::round (n.length * 1000.0f) / 1000.0f,
                                              (int) n.pitch, (int) n.velocity });
        }
        return arr;
    }
}

juce::String patternToJson (const Pattern& p)
{
    auto* tracks = new juce::DynamicObject();
    for (int t = 0; t < kTracks; ++t)
        tracks->setProperty (trackKey (t), notesVar (p.tracks[(size_t) t]));
    auto* root = new juce::DynamicObject();
    root->setProperty ("bars", p.bars);
    root->setProperty ("tracks", juce::var (tracks));
    return juce::JSON::toString (juce::var (root), true);
}

juce::String buildUserMessage (const Request& r)
{
    juce::String m;
    m << "Write a " << r.genre << " instrumental loop.\n"
      << "Key: " << r.key << " " << r.scale << ". Bars: " << r.bars << " (" << r.bars * 16 << " steps). Tempo: "
      << juce::String (juce::roundToInt (r.bpm)) << " BPM. Density: " << juce::roundToInt (r.density * 100.0f) << "%.\n";
    if (r.userText.trim().isNotEmpty())
        m << "Request: " << r.userText.trim() << "\n";
    juce::StringArray locked;
    for (int t = 0; t < kTracks; ++t)
        if (r.locked[(size_t) t]) locked.add (trackKey (t));
    if (! locked.isEmpty())
        m << "These tracks are locked and will be kept as they are, so return them unchanged or empty: " << locked.joinIntoString (", ") << "\n";
    if (r.current != nullptr && ! r.current->isEmpty())
        m << "Current beat (edit it):\n" << patternToJson (*r.current) << "\n";
    return m;
}

juce::String buildRequestBody (const Request& r)
{
    auto* msg = new juce::DynamicObject();
    msg->setProperty ("role", "user");
    msg->setProperty ("content", buildUserMessage (r));
    auto* body = new juce::DynamicObject();
    body->setProperty ("model", modelId (r.model));
    body->setProperty ("max_tokens", 16000);
    body->setProperty ("system", systemPrompt());
    body->setProperty ("messages", juce::Array<juce::var> { juce::var (msg) });
    return juce::JSON::toString (juce::var (body), true);
}

//==============================================================================
bool parsePatternJson (const juce::String& text, int defaultBars, Reply& reply)
{
    const int a = text.indexOfChar ('{'), b = text.lastIndexOfChar ('}');
    if (a < 0 || b <= a)
    {
        reply.error = "Claude's answer had no beat in it. Try again or reword the request.";
        return false;
    }
    juce::var root;
    if (const auto res = juce::JSON::parse (text.substring (a, b + 1), root); res.failed() || ! root.isObject())
    {
        reply.error = "Claude's answer could not be read (" + res.getErrorMessage().upToFirstOccurrenceOf ("\n", false, false) + "). Try again.";
        return false;
    }

    reply.pattern.clear();
    int bars = (int) root.getProperty ("bars", defaultBars);
    bars = bars <= 1 ? 1 : (bars <= 2 ? 2 : (bars <= 4 ? 4 : 8));
    reply.pattern.bars = bars;
    const float steps = (float) reply.pattern.lengthSteps();
    reply.bpm = (double) root.getProperty ("bpm", 0.0);
    if (reply.bpm > 0.0) reply.bpm = juce::jlimit (40.0, 240.0, reply.bpm);
    reply.chords = root.getProperty ("chords", juce::var()).toString().substring (0, 200);

    reply.sound.fill (-1);
    if (const auto sounds = root.getProperty ("sounds", juce::var()); sounds.isObject())
        for (int t = bass; t <= pad; ++t)
        {
            const auto name = sounds.getProperty (trackKey (t), juce::var()).toString().trim();
            if (name.isNotEmpty())
                reply.sound[(size_t) t] = typeChoices (t).indexOf (name, true);
        }

    const auto tracks = root.getProperty ("tracks", juce::var());
    if (! tracks.isObject())
    {
        reply.error = "Claude's answer had no tracks in it. Try again.";
        return false;
    }
    int total = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto* arr = tracks.getProperty (trackKey (t), juce::var()).getArray();
        if (arr == nullptr) continue;
        auto& tn = reply.pattern.tracks[(size_t) t];
        for (const auto& item : *arr)
        {
            const auto* f = item.getArray();
            if (f == nullptr || f->size() < 3) continue;
            Note n;
            n.start = (float) (double) (*f)[0];
            n.length = (float) (double) (*f)[1];
            int pitch = (int) (*f)[2];
            const int vel = f->size() > 3 ? (int) (*f)[3] : 100;
            if (! std::isfinite (n.start) || ! std::isfinite (n.length) || n.start < 0.0f || n.start >= steps) continue;
            n.length = juce::jlimit (0.1f, steps, n.length);
            if (t == bass) while (pitch > 60) pitch -= 12;
            n.pitch = (unsigned char) juce::jlimit (0, 127, pitch);
            n.velocity = (unsigned char) juce::jlimit (1, 127, vel);
            if (tn.add (n)) ++total;
        }
        tn.sort();
    }
    if (total == 0)
    {
        reply.error = "Claude's answer had no notes in it. Try again.";
        return false;
    }
    return true;
}

void parseApiResponse (int status, const juce::String& body, Reply& reply)
{
    reply.ok = false;
    const auto root = juce::JSON::parse (body);
    juce::String apiMessage;
    if (const auto err = root.getProperty ("error", juce::var()); err.isObject())
        apiMessage = err.getProperty ("message", juce::var()).toString();

    if (status != 200)
    {
        switch (status)
        {
            case 0:   reply.error = "Could not reach Claude. Check the internet connection."; break;
            case 401: reply.error = "Claude rejected the API key. Open AI KEY and paste a current key."; break;
            case 403: reply.error = "This API key is not allowed to do that. Check the key in the Claude Console."; break;
            case 404: reply.error = "Model not found for this key. Try the other model in AI KEY."; break;
            case 429: reply.error = "Rate limit or credit limit reached. Wait a minute, or check the credits in the Claude Console."; break;
            case 529: case 503: reply.error = "Claude is busy right now. Try again in a minute."; break;
            default:  reply.error = "Claude error " + juce::String (status) + "."; break;
        }
        if (apiMessage.isNotEmpty()) reply.error << " (" << apiMessage.substring (0, 160) << ")";
        return;
    }

    if (const auto usage = root.getProperty ("usage", juce::var()); usage.isObject())
    {
        reply.inputTokens = (int) usage.getProperty ("input_tokens", 0);
        reply.outputTokens = (int) usage.getProperty ("output_tokens", 0);
    }

    juce::String text;
    if (const auto* content = root.getProperty ("content", juce::var()).getArray())
        for (const auto& block : *content)
            if (block.getProperty ("type", juce::var()).toString() == "text")
                text << block.getProperty ("text", juce::var()).toString();

    if (root.getProperty ("stop_reason", juce::var()).toString() == "max_tokens")
    {
        reply.error = "Claude's answer was cut off (too many notes). Try fewer bars or a sparser style.";
        return;
    }
    if (root.getProperty ("stop_reason", juce::var()).toString() == "refusal")
    {
        reply.error = "Claude declined this request. Reword it and try again.";
        return;
    }
    reply.ok = parsePatternJson (text, 4, reply);
}

//==============================================================================
Job::Job (Request r, juce::String apiKey, std::function<void (std::unique_ptr<Reply>)> done, juce::String url, bool onMessageThread)
    : juce::Thread ("HEM Ask Claude"), request (std::move (r)), key (std::move (apiKey)), endpoint (std::move (url)), finished (std::move (done)),
      deliverOnMessageThread (onMessageThread)
{
    if (request.current != nullptr) { currentCopy = *request.current; request.current = &currentCopy; }
}

Job::~Job()
{
    alive->store (false);
    signalThreadShouldExit();
    if (auto* s = stream.load()) s->cancel();
    stopThread (4000);
}

void Job::run()
{
    auto reply = std::make_unique<Reply>();
    {
        juce::WebInputStream ws (juce::URL (endpoint).withPOSTData (buildRequestBody (request)), true);
        ws.withExtraHeaders ("x-api-key: " + key + "\r\nanthropic-version: 2023-06-01\r\ncontent-type: application/json")
          .withConnectionTimeout (180000)
          .withCustomRequestCommand ("POST");
        stream.store (&ws);
        const bool connected = ! threadShouldExit() && ws.connect (nullptr);
        int status = connected ? ws.getStatusCode() : 0;
        const juce::String body = connected ? ws.readEntireStreamAsString() : juce::String();
        stream.store (nullptr);
        if (threadShouldExit()) return;
        if (connected && status == 0) status = 200;   // some platforms report no code on success
        parseApiResponse (status, body, *reply);
    }

    if (! deliverOnMessageThread)
    {
        if (finished) finished (std::move (reply));
        return;
    }
    auto flag = alive;
    auto cb = finished;
    auto* raw = reply.release();
    juce::MessageManager::callAsync ([flag, cb, raw]
    {
        std::unique_ptr<Reply> r (raw);
        if (flag->load() && cb) cb (std::move (r));
    });
}
} // namespace hem::ai
