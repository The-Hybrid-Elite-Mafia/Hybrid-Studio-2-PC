#pragma once

#include "Engine/Parameters.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <algorithm>
#include <map>
#include <vector>

namespace hem::midiimport
{
/**
    Turns a standard MIDI file into the 13-lane x 32-step pattern (2 bars of 16th notes).

    Lane mapping
      - every note between 36 and 48 -> the same lanes as live MIDI (36 = lane 1 ... 48 = lane 13)
      - otherwise the file's distinct pitches are taken lowest-first and given lanes 1..13
        (so a drum loop on any notes, or a melody, still lands on lanes in pitch order);
        pitches beyond the 13th are reported as dropped
    Timing: note-ons are quantised to the nearest 16th; steps 0..31 are kept (the first 2 bars),
    later notes are counted as "beyond two bars". The file's first tempo sets the BPM.
    Runs on the message thread; the result is applied through HybridEngine::setLanePattern
    (atomic stores), so the audio thread is never involved in parsing.
*/
struct Result
{
    bool ok = false;
    juce::String error;
    std::array<juce::uint32, kNumLanes> patterns {};
    double bpm = 0.0;                 // 0 = file has no tempo event
    int notesUsed = 0, notesBeyondTwoBars = 0, notesUnmapped = 0;
    bool usedDrumMap = false;
    std::map<int, int> laneOfPitch;   // pitch -> lane index
};

inline Result convert (const juce::MidiFile& fileIn)
{
    Result r;
    const short tpq = fileIn.getTimeFormat();
    if (tpq <= 0)
    {
        r.error = "This MIDI file uses SMPTE timing, which can't be mapped to steps.";
        return r;
    }

    // collect note-ons (tick position) and the first tempo
    struct Note { double tick; int pitch; };
    std::vector<Note> notes;
    for (int t = 0; t < fileIn.getNumTracks(); ++t)
        if (auto* seq = fileIn.getTrack (t))
            for (auto* ev : *seq)
            {
                const auto& m = ev->message;
                if (m.isNoteOn() && m.getVelocity() > 0)
                    notes.push_back ({ m.getTimeStamp(), m.getNoteNumber() });
                else if (m.isTempoMetaEvent() && r.bpm <= 0.0)
                {
                    const double spq = m.getTempoSecondsPerQuarterNote();
                    if (spq > 0.0) r.bpm = 60.0 / spq;
                }
            }

    if (notes.empty())
    {
        r.error = "The MIDI file has no notes.";
        return r;
    }

    bool allInDrumRange = true;
    std::vector<int> pitches;
    for (auto& n : notes)
    {
        allInDrumRange = allInDrumRange && n.pitch >= 36 && n.pitch < 36 + kNumLanes;
        if (std::find (pitches.begin(), pitches.end(), n.pitch) == pitches.end()) pitches.push_back (n.pitch);
    }
    std::sort (pitches.begin(), pitches.end());
    r.usedDrumMap = allInDrumRange;
    for (size_t i = 0; i < pitches.size(); ++i)
    {
        const int lane = allInDrumRange ? pitches[i] - 36 : (int) i;
        if (lane < kNumLanes) r.laneOfPitch[pitches[i]] = lane;
    }

    const double ticksPerStep = tpq / 4.0;
    for (auto& n : notes)
    {
        const auto it = r.laneOfPitch.find (n.pitch);
        if (it == r.laneOfPitch.end()) { ++r.notesUnmapped; continue; }
        const auto step = (juce::int64) std::llround (n.tick / ticksPerStep);
        if (step < 0 || step >= kNumSteps) { ++r.notesBeyondTwoBars; continue; }
        r.patterns[(size_t) it->second] |= (1u << (juce::uint32) step);
        ++r.notesUsed;
    }
    if (r.notesUsed == 0)
    {
        r.error = "None of the notes fall in the first two bars.";
        return r;
    }
    r.ok = true;
    return r;
}

inline Result convertFile (const juce::File& f)
{
    juce::FileInputStream in (f);
    juce::MidiFile mf;
    int format = 0;
    if (! in.openedOk() || ! mf.readFrom (in, true, &format))
    {
        Result r;
        r.error = "Couldn't read " + f.getFileName() + " as a MIDI file.";
        return r;
    }
    return convert (mf);
}
} // namespace hem::midiimport
