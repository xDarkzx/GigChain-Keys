#pragma once

#include "MidiEvent.h"

#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "public.sdk/source/vst/hosting/eventlist.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace gigchain::engine {

// Where a VST3 MIDI FX puts what it sends out: the SDK's list, which only
// refuses an event past its room, also counts what it refused, so the
// strip can say notes were lost. Audio thread: nothing allocated.
class CountingEventList final : public Steinberg::Vst::EventList
{
public:
    using EventList::EventList;
    Steinberg::tresult PLUGIN_API addEvent(Steinberg::Vst::Event& event) override
    {
        const Steinberg::tresult added = EventList::addEvent(event);
        if (added != Steinberg::kResultTrue) ++m_refused;
        return added;
    }
    // Empty again, nothing refused (each block).
    void clear()
    {
        EventList::clear();
        m_refused = 0;
    }
    [[nodiscard]] int refused() const noexcept { return m_refused; }

private:
    int m_refused = 0;
};

// A VST3 plugin's MIDI out event (a MIDI FX's, #132) as the MIDI message it
// stands for; std::nullopt for one that is not a MIDI message (note
// expression, a chord's name, SysEx).
[[nodiscard]] inline std::optional<MidiEvent> midiFromVst3(const Steinberg::Vst::Event& event) noexcept
{
    namespace Vst = Steinberg::Vst;
    const auto byte = [](int value) { return static_cast<uint8_t>(std::clamp(value, 0, 127)); };
    const auto status = [](int type, int channel) { return static_cast<uint8_t>(type | std::clamp(channel, 0, 15)); };
    const auto level = [](float value) { return static_cast<int>(std::lround(std::clamp(value, 0.0F, 1.0F) * 127.0F)); };
    MidiEvent out;
    out.sampleOffset = std::max(event.sampleOffset, 0);
    switch (event.type) {
    case Vst::Event::kNoteOnEvent:
        out.status = status(0x90, event.noteOn.channel);
        out.data1 = byte(event.noteOn.pitch);
        // (A note-on at 0 would be a note-off: the softest note-on is 1.)
        out.data2 = static_cast<uint8_t>(std::clamp(level(event.noteOn.velocity), 1, 127));
        return out;
    case Vst::Event::kNoteOffEvent:
        out.status = status(0x80, event.noteOff.channel);
        out.data1 = byte(event.noteOff.pitch);
        out.data2 = byte(level(event.noteOff.velocity));
        return out;
    case Vst::Event::kPolyPressureEvent:
        out.status = status(0xA0, event.polyPressure.channel);
        out.data1 = byte(event.polyPressure.pitch);
        out.data2 = byte(level(event.polyPressure.pressure));
        return out;
    case Vst::Event::kLegacyMIDICCOutEvent: {
        const Vst::LegacyMIDICCOutEvent& cc = event.midiCCOut;
        if (cc.controlNumber < 128) { // a controller: 0-127
            out.status = status(0xB0, cc.channel);
            out.data1 = cc.controlNumber;
            out.data2 = byte(cc.value);
        } else if (cc.controlNumber == Vst::kAfterTouch) {
            out.status = status(0xD0, cc.channel);
            out.data1 = byte(cc.value);
        } else if (cc.controlNumber == Vst::kPitchBend) { // value: the low 7 bits, value2: the high
            out.status = status(0xE0, cc.channel);
            out.data1 = byte(cc.value);
            out.data2 = byte(cc.value2);
        } else if (cc.controlNumber == Vst::kCtrlProgramChange) {
            out.status = status(0xC0, cc.channel);
            out.data1 = byte(cc.value);
        } else if (cc.controlNumber == Vst::kCtrlPolyPressure) { // value: the key, value2: the pressure
            out.status = status(0xA0, cc.channel);
            out.data1 = byte(cc.value);
            out.data2 = byte(cc.value2);
        } else {
            return std::nullopt; // (quarter-frame and the like: no channel message)
        }
        return out;
    }
    default:
        return std::nullopt;
    }
}

} // namespace gigchain::engine
