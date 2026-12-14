#pragma once

#include <QJSEngine>
#include <QObject>
#include <QSet>
#include <QtQml/qqmlregistration.h>

class QQmlEngine;

namespace gigchain::ui {

// Whether a plugin's own window is shown in one of the app's windows (#128).
// A plugin draws in a native window, and a native window sits above all of
// Qt Quick's drawing in its window: a menu opened over it is hidden behind
// it. While one is shown, the app's menus and drop-downs open as windows of
// their own (above it); otherwise inside the app's window, as ever.
// PluginEditorHost says when its window is shown and when not.
class PluginWindows : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool anyShown READ anyShown NOTIFY anyShownChanged)

public:
    // The one the hosts tell and every QML engine reads.
    [[nodiscard]] static PluginWindows* instance();
    // (QML's: the same one, kept by C++.)
    static PluginWindows* create(QQmlEngine* /*qml*/, QJSEngine* /*js*/)
    {
        PluginWindows* one = instance();
        QJSEngine::setObjectOwnership(one, QJSEngine::CppOwnership);
        return one;
    }

    [[nodiscard]] bool anyShown() const { return !m_shown.isEmpty(); }
    // A host's window shown, or not (hidden, closed, or the host gone).
    void setShown(const QObject* host, bool shown);

signals:
    void anyShownChanged();

private:
    // Private: QML would build one of its own with a public one (it takes a
    // constructor before create()), and never hear the hosts.
    PluginWindows() = default;
    QSet<const QObject*> m_shown;
};

} // namespace gigchain::ui
