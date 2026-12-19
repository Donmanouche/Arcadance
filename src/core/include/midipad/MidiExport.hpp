#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "midipad/Session.hpp"

namespace midipad {

// A clip or the whole song, played by an engine of its own as fast as it
// goes (on its own clock, from beat 0), what it sends written down as a
// Standard MIDI File: notes, CCs and program changes, the tempo and the
// time signature. Chains, random steps and chances play as they would live,
// once; humanizing, mutes and solos are left out.
struct MidiExportOptions {
    double tempo = 120;
    int beatsPerBar = 4;
    std::string title;                           // the file's name inside it
    std::array<std::string, 16> channelNames{};  // a track name each (empty: "Channel n")
};

// The song from its first section to its end, a track per channel that plays
// (format 1); nothing when it has no section.
std::vector<std::uint8_t> exportSongMidi(const Session& session, const MidiExportOptions& options);
// A clip's loops and the full cycle they make: the beats after which all of
// them start again together, so that a DAW looping a file of that length
// plays what Arcadance plays. Each loop's period: a synced one's beats times
// its stretch, twice that played back and forth; a free one's at the export
// tempo, rounded to a sixteenth note (`free`); envelopes follow the notes and
// do not count. The cycle: their least common multiple, extended to whole
// bars (DAWs round a dropped clip to the bar), at most kMaxCycleBars (else
// `capped`, and the cycle is that many bars).
inline constexpr int kMaxCycleBars = 64;
struct ClipCycle {
    struct Lane {
        LoopSource source = LoopSource::Notes;
        int axis = 0;
        double beats = 0;  // its period
        bool free = false;  // played free: rounded to a sixteenth
    };
    std::vector<Lane> lanes;
    double notesBeats = 0;  // one turn of the clip: its note loop's, else its longest loop's
    double cycleBeats = 0;
    bool capped = false;
    int chanceNotes = 0;  // notes of its note loop played by chance: the file keeps one draw
};
ClipCycle clipCycle(const Session& session, const MidiExportOptions& options, int channel, int slot);

// Clip `slot` of `channel` on one track (format 0): one turn (at least a beat),
// or `beats` long (its free loops then fitted to the sixteenths clipCycle gives).
std::vector<std::uint8_t> exportClipMidi(const Session& session, const MidiExportOptions& options, int channel, int slot, double beats = 0);

void writeFile(const std::filesystem::path& file, const std::vector<std::uint8_t>& bytes);  // throws on I/O error

}  // namespace midipad
