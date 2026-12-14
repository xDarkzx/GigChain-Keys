#include "PluginWindows.h"

#include "gigchain/core/Checks.h"

namespace gigchain::ui {

PluginWindows* PluginWindows::instance()
{
    static PluginWindows one; // (to the end of the program: every QML engine is gone before it)
    return &one;
}

void PluginWindows::setShown(const QObject* host, bool shown)
{
    GC_ONLY_MAIN_THREAD();
    const bool before = anyShown();
    if (shown) m_shown.insert(host);
    else m_shown.remove(host);
    if (anyShown() != before) emit anyShownChanged();
}

} // namespace gigchain::ui
