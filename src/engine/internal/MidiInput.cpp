#include "MidiInput.h"

#include "EngineLog.h"
#include "MidiRouter.h"

#include <algorithm>

#include "gigchain/core/Branding.h"
#include "gigchain/engine/MidiSetup.h"

#include <rtmidi/RtMidi.h>

#include <QCoreApplication>

#include <chrono>
#include <exception>
#include <span>
#include <utility>

using namespace Qt::StringLiterals;

namespace gigchain::engine {
namespace {

RepeatedWarning s_listing; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): the listing's last failure, for listPorts (static)

int64_t nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

uint32_t MidiInput::transportRequestOf(const std::vector<unsigned char>& message)
{
    if (message.empty()) return 0;
    switch (message.front()) {
    case 0xFA: return transport::kStart;
    case 0xFB: return transport::kContinue;
    case 0xFC: return transport::kStop;
    default: break;
    }
    // MMC: F0 7F <device> 06 <command> F7; Stop 01, Play 02, Deferred Play 03.
    constexpr std::size_t kMmcLength = 6;
    if (message.size() == kMmcLength && message.at(0) == 0xF0 && message.at(1) == 0x7F && message.at(3) == 0x06 &&
        message.at(5) == 0xF7) {
        switch (message.at(4)) {
        case 0x01: return transport::kStop;
        case 0x02:
        case 0x03: return transport::kStart;
        case 0x04: return transport::kNextPart;     // Fast Forward
        case 0x05: return transport::kPreviousPart; // Rewind
        default: break;
        }
    }
    return 0;
}

uint32_t MidiInput::mackieRequestOf(uint8_t status, uint8_t note, uint8_t velocity, bool shift) noexcept
{
    if ((status & 0xF0) != 0x90 || velocity == 0) return 0;
    switch (note) {
    case 0x5E: return transport::kContinue; // Play
    case 0x5D: return transport::kStop;
    case 0x5B: return shift ? transport::kPreviousSong : transport::kPreviousPart; // Rewind
    case 0x5C: return shift ? transport::kNextSong : transport::kNextPart;         // Fast Forward
    case 0x56: return transport::kLoopPart;                                         // Cycle
    case 0x59: return transport::kClick;
    case 0x2E: return transport::kPreviousSong; // Bank left / right
    case 0x2F: return transport::kNextSong;
    case 0x30: return transport::kPreviousSound; // Channel left / right
    case 0x31: return transport::kNextSound;
    default: return 0;
    }
}

std::optional<MidiEvent> parseMidi(std::span<const unsigned char> bytes) noexcept
{
    if (bytes.empty()) return std::nullopt;
    const unsigned char status = bytes.front();
    if (status < 0x80 || status >= 0xF0) return std::nullopt; // data byte first, or a system message
    const int type = status & 0xF0;
    const std::size_t length = (type == 0xC0 || type == 0xD0) ? 2 : 3;
    if (bytes.size() < length) return std::nullopt;
    const std::span<const unsigned char> data = bytes.subspan(1, length - 1);
    if (std::ranges::any_of(data, [](unsigned char b) { return b > 0x7F; })) return std::nullopt;
    return MidiEvent{.status = status,
                     .data1 = data.front(),
                     .data2 = length == 3 ? data.back() : static_cast<uint8_t>(0),
                     .sampleOffset = 0};
}

bool translateControl(MidiEvent& event, std::span<const RigEntry> rig) noexcept
{
    const int type = event.status & 0xF0;
    const auto channel = static_cast<uint8_t>(event.status & 0x0F);
    // What it is as a control, and whether it is pressed (or how far a knob is).
    MidiTrigger::Kind kind = MidiTrigger::None;
    bool pressed = false;
    switch (type) {
    case 0xB0:
        kind = MidiTrigger::ControlChange;
        pressed = event.data2 > 0;
        break;
    case 0x90:
    case 0x80:
        kind = MidiTrigger::Note;
        pressed = type == 0x90 && event.data2 > 0;
        break;
    case 0xC0:
        kind = MidiTrigger::ProgramChange;
        pressed = true;
        break;
    default: return true; // pitch bend, aftertouch: never learned
    }
    const auto entry = std::ranges::find_if(rig, [&](const RigEntry& e) {
        return e.from.kind == kind && e.from.channel == channel && e.from.number == event.data1;
    });
    if (entry == rig.end()) return true;
    const MidiTrigger& to = entry->to;
    const auto status = [&to](int toType) { return static_cast<uint8_t>(toType | to.channel); };
    // How hard or how far, as the learned control takes it (a press with no value of its own: full).
    const uint8_t value = kind == MidiTrigger::ProgramChange ? uint8_t{127} : (pressed ? std::max<uint8_t>(event.data2, 1) : uint8_t{0});
    switch (to.kind) {
    case MidiTrigger::ControlChange:
        event.status = status(0xB0);
        event.data1 = to.number;
        event.data2 = kind == MidiTrigger::ControlChange ? event.data2 : (pressed ? uint8_t{127} : uint8_t{0}); // a knob as it is; a pad: on or off
        return true;
    case MidiTrigger::Note:
        event.status = status(pressed ? 0x90 : 0x80);
        event.data1 = to.number;
        event.data2 = value;
        return true;
    case MidiTrigger::ProgramChange:
        if (!pressed) return false; // let go: a program change has no "off"
        event.status = status(0xC0);
        event.data1 = to.number;
        event.data2 = 0;
        return true;
    case MidiTrigger::None: break;
    }
    return true;
}

std::optional<MidiEvent> shapeAsKeyboard(const KeyboardShape& keyboard, std::span<const unsigned char> bytes) noexcept
{
    auto event = parseMidi(bytes);
    if (!event || !passesChannelFilter(event->status, keyboard.channel)) return std::nullopt;
    event->source = keyboard.source; // (a channel may listen to this keyboard only)
    // A taught keyboard: its controls arrive as the ones learned on another keyboard.
    if (!translateControl(*event, keyboard.rig)) return std::nullopt;
    if (keyboard.controlsOnly) {
        event->controlsOnly = true; // its buttons and knobs: never played
    } else if ((event->status & 0xF0) == 0x90 && event->data2 > 0 && keyboard.velocity != nullptr) {
        event->data2 = keyboard.velocity->at(event->data2 & 0x7F); // the keyboard's touch (Settings > MIDI)
    }
    return event;
}

MidiInput::MidiInput() = default;

MidiInput::~MidiInput()
{
    close();
}

QStringList MidiInput::listPorts()
{
    QStringList ports;
    try {
        RtMidiIn probe;
        // Route RtMidi's own messages into our log instead of stderr.
        probe.setErrorCallback([](RtMidiError::Type type, const std::string& text, void*) {
            if (type == RtMidiError::WARNING || type == RtMidiError::DEBUG_WARNING) {
                qCInfo(lcEngine).noquote() << "MIDI:" << QString::fromStdString(text);
            } else {
                qCWarning(lcEngine).noquote() << "MIDI:" << QString::fromStdString(text);
            }
        });
        for (unsigned int i = 0; i < probe.getPortCount(); ++i) {
            ports << QString::fromStdString(probe.getPortName(i));
        }
        s_listing.ok();
    } catch (const std::exception& e) {
        // (Listed every few seconds: a lasting failure, such as no MIDI system
        // at all, is said once.)
        s_listing.fail(u"Listing MIDI inputs failed: "_s + QString::fromUtf8(e.what()));
    }
    return portNames(ports);
}

std::vector<QString> MidiInput::openAll(const std::vector<MidiPort>& ports)
{
    close();
    std::vector<QString> notices;
    const QStringList names = listPorts();
    if (names.isEmpty()) {
        qCInfo(lcEngine) << "No MIDI inputs found";
        return notices;
    }
    for (qsizetype i = 0; i < names.size(); ++i) {
        const QString& name = names.at(i);
        const auto wanted = std::ranges::find_if(ports, [&](const MidiPort& p) { return p.name == name; });
        if (wanted == ports.end() || (!wanted->enabled && !wanted->controlsOnly)) {
            qCInfo(lcEngine).noquote() << "MIDI input off:" << name;
            continue;
        }
        auto port = std::make_unique<Port>();
        port->owner = this;
        port->name = name;
        port->source = keyboardSource(name);
        port->channel = wanted->channel;
        port->controlsOnly = !wanted->enabled;
        port->rig = wanted->rig; // (fixed while it is open: its thread reads it)
        for (std::size_t v = 0; v < port->velocity.size(); ++v) {
            port->velocity.at(v) = static_cast<uint8_t>(v == 0 ? 0 : curvedVelocity(static_cast<int>(v), wanted->velocity));
        }
        try {
            port->in = std::make_unique<RtMidiIn>();
            port->in->setErrorCallback(
                [](RtMidiError::Type, const std::string& text, void* user) {
                    qCWarning(lcEngine).noquote()
                        << "MIDI input" << static_cast<Port*>(user)->name << "reported:" << QString::fromStdString(text);
                },
                port.get());
            port->in->openPort(static_cast<unsigned int>(i), branding::name().toStdString());
            // Active sensing ignored; timing (MIDI clock) and sysex (MMC Play/Stop) are read.
            port->in->ignoreTypes(false, false, true);
            port->in->setCallback(&MidiInput::callback, port.get());
        } catch (const std::exception& e) {
            notices.push_back(QCoreApplication::translate("Engine", "Could not open MIDI input %1: %2").arg(name, QString::fromUtf8(e.what())));
            qCWarning(lcEngine).noquote() << notices.back();
            continue;
        }
        qCInfo(lcEngine).noquote() << "MIDI input opened:" << name
                                   << (port->controlsOnly ? u"(buttons and knobs only)"_s
                                       : port->channel == 0 ? u"(all channels)"_s
                                                            : u"(channel %1 only)"_s.arg(port->channel))
                                   << (port->rig.empty() ? QString() : u"taught: %1 controls"_s.arg(port->rig.size()));
        m_ports.push_back(std::move(port));
    }
    return notices;
}

void MidiInput::close()
{
    for (const auto& port : m_ports) {
        try {
            port->in->cancelCallback();
            port->in->closePort();
        } catch (const std::exception& e) {
            qCWarning(lcEngine).noquote() << "Closing MIDI input" << port->name << "failed:" << QString::fromUtf8(e.what());
        }
    }
    m_ports.clear();
}

QStringList MidiInput::openPortNames() const
{
    QStringList names;
    for (const auto& port : m_ports) names << port->name;
    return names;
}

QStringList MidiInput::playingPortNames() const
{
    QStringList names;
    for (const auto& port : m_ports) {
        if (!port->controlsOnly) names << port->name;
    }
    return names;
}

std::size_t MidiInput::drain(std::span<MidiEvent> out) noexcept
{
    auto next = out.begin();
    for (const auto& port : m_ports) {
        MidiEvent event;
        while (next != out.end() && port->queue.pop(event)) *next++ = event;
    }
    return static_cast<std::size_t>(next - out.begin());
}

// The signature is RtMidi's (RtMidiIn::RtMidiCallback): the message cannot be const.
// cppcheck-suppress constParameterCallback
void MidiInput::callback(double, std::vector<unsigned char>* message, void* user)
{
    auto* port = static_cast<Port*>(user);
    if (message == nullptr) return;
    MidiInput& owner = *port->owner;
    if (!message->empty()) {
        // The keyboard's transport buttons (when they start the song).
        if (const uint32_t request = transportRequestOf(*message); request != 0) {
            if (message->front() == 0xFA) owner.m_clockStart.store(true, std::memory_order_relaxed); // (a clock's bar 1)
            if (owner.m_transportButtons.load(std::memory_order_relaxed)) {
                owner.m_transportRequests.fetch_or(request, std::memory_order_acq_rel);
            }
            return;
        }
        switch (message->front()) {
        case 0xF8: owner.onClockTick(*port); return; // MIDI clock
        case 0xF0: return;                          // other sysex: not for us
        default: break;
        }
    }
    // Its channel filter, its tag, its taught controls and its touch (shapeAsKeyboard).
    auto event = shapeAsKeyboard(port->shape(), *message);
    if (!event) return;
    // A keyboard's DAW port: Mackie Control's buttons, and the rest for
    // learned controls only (it never plays).
    if (port->controlsOnly) {
        if ((event->status & 0xF0) == 0x90 || (event->status & 0xF0) == 0x80) {
            constexpr uint8_t kShift = 0x46;
            if (event->data1 == kShift) port->shift = (event->status & 0xF0) == 0x90 && event->data2 > 0;
            const uint32_t request = mackieRequestOf(event->status, event->data1, event->data2, port->shift);
            if (request != 0 && owner.m_transportButtons.load(std::memory_order_relaxed)) {
                owner.m_transportRequests.fetch_or(request, std::memory_order_acq_rel);
            }
            if (request != 0 || event->data1 == kShift) return;
        }
        if (!port->queue.push(*event)) owner.m_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    // The sustain pedal pressed twice quickly: play or stop (it still sustains).
    if ((event->status & 0xF0) == 0xB0 && event->data1 == 64 &&
        port->sustain.change(event->data2 >= 64, nowNs()) && owner.m_sustainDoubleTap.load(std::memory_order_relaxed)) {
        owner.m_transportRequests.fetch_or(transport::kToggle, std::memory_order_acq_rel);
    }
    if ((event->status & 0xF0) == 0x90 && event->data2 > 0) {
        port->owner->m_activity.store(true, std::memory_order_relaxed);
        owner.recordPress(event->data1, event->data2); // (RtMidi's thread, not the audio thread)
    }
    owner.recordPlayed(*event);
    if (!port->queue.push(*event)) port->owner->m_dropped.fetch_add(1, std::memory_order_relaxed);
}

void MidiInput::recordPlayed(const MidiEvent& event)
{
    constexpr std::size_t kKept = 8192;
    constexpr uint8_t kSustain = 64;
    const int type = event.status & 0xF0;
    PlayedKey played{.kind = PlayedKey::Down, .note = event.data1, .velocity = 0, .timeNs = nowNs()};
    const std::scoped_lock lock(m_playedLock);
    if (type == 0x90 && event.data2 > 0) {
        played.velocity = event.data2;
    } else if (type == 0x80 || type == 0x90) {
        played.kind = PlayedKey::Up;
    } else if (type == 0xB0 && event.data1 == kSustain) {
        const bool down = event.data2 >= 64;
        if (down == m_pedalDown) return; // (a half pedal's next value: no new press)
        m_pedalDown = down;
        played.kind = down ? PlayedKey::PedalDown : PlayedKey::PedalUp;
    } else {
        return; // (not a key or the pedal)
    }
    if (m_played.size() >= kKept) {
        m_played.pop_front();
        ++m_playedLost;
    }
    m_played.push_back(played);
}

std::vector<PlayedKey> MidiInput::takePlayed()
{
    std::deque<PlayedKey> taken;
    std::size_t lost = 0;
    {
        const std::scoped_lock lock(m_playedLock);
        taken.swap(m_played);
        lost = m_playedLost;
        m_playedLost = 0;
    }
    if (lost > 0) {
        // (Logged here, on the main thread, not on RtMidi's.)
        qCWarning(lcEngine).noquote() << "History:" << lost << "keys played were not kept (they were not taken in time)";
    }
    return {taken.begin(), taken.end()};
}

void MidiInput::recordPress(int note, int velocity)
{
    constexpr std::size_t kKept = 1024;
    const KeyPress press{.note = note, .velocity = velocity, .timeNs = nowNs()};
    const std::scoped_lock lock(m_pressesLock);
    if (m_presses.size() >= kKept) m_presses.erase(m_presses.begin());
    m_presses.push_back(press);
}

std::vector<KeyPress> MidiInput::takePresses()
{
    const std::scoped_lock lock(m_pressesLock);
    return std::exchange(m_presses, {});
}

core::Result<std::optional<MidiEvent>> MidiInput::shapeAs(const QString& portName, std::span<const unsigned char> bytes)
{
    const QString hex = QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())).toHex(' ')); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): MIDI bytes as text
    if (bytes.empty() || bytes.front() < 0x80) {
        return core::fail(core::ErrorCode::InvalidData, u"Not a MIDI message (it starts with a status byte, 80-FF): \"%1\""_s.arg(hex));
    }
    if (bytes.front() == 0xF8) {
        return core::fail(core::ErrorCode::InvalidData, u"A MIDI clock tick cannot be played in: only a real clock keeps time"_s);
    }
    KeyboardShape keyboard; // (no name: from no particular keyboard)
    if (!portName.isEmpty()) {
        const auto port = std::ranges::find_if(m_ports, [&portName](const auto& p) { return p->name == portName; });
        if (port == m_ports.end()) {
            return core::fail(core::ErrorCode::DeviceUnavailable, u"%1 is not an open MIDI input (open: %2)"_s.arg(
                portName, openPortNames().isEmpty() ? u"none"_s : openPortNames().join(u", "_s)));
        }
        keyboard = (*port)->shape();
    }
    // A transport button: where a keyboard's goes (when they start the song).
    const std::vector<unsigned char> message(bytes.begin(), bytes.end());
    if (const uint32_t request = transportRequestOf(message); request != 0) {
        if (bytes.front() == 0xFA) m_clockStart.store(true, std::memory_order_relaxed);
        if (m_transportButtons.load(std::memory_order_relaxed)) m_transportRequests.fetch_or(request, std::memory_order_acq_rel);
        return std::optional<MidiEvent>{};
    }
    if (bytes.front() == 0xF0) return std::optional<MidiEvent>{}; // other sysex: not for us
    if (!parseMidi(bytes)) return core::fail(core::ErrorCode::InvalidData, u"Not a whole MIDI channel message: \"%1\""_s.arg(hex));
    auto event = shapeAsKeyboard(keyboard, bytes);
    if (event && !event->controlsOnly && (event->status & 0xF0) == 0x90 && event->data2 > 0) {
        m_activity.store(true, std::memory_order_relaxed); // (timed by the caller once it is queued: recordPress)
    }
    return event;
}

