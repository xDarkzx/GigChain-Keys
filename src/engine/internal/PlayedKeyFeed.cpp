#include "PlayedKeyFeed.h"

#include "EngineLog.h"

#include <utility>

namespace gigchain::engine {

void PlayedKeyFeed::add(const MidiEvent& event)
{
    constexpr uint8_t kSustain = 64;
    const int type = event.status & 0xF0;
    const auto channel = static_cast<uint8_t>(event.status & 0x0F);
    PlayedKey played{.kind = PlayedKey::Down, .note = event.data1, .velocity = 0, .timeNs = event.timeNs,
                     .source = event.source, .channel = channel};
    if (type == 0x90 && event.data2 > 0) {
        played.velocity = event.data2;
    } else if (type == 0x80 || type == 0x90) {
        played.kind = PlayedKey::Up;
    } else if (type == 0xB0 && event.data1 == kSustain) {
        const uint32_t holder = (static_cast<uint32_t>(event.source) << 4U) | channel;
        const bool down = event.data2 >= 64;
        const bool changed = down ? m_pedalsDown.insert(holder).second : m_pedalsDown.erase(holder) > 0;
        if (!changed) return; // (a half pedal's next value on the same keyboard and channel: no new press)
        played.kind = down ? PlayedKey::PedalDown : PlayedKey::PedalUp;
    } else {
        return; // (not a key or the pedal)
    }
    keep(played);
}

void PlayedKeyFeed::keep(const PlayedKey& key)
{
    if (m_keys.size() >= m_most) {
        ++m_lost;
        return;
    }
    m_keys.push_back(key);
}

std::vector<PlayedKey> PlayedKeyFeed::take()
{
    if (const std::size_t dropped = std::exchange(m_lost, 0); dropped > 0) {
        qCWarning(lcEngine).noquote() << "History:" << dropped << "keys played were not kept (they were not taken in time)";
    }
    return std::exchange(m_keys, {});
}

} // namespace gigchain::engine
