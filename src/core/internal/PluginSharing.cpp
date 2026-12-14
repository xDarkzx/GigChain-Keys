#include "gigchain/core/PluginSharing.h"

#include <QUuid>

#include <map>
#include <set>

using namespace Qt::StringLiterals;

namespace gigchain::core {

namespace {

using Place = PluginUse::Place;

// A place's role in an instance key: "i", "fx" or "mfx" (one plugin used as
// two of them is two instances).
QString roleOf(Place place)
{
    switch (place) {
    case Place::Effect: return u"fx"_s;
    case Place::MidiFx: return u"mfx"_s;
    case Place::Instrument: break;
    }
    return u"i"_s;
}

// Each slot the patch plays (const or not), with its place: each channel's
// instrument, its effects, then its MIDI FX (#132).
template <typename PatchT, typename Visit>
void eachPlayingSlot(PatchT& patch, Visit visit)
{
    for (std::size_t c = 0; c < patch.channels.size(); ++c) {
        auto& channel = patch.channels.at(c);
        if (channel.instrument) visit(static_cast<int>(c), Place::Instrument, -1, *channel.instrument);
        for (std::size_t e = 0; e < channel.effects.size(); ++e) {
            auto& effect = channel.effects.at(e);
            if (!effect.bypass) visit(static_cast<int>(c), Place::Effect, static_cast<int>(e), effect);
        }
        for (std::size_t m = 0; m < channel.midiPlugins.size(); ++m) {
            auto& midi = channel.midiPlugins.at(m);
            if (!midi.bypass) visit(static_cast<int>(c), Place::MidiFx, static_cast<int>(m), midi);
        }
    }
}

// Every slot of the patch, switched off ones too (they keep their instance
// tag, so switching one off moves no other's), in the order eachPlayingSlot
// plays them.
template <typename PatchT, typename Visit>
void eachSlot(PatchT& patch, Visit visit)
{
    for (std::size_t c = 0; c < patch.channels.size(); ++c) {
        auto& channel = patch.channels.at(c);
        if (channel.instrument) visit(static_cast<int>(c), Place::Instrument, -1, *channel.instrument);
        for (std::size_t e = 0; e < channel.effects.size(); ++e) visit(static_cast<int>(c), Place::Effect, static_cast<int>(e), channel.effects.at(e));
        for (std::size_t m = 0; m < channel.midiPlugins.size(); ++m) {
            visit(static_cast<int>(c), Place::MidiFx, static_cast<int>(m), channel.midiPlugins.at(m));
        }
    }
}

// A slot's key before its instance tag: its song's (or its share id's), its role and its plugin.
QString keyBase(const SongId& song, Place place, const PluginSlot& slot)
{
    const QString role = roleOf(place);
    return slot.shareId.isEmpty() ? song.value() + u'|' + role + u'|' + slot.pluginId
                                  : u"shared|"_s + slot.shareId + u'|' + role + u'|' + slot.pluginId;
}

// Each slot of the patch (eachSlot's order) with its instance tag.
std::vector<QString> patchTags(const SongId& song, const Patch& patch)
{
    std::vector<QString> groups;
    std::vector<const PluginSlot*> members;
    std::vector<bool> plays;
    eachSlot(patch, [&](int, Place place, int, const PluginSlot& slot) {
        groups.push_back(keyBase(song, place, slot));
        members.push_back(&slot);
        plays.push_back(place == Place::Instrument || !slot.bypass); // (an instrument always plays)
    });
    return instanceTags(groups, members, plays);
}

} // namespace

std::vector<QString> instanceTags(const std::vector<QString>& groups, const std::vector<const PluginSlot*>& members,
                                  const std::vector<bool>& plays)
{
    std::vector<QString> tags(members.size());
    std::map<QString, std::set<QString>> held; // group -> the tags its slots hold
    for (std::size_t i = 0; i < members.size(); ++i) { // first, each slot's own (the first to hold one keeps it)
        const QString& own = members.at(i)->instance;
        if (!own.isEmpty() && held[groups.at(i)].insert(own).second) tags.at(i) = own;
    }
    // Then those without: the smallest number not held. The playing ones
    // first, in order, as before tags: an older setlist plays the instances
    // (and settings) it always did; the switched-off ones after them.
    for (const bool playing : {true, false}) {
        for (std::size_t i = 0; i < members.size(); ++i) {
            if (!tags.at(i).isEmpty() || plays.at(i) != playing) continue;
            std::set<QString>& taken = held[groups.at(i)];
            int n = 0;
            while (taken.contains(QString::number(n))) ++n;
            tags.at(i) = QString::number(n);
            taken.insert(tags.at(i));
        }
    }
    return tags;
}

void tagInstances(Setlist& setlist)
{
    for (Song& song : setlist.songs) {
        for (Patch& patch : song.patches) {
            const std::vector<QString> tags = patchTags(song.id, patch);
            std::size_t i = 0;
            eachSlot(patch, [&](int, Place, int, PluginSlot& slot) { slot.instance = tags.at(i++); });
        }
    }
}

std::vector<PluginUse> pluginUses(const SongId& song, const Patch& patch)
{
    const std::vector<QString> tags = patchTags(song, patch);
    std::vector<PluginUse> uses;
    std::size_t i = 0;
    eachSlot(patch, [&](int channel, Place place, int index, const PluginSlot& slot) {
        const QString& tag = tags.at(i++);
        if (place != Place::Instrument && slot.bypass) return; // switched off: not played, no instance
        uses.push_back(PluginUse{.channel = channel, .place = place, .index = index, .slot = &slot,
                                 .key = keyBase(song, place, slot) + u'#' + tag});
    });
    return uses;
}

std::vector<int> songsUsing(const Setlist& setlist, const QString& key)
{
    std::vector<int> songs;
    for (std::size_t s = 0; s < setlist.songs.size(); ++s) {
        const Song& song = setlist.songs.at(s);
        bool uses = false;
        for (const Patch& patch : song.patches) {
            for (const PluginUse& use : pluginUses(song.id, patch)) uses = uses || use.key == key;
        }
        if (uses) songs.push_back(static_cast<int>(s));
    }
    return songs;
}

void linkForSharing(Song& song)
{
    std::map<QString, QString> idFor; // the instance a slot plays -> its share id
    for (Patch& patch : song.patches) {
        const std::vector<PluginUse> uses = pluginUses(song.id, patch);
        std::size_t i = 0;
        eachPlayingSlot(patch, [&](int, Place, int, PluginSlot& slot) {
            const QString& key = uses.at(i++).key;
            if (!slot.shareId.isEmpty()) return;
            auto& id = idFor[key];
            if (id.isEmpty()) id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            slot.shareId = id;
        });
    }
}

void unlinkFromSharing(Song& song, const QString& shareId)
{
    if (shareId.isEmpty()) return;
    for (Patch& patch : song.patches) {
        eachPlayingSlot(patch, [&](int, Place, int, PluginSlot& slot) {
            if (slot.shareId == shareId) slot.shareId.clear();
        });
    }
}

std::map<QString, QString> instanceRenames(const Setlist& before, const Setlist& after)
{
    // The key each slot plays, by the slot: "<song>|<sound>|<channel>|<place>|<plugin>"
    // (its place: its role and position, "i-1", "fx2", "mfx0").
    // (The plugin too: after an effect is removed, another one is in its
    // place; undone, that place has its first plugin back, never the other's instance.)
    const auto keysBySlot = [](const Setlist& setlist) {
        std::map<QString, QString> keys;
        for (const Song& song : setlist.songs) {
            for (const Patch& patch : song.patches) {
                for (const PluginUse& use : pluginUses(song.id, patch)) {
                    const Channel& channel = patch.channels.at(static_cast<std::size_t>(use.channel));
                    const QString place = roleOf(use.place) + QString::number(use.index);
                    keys[u"%1|%2|%3|%4|%5"_s.arg(song.id.value(), patch.id.value(), channel.id.value(), place, use.slot->pluginId)] = use.key;
                }
            }
        }
        return keys;
    };
    const std::map<QString, QString> was = keysBySlot(before);
    const std::map<QString, QString> now = keysBySlot(after);
    std::map<QString, std::set<QString>> becomes;  // old key -> the new keys its slots have
    std::map<QString, std::set<QString>> becameOf; // new key -> the old keys its slots had
    for (const auto& [slot, oldKey] : was) {
        const auto found = now.find(slot);
        if (found == now.end()) continue;
        becomes[oldKey].insert(found->second);
        becameOf[found->second].insert(oldKey);
    }
    std::map<QString, QString> renamed;
    for (const auto& [oldKey, newKeys] : becomes) {
        if (newKeys.size() != 1) continue; // split
        const QString& newKey = *newKeys.begin();
        if (newKey == oldKey || becameOf.at(newKey).size() != 1) continue; // the same, or merged
        renamed.emplace(oldKey, newKey);
    }
    return renamed;
}

} // namespace gigchain::core
