#pragma once

#include "EditorService.h"

#include "gigchain/engine/IPluginEditor.h"

#include <QAbstractNativeEventFilter>
#include <QPointer>
#include <QQuickItem>
#include <QWindow>
#include <QtQml/qqmlregistration.h>

#include <memory>

namespace gigchain::ui {

// Shows the selected channel's plugin editor inside this item's area, as
// Audacity 4's VstView (muse/framework/vst/qml/Muse/Vst/vstview.cpp): one
// native window, the plugin's own size but never bigger than the area, so it
// never covers anything else; the plugin is told the size it got, and one
// that cannot shrink is clipped by its window. Sized again when the plugin
// asks, when the area changes (maximize, restore, the mixer divider) and on
// another screen. Native windows sit above Qt Quick content, so the window is
// hidden whenever the item is invisible or `suspended` is set (e.g. while a
// dialog is open); while it is shown, the app's menus open as windows of
// their own, above it (PluginWindows).
class PluginEditorHost : public QQuickItem
{
    Q_OBJECT
    QML_ELEMENT

    // Fully qualified: QML's type registration resolves the name as written.
    Q_PROPERTY(gigchain::ui::EditorService* service READ service WRITE setService NOTIFY serviceChanged)
    Q_PROPERTY(bool suspended READ isSuspended WRITE setSuspended NOTIFY suspendedChanged)
    Q_PROPERTY(bool hasEditor READ hasEditor NOTIFY editorChanged)
    Q_PROPERTY(QString title READ title NOTIFY editorChanged)
    Q_PROPERTY(QString emptyReason READ emptyReason NOTIFY editorChanged)
    // The plugin's own size, in the screen's units (empty: none open): a
    // window of its own takes this size, as DAWs size plugin windows.
    Q_PROPERTY(QSize editorSize READ editorSize NOTIFY editorSizeChanged)

public:
    explicit PluginEditorHost(QQuickItem* parent = nullptr);
    ~PluginEditorHost() override;
    PluginEditorHost(const PluginEditorHost&) = delete;
    PluginEditorHost& operator=(const PluginEditorHost&) = delete;
    PluginEditorHost(PluginEditorHost&&) = delete;
    PluginEditorHost& operator=(PluginEditorHost&&) = delete;

    [[nodiscard]] EditorService* service() const { return m_service.data(); }
    void setService(EditorService* to);
    [[nodiscard]] bool isSuspended() const { return m_suspended; }
    void setSuspended(bool suspended);
    [[nodiscard]] bool hasEditor() const { return m_editor != nullptr; }
    [[nodiscard]] QString title() const { return m_editor ? m_editor->title() : QString(); }
    [[nodiscard]] QString emptyReason() const;
    [[nodiscard]] QSize editorSize() const { return m_editorSize; }

signals:
    void serviceChanged();
    void suspendedChanged();
    void editorChanged();
    void editorSizeChanged();

protected:
    void geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) override;
    void itemChange(ItemChange change, const ItemChangeData& value) override;
    // A press on the app, outside the plugin (a press on the plugin goes to
    // its own window): the keyboard back to the app (platform::takeKeyboardFromInside).
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void rebuild();
    void teardown();
    // Its instrument went to a window of its own (closed here at once, before
    // that window opens it), or came back.
    void elsewhereChanged();
    void setEditorSize(QSize size);
    void place();
    void updateVisibility();
    // The window side of VstView::resizeView: the size the window takes for
    // the size the plugin wants (physical pixels in and out).
    QSize fit(QSize wanted);

    // VstView::nativeEventFilter: the plugin's window is never erased (no
    // flicker), where the system needs it (platform::makeNoFlickerFilter).
    std::unique_ptr<QAbstractNativeEventFilter> m_eraseFilter;

    QPointer<EditorService> m_service;
    std::unique_ptr<engine::IPluginEditor> m_editor;
    QPointer<QWindow> m_window; // the plugin draws here; Qt-owned by the main window
    QPointer<QWindow> m_pressWatched; // the window its presses are watched in (while a plugin is open)
    QSize m_windowSize;         // the window's size, in the screen's units
    QSize m_editorSize;         // the plugin's own size, in the screen's units
    // Every frame the scene changes (afterAnimating) the window follows its
    // item: ancestors move it without a geometry change (splitter drags).
    QMetaObject::Connection m_frameConnection;
    QMetaObject::Connection m_screenConnection; // another screen: its scaling
    QMetaObject::Connection m_exposedConnection; // a window not shown yet: when it is
    WId m_hostWindow = 0; // the native window the plugin's is in (replaced: opened again)
    bool m_reopenQueued = false; // that reopening asked for, not yet run
    bool m_stale = false; // the editor to show changed while hidden: open it when shown
    bool m_suspended = false;
};

} // namespace gigchain::ui
