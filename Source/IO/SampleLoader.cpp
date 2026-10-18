#include "SampleLoader.h"

namespace hem
{
SampleLoader::SampleLoader (HybridEngine& e) : engine (e)
{
    formats.registerBasicFormats();
    for (auto& g : generation) g.store (0);
}

SampleLoader::~SampleLoader()
{
    alive->store (false);
    pool.removeAllJobs (true, 10000);
}

SampleData::Ptr SampleLoader::decode (juce::AudioFormatManager& fm, const juce::File& file, juce::String& error)
{
    std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (file));
    if (reader == nullptr)
    {
        error = "Unsupported or unreadable audio file: " + file.getFileName();
        return nullptr;
    }

    const auto maxFrames = (juce::int64) (kMaxSeconds * reader->sampleRate);
    if (reader->lengthInSamples <= 0 || reader->lengthInSamples > maxFrames)
    {
        error = "File is empty or longer than 15 minutes: " + file.getFileName();
        return nullptr;
    }

    const int channels = (int) juce::jlimit (1u, 2u, reader->numChannels);
    const int frames = (int) reader->lengthInSamples;

    juce::AudioBuffer<float> audio (channels, frames);
    if (! reader->read (&audio, 0, frames, 0, true, channels > 1))
    {
        error = "Read failed: " + file.getFileName();
        return nullptr;
    }

    return new SampleData (std::move (audio), reader->sampleRate, file);
}

void SampleLoader::loadIntoLane (int lane, const juce::File& file, Callback onDone)
{
    JUCE_ASSERT_MESSAGE_THREAD
    if (! juce::isPositiveAndBelow (lane, kNumLanes))
        return;

    const auto gen = ++generation[(size_t) lane];
    auto flag = alive;

    pool.addJob ([this, lane, file, gen, flag, onDone = std::move (onDone)]
    {
        juce::String error;
        auto sample = decode (formats, file, error);

        juce::MessageManager::callAsync ([this, lane, gen, flag, sample, error, onDone, file]
        {
            if (! flag->load())
                return;
            if (generation[(size_t) lane].load() != gen)
                return; // superseded by a newer request for this lane

            if (sample != nullptr)
                engine.setLaneSample (lane, sample);

            if (onDone)
                onDone (lane, sample != nullptr, sample != nullptr ? file.getFileName() : error);
        });
    });
}

void SampleLoader::clearLane (int lane)
{
    JUCE_ASSERT_MESSAGE_THREAD
    ++generation[(size_t) lane];
    engine.setLaneSample (lane, nullptr);
}
} // namespace hem
