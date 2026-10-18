#include "StemExport.h"
#include "WavExporter.h"
#include "IO/PickedFile.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace hem
{
namespace
{
    constexpr int kRenderBlock = 1024;

    std::unique_ptr<juce::AudioFormatWriter> makeWriter (const juce::File& f, double rate, int bits)
    {
        f.deleteFile();
        auto fos = std::make_unique<juce::FileOutputStream> (f);
        if (! fos->openedOk())
            return {};
        std::unique_ptr<juce::OutputStream> stream (std::move (fos));
        using SF = juce::AudioFormatWriterOptions::SampleFormat;
        const auto opts = juce::AudioFormatWriterOptions{}
                              .withSampleRate (rate)
                              .withNumChannels (2)
                              .withBitsPerSample (bits)
                              .withSampleFormat (bits == 32 ? SF::floatingPoint : SF::integral);
        juce::WavAudioFormat wav;
        return wav.createWriterFor (stream, opts);
    }

    juce::String legal (const juce::String& s) { return juce::File::createLegalFileName (s.trim()).substring (0, 80); }
}

//==============================================================================
juce::Array<juce::File> StemExportJob::render (HybridEngine& offline, const StemExportOptions& o, juce::String& error,
                                               std::function<void (double)> progress, std::function<bool()> cancel)
{
    juce::Array<juce::File> written;
    if (o.bitDepth != 16 && o.bitDepth != 24 && o.bitDepth != 32) { error = "Unsupported bit depth."; return {}; }

    // lanes that hold audio get a stem file
    std::array<bool, kNumLanes> stem {};
    int numStems = 0;
    for (int lane = 0; lane < kNumLanes; ++lane)
        if (auto s = offline.getLaneSample (lane); s != nullptr && ! s->isEmpty()) { stem[(size_t) lane] = true; ++numStems; }
    if (numStems == 0) { error = "Nothing to export: load audio into a lane first."; return {}; }

    ExportOptions lengthOpts;
    lengthOpts.sampleRate = o.sampleRate;
    lengthOpts.lengthFromStems = true;
    const juce::int64 length = OfflineRenderer::computeLengthSamples (offline, lengthOpts);

    offline.setNonRealtime (true);
    offline.prepareToPlay (o.sampleRate, kRenderBlock);
    offline.setOfflineTriggerLimit (length);
    const juce::int64 latMix = offline.getTotalLatency();
    const juce::int64 latStem = offline.getSunoFix().getActiveLatency();
    const juce::int64 total = length + juce::jmax (latMix, latStem);

    if (! o.folder.createDirectory()) { error = "Cannot create " + o.folder.getFullPathName(); return {}; }

    // writers: [0] = mix, then one per stem lane
    std::vector<std::unique_ptr<juce::AudioFormatWriter>> writers;
    std::vector<int> writerLane;   // -1 = mix
    auto open = [&] (const juce::File& f, int lane) -> bool
    {
        auto w = makeWriter (f, o.sampleRate, o.bitDepth);
        if (w == nullptr) { error = "Cannot write " + f.getFullPathName(); return false; }
        writers.push_back (std::move (w));
        writerLane.push_back (lane);
        written.add (f);
        return true;
    };
    const auto base = legal (o.baseName.isEmpty() ? juce::String ("HEM") : o.baseName);
    if (! open (o.folder.getChildFile (base + " - Mix (Suno Fix).wav"), -1)) return {};
    for (int lane = 0; lane < kNumLanes; ++lane)
        if (stem[(size_t) lane])
        {
            const auto name = "L" + juce::String (lane + 1).paddedLeft ('0', 2) + " - " + legal (o.laneNames[(size_t) lane]) + " (Suno Fix).wav";
            if (! open (o.folder.getChildFile (name), lane)) { writers.clear(); for (auto& f : written) f.deleteFile(); return {}; }
        }

    juce::AudioBuffer<float> block (2, kRenderBlock), tap (2 * kNumLanes, kRenderBlock), out (2, kRenderBlock);
    juce::MidiBuffer noMidi;
    juce::Random rng (0x48454D);
    const float lsb = 1.0f / 32768.0f;
    offline.setStemTap (&tap);

    auto fail = [&] (const juce::String& why)
    {
        offline.setStemTap (nullptr);
        writers.clear();
        for (auto& f : written) f.deleteFile();
        error = why;
        return juce::Array<juce::File>();
    };

    juce::int64 processed = 0;
    while (processed < total)
    {
        if (cancel && cancel()) return fail ("Export cancelled.");
        const int n = (int) juce::jmin ((juce::int64) kRenderBlock, total - processed);
        block.setSize (2, n, false, false, true);
        offline.processBlock (block, noMidi);

        for (size_t w = 0; w < writers.size(); ++w)
        {
            const int lane = writerLane[w];
            const juce::int64 lat = lane < 0 ? latMix : latStem;
            // keep output samples [lat, lat + length) of the processed stream
            const juce::int64 first = juce::jmax (processed, lat), last = juce::jmin (processed + n, lat + length);
            if (last <= first) continue;
            const int start = (int) (first - processed), count = (int) (last - first);
            out.setSize (2, count, false, false, true);
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* src = lane < 0 ? block.getReadPointer (ch, start) : tap.getReadPointer (2 * lane + ch, start);
                auto* d = out.getWritePointer (ch);
                juce::FloatVectorOperations::copy (d, src, count);
                if (o.bitDepth == 16)
                    for (int i = 0; i < count; ++i) d[i] += (rng.nextFloat() - rng.nextFloat()) * lsb;
            }
            if (! writers[w]->writeFromAudioSampleBuffer (out, 0, count))
                return fail ("Disk write failed.");
        }

        processed += n;
        if (progress) progress ((double) processed / (double) total);
    }

    offline.setStemTap (nullptr);
    writers.clear();   // flush + close
    return written;
}

