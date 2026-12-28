#include "WavExporter.h"
#include "StreamingExport.h"
#include "IO/PickedFile.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace hem
{
namespace { constexpr int kRenderBlock = 1024; }

//==============================================================================
OfflineRenderer::OfflineRenderer (HybridEngine& live, ExportOptions o) : options (std::move (o))
{
    JUCE_ASSERT_MESSAGE_THREAD
    offline.setNonRealtime (true);   // before the state copy: modules skip monitoring-only resources
    offline.copyStateFrom (live);
    offline.getAPVTS().getParameter (pid::play)->setValueNotifyingHost (1.0f);
    lengthSamples = computeLengthSamples (offline, options);
    tailSamples = (juce::int64) std::llround (juce::jmax (0.0, options.tailSeconds) * options.sampleRate);
}

juce::int64 OfflineRenderer::computeLengthSamples (HybridEngine& engine, const ExportOptions& o)
{
    auto& apvts = engine.getAPVTS();
    const double bpm = apvts.getRawParameterValue (pid::bpm)->load();
    const double barsLength = (double) juce::jmax (1, o.bars) * 16.0 * HybridEngine::stepLengthSamples (o.sampleRate, bpm);

    if (! o.lengthFromStems)
        return (juce::int64) std::ceil (barsLength);

    double longest = 0.0;
    for (int lane = 0; lane < kNumLanes; ++lane)
    {
        if (apvts.getRawParameterValue (pid::laneMode (lane))->load() < 0.5f)
            continue;
        auto s = engine.getLaneSample (lane);
        if (s == nullptr || s->isEmpty())
            continue;
        const double semis = apvts.getRawParameterValue (pid::laneTune (lane))->load();
        const double ratio = std::exp2 (semis / 12.0) * s->getSourceRate() / o.sampleRate;
        longest = juce::jmax (longest, (double) s->getNumFrames() / ratio + HybridEngine::kSequencerPreRoll);
    }
    return (juce::int64) std::ceil (longest > 0.0 ? longest : barsLength);
}

bool OfflineRenderer::render (std::function<void (double)> progress, std::function<bool()> shouldCancel, juce::String& error)
{
    if (options.bitDepth != 16 && options.bitDepth != 24 && options.bitDepth != 32)
    {
        error = "Unsupported bit depth.";
        return false;
    }

    offline.setNonRealtime (true);
    offline.prepareToPlay (options.sampleRate, kRenderBlock);
    offline.setOfflineTriggerLimit (lengthSamples);

    const juce::int64 latency = offline.getTotalLatency();   // limiter + rack modules
    const juce::int64 outputLength = lengthSamples + tailSamples;
    const juce::int64 totalToProcess = outputLength + latency;

    auto target = options.file.withFileExtension (".wav");
    juce::TemporaryFile temp (target);

    std::unique_ptr<juce::AudioFormatWriter> writer;
    {
        auto fos = std::make_unique<juce::FileOutputStream> (temp.getFile());
        if (! fos->openedOk())
        {
            error = "Cannot write to " + target.getFullPathName();
            return false;
        }
        std::unique_ptr<juce::OutputStream> stream (std::move (fos));

        using SF = juce::AudioFormatWriterOptions::SampleFormat;
        const auto opts = juce::AudioFormatWriterOptions{}
                              .withSampleRate (options.sampleRate)
                              .withNumChannels (2)
                              .withBitsPerSample (options.bitDepth)
                              .withSampleFormat (options.bitDepth == 32 ? SF::floatingPoint : SF::integral);

        juce::WavAudioFormat wav;
        writer = wav.createWriterFor (stream, opts);
        if (writer == nullptr)
        {
            error = "WAV writer rejected " + juce::String (options.bitDepth) + "-bit @ " + juce::String (options.sampleRate) + " Hz.";
            return false;
        }
    }

    juce::AudioBuffer<float> block (2, kRenderBlock);
    juce::MidiBuffer noMidi;
    juce::Random rng (0x48454D);   // deterministic TPDF dither for 16-bit
    const float lsb = 1.0f / 32768.0f;

    juce::int64 processed = 0;
    while (processed < totalToProcess)
    {
        if (shouldCancel && shouldCancel())
        {
            writer.reset();
            temp.deleteTemporaryFile();
            error = "Export cancelled.";
            return false;
        }

        const int n = (int) juce::jmin ((juce::int64) kRenderBlock, totalToProcess - processed);
        block.setSize (2, n, false, false, true);
        offline.processBlock (block, noMidi);

        // drop the limiter's lookahead latency from the head of the file
        const juce::int64 skip = juce::jlimit ((juce::int64) 0, (juce::int64) n, latency - processed);
        const int writeStart = (int) skip;
        const int writeCount = n - writeStart;

        if (writeCount > 0)
        {
            if (options.bitDepth == 16)
                for (int ch = 0; ch < 2; ++ch)
                {
                    auto* d = block.getWritePointer (ch, writeStart);
                    for (int i = 0; i < writeCount; ++i)
                        d[i] += (rng.nextFloat() - rng.nextFloat()) * lsb;
                }

            if (! writer->writeFromAudioSampleBuffer (block, writeStart, writeCount))
            {
                error = "Disk write failed.";
                writer.reset();
                temp.deleteTemporaryFile();
                return false;
            }
        }

        processed += n;
        if (progress)
            progress ((double) processed / (double) totalToProcess);
    }

    writer.reset(); // flush + close before the atomic replace
    if (! temp.overwriteTargetFileWithTemporary())
    {
        error = "Could not move the rendered file into place.";
        return false;
    }
    return true;
}

//==============================================================================
WavExportJob::WavExportJob (HybridEngine& live, ExportOptions o, std::function<void (bool, juce::String)> onFinished)
    : WavExportJob (live, o, o.streaming ? streaming::renderOptions (live, o) : o, std::move (onFinished))
{
}

WavExportJob::WavExportJob (HybridEngine& live, ExportOptions o, ExportOptions render, std::function<void (bool, juce::String)> onFinished)
    : juce::ThreadWithProgressWindow ("Exporting " + o.file.getFileName(), true, true, 10000, "Cancel"),
      renderer (live, render), options (o), finished (std::move (onFinished))
{
    if (o.streaming) streamingRender = render.file;
}

void WavExportJob::run()
{
    juce::String error;
    const double share = options.streaming ? 0.7 : 1.0;
    ok = renderer.render ([this, share] (double p) { setProgress (p * share); },
                          [this] { return threadShouldExit(); },
                          error);
    const auto rendered = options.file.withFileExtension (".wav");
    StreamingResult result;
    if (options.streaming)
    {
        ok = ok && streaming::finish (streamingRender, rendered, result, error,
                                      [this] (double p) { setProgress (0.7 + 0.3 * p); }, [this] { return threadShouldExit(); });
        streamingRender.deleteFile();
    }
    if (ok && options.deliverTo.isWellFormed())
    {
        if (io::deliverToChosenUrl (rendered, options.deliverTo))
            rendered.deleteFile();
        else
        {
            ok = false;
            error = "Rendered, but could not write to the chosen location.";
        }
    }
    message = ok ? "Exported " + (options.deliverTo.isWellFormed() ? options.deliverTo.getFileName() : rendered.getFileName()) : error;
    if (ok && options.streaming)
    {
        message << "  -  " << result.shortReport();
        details = result.report();
    }
}

void WavExportJob::threadComplete (bool userPressedCancel)
{
    if (userPressedCancel)
    {
        ok = false;
        message = "Export cancelled.";
    }
    if (ok && details.isNotEmpty())
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon, "Streaming export finished", details);
    if (finished)
        finished (ok, message);
    delete this;
}

