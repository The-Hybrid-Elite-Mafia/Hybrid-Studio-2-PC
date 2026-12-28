#include "StreamingExport.h"
#include "Engine/LookaheadLimiter.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace hem
{
//==============================================================================
ProgramMeter::ProgramMeter (double fs)
{
    const double pi = juce::MathConstants<double>::pi;
    {
        const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
        const double K = std::tan (pi * f0 / fs), Vh = std::pow (10.0, G / 20.0), Vb = std::pow (Vh, 0.4996667741545416);
        const double a0 = 1.0 + K / Q + K * K;
        for (auto& s : shelf)
        {
            s.b0 = (Vh + Vb * K / Q + K * K) / a0; s.b1 = 2.0 * (K * K - Vh) / a0; s.b2 = (Vh - Vb * K / Q + K * K) / a0;
            s.a1 = 2.0 * (K * K - 1.0) / a0;       s.a2 = (1.0 - K / Q + K * K) / a0;
        }
    }
    {
        const double f0 = 38.13547087602444, Q = 0.5003270373238773;
        const double K = std::tan (pi * f0 / fs), a0 = 1.0 + K / Q + K * K;
        for (auto& h : rlb)
        {
            h.b0 = 1.0; h.b1 = -2.0; h.b2 = 1.0;
            h.a1 = 2.0 * (K * K - 1.0) / a0; h.a2 = (1.0 - K / Q + K * K) / a0;
        }
    }
    blockLength = juce::jmax (1, (int) std::lround (fs * 0.1));

    // windowed sinc, one row per tap so the phases run side by side; phase 0 is the sample itself
    auto bessel0 = [] (double x) { double s = 1.0, t = 1.0; for (int k = 1; k < 40; ++k) { t *= (x / (2.0 * k)) * (x / (2.0 * k)); s += t; } return s; };
    for (int p = 0; p < kPhases; ++p)
    {
        double sum = 0.0, row[kTaps];
        for (int k = 0; k < kTaps; ++k)
        {
            const double x = (double) (k - kTaps / 2) + (double) p / kPhases;
            const double r = x / (kTaps / 2);
            const double sinc = std::abs (x) < 1.0e-12 ? 1.0 : std::sin (pi * x) / (pi * x);
            row[k] = std::abs (r) >= 1.0 ? 0.0 : sinc * bessel0 (7.0 * std::sqrt (1.0 - r * r)) / bessel0 (7.0);
            sum += row[k];
        }
        for (int k = 0; k < kTaps; ++k) coef[k][p] = (float) (row[k] / sum);
    }
}

void ProgramMeter::process (const float* left, const float* right, int n)
{
    const float* in[2] { left, right };
    for (int i = 0; i < n; ++i)
    {
        position = (position + kTaps - 1) % kTaps;
        for (int c = 0; c < 2; ++c)
        {
            const float x = in[c][i];
            const double k = rlb[c].process (shelf[c].process ((double) x));
            energy += k * k;
            broken = broken || ! std::isfinite (x);

            history[c][position] = history[c][position + kTaps] = x;
            const float* h = history[c] + position;
            float y[kPhases] {};
            for (int t = 0; t < kTaps; ++t)
                for (int p = 0; p < kPhases; ++p)
                    y[p] += coef[t][p] * h[t];
            for (float v : y) peak = juce::jmax (peak, std::abs (v));
        }
        if (++filled >= blockLength)
        {
            hundredMs.push_back (energy / blockLength);
            energy = 0.0;
            filled = 0;
        }
    }
    total += n;
}

double ProgramMeter::lufs() const noexcept
{
    if (broken) return std::numeric_limits<double>::quiet_NaN();
    auto toLufs = [] (double power) { return power > 0.0 ? -0.691 + 10.0 * std::log10 (power) : -200.0; };
    auto gatedMean = [&] (double gate, double& mean)
    {
        double sum = 0.0;
        juce::int64 count = 0;
        for (size_t i = 3; i < hundredMs.size(); ++i)
        {
            const double p = 0.25 * (hundredMs[i] + hundredMs[i - 1] + hundredMs[i - 2] + hundredMs[i - 3]);
            if (toLufs (p) > gate) { sum += p; ++count; }
        }
        if (count == 0) return false;
        mean = sum / (double) count;
        return true;
    };
    double mean = 0.0;
    if (! gatedMean (-70.0, mean)) return -200.0;
    if (! gatedMean (juce::jmax (-70.0, toLufs (mean) - 10.0), mean)) return -200.0;
    return toLufs (mean);
}

double ProgramMeter::truePeakDb() const noexcept { return peak > 1.0e-10f ? 20.0 * std::log10 ((double) peak) : -200.0; }

//==============================================================================
namespace
{
constexpr int kBlock = 4096;

/** One run over the whole render: gain, optional limiter, optional file, and the meter at the end of the chain. */
struct Pass
{
    double gainDb = 0.0, ceilingDb = 0.0;
    bool limit = false;
    juce::AudioFormatWriter* writer = nullptr;
    double lufs = 0.0, truePeakDb = 0.0, limiterDb = 0.0;

    bool run (juce::AudioFormatReader& in, const std::function<bool()>& shouldCancel, const std::function<void (double)>& progress, juce::String& error)
    {
        ProgramMeter meter (in.sampleRate);
        LookaheadLimiter limiter;
        limiter.prepare (in.sampleRate, kBlock);
        limiter.setCeilingDb ((float) ceilingDb);
        const int latency = limit ? limiter.getLatencySamples() : 0;
        const auto length = in.lengthInSamples;
        const float gain = (float) std::pow (10.0, gainDb / 20.0);

        juce::AudioBuffer<float> block (2, kBlock);
        for (juce::int64 pos = 0; pos < length + latency; pos += kBlock)
        {
            if (shouldCancel && shouldCancel()) { error = "Export cancelled."; return false; }
            const int n = (int) juce::jmin ((juce::int64) kBlock, length + latency - pos);
            block.setSize (2, n, false, false, true);
            block.clear();
            if (pos < length && ! in.read (&block, 0, (int) juce::jmin ((juce::int64) n, length - pos), pos, true, true))
            {
                error = "Could not read the render back.";
                return false;
            }
            block.applyGain (gain);
            if (limit)
                limiterDb = juce::jmax (limiterDb, (double) limiter.process (block.getWritePointer (0), block.getWritePointer (1), n, false));
            const int skip = (int) juce::jlimit ((juce::int64) 0, (juce::int64) n, latency - pos);   // the limiter's delay
            if (n > skip)
            {
                meter.process (block.getReadPointer (0, skip), block.getReadPointer (1, skip), n - skip);
                if (writer != nullptr && ! writer->writeFromAudioSampleBuffer (block, skip, n - skip)) { error = "Disk write failed."; return false; }
            }
            if (progress) progress ((double) (pos + n) / (double) (length + latency));
        }
        lufs = meter.lufs();
        truePeakDb = meter.truePeakDb();
        return true;
    }
};

std::unique_ptr<juce::AudioFormatReader> open (const juce::File& f)
{
    juce::WavAudioFormat wav;
    auto in = f.createInputStream();
    return std::unique_ptr<juce::AudioFormatReader> (in != nullptr ? wav.createReaderFor (in.release(), true) : nullptr);
}
juce::String db (double v) { return juce::String (v, 1) + " dB"; }
/** A peak must never be shown lower than it is. */
double upToTenth (double v) { return std::ceil (v * 10.0 - 1.0e-6) / 10.0; }
} // namespace

bool streaming::measure (const juce::File& f, double& lufs, double& peak, std::function<bool()> cancel)
{
    auto in = open (f);
    juce::String error;
    Pass p;
    if (in == nullptr || ! p.run (*in, cancel, {}, error)) return false;
    lufs = p.lufs;
    peak = p.truePeakDb;
    return true;
}

double streaming::songSampleRate (HybridEngine& engine, double fallback)
{
    double longest = 0.0, rate = fallback;
    for (int lane = 0; lane < kNumLanes; ++lane)
    {
        const auto s = engine.getLaneSample (lane);
        if (s == nullptr || s->isEmpty() || engine.getAPVTS().getRawParameterValue (pid::laneMode (lane))->load() < 0.5f) continue;
        const double seconds = (double) s->getNumFrames() / s->getSourceRate();
        if (seconds > longest) { longest = seconds; rate = s->getSourceRate(); }
    }
    return rate >= 8000.0 && rate <= 192000.0 ? rate : fallback;
}

ExportOptions streaming::renderOptions (HybridEngine& engine, ExportOptions o)
{
    o.sampleRate = songSampleRate (engine, o.sampleRate);
    o.lengthFromStems = true;    // the whole song; without a stem the renderer uses the bars
    o.bitDepth = 32;             // float: nothing is rounded or cut off before the level is set
    o.file = juce::File::createTempFile (".wav");
    return o;
}

bool streaming::finish (const juce::File& render, const juce::File& target, StreamingResult& r, juce::String& error,
                        std::function<void (double)> progress, std::function<bool()> cancel)
{
    auto in = open (render);
    if (in == nullptr) { error = "Could not read the render back."; return false; }
    r = {};
    r.sampleRate = in->sampleRate;
    r.seconds = (double) in->lengthInSamples / in->sampleRate;

    double base = 0.0;
    const auto sub = [&] (double share) { return [&, share] (double p) { if (progress) progress (juce::jmin (1.0, base + share * p)); }; };

    // 1. the song as it is
    Pass source;
    if (! source.run (*in, cancel, sub (0.25), error)) return false;
    base = 0.25;
    r.sourceLufs = source.lufs;
    r.sourcePeakDb = source.truePeakDb;
    const juce::String nothing = " No file was written.";
    if (! std::isfinite (source.lufs) || ! std::isfinite (source.truePeakDb)) { error = "The sound has broken values in it and can't be measured." + nothing; return false; }
    if (source.truePeakDb <= -199.0) { error = "The song is silent, so its loudness can't be measured." + nothing; return false; }
    if (r.seconds < 0.4) { error = "The song is too short to measure. Loudness needs at least 0.4 seconds of sound." + nothing; return false; }
    if (source.lufs <= ProgramMeter::kNoLoudness) { error = "The song is almost silent (under -70 LUFS), so its loudness can't be measured." + nothing; return false; }

    // 2. how much to turn it, and whether the limiter is needed at all
    double gain = kTargetLufs - source.lufs, ceiling = kPeakDb - 0.05;
    r.limiterNeededDb = juce::jmax (0.0, source.truePeakDb + gain - kPeakDb);
    bool limit = source.truePeakDb + gain > kPeakDb - 0.01;
    bool capped = false;
    if (limit)
        for (int turn = 0; turn < 8; ++turn)
        {
            Pass p;
            p.gainDb = gain; p.ceilingDb = ceiling; p.limit = true;
            if (! p.run (*in, cancel, {}, error)) return false;
            base = juce::jmin (0.75, base + 0.08);
            if (progress) progress (base);
            const double over = p.limiterDb - kMaxLimitDb, miss = kTargetLufs - p.lufs;
            if (over > 0.0) { gain -= over + 0.005; capped = true; continue; }      // 3 dB is the most it may work
            if (std::abs (miss) < 0.03 || (capped && miss > 0.0)) break;
            gain += miss;
        }

    // 3. write it, then measure the finished file itself; a peak over the line lowers the ceiling and tries again
    target.getParentDirectory().createDirectory();
    juce::TemporaryFile temp (target);
    for (int attempt = 0; attempt < 6; ++attempt)
    {
        auto stream = std::make_unique<juce::FileOutputStream> (temp.getFile());
        if (! stream->openedOk() || ! stream->setPosition (0) || stream->truncate().failed()) { error = "Cannot write to " + target.getFullPathName(); return false; }
        std::unique_ptr<juce::OutputStream> out (std::move (stream));
        juce::WavAudioFormat wav;
        auto writer = wav.createWriterFor (out, juce::AudioFormatWriterOptions{}.withSampleRate (in->sampleRate).withNumChannels (2).withBitsPerSample (24)
                                                    .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::integral));
        if (writer == nullptr) { error = "WAV writer rejected 24-bit @ " + juce::String (in->sampleRate) + " Hz."; return false; }

        Pass p;
        p.gainDb = gain; p.ceilingDb = ceiling; p.limit = limit; p.writer = writer.get();
        if (! p.run (*in, cancel, sub (0.12), error)) return false;
        writer.reset();   // flush + close
        r.gainDb = gain;
        r.limiterDb = p.limiterDb;
        if (! measure (temp.getFile(), r.lufs, r.truePeakDb, cancel)) { error = cancel && cancel() ? "Export cancelled." : "Could not measure the finished file."; return false; }

        const double peakOver = r.truePeakDb - kPeakDb, limitOver = r.limiterDb - kMaxLimitDb;
        if (peakOver <= 0.0 && limitOver <= 0.0)
        {
            r.quieterThanTarget = r.lufs < kTargetLufs - kToleranceLu;
            if (! temp.overwriteTargetFileWithTemporary()) { error = "Could not move the finished file into place."; return false; }
            if (progress) progress (1.0);
            return true;
        }
        if (peakOver > 0.0) { ceiling -= peakOver + 0.02; limit = true; }
        gain -= juce::jmax (0.0, limitOver) + (limitOver > 0.0 ? 0.005 : 0.0);
    }
    error = "Could not hold the true peak under " + db (kPeakDb) + "." + nothing;
    return false;
}

