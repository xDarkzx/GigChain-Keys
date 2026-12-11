#pragma once

#include "MidiEvent.h"
#include "MidiQueue.h"

#include "gigchain/core/Error.h"
#include "gigchain/engine/EngineTypes.h"

#include <QString>
#include <QStringList>

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace rt::midi {
class RtMidiIn;
} // namespace rt::midi

namespace gigchain::engine {

// A channel voice message from raw MIDI bytes, or nullopt for anything else
// (system messages, truncated or malformed input). Real-time safe.
std::optional<MidiEvent> parseMidi(std::span<const unsigned char> bytes) noexcept;

// A taught keyboard's control turned into the one it stands for (RigEntry):
// a knob's CC into the learned CC (where it is: unchanged); a pad (a note)
// and a button (a CC) into each other (pressed: on, let go: off); a press
// into a learned program change. Anything not in `rig` is left as it is.
// False: drop it (letting go of a button standing for a program change).
// Real-time safe.
[[nodiscard]] bool translateControl(MidiEvent& event, std::span<const RigEntry> rig) noexcept;

// A keyboard's settings, fixed while its input is open, applied to all it sends.
struct KeyboardShape
{
    uint16_t source = 0;       // keyboardSource(its name): 0 = from no particular keyboard
    int channel = 0;           // its channel filter: 0 = all channels
    bool controlsOnly = false; // its buttons and knobs only (a keyboard's DAW port): never played
    std::span<const RigEntry> rig;                      // its taught controls
    const std::array<uint8_t, 128>* velocity = nullptr; // its touch: each note-on velocity's new value (null: as played)
};
// What a keyboard passes on from `bytes` (a channel message): parsed, through
// its channel filter, tagged with its source, its taught controls translated,
// and its touch applied to a key's velocity (a control's keeps its own). Nullopt:
// nothing to pass on (not a channel message, another channel, a dropped
// control). The same for a real key and one played in as that keyboard.
// Real-time safe.
[[nodiscard]] std::optional<MidiEvent> shapeAsKeyboard(const KeyboardShape& keyboard, std::span<const unsigned char> bytes) noexcept;

// The sustain pedal's presses, for "a quick double press starts or stops the
// song": press() says whether this press came within kDoubleTapNs of the last
// (and then starts counting afresh: a third quick press is not another).
struct SustainTaps
{
    static constexpr int64_t kDoubleTapNs = 400'000'000; // 0.4 s
    bool down = false;
    int64_t lastPressNs = -1;

    // The pedal's value changed (CC 64) at `nowNs`: whether that was the second press of a double press.
    bool change(bool pressed, int64_t nowNs) noexcept
    {
        const bool newPress = pressed && !down;
        down = pressed;
        if (!newPress) return false;
        if (lastPressNs >= 0 && nowNs - lastPressNs <= kDoubleTapNs) {
            lastPressNs = -1;
            return true;
        }
        lastPressNs = nowNs;
        return false;
    }
};

// Every MIDI input port on the machine, wrapping RtMidi. The only unit that
// includes RtMidi. Each port has its own lock-free queue (RtMidi calls back
// on one thread per port); the audio thread drains them all.
class MidiInput
{
public:
    MidiInput();
    ~MidiInput();
    MidiInput(const MidiInput&) = delete;
    MidiInput& operator=(const MidiInput&) = delete;
    MidiInput(MidiInput&&) = delete;
    MidiInput& operator=(MidiInput&&) = delete;

    static QStringList listPorts();

    // Main thread. Opens the enabled ones of `ports` (see resolveMidiInputs),
    // each with its channel filter; a port that fails is logged and named in
    // the returned notices while the others still open. Not while the audio
    // thread drains (pause the stream first).
    std::vector<QString> openAll(const std::vector<MidiPort>& ports);
    void close();
    [[nodiscard]] QStringList openPortNames() const;
    // The open ones that play (not a keyboard's buttons and knobs only).
    [[nodiscard]] QStringList playingPortNames() const;

    // Audio thread: moves pending events into `out`, returns how many.
    std::size_t drain(std::span<MidiEvent> out) noexcept;

    // Any thread: a key pressed (the keyboard's, or one played from the
    // screen), kept with when it came; the most recent 1024. Taken by the
    // main thread.
    void recordPress(int note, int velocity);
    std::vector<KeyPress> takePresses();
    // Any thread: a played message (`event`, a keyboard's or the screen's) for
    // the history: a key pressed or let go, the sustain pedal pressed or let go
    // (anything else is not kept); the most recent 8192. Taken by the main thread.
    void recordPlayed(const MidiEvent& event);
    std::vector<PlayedKey> takePlayed();

