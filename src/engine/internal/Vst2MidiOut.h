#pragma once

#include "MidiEvent.h"
#include "Vst2Abi.h"

#include <algorithm>
#include <cstddef>
#include <span>

namespace gigchain::engine {

// What a VST2 plugin sends the host (host::kProcessEvents) while it plays: a
// MIDI FX's notes (#132). Every MIDI channel message of `list` goes into
// `into` from `count` on, in order; what does not fit is counted in
// `dropped`, and what is no channel message (SysEx, clock) is left out.
inline void takeVst2Events(const vst2::Events& list, std::span<MidiEvent> into, std::size_t& count, std::size_t& dropped) noexcept
{
    // (The list holds `numEvents` pointers, however many its type declares.)
    const std::span<vst2::MidiEvent* const> events(list.events.data(), static_cast<std::size_t>(std::max(list.numEvents, 0)));
    for (const vst2::MidiEvent* event : events) {
        if (event == nullptr || event->type != vst2::kMidiType) continue;
        const auto status = static_cast<uint8_t>(event->midiData.at(0));
        if (status < 0x80 || status >= 0xF0) continue;
        if (count >= into.size()) {
            ++dropped;
            continue;
        }
        MidiEvent& out = into[count++];
        out = MidiEvent{};
        out.status = status;
        out.data1 = static_cast<uint8_t>(event->midiData.at(1)) & 0x7FU;
        out.data2 = static_cast<uint8_t>(event->midiData.at(2)) & 0x7FU;
        out.sampleOffset = std::max(event->deltaFrames, 0);
    }
}

} // namespace gigchain::engine
