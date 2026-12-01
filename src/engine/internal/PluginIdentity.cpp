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
            }
        }
    }
}

} // namespace

int stampClassIds(core::Setlist& setlist, const std::vector<PluginInfo>& plugins)
{
    int changed = 0;
    forEachSlot(setlist, [&](core::PluginSlot& slot) {
        const PluginInfo* plugin = byFile(plugins, slot.pluginId);
        if (!plugin || plugin->classId.isEmpty() || plugin->classId == slot.classId) return;
        slot.classId = plugin->classId;
        ++changed;
    });
    return changed;
}

std::vector<RelocatedPlugin> relocateByClassId(core::Setlist& setlist, const std::vector<PluginInfo>& plugins)
{
    std::vector<RelocatedPlugin> moved;
    forEachSlot(setlist, [&](core::PluginSlot& slot) {
        if (slot.classId.isEmpty() || byFile(plugins, slot.pluginId)) return;
        const auto found = std::ranges::find_if(plugins, [&slot](const PluginInfo& p) {
            return QString::compare(p.classId, slot.classId, Qt::CaseInsensitive) == 0;
        });
        if (found == plugins.end()) return;
        moved.push_back(RelocatedPlugin{.name = slot.displayName, .from = slot.pluginId, .to = found->id});
        slot.pluginId = found->id;
    });
    return moved;
}

} // namespace gigchain::engine