    // Main thread: whether a note arrived since the last call.
    bool takeActivity() { return m_activity.exchange(false, std::memory_order_relaxed); }
    // Main thread: events dropped because a queue was full, since the last call.
    uint64_t takeDropped() { return m_dropped.exchange(0, std::memory_order_relaxed); }

    // Any thread: the tempo of the MIDI clock coming in (a drum machine, a
    // DAW), or 0 when no clock arrived in the last half second.
    [[nodiscard]] double clockTempo() const;
    // Any thread: true once after a MIDI Start (the clock's source started
    // its song at bar 1).
    bool takeClockStart() { return m_clockStart.exchange(false, std::memory_order_relaxed); }
    // Any thread: what the transport buttons and the sustain pedal asked
    // (transport::k* flags) since the last call, when switched on.
    uint32_t takeTransportRequests() { return m_transportRequests.exchange(0, std::memory_order_acq_rel); }
    void setTransportControls(bool buttons, bool sustainDoubleTap)
    {
        m_transportButtons.store(buttons, std::memory_order_relaxed);
        m_sustainDoubleTap.store(sustainDoubleTap, std::memory_order_relaxed);
    }
    // Whether `message` (RtMidi's bytes) is a transport request: its
    // transport::k* flag, else 0. Sysex: MMC Play (deferred too), Stop,
    // Fast Forward and Rewind.
    [[nodiscard]] static uint32_t transportRequestOf(const std::vector<unsigned char>& message);
    // A Mackie Control button pressed (a note-on from a keyboard's DAW
    // port): its transport::k* flag, else 0. `shift`: Shift is held.
    [[nodiscard]] static uint32_t mackieRequestOf(uint8_t status, uint8_t note, uint8_t velocity, bool shift) noexcept;

    // Main thread: one message (`bytes`) as the open input `portName` passes
    // it on (empty: from no particular keyboard), for the live test control.
    // A transport request goes where a keyboard's does; a key pressed is seen
    // as a keyboard's (the caller times it with recordPress once it is queued,
    // so a note refused is never counted). Nullopt: nothing to play (another channel, a
    // dropped control, a transport request, sysex). Errors: no open input of
    // that name, not a MIDI message, a clock tick (only a real clock times).
    // Never touches the input's own queue or its thread's state (its Mackie
    // Shift, its sustain double tap, its clock).
    core::Result<std::optional<MidiEvent>> shapeAs(const QString& portName, std::span<const unsigned char> bytes);

private:
    struct Port
    {
        std::unique_ptr<rt::midi::RtMidiIn> in;
        MidiQueue queue;
        MidiInput* owner = nullptr;
        QString name;
        uint16_t source = 0; // keyboardSource(name): stamped on all it sends
        int channel = 0;     // 0 = all channels
        // Not played: its buttons and knobs only (a keyboard's DAW port).
        bool controlsOnly = false;
        bool shift = false; // its Mackie Control Shift is held (this port's thread)
        // MIDI clock (RtMidi's thread for this port): the last tick, and the
        // smoothed time between ticks.
        int64_t lastTickNs = 0;
        double tickSeconds = 0.0;
        SustainTaps sustain; // (this port's thread)
        KeyboardRig rig;     // its keyboard's taught controls (translateControl)
        // Its touch (MidiPort::velocity): each note-on velocity's new value,
        // worked out when it opens (fixed while open: its thread reads it).
        std::array<uint8_t, 128> velocity{};

        // Its fixed settings, as shapeAsKeyboard takes them.
        [[nodiscard]] KeyboardShape shape() const
        {
            return KeyboardShape{.source = source, .channel = channel, .controlsOnly = controlsOnly, .rig = rig, .velocity = &velocity};
        }
    };

    static void callback(double timeStamp, std::vector<unsigned char>* message, void* user);
    void onClockTick(Port& port);

    std::vector<std::unique_ptr<Port>> m_ports;
    std::atomic<bool> m_activity{false};
    std::atomic<uint64_t> m_dropped{0};
    std::atomic<double> m_clockTempo{0.0};
    std::atomic<int64_t> m_lastClockNs{0};
    std::atomic<bool> m_clockStart{false};
    std::atomic<uint32_t> m_transportRequests{0};
    std::atomic<bool> m_transportButtons{true};
    std::atomic<bool> m_sustainDoubleTap{false};
    // Keys pressed, for timing (RtMidi's threads and the main thread add, the main thread takes).
    std::mutex m_pressesLock;
    std::vector<KeyPress> m_presses;
    // What was played, for the history (the same threads; its own lock).
    std::mutex m_playedLock;
    std::deque<PlayedKey> m_played;
    std::size_t m_playedLost = 0; // the oldest let go when it was full, since last taken
    bool m_pedalDown = false; // as last kept (a half pedal's many values: one press)
};

// MIDI clock: 24 ticks per quarter note.
inline constexpr int kClockTicksPerQuarter = 24;

} // namespace gigchain::engine