//==============================================================================
StemExportJob::StemExportJob (HybridEngine& live, StemExportOptions o, std::function<void (bool, juce::String)> onFinished)
    : juce::ThreadWithProgressWindow ("Suno Fix - exporting mix + stems", true, true, 10000, "Cancel"),
      options (std::move (o)), finished (std::move (onFinished))
{
    JUCE_ASSERT_MESSAGE_THREAD
    offline.setNonRealtime (true);
    offline.copyStateFrom (live);
    offline.getAPVTS().getParameter (pid::play)->setValueNotifyingHost (1.0f);
    offline.getAPVTS().getParameter (pid::loop)->setValueNotifyingHost (0.0f);
}

void StemExportJob::run()
{
    juce::String error;
    const auto files = render (offline, options, error, [this] (double p) { setProgress (p); }, [this] { return threadShouldExit(); });
    ok = ! files.isEmpty();
    if (! ok) { message = error; return; }

    if (options.deliverZip.isWellFormed())   // Android: one .zip into the document the user picked
    {
        setStatusMessage ("Zipping...");
        juce::ZipFile::Builder zip;
        for (auto& f : files) zip.addFile (f, 6);
        juce::TemporaryFile tmp (".zip");
        bool zipped = false;
        {
            juce::FileOutputStream os (tmp.getFile());
            zipped = os.openedOk() && zip.writeToStream (os, nullptr);
            os.flush();
        }
        ok = zipped && io::deliverToChosenUrl (tmp.getFile(), options.deliverZip);
        options.folder.deleteRecursively();
        message = ok ? "Exported " + juce::String (files.size()) + " files to " + options.deliverZip.getFileName()
                     : juce::String ("Rendered, but could not write the .zip to the chosen location.");
        return;
    }
    message = "Exported the mix + " + juce::String (files.size() - 1) + " stems to " + options.folder.getFullPathName();
}

void StemExportJob::threadComplete (bool userPressedCancel)
{
    if (userPressedCancel) { ok = false; message = "Export cancelled."; }
    if (finished) finished (ok, message);
    delete this;
}

void StemExportJob::showDialog (HybridEngine& live, std::array<juce::String, kNumLanes> laneNames,
                                std::function<void (bool, juce::String)> onFinished)
{
    JUCE_ASSERT_MESSAGE_THREAD
    auto* aw = new juce::AlertWindow ("Suno Fix - Export All",
                                      "Writes the master mix plus every loaded lane as its own WAV.\n"
                                      "Stems are the cleaned lanes (after SUNO FIX, before fader / pan / mute).",
                                      juce::MessageBoxIconType::NoIcon);
    aw->addComboBox ("bits", { "16-bit PCM (TPDF dither)", "24-bit PCM", "32-bit float" }, "Format");
    aw->getComboBoxComponent ("bits")->setSelectedItemIndex (1);
    aw->addComboBox ("rate", { "44100", "48000", "88200", "96000" }, "Sample rate");
    aw->getComboBoxComponent ("rate")->setSelectedItemIndex (1);
    aw->addTextEditor ("name", "HEM", "Name");
    aw->addButton ("Export", 1, juce::KeyPress (juce::KeyPress::returnKey));
    aw->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    aw->enterModalState (true, juce::ModalCallbackFunction::create ([aw, &live, laneNames, onFinished] (int result)
    {
        std::unique_ptr<juce::AlertWindow> owner (aw);
        if (result != 1)
            return;
        StemExportOptions o;
        const int b = aw->getComboBoxComponent ("bits")->getSelectedItemIndex();
        o.bitDepth = b == 0 ? 16 : (b == 1 ? 24 : 32);
        o.sampleRate = aw->getComboBoxComponent ("rate")->getText().getDoubleValue();
        o.baseName = aw->getTextEditorContents ("name").trim();
        o.laneNames = laneNames;

        static std::unique_ptr<juce::FileChooser> chooser;
       #if JUCE_ANDROID
        chooser = std::make_unique<juce::FileChooser> ("Save the mix + stems (.zip)", juce::File(), "*.zip");
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                              [o, &live, onFinished] (const juce::FileChooser& fc) mutable
        {
            if (! io::chooserHasResult (fc))
                return;
            o.deliverZip = fc.getURLResult();
            o.folder = io::workFolder ("Exports").getChildFile ("SunoFix-" + juce::String (juce::Time::currentTimeMillis()));
            (new StemExportJob (live, o, onFinished))->launch();
        });
       #else
        chooser = std::make_unique<juce::FileChooser> ("Choose a folder for the mix + stems", io::workFolder ("Exports"));
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                              [o, &live, onFinished] (const juce::FileChooser& fc) mutable
        {
            const auto dir = fc.getResult();
            if (dir == juce::File())
                return;
            o.folder = dir;
            (new StemExportJob (live, o, onFinished))->launch();
        });
       #endif
    }), false);
}
} // namespace hem
