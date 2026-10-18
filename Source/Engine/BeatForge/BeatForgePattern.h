#pragma once

#include "BeatForgeParams.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <memory>

namespace hem::beatforge
{
inline constexpr int kStepsPerBar = 16;            // 16th notes
inline constexpr int kMaxBars = 8;
inline constexpr int kMaxSteps = kStepsPerBar * kMaxBars;
inline constexpr int kMaxNotes = 512;              // per track

/** One note. Times are in 16th-note steps from the start of the pattern (fractions allowed:
    32nd rolls, triplets, humanize). Drum tracks use the pitch to pick the sound (GM-style numbers). */
struct Note
{
    float start = 0.0f;
    float length = 1.0f;
    unsigned char pitch = 60;
    unsigned char velocity = 100;   // 1..127
};

/** Drum sound numbers (General MIDI where one exists). */
namespace drum
{
    inline constexpr int kick = 36, rim = 37, snare = 38, clap = 39, snare2 = 40;
    inline constexpr int hatClosed = 42, hatPedal = 44, hatOpen = 46;
    inline constexpr int tomLow = 45, tomMid = 47, tomHigh = 50, crash = 49, tamb = 54, cowbell = 56, shaker = 70, clave = 75;
}

struct TrackNotes
{
    int count = 0;
    std::array<Note, kMaxNotes> notes {};

    void clear() noexcept { count = 0; }
    /** Adds a note (ignored when full); call sort() after a batch. */
    bool add (const Note& n) noexcept
    {
        if (count >= kMaxNotes) return false;
        notes[(size_t) count++] = n;
        return true;
    }
    void sort() noexcept
    {
        std::stable_sort (notes.begin(), notes.begin() + count, [] (const Note& a, const Note& b) { return a.start < b.start; });
    }
    void removeAt (int i) noexcept
    {
        if (i < 0 || i >= count) return;
        for (int k = i; k < count - 1; ++k) notes[(size_t) k] = notes[(size_t) k + 1];
        --count;
    }
};

/** A whole Beat Forge pattern: plain data, copied as a block between threads. */
struct Pattern
{
    int bars = 4;
    std::array<TrackNotes, kTracks> tracks {};

    int lengthSteps() const noexcept { return juce::jlimit (1, kMaxBars, bars) * kStepsPerBar; }
    bool isEmpty() const noexcept
    {
        for (auto& t : tracks) if (t.count > 0) return false;
        return true;
    }
    void clear() noexcept { for (auto& t : tracks) t.clear(); }
};

/**
    Lock-free single-writer / single-reader triple buffer. The writer (message thread) fills
    writeBuffer() and publishes; the reader (audio thread) calls update() once per block and reads
    read(). Neither side ever waits, allocates or sees a half-written object.
*/
template <class T>
class TripleBuffer
{
public:
    TripleBuffer() : slots (std::make_unique<T[]> (3)) {}

    T& writeBuffer() noexcept { return slots[(size_t) writeIdx]; }
    void publish() noexcept { writeIdx = middle.exchange (writeIdx | kDirty, std::memory_order_acq_rel) & kIndex; }

    /** Reader: true when a newer object was swapped in. */
    bool update() noexcept
    {
        if ((middle.load (std::memory_order_acquire) & kDirty) == 0)
            return false;
        readIdx = middle.exchange (readIdx, std::memory_order_acq_rel) & kIndex;
        return true;
    }
    const T& read() const noexcept { return slots[(size_t) readIdx]; }

private:
    static constexpr int kIndex = 3, kDirty = 4;
    std::unique_ptr<T[]> slots;
    std::atomic<int> middle { 1 };
    int writeIdx = 0, readIdx = 2;
};

/** Pattern <-> ValueTree (project files). Message thread. */
inline juce::ValueTree patternToTree (const Pattern& p)
{
    juce::ValueTree t ("BFPATTERN");
    t.setProperty ("bars", p.bars, nullptr);
    for (int tr = 0; tr < kTracks; ++tr)
    {
        juce::MemoryOutputStream out;
        const auto& tn = p.tracks[(size_t) tr];
        for (int i = 0; i < tn.count; ++i)
        {
            const auto& n = tn.notes[(size_t) i];
            out << juce::String (n.start, 4) << ',' << juce::String (n.length, 4) << ',' << (int) n.pitch << ',' << (int) n.velocity << ';';
        }
        t.setProperty (trackKey (tr), out.toString(), nullptr);
    }
    return t;
}

inline void patternFromTree (const juce::ValueTree& t, Pattern& p)
{
    p.clear();
    p.bars = juce::jlimit (1, kMaxBars, (int) t.getProperty ("bars", 4));
    for (int tr = 0; tr < kTracks; ++tr)
    {
        auto& tn = p.tracks[(size_t) tr];
        const auto items = juce::StringArray::fromTokens (t.getProperty (trackKey (tr)).toString(), ";", "");
        for (auto& it : items)
        {
            const auto f = juce::StringArray::fromTokens (it, ",", "");
            if (f.size() != 4) continue;
            Note n;
            n.start = juce::jlimit (0.0f, (float) kMaxSteps, f[0].getFloatValue());
            n.length = juce::jlimit (0.05f, (float) kMaxSteps, f[1].getFloatValue());
            n.pitch = (unsigned char) juce::jlimit (0, 127, f[2].getIntValue());
            n.velocity = (unsigned char) juce::jlimit (1, 127, f[3].getIntValue());
            tn.add (n);
        }
        tn.sort();
    }
}
} // namespace hem::beatforge