bool WavExportJob::hasLoadedStem (HybridEngine& live)
{
    for (int lane = 0; lane < kNumLanes; ++lane)
    {
        auto sample = live.getLaneSample (lane);
        if (sample != nullptr && ! sample->isEmpty()
            && live.getAPVTS().getRawParameterValue (pid::laneMode (lane))->load() > 0.5f)
            return true;
    }
    return false;
}

namespace
{
/** The STREAMING switch at the top of the export window, with one line that says what it does. */
struct StreamingSwitch final : public juce::Component
{
    explicit StreamingSwitch (double songRate) : rate (songRate)
    {
        setName ("For Spotify, Apple, Amazon and the rest");
        button.setClickingTogglesState (true);
        button.setTooltip ("For Spotify, Apple, Amazon and the rest: sets the finished song to -14 LUFS with true peak at -2 dBTP or lower");
        addAndMakeVisible (button);
        note.setJustificationType (juce::Justification::centredLeft);
        note.setMinimumHorizontalScale (0.8f);
        addAndMakeVisible (note);
        button.onClick = [this] { refresh(); };
        refresh();
        setSize (280, 34);
    }
    void resized() override
    {
        auto r = getLocalBounds();
        button.setBounds (r.removeFromLeft (112).reduced (0, 1));
        note.setBounds (r.withTrimmedLeft (6));
    }
    bool isOn() const { return button.getToggleState(); }

