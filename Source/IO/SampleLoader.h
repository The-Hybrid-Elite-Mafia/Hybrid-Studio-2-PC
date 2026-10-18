#pragma once

#include "Engine/HybridEngine.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <functional>
#include <memory>

namespace hem
{
/** Decodes audio files on a background ThreadPool and publishes the result to
    the engine on the message thread. The audio thread is never involved in I/O. */
class SampleLoader
{
public:
    static constexpr double kMaxSeconds = 15.0 * 60.0;   // per-file decode cap

    using Callback = std::function<void (int lane, bool ok, const juce::String& message)>;

    explicit SampleLoader (HybridEngine& engine);
    ~SampleLoader();

    /** Message thread. Later requests for the same lane supersede earlier ones. */
    void loadIntoLane (int lane, const juce::File& file, Callback onDone = {});
    void clearLane (int lane);

    juce::AudioFormatManager& getFormatManager() noexcept { return formats; }
    juce::String getWildcard() const { return formats.getWildcardForAllFormats(); }

    /** Synchronous decode, usable from any non-audio thread (also used by tests). */
    static SampleData::Ptr decode (juce::AudioFormatManager& formats, const juce::File& file, juce::String& error);

private:
    HybridEngine& engine;
    juce::AudioFormatManager formats;
    juce::ThreadPool pool { juce::ThreadPoolOptions{}.withThreadName ("HEM Loader").withNumberOfThreads (2) };
    std::array<std::atomic<juce::uint32>, kNumLanes> generation {};
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>> (true);

    JUCE_DECLARE_NON_COPYABLE (SampleLoader)
};
} // namespace hem
