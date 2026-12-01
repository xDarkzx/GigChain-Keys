#pragma once

#include "gigchain/core/Model.h"
#include "gigchain/engine/EngineTypes.h"

#include <QString>

#include <vector>

// A setlist names each plugin by where it is installed (its file) and by
// what it is (its class id, the same on every computer). Opened on another
// computer, where the same plugin sits in another folder, its slots are
// found again by the class id (#107).
namespace gigchain::engine {

// Each slot whose plugin is one of `plugins` (by its file) takes that
// plugin's class id, so the setlist saves it. Returns how many changed.
int stampClassIds(core::Setlist& setlist, const std::vector<PluginInfo>& plugins);

struct RelocatedPlugin
{
    QString name; // the slot's display name
    QString from; // the file the setlist named
    QString to;   // the installed plugin with the same class id
};

// Each slot whose file is not one of `plugins`, but whose class id is,
// is pointed at that installed plugin. A slot with neither stays as it is
// (the engine says it is not installed, as before).
std::vector<RelocatedPlugin> relocateByClassId(core::Setlist& setlist, const std::vector<PluginInfo>& plugins);

} // namespace gigchain::engine
