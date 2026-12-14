#pragma once

#include "gigchain/core/Ids.h"
#include "gigchain/core/Model.h"

#include <QString>

#include <cstdint>
#include <map>
#include <vector>

namespace gigchain::core {

// Which plugin instance each slot of a patch plays, as a key: slots with the
// same key play one loaded instance.
//
// A song's patches share its plugins (the same plugin, the nth time a patch
// uses it, is one instance). Across songs, slots linked by a share id play
// one instance, as MainStage's channel strip aliases: a piano used in twenty
// songs is loaded once, and a change to it changes every song that plays
// it. Duplicating a song links its copy; a song can take its own copy back.
// Within one patch, the same plugin used twice is two instances.
struct PluginUse
{
    // Where on its channel the slot is: never mistaken for one another, so a
    // plugin used both ways is two instances.
    enum class Place : uint8_t { Instrument, Effect, MidiFx };
    int channel = 0;
    Place place = Place::Instrument;
    int index = -1; // its position among the channel's effects or MIDI FX (-1: the instrument)
    const PluginSlot* slot = nullptr;
    QString key;
};

// The patch's playing slots in order (each channel's instrument, then its
// effects, then its MIDI FX; a bypassed effect or MIDI FX is not played and
// has no instance). Each slot's key ends in its instance tag (#137), so
// another copy removed or switched off changes no other slot's key.
[[nodiscard]] std::vector<PluginUse> pluginUses(const SongId& song, const Patch& patch);

// Each slot's instance tag among slots of one group (a key's part before its
// tag: the same plugin in the same role): its own tag, unless one before it in
// the list holds that tag already (a group added twice), or it has none; those
// take the smallest number not held, the ones that play (`plays`) first. An
// older setlist (no tags) gets "0", "1"... in order over the slots that play:
// the instances it always played. `groups`, `members` and `plays` match by index.
[[nodiscard]] std::vector<QString> instanceTags(const std::vector<QString>& groups, const std::vector<const PluginSlot*>& members,
                                                const std::vector<bool>& plays);

// Stores every slot's instance tag (instanceTags), so the tags stay as they
// are when another copy is removed or switched off. After every edit.
void tagInstances(Setlist& setlist);

// The songs (by index, in order) that play the instance with this key.
[[nodiscard]] std::vector<int> songsUsing(const Setlist& setlist, const QString& key);

// Gives every slot of the song a share id (the slots its patches already
// share get the same one), so copies of them play the same instances.
void linkForSharing(Song& song);

// The song's slots linked with the share id go back to the song's own
// instances (the song's patches still share them).
void unlinkFromSharing(Song& song, const QString& shareId);

// Two versions of a setlist (as undo puts one back): each instance key that
// changed, old -> new, by the slot that plays it (its song, sound, channel,
// place and plugin), so every slot keeps its own instance (IEngine::
// renameInstances). Only one-to-one changes: an instance that would be
// shared or split, or a place now holding another plugin, is left out.
[[nodiscard]] std::map<QString, QString> instanceRenames(const Setlist& before, const Setlist& after);

} // namespace gigchain::core