//==============================================================================
juce::String StreamingResult::shortReport() const
{
    return juce::String (lufs, 1) + " LUFS, true peak " + juce::String (upToTenth (truePeakDb), 1) + " dBTP" + (quieterThanTarget ? " (quieter than -14)" : "");
}

juce::String StreamingResult::report() const
{
    const auto turned = std::abs (gainDb) < 0.05 ? juce::String ("not changed")
                                                 : (gainDb > 0.0 ? "turned up " : "turned down ") + db (std::abs (gainDb));
    juce::String t;
    t << "Measured from the finished file:\n\n"
      << "Loudness:  " << juce::String (lufs, 1) << " LUFS\n"
      << "True peak:  " << juce::String (upToTenth (truePeakDb), 1) << " dBTP\n"
      << "Level:  " << turned << "\n"
      << "Limiter:  " << (limiterDb < 0.05 ? juce::String ("not needed") : "worked up to " + db (limiterDb)) << "\n"
      << "File:  stereo, 24-bit, " << juce::String (juce::roundToInt (sampleRate)) << " Hz\n\n"
      << "Before:  " << juce::String (sourceLufs, 1) << " LUFS, true peak " << juce::String (upToTenth (sourcePeakDb), 1) << " dBTP";
    if (quieterThanTarget)
        t << "\n\nThis song came out quieter than -14 LUFS. Its loudest hits stand too far above the rest: reaching -14 would take "
          << (limiterNeededDb > streaming::kMaxLimitDb + 0.05 ? "at least " + db (limiterNeededDb) : juce::String ("more than 3 dB")) << " of limiting. I stopped at 3 dB so the song isn't crushed.";
    return t;
}
} // namespace hem
