#pragma once

#include "Engine/BeatForge/BeatForgePattern.h"
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <atomic>
#include <functional>
#include <memory>

/**
    ASK CLAUDE for BEAT FORGE - bring your own key.

    Every user pastes their OWN Claude API key. It is stored only on that device (Windows: encrypted
    with the Windows account's DPAPI key; phone: in the app's private storage), is never part of the
    installer and is sent only to api.anthropic.com. Each request is billed to the key's owner.

    Claude writes notes (JSON); Beat Forge's own synths play them. No audio model, nothing to license.
*/
namespace hem::ai
{
inline constexpr const char* kEndpoint = "https://api.anthropic.com/v1/messages";
inline constexpr const char* kKeysPage = "https://platform.claude.com";

enum Model { sonnet = 0, opus = 1 };
juce::String modelId (int model);     // API model string
juce::String modelName (int model);   // for the UI
/** Estimated USD cost of one request (list prices; the monthly API credits of a Max plan are spent first). */
double estimateCost (int model, int inputTokens, int outputTokens);

/** Key, model choice and a running cost counter, in a settings file next to the app's other settings. */
class AiSettings
{
public:
    AiSettings();
    explicit AiSettings (const juce::File& file);   // tests: a private settings file
    ~AiSettings();

    bool hasKey() const;
    juce::String getKey() const;
    void setKey (const juce::String&);     // empty = forget the key
    juce::String keyHint() const;          // "sk-ant-...AbCd" for display; never the whole key

    int getModel() const;
    void setModel (int);

    struct Usage { juce::String month; int requests = 0; double dollars = 0.0; juce::int64 inputTokens = 0, outputTokens = 0; };
    Usage getUsage() const;                // this calendar month
    void addUsage (int model, int inputTokens, int outputTokens);

    /** How the key is stored on this device (shown in the dialog). */
    static juce::String storageDescription();

private:
    std::unique_ptr<juce::PropertiesFile> props;
};

//==============================================================================
struct Request
{
    juce::String userText;           // what the user typed ("dark outlaw country, sparse")
    juce::String genre, key, scale;  // current Beat Forge settings, as words
    int bars = 4;
    double bpm = 120.0;
    float density = 0.55f;
    const beatforge::Pattern* current = nullptr;   // non-null: send it so Claude edits instead of starting over
    std::array<bool, beatforge::kTracks> locked {};
    int model = sonnet;
};

struct Reply
{
    bool ok = false;
    juce::String error;              // plain words for the status line
    beatforge::Pattern pattern;
    double bpm = 0.0;                // 0 = not given
    std::array<int, beatforge::kTracks> sound {};   // sound type index per melodic track, -1 = not given
    juce::String chords;
    int inputTokens = 0, outputTokens = 0;
};

juce::String systemPrompt();
juce::String buildUserMessage (const Request&);
/** Messages API request body (JSON text). */
juce::String buildRequestBody (const Request&);
/** Current pattern as the same compact JSON Claude answers with. */
juce::String patternToJson (const beatforge::Pattern&);

/** Unwraps the API envelope (status + body) and parses the musical JSON inside. */
void parseApiResponse (int httpStatus, const juce::String& body, Reply&);
/** Parses Claude's JSON (tolerates text around it). False + reply.error when unusable. */
bool parsePatternJson (const juce::String& text, int defaultBars, Reply&);

//==============================================================================
/** One request on a worker thread. finished() is called on the message thread (unless cancelled). */
class Job final : private juce::Thread
{
public:
    /** onMessageThread = false calls finished() on the worker thread (tests). */
    Job (Request, juce::String apiKey, std::function<void (std::unique_ptr<Reply>)> finished, juce::String endpoint = kEndpoint,
         bool onMessageThread = true);
    ~Job() override;   // cancels and waits (bounded)

    void start() { startThread(); }
    bool isRunning() const { return isThreadRunning(); }

private:
    void run() override;

    Request request;
    beatforge::Pattern currentCopy;   // the request points here (the UI's pattern may change meanwhile)
    juce::String key, endpoint;
    std::function<void (std::unique_ptr<Reply>)> finished;
    bool deliverOnMessageThread = true;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>> (true);
    std::atomic<juce::WebInputStream*> stream { nullptr };
};
} // namespace hem::ai
