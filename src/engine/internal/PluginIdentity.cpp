#include "gigchain/engine/PluginIdentity.h"

#include "gigchain/platform/PluginFolders.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <functional>

namespace gigchain::engine {
namespace {

// The same file, as this system compares names (on Windows whatever the case).
bool sameFile(const QString& a, const QString& b)
{
    if (a == b) return true;
    const auto clean = [](const QString& p) { return QDir::cleanPath(QFileInfo(p).absoluteFilePath()); };
    return QString::compare(clean(a), clean(b), platform::fileNameCase()) == 0;
}

const PluginInfo* byFile(const std::vector<PluginInfo>& plugins, const QString& file)
{
    const auto it = std::ranges::find_if(plugins, [&file](const PluginInfo& p) { return sameFile(p.id, file); });
    return it == plugins.end() ? nullptr : &*it;
}

void forEachSlot(core::Setlist& setlist, const std::function<void(core::PluginSlot&)>& visit)
{
    for (core::Song& song : setlist.songs) {
        for (core::Patch& patch : song.patches) {
            for (core::Channel& channel : patch.channels) {
                if (channel.instrument) visit(*channel.instrument);
                for (core::PluginSlot& effect : channel.effects) visit(effect);
                for (core::PluginSlot& midi : channel.midiPlugins) visit(midi);
            }
        }
    }
}

} // namespace

int stampClassIds(core::Setlist& setlist, const std::vector<PluginInfo>& plugins)
{
    int changed = 0;
    forEachSlot(setlist, [&](core::PluginSlot& slot) {
        // Only a slot whose class id is not known yet: one already known is
        // what the slot means, never replaced by whatever sits at its path.
        if (!slot.classId.isEmpty()) return;
        const PluginInfo* plugin = byFile(plugins, slot.pluginId);
        if (!plugin || plugin->classId.isEmpty()) return;
        slot.classId = plugin->classId;
        ++changed;
    });
    return changed;
}

std::vector<RelocatedPlugin> relocateByClassId(core::Setlist& setlist, const std::vector<PluginInfo>& plugins)
{
    std::vector<RelocatedPlugin> moved;
    forEachSlot(setlist, [&](core::PluginSlot& slot) {
        if (slot.classId.isEmpty()) return;
        const auto sameClass = [&slot](const PluginInfo& p) {
            return QString::compare(p.classId, slot.classId, Qt::CaseInsensitive) == 0;
        };
        // At its saved path and the same plugin (or one whose class id is not
        // known): it stays. Another plugin there is not taken for it.
        if (const PluginInfo* atPath = byFile(plugins, slot.pluginId); atPath && (atPath->classId.isEmpty() || sameClass(*atPath))) {
            return;
        }
        const auto found = std::ranges::find_if(plugins, sameClass);
        if (found == plugins.end()) return;
        moved.push_back(RelocatedPlugin{.name = slot.displayName, .from = slot.pluginId, .to = found->id});
        slot.pluginId = found->id;
    });
    return moved;
}

} // namespace gigchain::engine