    void refresh()
    {
        const bool on = isOn();
        note.setText (on ? "-14 LUFS, peak -2 dBTP, 24-bit" : "OFF: normal export", juce::dontSendNotification);
        if (bits == nullptr) return;
        if (on)
        {
            bitsBefore = bits->getSelectedItemIndex(); rateBefore = rateBox->getSelectedItemIndex(); lengthBefore = length->getSelectedItemIndex();
            bits->setSelectedItemIndex (1, juce::dontSendNotification);
            rateBox->setText (juce::String (juce::roundToInt (rate > 0.0 ? rate : rateBox->getText().getDoubleValue())), juce::dontSendNotification);
            if (rate > 0.0) length->setSelectedItemIndex (1, juce::dontSendNotification);
        }
        else
        {
            bits->setSelectedItemIndex (bitsBefore, juce::dontSendNotification);
            rateBox->setSelectedItemIndex (rateBefore, juce::dontSendNotification);
            length->setSelectedItemIndex (lengthBefore, juce::dontSendNotification);
        }
        bits->setEnabled (! on);
        rateBox->setEnabled (! on || rate <= 0.0);     // the song's own rate; a drum pattern has none, so there you choose
        length->setEnabled (! on || rate <= 0.0);
    }

    juce::TextButton button { "STREAMING" };
    juce::Label note;
    juce::ComboBox* bits = nullptr; juce::ComboBox* rateBox = nullptr; juce::ComboBox* length = nullptr;
    double rate = 0.0;             // 0 = no stem loaded
    int bitsBefore = 1, rateBefore = 1, lengthBefore = 0;
};
} // namespace

void WavExportJob::showExportDialog (HybridEngine& live, std::function<void (bool, juce::String)> onFinished)
{
    JUCE_ASSERT_MESSAGE_THREAD
    auto* aw = new juce::AlertWindow ("Export WAV", "Offline render of the master bus.", juce::MessageBoxIconType::NoIcon);
    auto sw = std::make_shared<StreamingSwitch> (streaming::songSampleRate (live, 0.0));
    aw->addCustomComponent (sw.get());
    aw->addComboBox ("bits", { "16-bit PCM (TPDF dither)", "24-bit PCM", "32-bit float" }, "Format");
    aw->getComboBoxComponent ("bits")->setSelectedItemIndex (1);
    aw->addComboBox ("rate", { "44100", "48000", "88200", "96000" }, "Sample rate");
    aw->getComboBoxComponent ("rate")->setSelectedItemIndex (1);
    aw->addComboBox ("length", { "Pattern bars", "Longest stem" }, "Length");
    aw->getComboBoxComponent ("length")->setSelectedItemIndex (hasLoadedStem (live) ? 1 : 0);
    aw->addTextEditor ("bars", "2", "Bars (pattern mode)");
    aw->addComboBox ("tail", { "No tail", "1 s", "2 s", "4 s" }, "Tail");
    sw->bits = aw->getComboBoxComponent ("bits");
    sw->rateBox = aw->getComboBoxComponent ("rate");
    sw->length = aw->getComboBoxComponent ("length");
    aw->addButton ("Export", 1, juce::KeyPress (juce::KeyPress::returnKey));
    aw->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    aw->enterModalState (true, juce::ModalCallbackFunction::create ([aw, sw, &live, onFinished] (int result)
    {
        std::unique_ptr<juce::AlertWindow> owner (aw);
        if (result != 1)
            return;

        ExportOptions o;
        o.streaming = sw->isOn();
        const int bitsIdx = aw->getComboBoxComponent ("bits")->getSelectedItemIndex();
        o.bitDepth = bitsIdx == 0 ? 16 : (bitsIdx == 1 ? 24 : 32);
        o.sampleRate = aw->getComboBoxComponent ("rate")->getText().getDoubleValue();
        o.lengthFromStems = aw->getComboBoxComponent ("length")->getSelectedItemIndex() == 1;
        o.bars = juce::jlimit (1, 512, aw->getTextEditorContents ("bars").getIntValue());
        static constexpr double tails[] = { 0.0, 1.0, 2.0, 4.0 };
        o.tailSeconds = tails[juce::jlimit (0, 3, aw->getComboBoxComponent ("tail")->getSelectedItemIndex())];

        static std::unique_ptr<juce::FileChooser> chooser;
        const auto startDir = io::workFolder ("Exports");
        chooser = std::make_unique<juce::FileChooser> ("Export WAV", startDir.getChildFile ("HEM Export.wav"), "*.wav");
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                  | juce::FileBrowserComponent::warnAboutOverwriting,
                              [o, &live, onFinished] (const juce::FileChooser& fc) mutable
        {
           #if JUCE_ANDROID
            if (! io::chooserHasResult (fc))
                return;
            o.deliverTo = fc.getURLResult();
            auto name = juce::File::createLegalFileName (o.deliverTo.getFileName().upToLastOccurrenceOf (".", false, false));
            o.file = io::workFolder ("Exports").getChildFile ((name.isEmpty() ? juce::String ("HEM Export") : name) + ".wav");
           #else
            if (fc.getResult() == juce::File())
                return;
            o.file = fc.getResult();
           #endif
            (new WavExportJob (live, o, onFinished))->launch();
        });
    }), false);
}
} // namespace hem
