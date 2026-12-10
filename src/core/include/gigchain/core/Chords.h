#pragma once

#include <QString>

#include <cstdint>
#include <optional>
#include <span>

namespace gigchain::core {

// What a chord name means, for following what is played. Pitch classes
// 0-11 (C = 0).
struct ChordShape
{
    int root = 0;        // pitch class
    uint16_t family = 0; // every note the name gives, root included: bit n = pitch class n
    int bass = -1;       // a written slash bass ("D/E": E); -1 = none
    int third = -1;      // semitones above the root: 3 minor, 4 major; -1 = none (sus, 5, no3)
    int colour = -1;     // without a third, what stands in: 2 or 5 (sus2, sus4), 7 (a 5 chord); else -1

    friend bool operator==(const ChordShape&, const ChordShape&) = default;
};

// The chord a name like "G#m7", "Bbmaj7/D", "Csus", "E5" or "F#m7b5"
// means. A root A-G with # or b, then m/min/-, maj/M/Δ, dim/°, aug/+, ø,
// sus2/sus4/sus, 5, 6, 7, 9, 11, 13, add9/add11, no3, b5 #5 b9 #9 #11 b13
// and /bass, in any order; anything else after a clear root is skipped.
// nullopt when there is no clear root (a typo, "N.C.", a word).
[[nodiscard]] std::optional<ChordShape> parseChordName(const QString& name);

// The chord the keys held make (MIDI notes, any order, doubled or not),
// named as a chart writes it: "C", "Am7", "Csus4", "E5", "Bb9", and "C/E"
// when another of its notes is in the bass. Of the ways to read the notes,
// the one with its root in the bass wins (C E G A over C: C6; over A: Am7).
// A 7th or 9th played without its 5th is named as with it. "" when the keys
// make no chord: one note (in any octaves), two that are not a 5th, a cluster.
[[nodiscard]] QString nameChord(std::span<const int> keys);

} // namespace gigchain::core
