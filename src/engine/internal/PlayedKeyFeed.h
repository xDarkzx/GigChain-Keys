#pragma once

#include "MidiEvent.h"

#include "gigchain/engine/EngineTypes.h"

#include <cstddef>
#include <cstdint>
#include <set>
#include <vector>

namespace gigchain::engine {

// The history's feed (IEngine::takePlayedKeys): the keys and the sustain
// pedal a player played, as MIDI events, made into presses and let-goes and
// the pedal's presses, each with its keyboard and MIDI channel. A half
// pedal's many values are one press, each keyboard and channel its own (one
// keyboard's pedal never hides another's). Holds up to `most` between takes;
// past that the newest are not kept, counted, and how many said (logged) when taken.
// Main thread (the real engine's audio thread hands it its events through a queue).
class PlayedKeyFeed
{
public:
    explicit PlayedKeyFeed(std::size_t most) : m_most(most) {}

    // A note pressed or let go, or the sustain pedal (CC 64); anything else is
    // not for the history and goes nowhere.
    void add(const MidiEvent& event);
    // Played but not kept elsewhere (the audio thread's queue was full).
    void lost(std::size_t count) noexcept { m_lost += count; }
    // Everything since the last take, oldest first.
    [[nodiscard]] std::vector<PlayedKey> take();

private:
    void keep(const PlayedKey& key);

    std::size_t m_most;
    std::vector<PlayedKey> m_keys;
    std::size_t m_lost = 0;
    std::set<uint32_t> m_pedalsDown; // each keyboard and channel whose pedal is down: (source << 4) | channel
};

} // namespace gigchain::engine
