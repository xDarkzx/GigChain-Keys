#pragma once

#include "gigchain/core/Error.h"
#include "gigchain/core/Model.h"

#include <QByteArray>

namespace gigchain::core {

// 2: songs gained chart, key, tempo, notes, links and attachments.
// 3: channels gained velocity ranges, control mappings and audio inputs;
//    songs gained a backing track.
// 4: songs gained a time signature, "switch early", section setups and loop
//    sync; the setlist gained the looper's keyboard controls.
// 5: channels gained MIDI FX ("midiPlugins", #132).
// Older files still open (the new fields at their defaults).
inline constexpr int kSetlistFormatVersion = 5;
// What a setlist without MIDI FX is written as: nothing in it needs 5, so
// version 0.14 and older still open it. One with MIDI FX is written as 5,
// so they refuse it (saying why) instead of opening it and losing its MIDI
// FX when it is saved again.
inline constexpr int kSetlistFormatWithoutMidiFx = 4;

// Serialises a setlist as indented JSON with "formatVersion".
QByteArray toJson(const Setlist& setlist);

// Parses and fully validates untrusted JSON. Every field is required and
// type-checked; sizes and counts are checked before any work is done on them.
Result<Setlist> fromJson(const QByteArray& bytes);

} // namespace gigchain::core