void MidiInput::onClockTick(Port& port)
{
    const int64_t now = nowNs();
    const int64_t previous = std::exchange(port.lastTickNs, now);
    m_lastClockNs.store(now, std::memory_order_relaxed);
    if (previous == 0) return;
    const double seconds = static_cast<double>(now - previous) / 1e9;
    // Ticks further apart than 20 BPM are a restart, not a tempo.
    if (seconds <= 0.0 || seconds > 60.0 / (20.0 * kClockTicksPerQuarter)) {
        port.tickSeconds = 0.0;
        return;
    }
    // Smoothed over about a beat: single ticks jitter by a millisecond or so.
    port.tickSeconds = port.tickSeconds <= 0.0 ? seconds : port.tickSeconds + ((seconds - port.tickSeconds) / 24.0);
    m_clockTempo.store(60.0 / (port.tickSeconds * kClockTicksPerQuarter), std::memory_order_relaxed);
}

double MidiInput::clockTempo() const
{
    constexpr int64_t kStaleNs = 500'000'000; // half a second without a tick: the clock stopped
    if (nowNs() - m_lastClockNs.load(std::memory_order_relaxed) > kStaleNs) return 0.0;
    return m_clockTempo.load(std::memory_order_relaxed);
}

} // namespace gigchain::engine
