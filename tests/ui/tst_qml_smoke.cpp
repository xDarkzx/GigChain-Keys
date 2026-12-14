// Loads the real Main.qml with the demo engine and fails on any QML warning.
#include "Language.h"
#include "Notifications.h"
#include "PluginWindows.h"
#include "Session.h"
#include "StartupProgress.h"

#include "gigchain/core/Branding.h"
#include "gigchain/engine/BuiltinReadings.h"
#include "gigchain/engine/FakeEngineFactory.h"
#include "gigchain/engine/SidechainCurves.h"
#include "gigchain/platform/Audio.h"

#include "../common/MakeSoundFont.h"

#include <QClipboard>
#include <QElapsedTimer>
#include <QDir>
#include <QStandardPaths>
#include <QRegularExpression>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSettings>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QTimer>
#include <QtQml/qqmlextensionplugin.h>
#include <QtTest>

#include <QPainter>
#include <QPointer>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <numbers>
#include <optional>

Q_IMPORT_QML_PLUGIN(GigChain_UiPlugin)

using namespace gigchain;
using namespace Qt::StringLiterals;

// List delegates are children in the visual tree, not the QObject tree, so
// findChild() cannot see them.
QQuickItem* findItem(QQuickItem* item, const QString& name)
{
    if (item == nullptr) return nullptr;
    if (item->objectName() == name) return item;
    // The item itself is wanted, not whether one exists: a plain search.
    for (QQuickItem* child : item->childItems()) {
        // cppcheck-suppress useStlAlgorithm
        if (QQuickItem* found = findItem(child, name)) return found;
    }
    return nullptr;
}

// Every item with that name, in the visual tree's order.
void findAll(QQuickItem* item, const QString& name, QList<QQuickItem*>& found)
{
    if (item == nullptr) return;
    if (item->objectName() == name) found << item;
    for (QQuickItem* child : item->childItems()) findAll(child, name, found);
}
QList<QQuickItem*> findAll(QQuickItem* item, const QString& name)
{
    QList<QQuickItem*> found;
    findAll(item, name, found);
    return found;
}

// Scrolls whatever flickable holds `item` so that the item is in view (as
// a player would scroll to it).
void scrollIntoView(QQuickItem* item)
{
    for (QQuickItem* parent = item->parentItem(); parent != nullptr; parent = parent->parentItem()) {
        if (!parent->inherits("QQuickFlickable")) continue;
        auto* content = parent->property("contentItem").value<QQuickItem*>();
        const QPointF at = item->mapToItem(content, QPointF(0, 0));
        const qreal most = std::max(0.0, parent->property("contentHeight").toReal() - parent->height());
        parent->setProperty("contentY", std::clamp(at.y() - (parent->height() / 3), 0.0, most));
        return;
    }
}

// For the demo video (see demoVideo): the window, frame by frame, piped to
// ffmpeg at 30 frames a second of real time (a frame that took longer to
// draw is repeated, so the picture keeps time with the voice), and the
// subtitle of the moment shown on the overlay.
class SceneRecorder
{
public:
    static constexpr double kLead = 0.35; // seconds of picture before the voice starts
    static constexpr int kFps = 30;
    static constexpr int kWidth = 1920; // the frames
    static constexpr int kHeight = 1080;
    // The window: a laptop's screen, drawn 1.2 times over (QT_SCALE_FACTOR=1.2) so the frames are sharp and the text big.
    static constexpr int kWindowWidth = 1600;
    static constexpr int kWindowHeight = 900;

    SceneRecorder(QQuickWindow* window, QObject* overlay, QQuickWindow* toasts)
        : m_window(window), m_overlay(overlay), m_toasts(toasts)
    {
        m_timer.setInterval(5);
        QObject::connect(&m_timer, &QTimer::timeout, [this] { tick(); });
    }
    // Frames of `size` drawn by `compose` instead of the window (the Shorts:
    // two screens in one tall frame). Before start().
    void setCompose(QSize size, std::function<QImage()> compose)
    {
        m_size = size;
        m_compose = std::move(compose);
    }
    // Windows of their own (an effect's) drawn in where they sit over the main window.
    void setExtras(std::function<QList<QQuickWindow*>()> extras) { m_extras = std::move(extras); }

    bool start(const QString& path, const QJsonArray& lines)
    {
        if (m_ffmpeg.state() == QProcess::NotRunning && !prepare(path)) return false;
        m_lines = lines;
        m_frames = 0;
        m_clock.start();
        m_timer.start();
        tick();
        return true;
    }

    // ffmpeg started, waiting for the first frame.
    bool prepare(const QString& path)
    {
        m_ffmpeg.start(u"ffmpeg"_s, {u"-y"_s, u"-loglevel"_s, u"error"_s, u"-f"_s, u"rawvideo"_s, u"-pix_fmt"_s, u"bgra"_s,
                                     u"-s"_s, u"%1x%2"_s.arg(m_size.width()).arg(m_size.height()), u"-r"_s, QString::number(kFps), u"-i"_s, u"-"_s,
                                     u"-c:v"_s, u"libx264"_s, u"-preset"_s, u"veryfast"_s, u"-crf"_s, u"14"_s, u"-pix_fmt"_s,
                                     u"yuv420p"_s, path});
        if (!m_ffmpeg.waitForStarted(10000)) {
            m_problem = u"ffmpeg did not start: "_s + m_ffmpeg.errorString();
            return false;
        }
        return true;
    }

    // Seconds since the scene started.
    [[nodiscard]] double now() const { return static_cast<double>(m_clock.elapsed()) / 1000.0; }

    bool stop()
    {
        tick();
        qInfo() << "scene recorded:" << m_frames << "frames, slowest grab" << m_grabMs << "ms";
        m_grabMs = 0;
        m_timer.stop();
        m_overlay->setProperty("sub", QString());
        m_ffmpeg.closeWriteChannel();
        if (!m_ffmpeg.waitForFinished(300000) || m_ffmpeg.exitCode() != 0) {
            m_problem = u"ffmpeg failed: "_s + QString::fromUtf8(m_ffmpeg.readAllStandardError());
            return false;
        }
        return true;
    }

    [[nodiscard]] const QString& problem() const { return m_problem; }
    [[nodiscard]] qint64 frames() const { return m_frames; }

private:
    void tick()
    {
        if (m_busy) return;
        m_busy = true;
        // The line being said: from its first word until the next line (or a moment after its last word).
        const double voice = now() - kLead;
        QString sub;
        for (qsizetype i = 0; i < m_lines.size(); ++i) {
            const QJsonObject line = m_lines.at(i).toObject();
            const double end = line.value(u"end"_s).toDouble() + 0.9;
            const double until = i + 1 < m_lines.size() ? std::min(end, m_lines.at(i + 1).toObject().value(u"start"_s).toDouble()) : end;
            if (voice >= line.value(u"start"_s).toDouble() - 0.05 && voice < until) sub = line.value(u"text"_s).toString();
        }
        if (m_overlay->property("sub").toString() != sub) m_overlay->setProperty("sub", sub);
        const auto due = static_cast<qint64>(now() * kFps) + 1;
        if (m_frames < due) {
            QElapsedTimer took;
            took.start();
            QImage frame = m_compose ? m_compose() : m_window->grabWindow();
            m_grabMs = std::max(m_grabMs, took.elapsed());
            // The messages are a window of their own, at the main window's bottom right: drawn in where they show.
            if (!m_compose && m_toasts != nullptr && m_toasts->isVisible() && m_toasts->height() > 1) {
                QPainter painter(&frame);
                painter.drawImage(QPoint(m_toasts->x() - m_window->x(), m_toasts->y() - m_window->y()), m_toasts->grabWindow());
            }
            if (!m_compose && m_extras) {
                QPainter painter(&frame);
                const qreal dpr = frame.devicePixelRatio();
                for (QQuickWindow* extra : m_extras()) {
                    if (extra == nullptr || !extra->isVisible()) continue;
                    const QRect at((extra->x() - m_window->x()), (extra->y() - m_window->y()), extra->width(), extra->height());
                    // A soft shadow under it, as a window has.
                    painter.fillRect(at.translated(6, 8), QColor(0, 0, 0, 90));
                    QImage image = extra->grabWindow();
                    image.setDevicePixelRatio(dpr);
                    painter.drawImage(at.topLeft(), image);
                }
            }
            if (frame.size() != m_size) frame = frame.scaled(m_size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            frame = frame.convertToFormat(QImage::Format_RGB32); // (blue, green, red, 255 in memory: ffmpeg's bgra)
            QByteArray bytes(frame.sizeInBytes(), Qt::Uninitialized);
            std::memcpy(bytes.data(), frame.constBits(), static_cast<std::size_t>(frame.sizeInBytes()));
            for (; m_frames < due; ++m_frames) m_ffmpeg.write(bytes);
            // Written as ffmpeg takes them; waited for only when far behind (a wait stalls the app, and its notes come late).
            constexpr qint64 kFarBehind = qint64{400} * 1024 * 1024;
            while (m_ffmpeg.bytesToWrite() > kFarBehind && m_ffmpeg.waitForBytesWritten(10000)) {}
        }
        m_busy = false;
    }

    QQuickWindow* m_window;
    QObject* m_overlay;
    QQuickWindow* m_toasts;
    QSize m_size{kWidth, kHeight};
    std::function<QImage()> m_compose;
    std::function<QList<QQuickWindow*>()> m_extras;
    QProcess m_ffmpeg;
    QElapsedTimer m_clock;
    QTimer m_timer;
    QJsonArray m_lines;
    qint64 m_frames = 0;
    qint64 m_grabMs = 0;
    bool m_busy = false;
    QString m_problem;
};

class TestQmlSmoke : public QObject
{
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<QSettings> m_settings;
    std::unique_ptr<engine::IEngine> m_engine;
    std::unique_ptr<ui::Session> m_session;
    std::unique_ptr<QQmlApplicationEngine> m_qml;
    QStringList m_warnings;

    QQuickWindow* window() const { return qobject_cast<QQuickWindow*>(m_qml->rootObjects().value(0)); }

    void settle()
    {
        QTest::qWait(150);
        QVERIFY2(m_warnings.isEmpty(), qPrintable(m_warnings.join(u'\n')));
    }

    // For looking at the screens: with GIGCHAIN_SCREENSHOTS set to a folder,
    // the window as it is now is saved there as <name>.png. Off otherwise.
    void shoot(const QString& name) const
    {
        const QString folder = qEnvironmentVariable("GIGCHAIN_SCREENSHOTS");
        if (folder.isEmpty()) return;
        QVERIFY(window()->grabWindow().save(folder + u'/' + name + u".png"_s));
    }

    // An item inside the first channel strip (delegates are not QObject
    // children of the window).
    QQuickItem* stripChild(const QString& name) const
    {
        auto* strips = window()->findChild<QObject*>(u"mixerStrips"_s);
        QQuickItem* strip = nullptr;
        if (strips == nullptr
            || !QMetaObject::invokeMethod(strips, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, strip), Q_ARG(int, 0))
            || strip == nullptr) {
            return nullptr;
        }
        return strip->findChild<QQuickItem*>(name);
    }

    // An item by its objectName in the visual tree (a Repeater's items are
    // not QObject children of the window): the first visible one, else any.
    static QQuickItem* visualChild(QQuickItem* from, const QString& name, bool visibleOnly)
    {
        for (QQuickItem* child : from->childItems()) {
            if (child->objectName() == name && (!visibleOnly || child->isVisible())) return child;
            if (QQuickItem* found = visualChild(child, name, visibleOnly)) return found;
        }
        return nullptr;
    }

    // (Visible first: an Edit and a Perform view can each have one.)
    QQuickItem* item(const QString& name) const
    {
        const QList<QQuickItem*> named = window()->findChildren<QQuickItem*>(name);
        if (const auto visibleOne = std::ranges::find_if(named, &QQuickItem::isVisible); visibleOne != named.end()) return *visibleOne;
        if (auto* found = stripChild(name)) return found;
        if (auto* found = visualChild(window()->contentItem(), name, true)) return found;
        if (!named.isEmpty()) return named.front();
        return visualChild(window()->contentItem(), name, false);
    }

    void click(const QString& name)
    {
        QQuickItem* target = item(name);
        QVERIFY2(target != nullptr, qPrintable(name));
        QTest::mouseClick(window(), Qt::LeftButton, {},
                          target->mapToScene(QPointF(target->width() / 2, target->height() / 2)).toPoint());
        QTest::qWait(20);
    }

    // A finger on a touch screen: pressed at `from`, slid to `to` the way a
    // hand moves (a frame at a time), lifted.
    QPointingDevice* m_finger = nullptr;
    void fingerDrag(QPoint from, QPoint to)
    {
        QTest::touchEvent(window(), m_finger).press(0, from);
        constexpr int kSteps = 12;
        for (int i = 1; i <= kSteps; ++i) {
            QTest::qWait(16);
            QTest::touchEvent(window(), m_finger).move(0, from + ((to - from) * i / kSteps));
        }
        QTest::touchEvent(window(), m_finger).release(0, to);
        QTest::qWait(50);
    }
    void fingerTap(QQuickItem* target)
    {
        const QPoint at = target->mapToScene(QPointF(target->width() / 2, target->height() / 2)).toPoint();
        QTest::touchEvent(window(), m_finger).press(0, at);
        QTest::qWait(30);
        QTest::touchEvent(window(), m_finger).release(0, at);
        QTest::qWait(30);
    }
    // A finger held still on `target` (at `where` in it; its middle if not given)
    // past a long press, then lifted (#120).
    void fingerHold(const QQuickItem* target, std::optional<QPointF> where = std::nullopt)
    {
        const QPoint point = target->mapToScene(where.value_or(QPointF(target->width() / 2, target->height() / 2))).toPoint();
        QTest::touchEvent(window(), m_finger).press(0, point);
        QTest::qWait(QGuiApplication::styleHints()->mousePressAndHoldInterval() + 400);
        QTest::touchEvent(window(), m_finger).release(0, point);
        QTest::qWait(50);
    }
    // Every menu open, by its name ("?" for one without), in order. A menu
    // belongs to the item it is declared in (a Repeater's delegate has no
    // QObject parent, so the items are walked, not the objects).
    // Where a menu (a popup) is drawn, in the scene.
    [[nodiscard]] static QRectF popupRect(const QObject* popup)
    {
        const auto* content = qobject_cast<QQuickItem*>(popup->property("contentItem").value<QObject*>());
        if (content == nullptr) return {};
        return {content->mapToScene({0, 0}), content->size()};
    }
    // The one menu open is at `held` (within 40 pixels of it), not where the mouse is.
    void verifyMenuAt(const QQuickItem* held) const
    {
        const QObjectList menus = shownMenus();
        QCOMPARE(menus.size(), qsizetype{1});
        const QRectF place = popupRect(menus.front());
        const QRectF target(held->mapToScene({0, 0}), held->size());
        QVERIFY2(place.top() < target.bottom() + 40 && place.left() < target.right() + 40 && place.top() > target.top() - 40
                     && place.left() > target.left() - 40,
                 qPrintable(u"the menu at %1,%2; what was held %3,%4 to %5,%6"_s.arg(place.left()).arg(place.top())
                                .arg(target.left()).arg(target.top()).arg(target.right()).arg(target.bottom())));
    }
    // The menus open now (each belongs to an item of the window, wherever it is drawn).
    [[nodiscard]] QObjectList shownMenus() const
    {
        QObjectList open;
        const std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
            for (QObject* child : item->children()) {
                if (child->inherits("QQuickMenu") && child->property("visible").toBool()) open << child;
            }
            for (QQuickItem* child : item->childItems()) walk(child);
        };
        walk(window()->contentItem());
        return open;
    }
    [[nodiscard]] QStringList openMenus() const
    {
        QStringList open;
        for (const QObject* menu : shownMenus()) open << (menu->objectName().isEmpty() ? u"?"_s : menu->objectName());
        open.sort();
        return open;
    }
    // Every open menu closed. (Closed as such, not with Escape: a menu in a
    // window of its own, over a plugin's, has no keyboard on the offscreen
    // platform the tests run on.)
    void closeMenus()
    {
        for (QObject* menu : shownMenus()) QVERIFY(QMetaObject::invokeMethod(menu, "close"));
        QTRY_VERIFY(openMenus().isEmpty());
    }
    // The windows shown (the main one, and any a click opened).
    [[nodiscard]] static int windowsShown()
    {
        const QWindowList all = QGuiApplication::topLevelWindows();
        return static_cast<int>(std::ranges::count_if(all, &QWindow::isVisible));
    }

    // Clicks a value box, types, presses Enter.
    void type(const QString& name, const QString& text)
    {
        click(name);
        for (const QChar c : text) QTest::keyClick(window(), c.toLatin1()); // keyClicks is widgets-only
        QTest::keyClick(window(), Qt::Key_Return);
        QTest::qWait(20);
    }

    // ---- The demo video's director (see demoVideo) ----------------------
    QObject* m_overlay = nullptr;
    SceneRecorder* m_recorder = nullptr;

    // The videos' setlist: six songs, the first with a chart, sections, a
    // flow and four sounds (the demo engine's), saved (the title bar names it).
    void buildDemoSetlist()
    {
        ui::DocumentController& doc = m_session->document();
        const auto part = [](const QString& name) { return QVariantMap{{u"name"_s, name}, {u"occurrence"_s, 1}}; };
        QVERIFY(doc.renameSong(0, u"Morning Light"_s));
        QVERIFY(doc.setSongTempo(0, 96));
        QVERIFY(doc.setSongChart(0, u"{comment: Verse 1}\n"
                                  "[C]Down by the [G]water we [Am]wait for the [F]morning\n"
                                  "[C]Every small [G]light on the [F]harbour wall\n"
                                  "{comment: Chorus}\n"
                                  "[F]Hold on, [G]hold on, the [Am]night is nearly [F]over\n"
                                  "[C]We are [G]almost [F]home\n"
                                  "{comment: Verse 2}\n"
                                  "[C]Out on the [G]road where the [Am]rain keeps on [F]falling\n"
                                  "[C]Every old [G]song brings me [F]back again\n"
                                  "{comment: Bridge}\n"
                                  "[Am]And if the [G]light should [F]fade\n"
                                  "[Am]I will [G]find my [F]way [G]home\n"_s));
        QVERIFY(doc.setSongFlow({part(u"Verse 1"_s), part(u"Chorus"_s), part(u"Verse 2"_s), part(u"Chorus"_s), part(u"Bridge"_s),
                                 part(u"Chorus"_s)}));
        for (int section = 0; section < 4; ++section) QVERIFY(doc.setSectionBars(section, 2));
        QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        QVERIFY(doc.setChannelName(0, u"Warm Piano"_s));
        QVERIFY(doc.addEffect(0, u"fake.reverb"_s, u"Reverb"_s));
        QVERIFY(doc.addChannel(u"fake.analog-pad"_s, u"Analog Pad"_s));
        QVERIFY(doc.setChannelName(1, u"Soft Pad"_s));
        QVERIFY(doc.setChannelVolume(1, -8.0));
        QVERIFY(doc.addEffect(1, u"fake.chorus"_s, u"Chorus"_s));
        QVERIFY(doc.addChannel(u"fake.string-ensemble"_s, u"String Ensemble"_s));
        QVERIFY(doc.setChannelName(2, u"Strings"_s));
        QVERIFY(doc.setChannelVolume(2, -12.0));
        QVERIFY(doc.addChannel(u"fake.synth-lead"_s, u"Synth Lead"_s));
        QVERIFY(doc.setChannelName(3, u"Synth Bass"_s));
        QVERIFY(doc.setChannelVolume(3, -6.0));
        QVERIFY(doc.removeSectionChannel(0, 2)); // the strings wait for the chorus
        QVERIFY(doc.removeSectionChannel(2, 2));
        const QList<std::pair<QString, QList<std::pair<QString, QString>>>> others = {
            {u"Blue Harbour"_s, {{u"fake.electric-piano"_s, u"Electric Piano"_s}, {u"fake.tonewheel-organ"_s, u"Tonewheel Organ"_s}}},
            {u"Silver Line"_s, {{u"fake.grand-piano"_s, u"Grand Piano"_s}, {u"fake.synth-lead"_s, u"Synth Lead"_s}}},
            {u"Golden Hour"_s, {{u"fake.electric-piano"_s, u"Electric Piano"_s}, {u"fake.analog-pad"_s, u"Analog Pad"_s}}},
            {u"City Rain"_s, {{u"fake.tonewheel-organ"_s, u"Tonewheel Organ"_s}}},
            {u"Last Train Home"_s, {{u"fake.grand-piano"_s, u"Grand Piano"_s}, {u"fake.string-ensemble"_s, u"String Ensemble"_s}}},
        };
        for (const auto& [name, instruments] : others) {
            QVERIFY(doc.addSong());
            const int song = static_cast<int>(doc.setlist().songs.size()) - 1;
            QVERIFY(doc.renameSong(song, name));
            QVERIFY(doc.selectPatch(song, 0));
            for (const auto& [id, instrument] : instruments) QVERIFY(doc.addChannel(id, instrument));
            if (song == 2) QVERIFY(doc.addEffect(0, u"fake.delay"_s, u"Delay"_s));
        }
        QVERIFY(doc.saveAs(m_dir->filePath(u"Saturday Gig.gigchain.json"_s))); // (the title bar names it)
    }
    // A song as a chord website shows it (chords on their own lines), for pasting.
    static QString demoPastedSong()
    {
        return u"Verse\n"
               "C              G\n"
               "Under the streetlights the city is sleeping\n"
               "Am               F\n"
               "I hear your voice in the hum of the rain\n"
               "Chorus\n"
               "F          G          C\n"
               "Carry me home, carry me home\n"
               "Am         F           G\n"
               "Back to the place where the river runs slow\n"_s;
    }

    // Waits until `seconds` into the scene's voice.
    void at(double seconds) const
    {
        while (m_recorder->now() < seconds + SceneRecorder::kLead) QTest::qWait(4);
    }
    static QPointF centre(const QQuickItem* item) { return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)); }
    static QRectF rectOf(const QQuickItem* item) { return item->mapRectToScene(QRectF(0, 0, item->width(), item->height())); }
    // The pointer glides there.
    void glide(QPointF to, int ms = 600) const
    {
        m_overlay->setProperty("glide", ms);
        m_overlay->setProperty("pointer", to);
        QTest::qWait(ms + 40);
    }
    // The pointer glides to the item and clicks it (a ripple shows the click).
    void press(const QQuickItem* target, Qt::MouseButton button = Qt::LeftButton, int ms = 600)
    {
        QVERIFY(target != nullptr);
        glide(centre(target), ms);
        QVERIFY(QMetaObject::invokeMethod(m_overlay, "click"));
        QTest::mouseClick(window(), button, {}, centre(target).toPoint());
        QTest::qWait(30);
    }
    void spot(const QRectF& area) const
    {
        m_overlay->setProperty("spot", area);
        m_overlay->setProperty("spotOn", true);
    }
    void spot(const QQuickItem* target) const
    {
        QVERIFY(target != nullptr);
        spot(rectOf(target));
    }
    void unspot() const { m_overlay->setProperty("spotOn", false); }
    // The visible items with that name, in the visual tree's order.
    [[nodiscard]] QList<QQuickItem*> shown(const QString& name) const
    {
        QList<QQuickItem*> found = findAll(window()->contentItem(), name);
        found.removeIf([](const QQuickItem* item) { return !item->isVisible() || item->width() <= 0; });
        return found;
    }
    [[nodiscard]] QQuickItem* shownOne(const QString& name) const { return shown(name).value(0); }
    // The chart's chords that a tap opens (a tap handler is not an item: the chord it sits on is).
    [[nodiscard]] QList<QQuickItem*> tappableChords() const
    {
        QList<QQuickItem*> found;
        const std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
            for (const QObject* child : item->children()) {
                if (child->objectName() == u"chordTap"_s && child->property("enabled").toBool() && item->isVisible()) found << item;
            }
            for (QQuickItem* inner : item->childItems()) walk(inner);
        };
        walk(window()->contentItem());
        return found;
    }
    // The strips of the first `count` channels, together (as much as the mixer shows of them).
    [[nodiscard]] QRectF stripsArea(int count) const
    {
        QRectF area;
        for (int i = 0; i < count; ++i) {
            if (const QQuickItem* s = strip(i)) area = area.united(rectOf(s));
        }
        if (const auto* strips = window()->findChild<QQuickItem*>(u"mixerStrips"_s)) area = area.intersected(rectOf(strips));
        return area;
    }
    // The strip of a channel (delegates are not QObject children).
    [[nodiscard]] QQuickItem* strip(int channel) const
    {
        auto* strips = window()->findChild<QObject*>(u"mixerStrips"_s);
        QQuickItem* found = nullptr;
        if (strips != nullptr) QMetaObject::invokeMethod(strips, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, found), Q_ARG(int, channel));
        return found;
    }
    // Practice: each falling note played as it lands (and let go), until `done`.
    void playAlong(QList<QVariantMap>& toPlay, QList<std::pair<int, double>>& held, const std::function<bool()>& done)
    {
        const ui::PracticeController& practice = m_session->practice();
        while (!done()) {
            QTest::qWait(4);
            for (auto it = held.begin(); it != held.end();) {
                if (practice.position() < it->second) {
                    ++it;
                    continue;
                }
                m_engine->injectNote(1, it->first, 0);
                it = held.erase(it);
            }
            for (auto it = toPlay.begin(); it != toPlay.end();) {
                const double start = it->value(u"start"_s).toDouble();
                if (practice.position() + 0.01 < start) {
                    ++it;
                    continue;
                }
                m_engine->injectNote(1, it->value(u"pitch"_s).toInt(), 96);
                held << std::pair{it->value(u"pitch"_s).toInt(), start + (it->value(u"length"_s).toDouble() * 0.9)};
                it = toPlay.erase(it);
            }
        }
    }
    void playAlong(QList<QVariantMap>& toPlay, QList<std::pair<int, double>>& held, double untilSeconds)
    {
        playAlong(toPlay, held, [this, untilSeconds] { return m_recorder->now() >= untilSeconds + SceneRecorder::kLead; });
    }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true); // (a save's backup goes to a test folder, never the player's)
        QQuickStyle::setStyle(u"Basic"_s);
        m_finger = QTest::createTouchDevice();
    }

    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        m_settings = std::make_unique<QSettings>(m_dir->filePath(u"s.ini"_s), QSettings::IniFormat);
        // As a player who has seen the welcome and this version's news: no window
        // pops up in the middle of a test (tst_community checks when they are due).
        m_settings->setValue(u"community/welcomed"_s, true);
        m_settings->setValue(u"community/lastVersion"_s, branding::version());
        m_engine = engine::createFakeEngine();
        m_session = std::make_unique<ui::Session>(*m_engine, *m_settings);
        m_session->document().newSetlist();
        QVERIFY(m_session->document().addSong());
        m_qml = std::make_unique<QQmlApplicationEngine>();
        ui::PluginIconProvider::install(*m_qml); // as main() does
        m_warnings.clear();
        connect(m_qml.get(), &QQmlEngine::warnings, this, [this](const QList<QQmlError>& warnings) {
            for (const QQmlError& w : warnings) m_warnings << w.toString();
        });
        m_qml->setInitialProperties(m_session->initialProperties());
        m_qml->loadFromModule(u"GigChain.Ui"_s, u"Main"_s);
    }

    void cleanup()
    {
        m_qml.reset(); // QML goes first: it binds to the session's objects
        m_session.reset();
        m_engine.reset();
        m_settings.reset();
        m_dir.reset();
    }

    void loadsWithoutWarnings()
    {
        QCOMPARE(m_qml->rootObjects().size(), 1);
        settle();
    }

    // The main window in a language with long words and in other scripts
    // (docs/i18n/app.md): it loads as cleanly as in English, and speaks it.
    void speaksOtherLanguages_data()
    {
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("script"); // its own letters, when not Latin
        QTest::newRow("de") << u"de"_s << QString();
        QTest::newRow("ru") << u"ru"_s << u"[\\x{0400}-\\x{04FF}]"_s;
        QTest::newRow("hi") << u"hi"_s << u"[\\x{0900}-\\x{097F}]"_s;
        QTest::newRow("ja") << u"ja"_s << u"[\\x{3040}-\\x{30FF}\\x{4E00}-\\x{9FFF}]"_s;
    }
    void speaksOtherLanguages()
    {
        QFETCH(QString, code);
        QFETCH(QString, script);
        QStringList texts;
        const std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
            if (item->isVisible()) {
                if (const QVariant text = item->property("text"); text.isValid() && !text.toString().isEmpty()) texts << text.toString();
            }
            for (QQuickItem* child : item->childItems()) walk(child);
        };
        walk(window()->contentItem()); // in English (init)
        const QStringList english = texts;
        texts.clear();
        m_qml.reset();
        ui::Language language;
        QVERIFY2(language.install(code), qPrintable(code));
        m_qml = std::make_unique<QQmlApplicationEngine>();
        ui::PluginIconProvider::install(*m_qml);
        connect(m_qml.get(), &QQmlEngine::warnings, this, [this](const QList<QQmlError>& warnings) {
            for (const QQmlError& w : warnings) m_warnings << w.toString();
        });
        m_qml->setInitialProperties(m_session->initialProperties());
        m_qml->loadFromModule(u"GigChain.Ui"_s, u"Main"_s);
        QCOMPARE(m_qml->rootObjects().size(), 1);
        settle();
        shoot(u"main-"_s + code);

        // On screen in the language: words English does not show, in its own letters.
        walk(window()->contentItem());
        QStringList translated = texts;
        translated.removeIf([&english](const QString& t) { return english.contains(t); });
        QVERIFY2(!translated.isEmpty(), qPrintable(code + u": the window shows only English"_s));
        if (!script.isEmpty()) {
            const QRegularExpression letters(script);
            QVERIFY2(std::ranges::any_of(translated, [&letters](const QString& t) { return letters.match(t).hasMatch(); }),
                     qPrintable(code + u": none of its letters on screen: "_s + translated.join(u" | "_s)));
        }
        m_qml.reset(); // (before the language goes)
    }

    // The support ask works from the keyboard: Tab reaches "Don't ask again"
    // and Space chooses it.
    void theSupportAskOptOutWorksFromTheKeyboard()
    {
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(w));
        auto* dialog = w->findChild<QObject*>(u"supportDialog"_s);
        QVERIFY(dialog != nullptr);
        QVERIFY(QMetaObject::invokeMethod(dialog, "openAs", Q_ARG(QVariant, u"month"_s)));
        settle();
        QVERIFY(dialog->property("visible").toBool());
        bool reached = false;
        for (int i = 0; i < 12 && !reached; ++i) {
            QTest::keyClick(w, Qt::Key_Tab);
            reached = w->activeFocusItem() != nullptr && w->activeFocusItem()->objectName() == u"supportNever"_s;
        }
        QVERIFY2(reached, "Tab never reached Don't ask again");
        QTest::keyClick(w, Qt::Key_Space);
        settle();
        QVERIFY(m_settings->value(u"community/neverAsk"_s, false).toBool());
        QVERIFY(!dialog->property("visible").toBool());
    }

    // In a short window the support ask's ways to help scroll, and its
    // buttons stay on screen (a touch screen has no other way to them).
    void theSupportAskFitsAShortWindow()
    {
        QQuickWindow* w = window();
        w->resize(900, 400);
        QVERIFY(QTest::qWaitForWindowExposed(w));
        auto* dialog = w->findChild<QObject*>(u"supportDialog"_s);
        QVERIFY(dialog != nullptr);
        QVERIFY(QMetaObject::invokeMethod(dialog, "openAs", Q_ARG(QVariant, u"month"_s)));
        settle();
        for (const QString& name : {u"supportNever"_s, u"supportClose"_s}) {
            QQuickItem* button = item(name);
            QVERIFY2(button != nullptr && button->isVisible(), qPrintable(name));
            const QRectF onScreen = button->mapRectToScene(QRectF(0, 0, button->width(), button->height()));
            QVERIFY2(onScreen.top() >= 0 && onScreen.bottom() <= w->height(),
                     qPrintable(u"%1 at %2-%3 in a %4 px window"_s.arg(name).arg(onScreen.top()).arg(onScreen.bottom()).arg(w->height())));
        }
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        settle();
    }

    // What's new offers Support (donate or sponsor) first, and every button fits inside the window
    // (none pushed off its right edge).
    void whatsNewOffersSupportAndItsButtonsFit()
    {
        QQuickWindow* w = window();
        w->resize(1280, 800);
        QVERIFY(QTest::qWaitForWindowExposed(w));
        auto* dialog = w->findChild<QObject*>(u"whatsNewDialog"_s);
        QVERIFY(dialog != nullptr);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        settle();
        const qreal left = dialog->property("x").toReal();
        const qreal right = left + dialog->property("width").toReal();
        if (const QString to = qEnvironmentVariable("GIGCHAIN_SHOT_WHATSNEW"); !to.isEmpty()) QVERIFY(w->grabWindow().save(to));
        for (const QString& name : {u"whatsNewSupport"_s, u"whatsNewStar"_s, u"whatsNewClose"_s}) {
            QQuickItem* button = item(name);
            QVERIFY2(button != nullptr && button->isVisible(), qPrintable(name));
            const QRectF place = button->mapRectToScene(QRectF(0, 0, button->width(), button->height()));
            // Inside What's new, and on screen (all four edges of the app's window).
            QVERIFY2(place.left() >= left && place.right() <= right,
                     qPrintable(u"%1 at %2-%3, What's new %4-%5"_s.arg(name).arg(place.left()).arg(place.right()).arg(left).arg(right)));
            QVERIFY2(QRectF(0, 0, w->width(), w->height()).contains(place),
                     qPrintable(u"%1 at %2,%3 %4x%5, off the %6x%7 window"_s.arg(name).arg(place.x()).arg(place.y()).arg(place.width())
                                    .arg(place.height()).arg(w->width()).arg(w->height())));
        }
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        settle();
    }

    void performModeToggles()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->setProperty("performMode", true));
        settle();
        auto* name = root->findChild<QObject*>(u"performPatchName"_s);
        QVERIFY(name != nullptr);
        QCOMPARE(name->property("text").toString(), u"Sound 1"_s);
        // The chart, big, on stage.
        QVERIFY(m_session->document().setSongChart(0, u"{comment: Verse}\n[C]Hello [G]world\n"_s));
        settle();
        auto* song = root->findChild<QObject*>(u"performSongName"_s);
        QVERIFY(song != nullptr);
        QCOMPARE(song->property("text").toString(), u"Song 1"_s);
        auto* chart = root->findChild<QQuickItem*>(u"performChart"_s);
        QVERIFY(chart != nullptr);
        QVERIFY(chart->property("contentHeight").toDouble() > 40); // the lines are there
        shoot(u"perform"_s);
        auto* panic = root->findChild<QObject*>(u"panicButton"_s); // in the toolbar, as MainStage's
        QVERIFY(panic != nullptr);
        QVERIFY(QMetaObject::invokeMethod(panic, "clicked"));
        const ui::Notifications& shown = *m_session->document().notifications();
        QVERIFY(shown.rowCount() > 0 && shown.text(shown.rowCount() - 1).contains(u"Panic"_s));
        QVERIFY(root->setProperty("performMode", false));
        settle();
    }

    // On stage, as MainStage and Gig Performer lay it out: a slim header
    // (previous, the song, next), the song's parts as tiles, and the chart
    // filling the rest. Panic is the toolbar's (no second, bigger one).
    void performIsTheChartWithASlimHeaderAndTheSongsParts()
    {
        QObject* root = m_qml->rootObjects().value(0);
        window()->resize(1600, 900);
        QVERIFY(m_session->document().addSong());
        QVERIFY(m_session->document().selectPatch(0, 0));
        QVERIFY(m_session->document().setSongChart(
            0, u"{comment: Verse}\n[C]Hello [G]world\n[Am]Here we [F]go\n{comment: Chorus}\n[F]Sing it [G]loud\n"_s));
        QVERIFY(root->setProperty("performMode", true));
        settle();
        shoot(u"perform-song"_s);
        QVERIFY(root->findChild<QObject*>(u"performPanic"_s) == nullptr);
        // The chart has the screen: the mixer and keyboard stay closed on
        // stage unless asked for, and Edit keeps its own.
        QCOMPARE(root->property("mixerOpen").toBool(), false);
        QCOMPARE(root->property("keyboardOpen").toBool(), false);
        QCOMPARE(root->property("editMixerOpen").toBool(), true);

        // Previous and next: small, in the header, next to the song's name.
        auto* previous = root->findChild<QQuickItem*>(u"performPrevious"_s);
        auto* next = root->findChild<QQuickItem*>(u"performNext"_s);
        auto* chart = root->findChild<QQuickItem*>(u"performChart"_s);
        QVERIFY(previous != nullptr && next != nullptr && chart != nullptr);
        QVERIFY2(previous->height() <= 56 && previous->width() <= 64, "previous is a small header button");
        QVERIFY2(next->height() <= 56 && next->width() <= 64, "next is a small header button");
        const double chartTop = chart->mapToScene({0, 0}).y();
        QVERIFY2(previous->mapToScene({0, 0}).y() < chartTop, "previous sits above the chart");
        QVERIFY2(next->mapToScene({0, 0}).y() < chartTop, "next sits above the chart");
        auto* perform = root->findChild<QQuickItem*>(u"performView"_s);
        QVERIFY(perform != nullptr);
        QVERIFY2(chart->height() > perform->height() * 0.55, qPrintable(u"the chart has %1 of %2"_s.arg(chart->height()).arg(perform->height())));
        QVERIFY(QMetaObject::invokeMethod(next, "clicked"));
        QCOMPARE(m_session->document().songIndex(), 1);
        QVERIFY(QMetaObject::invokeMethod(previous, "clicked"));
        QCOMPARE(m_session->document().songIndex(), 0);

        // The song's parts, as tiles: the current one lit, a tap goes there.
        auto* parts = root->findChild<QQuickItem*>(u"performParts"_s);
        QVERIFY(parts != nullptr);
        QVERIFY(parts->isVisible());
        QCOMPARE(parts->property("count").toInt(), 2);
        shoot(u"perform-parts"_s);
        // The chart is read, not edited, on stage: no "+" to add an
        // instrument, no click-to-type length in its section titles.
        // (Delegates are the chart's visual children, not its QObject ones.)
        const auto all = [](QQuickItem* top, const QString& name) {
            QList<QQuickItem*> found;
            QList<QQuickItem*> todo{top};
            while (!todo.isEmpty()) {
                QQuickItem* item = todo.takeLast();
                if (item->objectName() == name) found << item;
                todo << item->childItems();
            }
            return found;
        };
        const auto stageItems = [&all, chart](const QString& name) {
            const QList<QQuickItem*> found = all(chart, name);
            return static_cast<int>(std::ranges::count_if(found, [](const QQuickItem* item) { return item->isVisible(); }));
        };
        QCOMPARE(stageItems(u"sectionTitle"_s), 2);
        QCOMPARE(stageItems(u"sectionAdd"_s), 0);
        QCOMPARE(stageItems(u"sectionBarsInput"_s), 0);
        const QList<QQuickItem*> bars = all(chart, u"sectionBars"_s);
        QVERIFY(!bars.isEmpty());
        QCOMPARE(bars.first()->property("editable").toBool(), false);
        QVERIFY(QMetaObject::invokeMethod(parts, "choose", Q_ARG(QVariant, 1)));
        settle();
        QCOMPARE(m_engine->songPosition().section, 1);

        // A song with no lyrics or chords says so and leads to the editor.
        QVERIFY(m_session->document().selectPatch(1, 0));
        settle();
        QVERIFY(!parts->isVisible());
        auto* add = root->findChild<QQuickItem*>(u"performAddChart"_s);
        QVERIFY(add != nullptr && add->isVisible());
        QCOMPARE(add->property("text").toString(), u"Add lyrics & chords"_s);
        auto* none = root->findChild<QQuickItem*>(u"performNoChart"_s);
        QVERIFY(none != nullptr && none->isVisible());
        QVERIFY2(none->mapToScene({0, 0}).y() > perform->mapToScene({0, 0}).y() + 100, "the message is in the open, under the header");
        shoot(u"perform-empty"_s);
        QVERIFY(QMetaObject::invokeMethod(add, "clicked"));
        settle();
        QCOMPARE(root->property("performMode").toBool(), false);
        auto* tabs = root->findChild<QObject*>(u"mainTabs"_s);
        QCOMPARE(tabs->property("currentIndex").toInt(), 0); // the chart tab
    }

    // #115: the main area opens on the tab last used (the Instrument tab opens
    // the selected plugin's window, which is what some keyboards' screens follow).
    void theMainAreaReopensOnTheLastTab()
    {
        auto* root = m_qml->rootObjects().constFirst();
        settle();
        auto* tabs = root->findChild<QObject*>(u"mainTabs"_s);
        QVERIFY(tabs != nullptr);
        QCOMPARE(tabs->property("currentIndex").toInt(), 0); // the chart, until another is chosen
        QVERIFY(tabs->setProperty("currentIndex", 1));
        settle();
        QCOMPARE(m_session->settingsController().mainTab(), 1);

        // The next start.
        m_qml = std::make_unique<QQmlApplicationEngine>();
        ui::PluginIconProvider::install(*m_qml);
        m_qml->setInitialProperties(m_session->initialProperties());
        m_qml->loadFromModule(u"GigChain.Ui"_s, u"Main"_s);
        QCOMPARE(m_qml->rootObjects().size(), 1);
        settle();
        tabs = m_qml->rootObjects().constFirst()->findChild<QObject*>(u"mainTabs"_s);
        QVERIFY(tabs != nullptr);
        QCOMPARE(tabs->property("currentIndex").toInt(), 1);
    }

    // On stage with a touch screen: Play, Next part and Loop part are big
    // enough for a finger and work with one; a part tile tapped is where the
    // song goes; a finger slid over the chart scrolls it (and plays nothing,
    // even when it starts on a tile or a chord).
    void aFingerPlaysAndScrollsOnStage()
    {
        QObject* root = m_qml->rootObjects().value(0);
        window()->resize(1400, 800);
        ui::DocumentController& doc = m_session->document();
        QString chart = u"{comment: Verse}\n"_s;
        for (int i = 0; i < 30; ++i) chart += u"[C]Line [G]of the [Am]long [F]verse\n"_s;
        chart += u"{comment: Chorus}\n[F]Sing it [G]loud\n"_s;
        QVERIFY(doc.setSongChart(0, chart));
        QVERIFY(doc.selectPatch(0, 0));
        QVERIFY(root->setProperty("performMode", true));
        QVERIFY(QTest::qWaitForWindowExposed(window()));
        settle();

        auto* play = item(u"performPlay"_s);
        auto* nextPart = item(u"performNextPart"_s);
        auto* loopPart = item(u"performLoopPart"_s);
        QVERIFY(play != nullptr && nextPart != nullptr && loopPart != nullptr);
        for (QQuickItem* button : {play, nextPart, loopPart}) {
            QVERIFY2(button->isVisible() && button->height() >= 44,
                     qPrintable(u"%1 is %2 px high: too small for a finger"_s.arg(button->objectName()).arg(button->height())));
        }
        shoot(u"perform-transport"_s);

        // A tile tapped (stopped): that part is where the song is.
        const QList<QQuickItem*> tiles = findAll(item(u"performParts"_s), u"performPart"_s);
        QCOMPARE(tiles.size(), 2);
        QVERIFY(tiles.at(1)->height() >= 44);
        auto* stage = item(u"performChart"_s);
        QVERIFY(stage != nullptr);
        fingerTap(tiles.at(1));
        QTRY_COMPARE(m_engine->songPosition().section, 1);
        // #34: the chart goes to the part tapped (the chorus, under the long verse).
        QTRY_VERIFY2(stage->property("contentY").toReal() > 300,
                     qPrintable(u"the chart is at %1"_s.arg(stage->property("contentY").toReal())));
        fingerTap(tiles.at(0));
        QTRY_COMPARE(m_engine->songPosition().section, 0);
        QTRY_COMPARE(stage->property("contentY").toReal(), 0.0);

        // A finger slid up the chart scrolls it, even starting on a chord.
        QVERIFY(stage->property("contentHeight").toReal() > stage->height());
        const QPoint start = stage->mapToScene(QPointF(stage->width() / 2, stage->height() * 0.8)).toPoint();
        fingerDrag(start, start - QPoint(0, 300));
        QTRY_VERIFY2(stage->property("contentY").toReal() > 100,
                     qPrintable(u"the chart scrolled to %1"_s.arg(stage->property("contentY").toReal())));
        QCOMPARE(m_engine->songPosition().section, 0); // nothing was tapped on the way

        // Play, by finger: the song plays; Loop part lights; Stop.
        fingerTap(play);
        QTRY_VERIFY(m_engine->songPosition().playing);
        QTRY_VERIFY(loopPart->isEnabled()); // (it opens once the screen has seen the song playing)
        fingerTap(loopPart);
        QTRY_VERIFY(loopPart->property("checked").toBool());
        fingerTap(play);
        QTRY_VERIFY(!m_engine->songPosition().playing);
    }

    // Picks `entry` in the toolbar's Mixer menu, as a player would.
    void pickMixerPlace(const QString& entry)
    {
        click(u"mixerButton"_s);
        QTRY_VERIFY2(item(entry) != nullptr && item(entry)->isVisible(), qPrintable(entry));
        click(entry);
        settle();
    }

    // The mixer's place, from the toolbar's Mixer button (one button: its
    // menu): down the right or left side, its strips upright as along the
    // bottom (channels, then the aux and the master); hidden; back.
    void theMixerGoesDownASideFromItsButtonsMenu()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        QVERIFY(doc.addChannel(u"fake.analog-pad"_s, u"Analog Pad"_s));
        window()->resize(1600, 1000);
        settle();
        auto* layout = m_qml->rootObjects().value(0)->property("mixerLayout").value<QObject*>();
        QVERIFY(layout != nullptr);
        QVERIFY(item(u"mixerBottom"_s)->isVisible());
        // A 1080p screen's window (1600x1000, the loop station shown): the strip's
        // fader keeps room to ride a level (it had 83 pixels, under the mixer's cap of 60% of the room).
        {
            QQuickItem* fader = findItem(item(u"mixerBottom"_s), u"channelFader"_s);
            QVERIFY(fader != nullptr);
            QTRY_VERIFY2(fader->height() >= 140, qPrintable(u"the fader is %1 high"_s.arg(fader->height())));
            // A short strip that plays an audio input still says INPUT (its slot names no instrument).
            QVERIFY(doc.addInputChannel(1, 2));
            const auto saysInput = [this] {
                const QList<QQuickItem*> labels = findAll(item(u"mixerBottom"_s), u"sectionLabel"_s);
                return std::ranges::any_of(labels, [](QQuickItem* label) {
                    return label->isVisible() && label->property("text").toString() == u"INPUT"_s;
                });
            };
            QTRY_VERIFY2(saysInput(), "no INPUT label on the input's strip");
        }
        // "" when its strips stand upright (the fader taller than wide) with the aux and master in sight, else what was found.
        const auto notUpright = [](QQuickItem* in) -> QString {
            auto* strips = in->findChild<QQuickItem*>(u"mixerStrips"_s);
            if (strips == nullptr) return u"no strips"_s;
            QQuickItem* fader = findItem(strips, u"channelFader"_s);
            if (fader == nullptr) return u"no fader in %1 strips"_s.arg(strips->property("count").toInt());
            if (!fader->isVisible() || fader->height() <= fader->width()) return u"a fader %1x%2"_s.arg(fader->width()).arg(fader->height());
            for (const QString& bus : {u"auxStrip"_s, u"masterFader"_s}) {
                auto* busItem = in->findChild<QQuickItem*>(bus);
                if (busItem == nullptr || !busItem->isVisible() || busItem->width() <= 0) return bus + u" not in sight"_s;
            }
            return {};
        };
        pickMixerPlace(u"mixerAtRight"_s);
        auto* right = qobject_cast<QQuickItem*>(window()->findChild<QObject*>(u"mixerRight"_s));
        QVERIFY(right != nullptr);
        QTRY_VERIFY(right->isVisible() && right->property("item").value<QQuickItem*>() != nullptr);
        auto* side = right->property("item").value<QQuickItem*>();
        QVERIFY(!item(u"mixerBottom"_s)->isVisible());
        QTRY_VERIFY2(notUpright(side).isEmpty(), qPrintable(notUpright(side)));
        QVERIFY(right->mapToScene({0, 0}).x() > window()->width() / 2.0); // down the right
        QCOMPARE(layout->property("placement").toInt(), 2);
        shoot(u"mixer-right"_s);
        pickMixerPlace(u"mixerAtLeft"_s);
        auto* left = qobject_cast<QQuickItem*>(window()->findChild<QObject*>(u"mixerLeft"_s));
        QTRY_VERIFY(left != nullptr && left->isVisible() && left->property("item").value<QQuickItem*>() != nullptr);
        QTRY_VERIFY2(notUpright(left->property("item").value<QQuickItem*>()).isEmpty(),
                     qPrintable(notUpright(left->property("item").value<QQuickItem*>())));
        QVERIFY(left->mapToScene({0, 0}).x() < window()->width() / 2.0); // down the left
        QVERIFY(!right->isVisible());
        // Hidden: nowhere; then along the bottom again (shown by picking it).
        pickMixerPlace(u"mixerHide"_s);
        QVERIFY(!left->isVisible() && !item(u"mixerBottom"_s)->isVisible());
        pickMixerPlace(u"mixerAtBottom"_s);
        QTRY_VERIFY(item(u"mixerBottom"_s)->isVisible());
        QVERIFY(notUpright(item(u"mixerBottom"_s)).isEmpty());
        QVERIFY(!left->isVisible());
    }

    // Its own window, from the same menu: the whole mixer there, gone from
    // the main window; closing it (or the key) brings it back.
    void theMixerDetachesIntoItsOwnWindow()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        settle();
        const auto mixerWindow = [] {
            const QWindowList all = QGuiApplication::topLevelWindows();
            const auto it = std::ranges::find_if(all, [](const QWindow* w) { return w->objectName() == u"mixerWindow"_s && w->isVisible(); });
            return it != all.end() ? qobject_cast<QQuickWindow*>(*it) : nullptr;
        };
        QVERIFY(mixerWindow() == nullptr);
        pickMixerPlace(u"mixerInWindow"_s);
        QTRY_VERIFY(mixerWindow() != nullptr);
        QQuickWindow* own = mixerWindow();
        QVERIFY(!item(u"mixerBottom"_s)->isVisible()); // not in the main window as well
        auto* strips = own->findChild<QQuickItem*>(u"mixerStrips"_s);
        QVERIFY(strips != nullptr && strips->property("count").toInt() == 1);
        QVERIFY(own->findChild<QQuickItem*>(u"auxStrip"_s)->isVisible());
        if (const QString folder = qEnvironmentVariable("GIGCHAIN_SCREENSHOTS"); !folder.isEmpty()) {
            QVERIFY(own->grabWindow().save(folder + u"/mixer-window.png"_s));
        }
        // Closed: the window goes, the mixer is back in its place.
        own->close();
        QTRY_VERIFY(mixerWindow() == nullptr);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); // the window really gone, quietly
        settle();
        QTRY_VERIFY(item(u"mixerBottom"_s)->isVisible());
        // The key does both.
        auto* key = window()->findChild<QObject*>(u"keyMixerWindow"_s);
        QVERIFY(key != nullptr);
        QVERIFY(QMetaObject::invokeMethod(key, "activated"));
        QTRY_VERIFY(mixerWindow() != nullptr);
        QVERIFY(QMetaObject::invokeMethod(key, "activated"));
        QTRY_VERIFY(mixerWindow() == nullptr);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        settle();
    }

    // Sustain Pads from the toolbar's button: its unit under the main area;
    // tapping a key plays the pad there (the engine hears it on, in that
    // key), tapping it again fades it out; Activate does the same; Detach
    // puts the unit in a window of its own (gone from the main window), and
    // closing that window brings it back.
    void sustainPadsPlayFromTheirPanelAndDetach()
    {
        window()->resize(1600, 1000);
        settle();
        auto* pads = m_qml->rootObjects().value(0)->property("sustainPads").value<QObject*>();
        QVERIFY(pads != nullptr);
        // The engine meters the pad while it sounds (the demo engine: while it is on).
        const auto sounding = [this] { return m_engine->sustainPadsLevel().peak > 0.0F; };
        QVERIFY(!sounding());
        QVERIFY(window()->findChild<QQuickItem*>(u"sustainPadsBar"_s) == nullptr); // hidden at first
        click(u"sustainPadsButton"_s);
        QTRY_VERIFY(item(u"sustainPadsInBar"_s) != nullptr && item(u"sustainPadsInBar"_s)->isVisible());
        click(u"sustainPadsInBar"_s);
        settle();
        QTRY_VERIFY(item(u"sustainPadsBar"_s) != nullptr && item(u"sustainPadsBar"_s)->isVisible());
        QQuickItem* unit = item(u"sustainPadsBar"_s);
        QVERIFY(unit->height() > 60);
        shoot(u"sustain-pads"_s);

        // A key picked ahead (on stage, before the song): silent, ready.
        click(u"sustainKey7"_s); // G
        QTRY_COMPARE(pads->property("key").toInt(), 7);
        QTest::qWait(200);
        QVERIFY(!sounding());
        QVERIFY(!pads->property("active").toBool());
        click(u"sustainActivate"_s); // Activate: now it plays
        QTRY_VERIFY(sounding());
        click(u"sustainKey2"_s); // to D, still playing
        QTRY_COMPARE(pads->property("key").toInt(), 2);
        QVERIFY(sounding());
        click(u"sustainKey2"_s); // D again: still playing (only Activate stops it)
        QTest::qWait(200);
        QVERIFY(sounding());
        click(u"sustainActivate"_s); // Activate again: off
        QTRY_VERIFY(!sounding());
        click(u"sustainActivate"_s);
        QTRY_VERIFY(sounding());
        // Panic: the pad too, switched off on its panel.
        click(u"panicButton"_s);
        QTRY_VERIFY(!pads->property("active").toBool());
        QTRY_VERIFY(!sounding());
        click(u"sustainActivate"_s);
        QTRY_VERIFY(sounding());
        click(u"sustainNextPad"_s);
        QTRY_COMPARE(pads->property("preset").toInt(), 2); // (Lush, the first, then Dark)
        click(u"sustainOctaveUp"_s);
        QTRY_COMPARE(pads->property("octave").toInt(), 1);

        const auto padsWindow = [] {
            const QWindowList all = QGuiApplication::topLevelWindows();
            const auto it = std::ranges::find_if(all, [](const QWindow* w) { return w->objectName() == u"sustainPadsWindow"_s && w->isVisible(); });
            return it != all.end() ? qobject_cast<QQuickWindow*>(*it) : nullptr;
        };
        QVERIFY(padsWindow() == nullptr);
        click(u"sustainDetach"_s);
        QTRY_VERIFY(padsWindow() != nullptr);
        QQuickWindow* own = padsWindow();
        // Not in the main window as well (its window is a child of the main one: its own loader is checked).
        auto* here = window()->findChild<QObject*>(u"sustainPadsHere"_s);
        QVERIFY(here != nullptr);
        QTRY_VERIFY(!here->property("active").toBool());
        QVERIFY(own->findChild<QQuickItem*>(u"sustainActivate"_s) != nullptr);
        QVERIFY(sounding()); // still playing: the window is only where it is
        if (const QString folder = qEnvironmentVariable("GIGCHAIN_SCREENSHOTS"); !folder.isEmpty()) {
            QVERIFY(own->grabWindow().save(folder + u"/sustain-pads-window.png"_s));
        }
        own->close();
        QTRY_VERIFY(padsWindow() == nullptr);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        settle();
        QTRY_VERIFY(item(u"sustainPadsBar"_s) != nullptr && item(u"sustainPadsBar"_s)->isVisible());
        // Its channel strip in the mixer, as a channel's: an instrument
        // dropped on it plays the pad (its name on the panel, Pads Pro's
        // square and Motion gone: its own window has them); right-click its
        // instrument: Pads Pro again; its mute.
        QTRY_VERIFY(item(u"sustainPadsStrip"_s) != nullptr && item(u"sustainPadsStrip"_s)->isVisible());
        auto* drop = item(u"sustainPadsStrip"_s)->findChild<QObject*>(u"sustainPadsDrop"_s);
        QVERIFY(drop != nullptr);
        const QVariantMap dropped{{u"pluginId"_s, u"fake.analog-pad"_s}, {u"name"_s, u"Analog Pad"_s}, {u"kind"_s, u"instrument"_s}};
        QVERIFY(QMetaObject::invokeMethod(drop, "acceptDrop", Q_ARG(QVariant, dropped)));
        QTRY_COMPARE(pads->property("instrumentId").toString(), u"fake.analog-pad"_s);
        QTRY_COMPARE(item(u"sustainPadName"_s)->property("text").toString(), u"Analog Pad"_s);
        QCOMPARE(item(u"sustainInstrumentSlot"_s)->property("text").toString(), u"Analog Pad"_s);
        QVERIFY(!item(u"sustainXY"_s)->isVisible());
        QVERIFY(!item(u"sustainMotion"_s)->isVisible());
        shoot(u"sustain-pads-vst"_s);
        QQuickItem* slot = item(u"sustainInstrumentSlot"_s);
        QTest::mouseClick(window(), Qt::RightButton, {}, slot->mapToScene(QPointF(slot->width() / 2, slot->height() / 2)).toPoint());
        QTRY_VERIFY(item(u"sustainUsePadsPro"_s) != nullptr && item(u"sustainUsePadsPro"_s)->isVisible());
        click(u"sustainUsePadsPro"_s);
        QTRY_COMPARE(pads->property("instrumentId").toString(), QString());
        QTRY_VERIFY(item(u"sustainXY"_s)->isVisible());
        click(u"sustainPadsMute"_s);
        QTRY_VERIFY(pads->property("muted").toBool());
        click(u"sustainPadsMute"_s);
        QTRY_VERIFY(!pads->property("muted").toBool());
        settle();

        // Hidden from the menu: gone, still playing until switched off.
        click(u"sustainPadsButton"_s);
        QTRY_VERIFY(item(u"sustainPadsHide"_s) != nullptr && item(u"sustainPadsHide"_s)->isVisible());
        click(u"sustainPadsHide"_s);
        settle();
        QTRY_VERIFY(item(u"sustainPadsBar"_s) == nullptr);
        QVERIFY(sounding());
    }

    // A short window (a laptop, the keyboard shown): the mixer takes at most
    // its share, and each strip fits inside it, its fader shorter, its mute,
    // solo and name plate still in sight (they were pushed under the keyboard).
    // However narrow the window, its minimise, maximise and close buttons
    // are in sight, and so is every toolbar button that matters (the row
    // gives way: its least needed parts step aside, never these).
    void theToolbarFitsANarrowWindow()
    {
        auto* row = window()->findChild<QQuickItem*>(u"toolbarRow"_s);
        auto* controls = window()->findChild<QQuickItem*>(u"windowControls"_s);
        QVERIFY(row != nullptr && controls != nullptr);
        for (const int width : {1920, 1600, 1440, 1366, 1280}) {
            window()->resize(width, 900);
            settle();
            // (The row fits itself once the window has its new size: waited for, as a busy machine is slower.)
            QTRY_VERIFY2(window()->width() == width && row->width() < width - controls->width()
                             && row->implicitWidth() <= row->width() + 0.5,
                         qPrintable(u"%1 px: the row needs %2 px, has %3"_s.arg(width).arg(row->implicitWidth()).arg(row->width())));
            const double rowRight = row->mapToScene({row->width(), 0}).x();
            qInfo().noquote() << u"%1 px wide: the row needs %2 px, has %3"_s.arg(width).arg(row->implicitWidth()).arg(row->width());
            QVERIFY2(controls->isVisible(), qPrintable(u"%1 px: the window's buttons are hidden"_s.arg(width)));
            QVERIFY2(controls->mapToScene({controls->width(), 0}).x() <= width + 0.5,
                     qPrintable(u"%1 px: the window's buttons run off the window"_s.arg(width)));
            for (const QString& name : {u"panicButton"_s, u"mixerButton"_s, u"panelButton"_s, u"sustainPadsButton"_s,
                                        u"settingsButton"_s, u"helpButton"_s}) {
                QQuickItem* button = item(name);
                QVERIFY2(button != nullptr, qPrintable(name));
                const double right = button->mapToScene({button->width(), 0}).x();
                QVERIFY2(right <= rowRight + 0.5, qPrintable(u"%1 px: %2 is cut off (ends at %3, the row at %4)"_s
                                                                .arg(width).arg(name).arg(right).arg(rowRight)));
            }
        }
    }

    void aShortWindowKeepsWholeStripsInSight()
    {
        window()->resize(1400, 760);
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        QVERIFY(QTest::qWaitForWindowExposed(window()));
        settle();
        auto* strips = window()->findChild<QQuickItem*>(u"mixerStrips"_s);
        QVERIFY(strips != nullptr);
        QQuickItem* plate = findItem(strips, u"stripNamePlate"_s);
        QVERIFY(plate != nullptr);
        const double plateBottom = plate->mapToScene({0, plate->height()}).y();
        const double stripsBottom = strips->mapToScene({0, strips->height()}).y();
        const double keyboardTop = window()->findChild<QQuickItem*>(u"keyboardView"_s)->mapToScene({0, 0}).y();
        QVERIFY2(plateBottom <= stripsBottom + 0.5, qPrintable(u"the name plate ends at %1, the strips at %2"_s.arg(plateBottom).arg(stripsBottom)));
        QVERIFY2(stripsBottom <= keyboardTop + 0.5, qPrintable(u"the strips end at %1, under the keyboard at %2"_s.arg(stripsBottom).arg(keyboardTop)));
    }

    // In the setlist a finger slid over the songs scrolls the list; it does
    // not drag a song to another place (a mouse still does).
    void aFingerScrollsTheSetlist()
    {
        window()->resize(1400, 700);
        ui::DocumentController& doc = m_session->document();
        for (int i = 0; i < 40; ++i) QVERIFY(doc.addSong());
        QVERIFY(doc.selectPatch(0, 0));
        QVERIFY(QTest::qWaitForWindowExposed(window()));
        settle();
        auto* list = window()->findChild<QQuickItem*>(u"setlistList"_s);
        QVERIFY(list != nullptr);
        QVERIFY(list->property("contentHeight").toReal() > list->height());
        const double before = list->property("contentY").toReal();
        QStringList order;
        for (const core::Song& song : doc.setlist().songs) order << song.id.value();
        const QPoint start = list->mapToScene(QPointF(list->width() / 2, list->height() * 0.7)).toPoint();
        fingerDrag(start, start - QPoint(0, 250));
        QTRY_VERIFY2(list->property("contentY").toReal() > before + 100,
                     qPrintable(u"the list scrolled from %1 to %2"_s.arg(before).arg(list->property("contentY").toReal())));
        QStringList after;
        for (const core::Song& song : doc.setlist().songs) after << song.id.value();
        QCOMPARE(after, order); // no song was moved
    }

    // #94: a strip dragged by its grip goes where it is dropped (a mouse or
    // a finger); past the edge the strips scroll along; on stage there is
    // no grip (nothing moved by accident in a song).
    void aStripIsDraggedByItsGripIntoAnotherPlace()
    {
        window()->resize(1400, 760);
        ui::DocumentController& doc = m_session->document();
        for (const QString& name : {u"Piano"_s, u"Organ"_s, u"Pad"_s}) QVERIFY(doc.addChannel(u"demo.piano"_s, name));
        const auto names = [&doc] {
            QStringList list;
            for (const core::Channel& c : doc.currentPatch()->channels) list << c.name;
            return list;
        };
        QCOMPARE(names(), (QStringList{u"Piano"_s, u"Organ"_s, u"Pad"_s}));
        QQuickWindow* w = window();
        QVERIFY(QTest::qWaitForWindowExposed(w));
        settle();
        auto* strips = w->findChild<QQuickItem*>(u"mixerStrips"_s);
        QVERIFY(strips != nullptr);
        const auto stripAt = [strips](int index) {
            QQuickItem* strip = nullptr;
            QMetaObject::invokeMethod(strips, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, strip), Q_ARG(int, index));
            return strip;
        };
        const auto gripOf = [&stripAt](int index) {
            QQuickItem* strip = stripAt(index);
            QQuickItem* grip = strip != nullptr ? strip->findChild<QQuickItem*>(u"stripGrip"_s) : nullptr;
            return grip != nullptr ? grip->mapToScene(QPointF(grip->width() / 2, grip->height() / 2)).toPoint() : QPoint();
        };
        const auto leftOf = [&stripAt](int index) {
            QQuickItem* strip = stripAt(index);
            return strip->mapToScene(QPointF(strip->width() * 0.2, strip->height() / 2)).toPoint();
        };
        QVERIFY(!gripOf(2).isNull());
        doc.setSelectedChannel(1); // Organ
        settle();

        // The mouse: Pad onto Piano's left half -> first.
        QPoint from = gripOf(2);
        QPoint to = QPoint(leftOf(0).x(), from.y());
        QTest::mousePress(w, Qt::LeftButton, {}, from);
        for (int i = 1; i <= 12; ++i) QTest::mouseMove(w, from + ((to - from) * i / 12), 15);
        auto* marker = w->findChild<QQuickItem*>(u"stripDropMarker"_s);
        QVERIFY(marker != nullptr);
        QVERIFY(marker->isVisible()); // where it will land, shown while dragging
        shoot(u"strip-drag"_s);
        QTest::mouseRelease(w, Qt::LeftButton, {}, to);
        QTRY_COMPARE(names(), (QStringList{u"Pad"_s, u"Piano"_s, u"Organ"_s}));
        QCOMPARE(doc.selectedChannel(), 2); // still the Organ
        QVERIFY(!marker->isVisible());
        settle();

        // A finger: Pad (now first) to the far right.
        from = gripOf(0);
        to = QPoint(stripAt(2)->mapToScene(QPointF(stripAt(2)->width() * 0.8, 0)).toPoint().x(), from.y());
        fingerDrag(from, to);
        QTRY_COMPARE(names(), (QStringList{u"Piano"_s, u"Organ"_s, u"Pad"_s}));
        QVERIFY(doc.undo());
        QCOMPARE(names(), (QStringList{u"Pad"_s, u"Piano"_s, u"Organ"_s}));
        settle();

        // More strips than fit: held at the edge, the strips scroll along, all
        // the way to the last (the held strip's own place long out of view).
        for (int i = 0; i < 14; ++i) QVERIFY(doc.addChannel(u"demo.piano"_s, u"Extra"_s));
        settle();
        strips->setProperty("contentX", 0);
        settle();
        const qreal most = strips->property("originX").toReal() + strips->property("contentWidth").toReal() - strips->width();
        QVERIFY(most > strips->width()); // (far more strips than fit)
        from = gripOf(0);
        to = QPoint(strips->mapToScene(QPointF(strips->width() - 6, 0)).toPoint().x(), from.y());
        QTest::mousePress(w, Qt::LeftButton, {}, from);
        for (int i = 1; i <= 12; ++i) QTest::mouseMove(w, from + ((to - from) * i / 12), 15);
        QTRY_VERIFY2_WITH_TIMEOUT(strips->property("contentX").toReal() >= most - 1,
                                  qPrintable(u"scrolled to %1 of %2"_s.arg(strips->property("contentX").toReal()).arg(most)), 10000);
        QTest::mouseMove(w, to + QPoint(-1, 0), 15); // (still held, at the end)
        QTest::mouseRelease(w, Qt::LeftButton, {}, to);
        QTRY_COMPARE(names().last(), u"Pad"_s); // dropped last
        QVERIFY(strips->property("interactive").toBool()); // the drag is over: the strips scroll again
        QVERIFY(!marker->isVisible());
        settle();

        // The strips rebuilt mid-drag (another sound, from a pedal): the drag
        // is off and the strips scroll again.
        strips->setProperty("contentX", 0);
        settle();
        from = gripOf(1);
        QTest::mousePress(w, Qt::LeftButton, {}, from);
        for (int i = 1; i <= 4; ++i) QTest::mouseMove(w, from + QPoint(10 * i, 0), 15);
        QVERIFY(!strips->property("interactive").toBool()); // (dragging)
        QVERIFY(doc.addPatch(0));
        QVERIFY(doc.selectPatch(0, 1));
        settle();
        QTest::mouseRelease(w, Qt::LeftButton, {}, from + QPoint(40, 0));
        QTRY_VERIFY(strips->property("interactive").toBool());
        QVERIFY(doc.selectPatch(0, 0));
        settle();

        // On stage: no grip.
        QVERIFY(strips->parentItem() != nullptr);
        auto* mixer = w->findChild<QObject*>(u"mixerBottom"_s);
        QVERIFY(mixer != nullptr);
        QVERIFY(mixer->setProperty("editable", false));
        settle();
        auto* grip = stripAt(0)->findChild<QQuickItem*>(u"stripGrip"_s);
        QVERIFY(grip != nullptr && !grip->isVisible());
        QVERIFY(mixer->setProperty("editable", true));
        settle();
    }

    // A channel is named after the sound it plays: double-click its name
    // plate, type, Enter (F2 does the same for the strip clicked).
    void aChannelIsRenamedOnItsStrip()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Analog Lab V"_s));
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Analog Lab V"_s));
        QCOMPARE(doc.currentPatch()->channels.at(1).name, u"Analog Lab V 2"_s);
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        settle();
        QQuickItem* plate = stripChild(u"stripNamePlate"_s);
        QVERIFY(plate != nullptr);
        const QPoint at = plate->mapToScene(QPointF(plate->width() / 2, plate->height() / 2)).toPoint();
        QTest::mouseDClick(w, Qt::LeftButton, {}, at);
        QQuickItem* field = stripChild(u"stripNameField"_s);
        QVERIFY(field != nullptr);
        QTRY_VERIFY(field->isVisible() && field->hasActiveFocus());
        QVERIFY(field->setProperty("text", u"Classic American Piano"_s));
        QTest::keyClick(w, Qt::Key_Return);
        QTRY_COMPARE(doc.currentPatch()->channels.at(0).name, u"Classic American Piano"_s);
        QVERIFY(!field->isVisible());
        settle();

        // F2 on the strip clicked.
        click(u"stripNamePlate"_s); // selects the strip (the mixer takes the keys)
        QTest::keyClick(w, Qt::Key_F2);
        QTRY_VERIFY(field->isVisible());
        QTest::keyClick(w, Qt::Key_Escape); // nothing changed
        QTRY_VERIFY(!field->isVisible());
        QCOMPARE(doc.currentPatch()->channels.at(0).name, u"Classic American Piano"_s);
    }

    // Right-click a strip's fader: Learn a keyboard knob; the banner says
    // what to do and Esc calls it off. The master fader too.
    // The Keyboard zone box: unticking "Sustain pedal" sets the channel not
    // to take it; ticking it again takes it back.
    void theZoneBoxSetsWhatAChannelTakes()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.pad"_s, u"Pad"_s));
        doc.setSelectedChannel(0);
        QVERIFY(QMetaObject::invokeMethod(&doc, "editChannel", Q_ARG(int, 0), Q_ARG(QString, u"zone"_s)));
        QQuickWindow* w = window();
        QTRY_VERIFY(findItem(w->contentItem(), u"takes_sustain"_s) != nullptr);
        QQuickItem* sustain = findItem(w->contentItem(), u"takes_sustain"_s);
        QTRY_VERIFY(sustain->isVisible());
        QVERIFY(sustain->property("checked").toBool());
        QTest::mouseClick(w, Qt::LeftButton, {}, sustain->mapToScene(QPointF(12, sustain->height() / 2)).toPoint());
        QTRY_VERIFY(!doc.currentPatch()->channels.at(0).takesSustain);
        QVERIFY(!sustain->property("checked").toBool());
        QTest::mouseClick(w, Qt::LeftButton, {}, sustain->mapToScene(QPointF(12, sustain->height() / 2)).toPoint());
        QTRY_VERIFY(doc.currentPatch()->channels.at(0).takesSustain);
        settle();
    }

    void aFaderLearnsAKeyboardKnobFromItsMenu()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano"_s));
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        settle();
        auto* status = m_qml->rootObjects().value(0)->property("engineStatus").value<QObject*>();
        QVERIFY(status != nullptr);
        QQuickItem* fader = stripChild(u"faderKnobArea"_s);
        QVERIFY(fader != nullptr);
        QTest::mouseClick(w, Qt::RightButton, {}, fader->mapToScene(QPointF(fader->width() / 2, fader->height() / 2)).toPoint());
        // The menu that opened (a menu's rows are in the window's overlay while it is open).
        const auto openLearnItem = [w]() -> QQuickItem* {
            const QList<QQuickItem*> items = findAll(w->contentItem(), u"learnKnob"_s);
            const auto open = std::ranges::find_if(items, [](const QQuickItem* item) {
                return item->isVisible() && item->property("enabled").toBool();
            });
            return open != items.end() ? *open : nullptr;
        };
        QTRY_VERIFY(openLearnItem() != nullptr);
        QQuickItem* learn = openLearnItem();
        QTest::mouseClick(w, Qt::LeftButton, {}, learn->mapToScene(QPointF(learn->width() / 2, learn->height() / 2)).toPoint());
        QTRY_COMPARE(status->property("learningMixerKnob").toInt(), 1);
        auto* banner = w->findChild<QQuickItem*>(u"knobLearnBanner"_s);
        QVERIFY(banner != nullptr);
        QTRY_VERIFY(banner->isVisible());
        shoot(u"knob-learn"_s);
        QTest::keyClick(w, Qt::Key_Escape);
        QTRY_COMPARE(status->property("learningMixerKnob").toInt(), -1);
        QVERIFY(!banner->isVisible());

        // A knob inside the plugin: the strip's menu starts learning on the
        // Instrument tab, and the banner says to move the knob in the plugin.
        QVERIFY(QMetaObject::invokeMethod(&doc, "editChannel", Q_ARG(int, 0), Q_ARG(QString, u"plugin-learn"_s)));
        QTRY_VERIFY(status->property("learningMapping").toBool());
        QTRY_VERIFY(banner->isVisible());
        auto* text = w->findChild<QQuickItem*>(u"knobLearnText"_s);
        QVERIFY(text != nullptr);
        QVERIFY2(text->property("text").toString().contains(u"in the plugin"_s), qPrintable(text->property("text").toString()));
        QCOMPARE(w->findChild<QObject*>(u"mainTabs"_s)->property("currentIndex").toInt(), 1); // the Instrument tab
        QTest::keyClick(w, Qt::Key_Escape);
        QTRY_VERIFY(!status->property("learningMapping").toBool());
    }

    // The mixer's "+ Instrument" offers the other songs' instruments ("Same
    // as in another song"); choosing one adds it to this song, shared.
    void anotherSongsInstrumentIsAddedFromTheMixer()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano"_s));
        QVERIFY(doc.setChannelName(0, u"Warm Piano"_s));
        QVERIFY(doc.addSong());
        QVERIFY(doc.selectPatch(1, 0));
        settle();
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        click(u"addInstrumentChannel"_s);
        // (A submenu's entries are on screen only while it is open: found by name.)
        QObject* root = m_qml->rootObjects().value(0);
        QTRY_VERIFY(!root->findChildren<QObject*>(u"sharedInstrument"_s).isEmpty());
        QObject* entry = root->findChildren<QObject*>(u"sharedInstrument"_s).front();
        QVERIFY2(entry->property("text").toString().contains(u"Warm Piano"_s), qPrintable(entry->property("text").toString()));
        QVERIFY(QMetaObject::invokeMethod(entry, "triggered"));
        QTRY_COMPARE(doc.currentPatch()->channels.size(), std::size_t{1});
        QCOMPARE(doc.currentPatch()->channels.at(0).name, u"Warm Piano"_s);
        QCOMPARE(doc.selectedInstrumentSongs(), 2);
        settle();
    }

    // #127: a strip's Save as group… keeps the sound's instruments (those
    // ticked) in the library; the mixer's Group slot adds them to another
    // song's sound, and can take the group out of the library again.
    // A sound full of strips (32): the list of strips scrolls, and the
    // dialog, its name and its Save stay inside the window.
    void theGroupDialogFitsASoundFullOfStrips()
    {
        ui::DocumentController& doc = m_session->document();
        for (int i = 0; i < 32; ++i) QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Piano %1"_s.arg(i + 1)));
        const QString longName = QString(190, u'L') + u" the end"_s;
        QVERIFY(doc.setChannelName(0, longName));
        QVERIFY(doc.addPatch(0)); // (another sound, for the end)
        QVERIFY(doc.selectPatch(0, 0));
        window()->resize(1440, 880);
        settle();
        QObject* root = m_qml->rootObjects().value(0);
        auto* dialog = root->findChild<QObject*>(u"saveGroupDialog"_s); // (a Popup: no item)
        QVERIFY(dialog != nullptr);
        QVERIFY(QMetaObject::invokeMethod(dialog, "begin"));
        QTRY_VERIFY(dialog->property("visible").toBool());
        settle();
        auto* content = qobject_cast<QQuickItem*>(dialog->property("contentItem").value<QObject*>());
        QVERIFY(content != nullptr);
        const QRectF frame(content->mapToScene({0, 0}), content->size());
        QVERIFY2(frame.top() >= 0 && frame.bottom() <= window()->height(),
                 qPrintable(u"the dialog spans %1 to %2 of %3"_s.arg(frame.top()).arg(frame.bottom()).arg(window()->height())));
        const auto* save = qobject_cast<QQuickItem*>(dialog->findChild<QObject*>(u"saveGroup"_s));
        QVERIFY(save != nullptr);
        QVERIFY(save->mapToScene({0, save->height()}).y() <= window()->height());
        // Each strip a fingertip high; the long name whole, wrapped inside the list.
        const auto* list = findItem(content, u"groupChannels"_s);
        QVERIFY(list != nullptr);
        const QList<QQuickItem*> picks = findAll(content, u"groupChannel"_s);
        QCOMPARE(picks.size(), 32);
        QQuickItem* longest = nullptr;
        for (QQuickItem* pick : picks) {
            QVERIFY2(pick->height() >= 48, qPrintable(u"a strip's row is %1 high"_s.arg(pick->height())));
            QVERIFY(pick->width() <= list->width());
            if (pick->property("text").toString() == longName) longest = pick;
        }
        QVERIFY(longest != nullptr);
        QVERIFY2(longest->height() > picks.back()->height(), "the long name is not wrapped");
        // Another sound chosen (a pedal) while it is open: closed, nothing saved.
        QVERIFY(doc.selectPatch(0, 1));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        settle();
    }

    void aGroupIsSavedFromAStripAndAddedFromTheMixer()
    {
        QDir(ui::DocumentController::instrumentGroupsFolder()).removeRecursively();
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        QVERIFY(doc.addChannel(u"fake.analog-pad"_s, u"Analog Pad"_s));
        QVERIFY(doc.setChannelName(1, u"Cellos"_s));
        QVERIFY(doc.addSong());
        QVERIFY(doc.selectPatch(0, 0));
        settle();
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        QObject* root = m_qml->rootObjects().value(0);

        // The strip's menu: Save as group…, every strip ticked to begin with.
        QQuickItem* first = nullptr;
        auto* strips = w->findChild<QObject*>(u"mixerStrips"_s);
        QVERIFY(strips != nullptr);
        QVERIFY(QMetaObject::invokeMethod(strips, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, first), Q_ARG(int, 0)));
        QVERIFY(first != nullptr);
        QTest::mouseClick(w, Qt::RightButton, {}, first->mapToScene(QPointF(first->width() / 2, 14)).toPoint());
        // (The strip builds its menu as its own child the first time it opens.)
        QTRY_VERIFY(!first->findChildren<QObject*>(u"saveAsGroup"_s).isEmpty());
        QVERIFY(QMetaObject::invokeMethod(first->findChildren<QObject*>(u"saveAsGroup"_s).front(), "triggered"));
        auto* dialog = root->findChild<QObject*>(u"saveGroupDialog"_s);
        QVERIFY(dialog != nullptr);
        QTRY_VERIFY(dialog->property("visible").toBool());
        QCOMPARE(dialog->property("picked").toList().size(), 2);
        auto* save = dialog->findChild<QObject*>(u"saveGroup"_s);
        QVERIFY(save != nullptr);
        QVERIFY(!save->property("enabled").toBool()); // (no name yet)
        // Only the cellos: the piano unticked.
        auto* content = qobject_cast<QQuickItem*>(dialog->property("contentItem").value<QObject*>());
        QVERIFY(content != nullptr);
        QList<QQuickItem*> picks = findAll(content, u"groupChannel"_s); // (a Repeater's rows: in the visual tree)
        QCOMPARE(picks.size(), 2);
        std::ranges::sort(picks, [](QQuickItem* a, QQuickItem* b) { return a->property("index").toInt() < b->property("index").toInt(); });
        QCOMPARE(picks.back()->property("text").toString(), u"Cellos"_s);
        QVERIFY(picks.front()->setProperty("checked", false));
        QVERIFY(QMetaObject::invokeMethod(picks.front(), "toggled"));
        QVERIFY(dialog->findChild<QObject*>(u"groupName"_s)->setProperty("text", u"Strings"_s));
        QTRY_VERIFY(save->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(save, "clicked"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(doc.instrumentGroups(), QStringList{u"Strings"_s});

        // Another song: its mixer's Group slot lists it; chosen, the cellos come in.
        QVERIFY(doc.selectPatch(1, 0));
        settle();
        click(u"addGroupChannels"_s);
        const auto entry = [root](const QString& name) -> QObject* {
            const QList<QObject*> found = root->findChildren<QObject*>(name);
            return found.isEmpty() ? nullptr : found.front();
        };
        QTRY_VERIFY(entry(u"groupToAdd"_s) != nullptr);
        QCOMPARE(entry(u"groupToAdd"_s)->property("text").toString(), u"Strings"_s);
        QVERIFY(QMetaObject::invokeMethod(entry(u"groupToAdd"_s), "triggered"));
        QTRY_COMPARE(doc.currentPatch()->channels.size(), std::size_t{1});
        QCOMPARE(doc.currentPatch()->channels.at(0).name, u"Cellos"_s);
        const auto& cellos = doc.currentPatch()->channels.at(0).instrument;
        if (!cellos) QFAIL("the group's cellos came without their instrument");
        QCOMPARE(cellos->pluginId, u"fake.analog-pad"_s);
        auto* menu = root->findChild<QObject*>(u"addGroupMenu"_s);
        QVERIFY(menu != nullptr);
        QTRY_VERIFY(!menu->property("visible").toBool()); // (closed by the choice)

        // Taken out of the library from the same menu.
        click(u"addGroupChannels"_s);
        QTRY_VERIFY(menu->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(entry(u"groupToRemove"_s), "triggered"));
        QTRY_VERIFY(doc.instrumentGroups().isEmpty());
        QTest::keyClick(w, Qt::Key_Escape);
        QTRY_VERIFY(!menu->property("visible").toBool());
        QVERIFY2(m_warnings.isEmpty(), qPrintable(m_warnings.join(u'\n')));
    }

    // A−/A+ in the Perform view change the chart's size, kept for next time.
    void theStageChartGrowsAndShrinks()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(m_session->document().setSongChart(0, u"[C]Hello [G]world\n"_s));
        QVERIFY(root->setProperty("performMode", true));
        settle();
        auto* bigger = root->findChild<QQuickItem*>(u"performBigger"_s);
        auto* smaller = root->findChild<QQuickItem*>(u"performSmaller"_s);
        QVERIFY(bigger != nullptr && smaller != nullptr);
        const double before = m_session->settingsController().chartTextSize();
        QVERIFY(QMetaObject::invokeMethod(bigger, "clicked"));
        QVERIFY(m_session->settingsController().chartTextSize() > before);
        QVERIFY(QMetaObject::invokeMethod(smaller, "clicked"));
        QVERIFY(QMetaObject::invokeMethod(smaller, "clicked"));
        QVERIFY(m_session->settingsController().chartTextSize() < before);
    }

    // The master strip, used with the mouse and keyboard as a person would.
    void masterFaderDragsTypesAndMutes()
    {
        window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(window()));
        auto* fader = window()->findChild<QQuickItem*>(u"masterFader"_s);
        QVERIFY(fader != nullptr);
        auto* slider = fader->findChild<QQuickItem*>(u"faderSlider"_s);
        QVERIFY(slider != nullptr);

        // Drag the fader cap down: the output gets quieter.
        const QPoint cap = slider->mapToScene(QPointF(slider->width() / 2, slider->height() * (1 - 60.0 / 72))).toPoint();
        QTest::mousePress(window(), Qt::LeftButton, {}, cap);
        for (int dy = 4; dy <= 40; dy += 4) QTest::mouseMove(window(), cap + QPoint(0, dy));
        QTest::mouseRelease(window(), Qt::LeftButton, {}, cap + QPoint(0, 40));
        QVERIFY2(m_engine->masterVolume() < -1.0, qPrintable(QString::number(m_engine->masterVolume())));

        // Click the readout, type 0, Enter: back to 0 dB, and the fader follows.
        type(u"masterVolumeReadout"_s, u"0"_s);
        QCOMPARE(m_engine->masterVolume(), 0.0);
        QCOMPARE(slider->property("value").toDouble(), 0.0);
        type(u"masterVolumeReadout"_s, u"-12.5"_s);
        QCOMPARE(m_engine->masterVolume(), -12.5);
        QCOMPARE(slider->property("value").toDouble(), -12.5);
        type(u"masterVolumeReadout"_s, u"loud"_s); // not a number: nothing changes
        QCOMPARE(m_engine->masterVolume(), -12.5);

        // The speaker button mutes everything, and unmutes.
        click(u"masterMuteButton"_s);
        QVERIFY(m_engine->masterMuted());
        click(u"masterMuteButton"_s);
        QVERIFY(!m_engine->masterMuted());
        settle();
    }

    void masterStripTakesEffectsAndShowsTheLimiter()
    {
        auto* bus = window()->property("masterBus").value<QObject*>();
        QVERIFY(bus != nullptr);
        bool added = false;
        QVERIFY(QMetaObject::invokeMethod(bus, "addEffect", Q_RETURN_ARG(bool, added), Q_ARG(QString, u"fake.reverb"_s),
                                          Q_ARG(QString, u"Reverb"_s)));
        QVERIFY(added);
        settle();
        auto* list = item(u"masterEffectList"_s);
        QVERIFY(list != nullptr);
        QCOMPARE(list->property("count").toInt(), 1);
        QVERIFY(item(u"masterAddEffect"_s) != nullptr);
        QVERIFY(item(u"limiterLight"_s) != nullptr);
        auto* dialog = window()->findChild<QObject*>(u"settingsDialog"_s);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QVERIFY(dialog->setProperty("page", 1)); // Audio: the limiter's settings
        settle();
        QVERIFY(dialog->findChild<QObject*>(u"limiterCeiling"_s) != nullptr);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        settle();
    }

    // The panel bar: the song's sounds as buttons (a click picks one), its
    // parts lit when on (a click turns one off), and ASSIGN arms a button
    // to wait for a pad; the zone dialog can be set by playing.
    void thePanelBarPicksSoundsAndArmsButtons()
    {
        auto& doc = m_session->document();
        QVERIFY(doc.addPatch(0));
        QVERIFY(doc.renamePatch(0, 1, u"Strings"_s));
        QVERIFY(doc.selectPatch(0, 0));
        QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        window()->resize(1440, 1040); // room for it, as a full-HD screen (a short window leaves it out)
        window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(window()));
        settle();
        QVERIFY(item(u"panelBar"_s) != nullptr && item(u"panelBar"_s)->isVisible());
        QCOMPARE(m_session->panel().sounds().size(), 2);
        core::PanelControls pads; // (for the screenshot: a pad under the first sound)
        pads.sounds.at(0) = core::LearnedControl{.kind = 0x90, .channel = 10, .number = 36};
        QVERIFY(doc.setPanelControls(pads));
        settle();
        shoot(u"panel-bar"_s);
        click(u"panelSound1"_s);
        QCOMPARE(doc.cursor().patch, 1);
        click(u"panelSound0"_s);
        QCOMPARE(doc.cursor().patch, 0);
        click(u"panelPart0"_s); // the piano off
        QVERIFY(doc.currentPatch()->channels.at(0).mute);
        click(u"panelPart0"_s); // and on
        QVERIFY(!doc.currentPatch()->channels.at(0).mute);

        click(u"panelAssign"_s);
        QVERIFY(m_session->panel().assigning());
        click(u"panelSound1"_s);
        QCOMPARE(m_session->panel().armed().value(u"index"_s).toInt(), 1);
        QCOMPARE(doc.cursor().patch, 0); // assigning: a tap arms, it does not pick
        QVERIFY(item(u"panelHint"_s)->isVisible());
        shoot(u"panel-bar-assigning"_s);
        click(u"panelAssign"_s); // Done
        QVERIFY(!m_session->panel().assigning());
        settle();

        // + on SOUNDS: an empty sound after the others, its name typed at once.
        click(u"panelAddSound"_s);
        QTRY_VERIFY(item(u"panelAddSoundEmpty"_s) != nullptr && item(u"panelAddSoundEmpty"_s)->isVisible());
        shoot(u"panel-add-menu"_s);
        click(u"panelAddSoundEmpty"_s);
        QTRY_COMPARE(m_session->panel().sounds().size(), 3);
        QCOMPARE(doc.cursor().patch, 2);
        QTRY_VERIFY(window()->activeFocusItem() != nullptr && window()->activeFocusItem()->inherits("QQuickTextInput"));
        QTest::keyClick(window(), Qt::Key_A, Qt::ControlModifier);
        for (const QChar c : u"Organ"_s) QTest::keyClick(window(), c.toLatin1()); // keyClicks is widgets-only
        QTest::keyClick(window(), Qt::Key_Return);
        QTRY_COMPARE(m_session->panel().sounds().at(2).toMap().value(u"name"_s).toString(), u"Organ"_s);
        settle();
        shoot(u"panel-bar-added"_s);
    }

    // "Learn this keyboard" in Settings > MIDI: the control to move is shown
    // by what it does; closing Settings cancels it.
    void teachingAKeyboardShowsTheControlToMove()
    {
        core::LoopControls looper;
        looper.buttons.at(core::LoopControls::Record) = core::LearnedControl{.kind = 0x90, .channel = 10, .number = 36};
        QVERIFY(m_session->document().setLoopControls(looper));
        auto* dialog = window()->findChild<QObject*>(u"settingsDialog"_s);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QVERIFY(dialog->setProperty("page", 2)); // MIDI
        settle();
        QVERIFY(m_session->settingsController().startTeaching(u"Backup Keys"_s));
        settle();
        auto* panel = dialog->findChild<QQuickItem*>(u"teachingPanel"_s);
        QVERIFY(panel != nullptr && panel->isVisible());
        auto* ask = dialog->findChild<QQuickItem*>(u"teachingAsk"_s);
        QVERIFY(ask != nullptr);
        QCOMPARE(ask->property("text").toString(), u"Looper: Record"_s);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        settle();
        QVERIFY(!m_session->settingsController().teaching().value(u"active"_s).toBool());
        QVERIFY(m_session->document().setLoopControls({}));
    }

    // Settings > General has the language box: the computer's, English and
    // every language the app has; a new choice says it shows at the next start.
    void settingsOfferTheLanguages()
    {
        auto* dialog = window()->findChild<QObject*>(u"settingsDialog"_s);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QVERIFY(dialog->setProperty("page", 0)); // General
        settle();
        auto* box = dialog->findChild<QQuickItem*>(u"languageBox"_s);
        QVERIFY(box != nullptr && box->isVisible());
        QCOMPARE(box->property("count").toInt(), 2 + static_cast<int>(ui::Language::available().size()));
        const QVariantList choices = ui::SettingsController::languages();
        const auto german = std::ranges::find_if(choices, [](const QVariant& c) { return c.toMap().value(u"code"_s) == u"de"_s; });
        QVERIFY(german != choices.end());
        const int index = static_cast<int>(german - choices.begin());
        QVERIFY(box->setProperty("currentIndex", index));
        QVERIFY(QMetaObject::invokeMethod(box, "activated", Q_ARG(int, index)));
        settle();
        QCOMPARE(m_session->settingsController().language(), u"de"_s);
        QVERIFY(m_session->settingsController().languageNeedsRestart() == (ui::Language::resolve(QString(), QLocale().uiLanguages()) != u"de"_s));
        shoot(u"settings-language"_s);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        settle();
    }

    // Settings > MIDI shows each input's whole name: a keyboard's two ports
    // differ only at the end (#56).
    void midiInputsShowTheirWholeNames()
    {
        const QStringList names{u"KeyLab mkII 88 MIDI 40:0"_s, u"KeyLab mkII 88 DAW 40:1"_s};
        engine::MidiSetup setup;
        setup.enabled = names;
        setup.configured = true;
        QVERIFY(m_engine->setMidiSetup(setup).has_value());
        const QSize before = window()->size();
        window()->resize(880, 640); // the report's window (1424 x 1038 at 162%)
        auto* dialog = window()->findChild<QObject*>(u"settingsDialog"_s);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QVERIFY(dialog->setProperty("page", 2)); // MIDI
        settle();
        shoot(u"settings-midi-names"_s);
        auto* content = dialog->property("contentItem").value<QQuickItem*>();
        QVERIFY(content != nullptr);
        const auto rightEdge = [content](QQuickItem* item) { return item->mapToItem(content, QPointF(item->width(), 0)).x(); };
        for (int i = 0; i < names.size(); ++i) {
            auto* name = visualChild(content, u"midiName%1"_s.arg(i), false);
            QVERIFY(name != nullptr);
            QCOMPARE(name->property("text").toString(), names.at(i));
            // The whole name has room, inside the dialog; and so do the row's controls.
            QVERIFY2(name->width() >= name->implicitWidth(), qPrintable(u"%1: %2 of %3"_s.arg(names.at(i)).arg(name->width()).arg(name->implicitWidth())));
            const double textEnd = name->mapToItem(content, QPointF(name->implicitWidth(), 0)).x(); // (where its text ends)
            QVERIFY2(textEnd <= content->width(), qPrintable(u"%1 ends at %2 of %3"_s.arg(names.at(i)).arg(textEnd).arg(content->width())));
            auto* teach = visualChild(content, u"teachKeyboard%1"_s.arg(i), false);
            QVERIFY(teach != nullptr);
            QVERIFY2(rightEdge(teach) <= content->width(), qPrintable(u"Teach… ends at %1 of %2"_s.arg(rightEdge(teach)).arg(content->width())));
        }
        window()->resize(before);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        settle();
        QVERIFY(m_engine->setMidiSetup({}).has_value());
    }

    void channelVolumeTypesAndPanDragsSideways()
    {
        QVERIFY(m_session->document().addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(window()));
        settle();

        type(u"volumeReadout"_s, u"-6"_s);
        QCOMPARE(m_session->document().currentPatch()->channels[0].volumeDb, -6.0);
        auto* channelSlider = stripChild(u"channelFader"_s)->findChild<QQuickItem*>(u"faderSlider"_s);
        QCOMPARE(channelSlider->property("value").toDouble(), -6.0);

        // Drag the pan knob to the right, then to the left.
        auto* knob = stripChild(u"panKnob"_s);
        const QPoint centre = knob->mapToScene(QPointF(knob->width() / 2, knob->height() / 2)).toPoint();
        QTest::mousePress(window(), Qt::LeftButton, {}, centre);
        for (int dx = 5; dx <= 40; dx += 5) QTest::mouseMove(window(), centre + QPoint(dx, 0));
        QTest::mouseRelease(window(), Qt::LeftButton, {}, centre + QPoint(40, 0));
        const double right = m_session->document().currentPatch()->channels[0].pan;
        QVERIFY2(right > 0.2, qPrintable(QString::number(right)));
        QTest::mousePress(window(), Qt::LeftButton, {}, centre);
        for (int dx = 5; dx <= 80; dx += 5) QTest::mouseMove(window(), centre - QPoint(dx, 0));
        QTest::mouseRelease(window(), Qt::LeftButton, {}, centre - QPoint(80, 0));
        QVERIFY(m_session->document().currentPatch()->channels[0].pan < -0.2);
        QTest::mouseDClick(window(), Qt::LeftButton, {}, centre); // double-click centres
        QCOMPARE(m_session->document().currentPatch()->channels[0].pan, 0.0);
        settle();
    }

    void manyEffectsScrollInsteadOfSqueezingTheFader()
    {
        QVERIFY(m_session->document().addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        for (int i = 0; i < 6; ++i) QVERIFY(m_session->document().addEffect(0, u"fake.reverb"_s, u"Reverb"_s));
        settle();
        auto* strips = m_qml->rootObjects().value(0)->findChild<QObject*>(u"mixerStrips"_s);
        QVERIFY(strips != nullptr);
        QQuickItem* strip = nullptr;
        QVERIFY(QMetaObject::invokeMethod(strips, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, strip), Q_ARG(int, 0)));
        QVERIFY(strip != nullptr);
        auto* list = strip->findChild<QObject*>(u"effectList"_s);
        QVERIFY(list != nullptr);
        QCOMPARE(list->property("count").toInt(), 6);
        QVERIFY(list->property("height").toDouble() <= 4 * 23.0); // four shown, the rest scroll
        QVERIFY(list->property("interactive").toBool());
    }

    // #138: a finger on an effect's or MIDI FX's slot opens the plugin and
    // never switches it off, even on the power dot (a 16 px target a
    // fingertip covers); the mouse keeps the dot, and a finger switches it
    // off from the slot's menu.
    void aFingerOnASlotNeverSwitchesThePluginOff()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        QVERIFY(doc.addEffect(0, u"fake.reverb"_s, u"Reverb"_s));
        QVERIFY(doc.addMidiPlugin(0, u"fake.reverb"_s, u"Strummer"_s));
        settle();
        for (const QString& name : {u"effectSlot"_s, u"midiFxSlot"_s}) {
            const bool midi = name == u"midiFxSlot"_s;
            const auto bypassed = [&doc, midi] {
                const core::Channel& channel = doc.currentPatch()->channels.at(0);
                return midi ? channel.midiPlugins.at(0).bypass : channel.effects.at(0).bypass;
            };
            QQuickItem* slot = findItem(strip(0), name);
            QVERIFY2(slot != nullptr, qPrintable(name));
            const QPoint dot = slot->mapToScene(QPointF(9, slot->height() / 2)).toPoint(); // the power dot's middle
            QTest::touchEvent(window(), m_finger).press(0, dot);
            QTest::qWait(30);
            QTest::touchEvent(window(), m_finger).release(0, dot);
            settle();
            QVERIFY2(!bypassed(), qPrintable(name + u": a finger on the dot switched it off"_s));
            // The mouse, even pressed slowly (past a long press): it switches it off.
            QTest::mousePress(window(), Qt::LeftButton, {}, dot);
            QTest::qWait(QGuiApplication::styleHints()->mousePressAndHoldInterval() + 300);
            QTest::mouseRelease(window(), Qt::LeftButton, {}, dot);
            settle();
            QVERIFY2(bypassed(), qPrintable(name + u": the mouse on the dot did not switch it off"_s));
            QVERIFY(midi ? doc.setMidiPluginBypass(0, 0, false) : doc.setEffectBypass(0, 0, false));
            settle();
        }
    }

    // #132: a strip shows its MIDI FX above its instrument, each in its own
    // slot, with an empty slot to add another until it has four; an audio
    // input's strip (no keys) has none.
    void aStripShowsItsMidiFx()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        QVERIFY(doc.addMidiPlugin(0, u"fake.reverb"_s, u"Strummer"_s));
        settle();
        QQuickItem* piano = strip(0);
        QVERIFY(piano != nullptr);
        const auto* section = findItem(piano, u"midiFxSection"_s);
        QVERIFY(section != nullptr && section->isVisible());
        // A short strip shows no empty slot (its fader keeps the room): the channel menu adds one.
        const bool roomForAnother = !piano->property("compact").toBool();
        const QList<QQuickItem*> midiFx = findAll(piano, u"midiFxSlot"_s);
        QCOMPARE(midiFx.size(), 1);
        QCOMPARE(midiFx.front()->property("text").toString(), u"Strummer"_s);
        const auto* instrument = findItem(piano, u"instrumentSlot"_s);
        QVERIFY(instrument != nullptr && midiFx.front()->mapToScene({0, 0}).y() < instrument->mapToScene({0, 0}).y()); // above the instrument
        const auto* add = findItem(piano, u"addMidiFxSlot"_s);
        QVERIFY(add != nullptr);
        QCOMPARE(add->isVisible(), roomForAnother);
        for (int i = 0; i < 3; ++i) QVERIFY(doc.addMidiPlugin(0, u"fake.reverb"_s, u"Arp"_s));
        settle();
        QVERIFY(!add->isVisible()); // four: no room for another

        QVERIFY(doc.addInputChannel(1, 0));
        settle();
        QQuickItem* input = strip(1);
        QVERIFY(input != nullptr);
        const auto* none = findItem(input, u"midiFxSection"_s);
        QVERIFY(none != nullptr && !none->isVisible());
    }

    void addingAChannelShowsAStrip()
    {
        QVERIFY(m_session->document().addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        QVERIFY(m_session->document().addEffect(0, u"fake.reverb"_s, u"Reverb"_s));
        settle();
        auto* strips = m_qml->rootObjects().value(0)->findChild<QObject*>(u"mixerStrips"_s);
        QVERIFY(strips != nullptr);
        QCOMPARE(strips->property("count").toInt(), 1);
        auto* plugins = m_qml->rootObjects().value(0)->findChild<QObject*>(u"pluginList"_s);
        QVERIFY(plugins != nullptr);
        QVERIFY(plugins->property("count").toInt() > 0);
    }

    // The play mode (the top bar's layers button): all together lights every
    // strip; one at a time dims the others (the reason on hover); a click on
    // another strip plays that one instead.
    void theMixerPlaysAllTogetherOrOneAtATime()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano"_s));
        QVERIFY(doc.addChannel(u"demo.pad"_s, u"Pad"_s));
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(w));
        settle();
        auto* strips = m_qml->rootObjects().value(0)->findChild<QObject*>(u"mixerStrips"_s);
        QVERIFY(strips != nullptr);
        const auto stripAt = [strips](int i) {
            QQuickItem* strip = nullptr;
            QMetaObject::invokeMethod(strips, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, strip), Q_ARG(int, i));
            return strip;
        };
        QVERIFY(stripAt(0) != nullptr && stripAt(1) != nullptr);
        QCOMPARE(stripAt(0)->property("silentReason").toString(), QString());
        QCOMPARE(stripAt(1)->property("silentReason").toString(), QString()); // layers: both play
        const auto centre = [](QQuickItem* item) { return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint(); };

        // One button in the top bar, where it always is: lit while one at a time.
        QQuickItem* mode = item(u"playModeButton"_s);
        QVERIFY(mode != nullptr && mode->isVisible());
        QVERIFY(!mode->property("checked").toBool());
        QVERIFY(mode->property("tip").toString().contains(u"together"_s));
        doc.setSelectedChannel(0);
        click(u"playModeButton"_s);
        settle();
        QCOMPARE(doc.playMode(), 1);
        QVERIFY(mode->property("checked").toBool());
        QVERIFY(mode->property("iconSource").toString().contains(u"stack-single"_s));
        shoot(u"play-mode-one"_s);
        QVERIFY(stripAt(1)->property("silentReason").toString().contains(u"One at a time"_s));
        QVERIFY(stripAt(1)->opacity() < 1.0);
        QCOMPARE(stripAt(0)->opacity(), 1.0);

        // The pad's strip clicked: the pad plays, the piano rests.
        QQuickItem* padSlot = findItem(stripAt(1), u"instrumentSlot"_s);
        QVERIFY(padSlot != nullptr);
        QTest::mouseClick(w, Qt::LeftButton, {}, centre(padSlot));
        settle();
        QCOMPARE(doc.selectedChannel(), 1);
        QCOMPARE(stripAt(1)->property("silentReason").toString(), QString());
        QVERIFY(!stripAt(0)->property("silentReason").toString().isEmpty());

        click(u"playModeButton"_s);
        settle();
        QCOMPARE(doc.playMode(), 0);
        QVERIFY(!mode->property("checked").toBool());
        QCOMPARE(stripAt(0)->property("silentReason").toString(), QString());
    }

    // #86: one at a time on a touch screen, a finger on another strip's fader
    // picks that instrument and leaves its volume alone; once it is the
    // selected one, the fader moves. Playing all together, the fader moves at once.
    void oneAtATimeTheFirstTouchOnAFaderOnlySelects()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano"_s));
        QVERIFY(doc.addChannel(u"demo.pad"_s, u"Pad"_s));
        QVERIFY(doc.setPlayMode(1));
        doc.setSelectedChannel(0);
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(w));
        settle();
        auto* strips = m_qml->rootObjects().value(0)->findChild<QObject*>(u"mixerStrips"_s);
        QVERIFY(strips != nullptr);
        const auto stripAt = [strips](int i) {
            QQuickItem* strip = nullptr;
            QMetaObject::invokeMethod(strips, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, strip), Q_ARG(int, i));
            return strip;
        };
        QQuickItem* padFader = findItem(stripAt(1), u"faderSlider"_s);
        QVERIFY(padFader != nullptr);
        // From below the cap (at 0 dB) further down: a slider jumps to the finger.
        const QPoint from = padFader->mapToScene(QPointF(padFader->width() / 2, padFader->height() * 0.6)).toPoint();
        const QPoint to = from + QPoint(0, 30);
        const auto padVolume = [&doc] { return doc.currentPatch()->channels.at(1).volumeDb; };

        QVERIFY(!padFader->isEnabled()); // (no finger moves it, a second one included)
        fingerDrag(from, to);
        settle();
        QCOMPARE(doc.selectedChannel(), 1); // the pad picked
        QVERIFY(padFader->isEnabled());
        QCOMPARE(padVolume(), 0.0);         // and its volume left alone

        fingerDrag(from, to); // selected now: the fader moves
        settle();
        QVERIFY2(padVolume() < -1.0, qPrintable(QString::number(padVolume())));

        // Playing all together: no selecting first.
        QVERIFY(doc.setPlayMode(0));
        settle();
        QQuickItem* pianoFader = findItem(stripAt(0), u"faderSlider"_s);
        QVERIFY(pianoFader != nullptr);
        const QPoint pianoFrom = pianoFader->mapToScene(QPointF(pianoFader->width() / 2, pianoFader->height() * 0.6)).toPoint();
        fingerDrag(pianoFrom, pianoFrom + QPoint(0, 30));
        settle();
        QVERIFY(doc.currentPatch()->channels.at(0).volumeDb < -1.0);
    }

    // A message is shown in its level's colour, in its own window (above a
    // plugin's window), and goes away by itself; worse news stays longer.
    void notificationsShowInTheirColourAndGoAwayByThemselves()
    {
        auto* toasts = window()->findChild<QQuickWindow*>(u"notificationWindow"_s);
        QVERIFY(toasts != nullptr);
        QVERIFY(!toasts->isVisible()); // nothing to say yet
        ui::Notifications& n = *m_session->document().notifications();
        n.post(u"MIDI input connected: Impact GXP61"_s, ui::Notifications::Info);
        n.post(u"Could not load Broken Synth"_s, ui::Notifications::Error);
        QTRY_VERIFY2_WITH_TIMEOUT(toasts->isVisible(), qPrintable(m_warnings.join(u'\n')), 2000);
        QCOMPARE(toasts->transientParent(), window()); // stays with the main window
        auto* list = toasts->findChild<QObject*>(u"notificationList"_s);
        QVERIFY(list != nullptr);
        QTRY_COMPARE(list->property("count").toInt(), 2);
        auto colourOf = [list](int row) {
            QQuickItem* item = nullptr;
            QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, item), Q_ARG(int, row));
            return item != nullptr ? item->property("levelColour").value<QColor>() : QColor();
        };
        auto* theme = m_qml->singletonInstance<QObject*>("GigChain.Ui", "Theme");
        QVERIFY(theme != nullptr);
        QTRY_COMPARE(colourOf(0), theme->property("info").value<QColor>()); // once the rows are laid out
        QTRY_COMPARE(colourOf(1), theme->property("danger").value<QColor>());
        // The info goes first, by itself; the error is still there then.
        QTRY_COMPARE_WITH_TIMEOUT(n.rowCount(), 1, ui::Notifications::shownFor(ui::Notifications::Info) + 1000);
        QCOMPARE(n.level(0), ui::Notifications::Error);
        QTRY_COMPARE_WITH_TIMEOUT(n.rowCount(), 0, ui::Notifications::shownFor(ui::Notifications::Error) + 1000);
        QTRY_VERIFY_WITH_TIMEOUT(!toasts->isVisible(), 2000);
        QVERIFY2(m_warnings.isEmpty(), qPrintable(m_warnings.join(u'\n')));
    }

    // A message said while the main window is not up yet (at start, behind
    // the splash: no audio, a crash last time, no realtime priority, #71)
    // waits for it: its time counts only once it can be seen.
    void aMessageSaidBeforeTheWindowIsUpWaitsForIt()
    {
        // As at start: the message is there when the windows are made, and
        // the main window is hidden (main.cpp shows it after the splash).
        ui::Notifications n;
        n.post(u"Said behind the splash"_s, ui::Notifications::Info);
        QQmlComponent component(m_qml.get());
        component.setData(R"(import QtQuick
import GigChain.Ui
Window {
    id: owner
    required property Notifications model
    width: 800
    height: 600
    property NotificationWindow toasts: NotificationWindow { notifications: owner.model; owner: owner }
})"_ba, QUrl(u"qrc:/startup-messages.qml"_s));
        std::unique_ptr<QObject> made(component.createWithInitialProperties({{u"model"_s, QVariant::fromValue(&n)}}));
        QVERIFY2(made != nullptr, qPrintable(component.errorString()));
        auto* owner = qobject_cast<QQuickWindow*>(made.get());
        auto* toasts = made->property("toasts").value<QQuickWindow*>();
        QVERIFY(owner != nullptr && toasts != nullptr);
        QVERIFY(!owner->isVisible());
        QTest::qWait(ui::Notifications::shownFor(ui::Notifications::Info) / 2);
        n.post(u"Said behind the splash"_s, ui::Notifications::Info); // said again: counted, still unseen
        QTest::qWait(ui::Notifications::shownFor(ui::Notifications::Info) + 1500);
        QCOMPARE(n.rowCount(), 1); // still owed: never seen
        QVERIFY(!toasts->isVisible());
        owner->show();
        QTRY_VERIFY_WITH_TIMEOUT(toasts->isVisible(), 2000);
        QTest::qWait(ui::Notifications::shownFor(ui::Notifications::Info) / 2);
        QCOMPARE(n.rowCount(), 1); // its whole time, from being seen
        QTRY_COMPARE_WITH_TIMEOUT(n.rowCount(), 0, ui::Notifications::shownFor(ui::Notifications::Info) + 1000);
        QVERIFY2(m_warnings.isEmpty(), qPrintable(m_warnings.join(u'\n')));
    }

    // The longest message the app says at start (#71's, with the commands to
    // type) is read whole, not cut short with "...".
    void aLongMessageIsShownWhole()
    {
        auto* toasts = window()->findChild<QQuickWindow*>(u"notificationWindow"_s);
        QVERIFY(toasts != nullptr);
        ui::Notifications& n = *m_session->document().notifications();
        n.post(platform::realtimePriorityAdvice(0), ui::Notifications::Warning);
        QTRY_VERIFY_WITH_TIMEOUT(toasts->isVisible(), 2000);
        auto* list = toasts->findChild<QObject*>(u"notificationList"_s);
        QVERIFY(list != nullptr);
        QObject* text = nullptr;
        QTRY_VERIFY([&] {
            QQuickItem* row = nullptr;
            QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, 0));
            text = row != nullptr ? row->findChild<QObject*>(u"notificationText"_s) : nullptr;
            return text != nullptr;
        }());
        QTRY_VERIFY(text->property("width").toReal() > 0);
        QVERIFY2(!text->property("truncated").toBool(), qPrintable(text->property("text").toString()));
        n.dismiss(n.data(n.index(0), n.roleNames().key("notificationId")).toInt()); // (closed, as its button does)
        QTRY_VERIFY_WITH_TIMEOUT(!toasts->isVisible(), 2000);
    }

    // A channel's keyboard zone and knobs, from its menu, as a person uses them.
    void zoneAndKnobDialogsEditTheChannel()
    {
        window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(window()));
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        settle();
        QVERIFY(stripChild(u"zoneText"_s) != nullptr);
        QVERIFY(!stripChild(u"zoneText"_s)->isVisible()); // the whole keyboard: nothing to say

        doc.editChannel(0, u"zone"_s);
        settle();
        auto* zone = window()->findChild<QObject*>(u"zoneDialog"_s);
        QVERIFY(zone != nullptr);
        QTRY_VERIFY(zone->property("visible").toBool());
        auto* high = window()->findChild<QQuickItem*>(u"velocityHighBox"_s);
        QVERIFY(high != nullptr);
        high->forceActiveFocus();
        QTest::keyClick(window(), Qt::Key_Down); // one step down: a velocity layer of 1-126
        settle();
        QCOMPARE(doc.currentPatch()->channels.at(0).velocityHigh, 126);
        // Its keyboard (issue #51): every keyboard at first; one not plugged in is said.
        auto* keyboard = window()->findChild<QQuickItem*>(u"keyboardBox"_s);
        QVERIFY(keyboard != nullptr);
        QCOMPARE(keyboard->property("displayText").toString(), u"Every keyboard"_s);
        QVERIFY(doc.setChannelKeyboard(0, u"Keystation 61 MK3"_s));
        settle();
        QCOMPARE(doc.currentPatch()->channels.at(0).keyboard, u"Keystation 61 MK3"_s);
        QTRY_COMPARE(keyboard->property("displayText").toString(), u"Keystation 61 MK3 (not connected: plays from every keyboard)"_s);
        {
            // Every control is inside the dialog's box: none drawn past its edge, cut off (the arpeggiator's octaves).
            auto* box = zone->property("background").value<QQuickItem*>();
            QVERIFY(box != nullptr);
            const QRectF inside = box->mapRectToScene(QRectF(0, 0, box->width(), box->height()));
            // (The dialog's own items, those a Repeater made included: findChild does not see those.)
            const std::function<QQuickItem*(QQuickItem*, const QString&)> visual = [&visual](QQuickItem* from, const QString& name) -> QQuickItem* {
                if (from->objectName() == name) return from;
                for (QQuickItem* child : from->childItems()) {
                    if (QQuickItem* found = visual(child, name)) return found;
                }
                return nullptr;
            };
            for (const QString& name : {u"arpOctavesBox"_s, u"arpRateBox"_s, u"setZoneByPlaying"_s, u"takes_modWheel"_s, u"takes_aftertouch"_s}) {
                QQuickItem* control = visual(box->parentItem(), name);
                QVERIFY2(control != nullptr, qPrintable(name));
                if (!control->isVisible()) continue;
                const QRectF drawn = control->mapRectToScene(QRectF(0, 0, control->width(), control->height()));
                QVERIFY2(inside.contains(drawn), qPrintable(u"%1 at %2..%3 is outside the dialog's %4..%5"_s.arg(name).arg(drawn.left()).arg(drawn.right())
                                                                .arg(inside.left()).arg(inside.right())));
            }
        }
        shoot(u"zone-dialog"_s);
        QVERIFY(QMetaObject::invokeMethod(zone, "close"));
        settle();
        QTRY_VERIFY(stripChild(u"zoneText"_s)->isVisible());
        QVERIFY(stripChild(u"zoneText"_s)->property("text").toString().contains(u"vel 1–126"_s));
        QVERIFY(stripChild(u"zoneText"_s)->property("text").toString().contains(u"Keystation 61 MK3"_s));

        doc.editChannel(0, u"knobs"_s);
        settle();
        auto* knobs = window()->findChild<QObject*>(u"knobDialog"_s);
        QVERIFY(knobs != nullptr);
        QTRY_VERIFY(knobs->property("visible").toBool());
        auto* parameters = window()->findChild<QObject*>(u"parameterList"_s);
        QVERIFY(parameters != nullptr);
        QTRY_COMPARE(parameters->property("count").toInt(), 2); // the demo plugin's Cutoff and Resonance
        {
            // Each setting's name is on screen: its row's text has room (the
            // row's own padding once left it no height at all).
            QQuickItem* row = nullptr;
            QVERIFY(QMetaObject::invokeMethod(parameters, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, 0)));
            QVERIFY(row != nullptr);
            auto* name = row->property("contentItem").value<QQuickItem*>();
            QVERIFY(name != nullptr);
            QCOMPARE(name->property("text").toString(), u"Cutoff"_s);
            QVERIFY2(name->height() >= 14, qPrintable(QString::number(name->height())));
        }
        shoot(u"knob-dialog"_s);
        QVERIFY(QMetaObject::invokeMethod(knobs, "close"));
        settle();
    }

    // No Windows frame: the toolbar is the title bar, with mac-style lights
    // that zoom (within the screen's work area, not over the taskbar),
    // minimise and close.
    void theWindowHasItsOwnTitleBar()
    {
        QQuickWindow* w = window();
        QVERIFY(w->flags().testFlag(Qt::FramelessWindowHint));
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(w));

        // The display in the bar's middle: the setlist above, the song and patch under it.
        auto* title = w->findChild<QQuickItem*>(u"windowTitle"_s);
        auto* setlist = w->findChild<QQuickItem*>(u"windowSetlist"_s);
        QVERIFY(title != nullptr && setlist != nullptr);
        const QString shown = title->property("text").toString();
        QVERIFY2(setlist->property("text").toString().contains(m_session->document().displayName()),
                 qPrintable(setlist->property("text").toString()));
        QVERIFY2(shown.contains(u"Song 1"_s) && shown.contains(u"Sound 1"_s), qPrintable(shown));
        QVERIFY(m_session->document().renameSong(0, u"<b>A & B</b>"_s));
        QTRY_VERIFY2(title->property("text").toString().contains(u"&lt;b&gt;A &amp; B&lt;/b&gt;"_s),
                     qPrintable(title->property("text").toString())); // shown as typed, not as markup

        // Status line: the audio setup sits in the middle.
        auto* audio = w->findChild<QQuickItem*>(u"statusAudio"_s);
        QVERIFY(audio != nullptr);
        const double middle = audio->mapToScene(QPointF(audio->width() / 2, 0)).x();
        QVERIFY2(qAbs(middle - w->width() / 2.0) <= 1, qPrintable(QString::number(middle)));
        QVERIFY(!audio->property("text").toString().isEmpty());

        // The lights sit at the right end, close last, as on Windows.
        auto* minimise = item(u"windowMinimise"_s);
        auto* zoom = item(u"windowZoom"_s);
        auto* close = item(u"windowClose"_s);
        QVERIFY(minimise != nullptr && zoom != nullptr && close != nullptr);
        const auto left = [](const QQuickItem* i) { return i->mapToScene(QPointF(0, 0)).x(); };
        QVERIFY(left(minimise) < left(zoom) && left(zoom) < left(close));
        QVERIFY2(left(close) + close->width() > w->width() - 40, qPrintable(QString::number(left(close))));
        auto* settingsButton = w->findChild<QQuickItem*>(u"settingsButton"_s);
        QVERIFY(settingsButton != nullptr);
        QVERIFY(left(minimise) > left(settingsButton)); // after the last toolbar button

        // The edges resize while windowed, and step aside when maximised.
        auto* edges = w->findChild<QQuickItem*>(u"resizeEdges"_s);
        QVERIFY(edges != nullptr);
        QVERIFY(edges->isVisible());

        // Green: maximised inside the work area, then back.
        const QRect normal = w->geometry();
        click(u"windowZoom"_s);
        QTRY_COMPARE(w->visibility(), QWindow::Maximized);
        const QRect work = w->screen()->availableGeometry();
        QTRY_VERIFY2(work.contains(w->geometry()), qPrintable(u"%1,%2 %3x%4 in %5,%6 %7x%8"_s
            .arg(w->x()).arg(w->y()).arg(w->width()).arg(w->height())
            .arg(work.x()).arg(work.y()).arg(work.width()).arg(work.height())));
        QVERIFY(!edges->isVisible());
        shoot(u"maximised"_s);
        click(u"windowZoom"_s);
        QTRY_COMPARE(w->visibility(), QWindow::Windowed);
        QVERIFY(edges->isVisible());
        QTRY_COMPARE(w->geometry().size(), normal.size());

        // Yellow: minimised.
        click(u"windowMinimise"_s);
        QTRY_COMPARE(w->visibility(), QWindow::Minimized);
        w->showNormal();
        QTRY_COMPARE(w->visibility(), QWindow::Windowed);
        QVERIFY(QTest::qWaitForWindowExposed(w));

        // Red: asks the window to close (caught here so the test app stays up;
        // the unsaved-changes guard in onClosing is what runs for real).
        struct CloseCatcher : QObject {
            int closes = 0;
            bool eventFilter(QObject*, QEvent* event) override
            {
                if (event->type() != QEvent::Close) return false;
                ++closes;
                event->ignore();
                return true;
            }
        } catcher;
        w->installEventFilter(&catcher);
        click(u"windowClose"_s);
        w->removeEventFilter(&catcher);
        QCOMPARE(catcher.closes, 1);
        QVERIFY(w->isVisible());
        settle();
    }

    // Song sections in the chart: centred, large titles with what each
    // section plays; assigned by clicking, counted when played.
    void sectionsInTheChartAreAssignedByClicking()
    {
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(w));
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano"_s));
        QVERIFY(doc.addChannel(u"demo.strings"_s, u"Strings"_s));
        QVERIFY(doc.setSongChart(0, u"{comment: Verse}\n[C]words [G]more\n{comment: Chorus}\n[F]la la\n"_s));
        // (Room for the chart under its flow bar: the mixer stays, the keys go.)
        QVERIFY(m_qml->rootObjects().value(0)->setProperty("editKeyboardOpen", false));
        // Adding an instrument showed its tab: back to the chart.
        auto* tabs = w->findChild<QObject*>(u"mainTabs"_s);
        QVERIFY(tabs != nullptr);
        QVERIFY(tabs->setProperty("currentIndex", 0));
        settle();

        auto* chart = w->findChild<QQuickItem*>(u"chartView"_s);
        QVERIFY(chart != nullptr);
        QTRY_COMPARE(findAll(chart, u"sectionHeader"_s).size(), 2);
        const QList<QQuickItem*> headers = findAll(chart, u"sectionHeader"_s);
        QVERIFY(chart->isVisible());

        // Centred and larger than the lyrics.
        QQuickItem* title = findItem(headers.value(0), u"sectionTitle"_s);
        QVERIFY(title != nullptr);
        const double centre = title->mapToScene(QPointF(title->width() / 2, 0)).x();
        const double chartCentre = chart->mapToScene(QPointF(chart->width() / 2, 0)).x();
        QVERIFY2(qAbs(centre - chartCentre) <= 1.0, qPrintable(u"%1 vs %2"_s.arg(centre).arg(chartCentre)));
        const int titleSize = title->property("font").value<QFont>().pixelSize();
        QVERIFY2(titleSize >= 26, qPrintable(QString::number(titleSize))); // lyrics are 20 px here
        // The lyrics are centred like the titles (each line as a whole; in the
        // Chart tab a line is its word cells).
        const QList<QQuickItem*> lyrics = findAll(chart, u"chartCells"_s);
        QVERIFY(!lyrics.isEmpty());
        for (QQuickItem* line : lyrics) {
            QVERIFY(line->width() > 0 && line->width() < chart->width()); // a short line: narrower than the chart...
            const double lineCentre = line->mapToScene(QPointF(line->width() / 2, 0)).x();
            QVERIFY2(qAbs(lineCentre - chartCentre) <= 3.0, qPrintable(u"%1 vs %2"_s.arg(lineCentre).arg(chartCentre))); // ... in its middle
        }

        // Each plays every instrument (layers) until told otherwise.
        const auto chipNames = [](QQuickItem* header) {
            QStringList names;
            for (QQuickItem* chip : findAll(header, u"sectionChip"_s)) {
                for (QQuickItem* text : chip->childItems().value(0)->childItems()) {
                    if (text->objectName().isEmpty()) names << text->property("text").toString();
                }
            }
            return names;
        };
        QCOMPARE(chipNames(headers.value(0)), (QStringList{u"Piano"_s, u"Strings"_s}));
        QCOMPARE(chipNames(headers.value(1)), (QStringList{u"Piano"_s, u"Strings"_s}));
        QVERIFY(!findItem(headers.value(1), u"sectionAdd"_s)->isEnabled()); // nothing left to add
        // The header of section `n`, as the chart shows it now.
        const auto header = [chart](int n) { return findAll(chart, u"sectionHeader"_s).value(n); };

        // ✕ on the chorus's Strings: the piano alone.
        QQuickItem* takeOut = findAll(headers.value(1), u"sectionChipRemove"_s).value(1);
        QVERIFY(takeOut != nullptr);
        scrollIntoView(takeOut);
        settle();
        QTest::mouseClick(w, Qt::LeftButton, {}, takeOut->mapToScene(QPointF(takeOut->width() / 2, takeOut->height() / 2)).toPoint());
        QTRY_COMPARE(chipNames(header(1)), QStringList{u"Piano"_s});

        // [+] on the chorus: the menu offers Strings; picking it adds it back.
        QQuickItem* add = findItem(header(1), u"sectionAdd"_s);
        QVERIFY(add != nullptr && add->isEnabled());
        scrollIntoView(add);
        settle();
        QTest::mouseClick(w, Qt::LeftButton, {}, add->mapToScene(QPointF(add->width() / 2, add->height() / 2)).toPoint());
        auto* menu = add->findChild<QObject*>(u"sectionAddMenu"_s);
        QVERIFY(menu != nullptr);
        QTRY_VERIFY(menu->property("visible").toBool());
        QQuickItem* strings = nullptr;
        QVERIFY(QMetaObject::invokeMethod(menu, "itemAt", Q_RETURN_ARG(QQuickItem*, strings), Q_ARG(int, 0)));
        QVERIFY(strings != nullptr);
        QCOMPARE(strings->property("text").toString(), u"Strings"_s);
        QTRY_VERIFY(strings->isVisible() && strings->width() > 0);
        QTest::mouseClick(w, Qt::LeftButton, {}, strings->mapToScene(QPointF(strings->width() / 2, strings->height() / 2)).toPoint());
        QTRY_COMPARE(chipNames(header(1)), (QStringList{u"Piano"_s, u"Strings"_s}));
        QVERIFY(!findItem(header(1), u"sectionAdd"_s)->isEnabled()); // nothing left to add
        shoot(u"sections"_s);

        // ✕ takes one out.
        QQuickItem* remove = findAll(header(1), u"sectionChipRemove"_s).value(0);
        QVERIFY(remove != nullptr);
        scrollIntoView(remove);
        settle();
        QTest::mouseClick(w, Qt::LeftButton, {}, remove->mapToScene(QPointF(remove->width() / 2, remove->height() / 2)).toPoint());
        QTRY_COMPARE(chipNames(header(1)), QStringList{u"Strings"_s});

        // The length: click, type, Enter.
        QQuickItem* bars = findItem(header(0), u"sectionBars"_s);
        QVERIFY(bars != nullptr);
        scrollIntoView(bars);
        settle();
        QTest::mouseClick(w, Qt::LeftButton, {}, bars->mapToScene(QPointF(bars->width() / 2, bars->height() / 2)).toPoint());
        QTest::keyClick(w, Qt::Key_8);
        QTest::keyClick(w, Qt::Key_Return);
        QTRY_COMPARE(doc.currentSections().at(0).toMap().value(u"bars"_s).toInt(), 8);

        // Play counts the bars along its timeline, the toolbar shows where
        // the song is, the chart lights the section.
        auto* play = w->findChild<QQuickItem*>(u"songPlayButton"_s);
        QVERIFY(play != nullptr);
        QTRY_VERIFY(play->isVisible() && play->width() > 0);
        settle(); // (the toolbar laid out again with Play in it)
        click(u"songPlayButton"_s);
        auto* where = w->findChild<QQuickItem*>(u"songWhere"_s);
        QVERIFY(where != nullptr);
        QTRY_COMPARE(where->property("text").toString(), u"Verse · 1/8"_s);
        // The verse's own count, under its lit title.
        QQuickItem* verseBars = findItem(header(0), u"sectionBars"_s);
        QVERIFY(verseBars != nullptr && !verseBars->childItems().isEmpty());
        QTRY_COMPARE(verseBars->childItems().at(0)->property("text").toString(), u"bar 1 of 8"_s);
        shoot(u"sections-playing"_s);
        click(u"songPlayButton"_s); // stops
        QTRY_VERIFY(!m_engine->songPosition().playing);
        settle();
    }

    // The loop pedal over the mixer: a record and a loop button above each
    // strip; the pill when the strip is out of sight; the Loops menu.
    void theLooperStripRecordsAndLoops()
    {
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(w));
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano"_s));
        QVERIFY(doc.addChannel(u"demo.pad"_s, u"Pad"_s));
        settle();

        auto* cells = w->findChild<QQuickItem*>(u"looperCells"_s);
        auto* strips = w->findChild<QQuickItem*>(u"mixerStrips"_s);
        QVERIFY(cells != nullptr && strips != nullptr);
        QTRY_COMPARE(findAll(cells, u"loopRecord"_s).size(), 2);
        // Each cell sits over its strip.
        QQuickItem* strip = nullptr;
        QVERIFY(QMetaObject::invokeMethod(strips, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, strip), Q_ARG(int, 1)));
        QQuickItem* cell = nullptr;
        QVERIFY(QMetaObject::invokeMethod(cells, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, cell), Q_ARG(int, 1)));
        QVERIFY(strip != nullptr && cell != nullptr);
        QCOMPARE(cell->mapToScene(QPointF(0, 0)).x(), strip->mapToScene(QPointF(0, 0)).x());
        QCOMPARE(cell->width(), strip->width());
        QVERIFY(cell->mapToScene(QPointF(0, cell->height())).y() <= strip->mapToScene(QPointF(0, 0)).y()); // above it
        // The loop station runs right across the mixer (over the master
        // strip too), its name in the middle.
        auto* band = w->findChild<QQuickItem*>(u"looperBand"_s);
        auto* mixer = strips->parentItem()->parentItem(); // (strips in their row, in the mixer's column)
        QVERIFY(band != nullptr && mixer != nullptr);
        QCOMPARE(band->width(), mixer->width());
        auto* master = w->findChild<QQuickItem*>(u"masterEffectList"_s);
        QVERIFY(master != nullptr);
        QVERIFY(band->mapToScene(QPointF(band->width(), 0)).x() >= master->mapToScene(QPointF(master->width(), 0)).x());
        auto* title = w->findChild<QQuickItem*>(u"looperTitle"_s);
        QVERIFY(title != nullptr);
        QCOMPARE(title->property("text").toString(), u"LOOP STATION"_s);
        const double titleCentre = title->mapToScene(QPointF(title->width() / 2, 0)).x();
        const double bandCentre = band->mapToScene(QPointF(band->width() / 2, 0)).x();
        QVERIFY2(qAbs(titleCentre - bandCentre) <= 1.0, qPrintable(u"%1 vs %2"_s.arg(titleCentre).arg(bandCentre)));

        const auto press = [w](QQuickItem* item) {
            QTest::mouseClick(w, Qt::LeftButton, {}, item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
        };
        const auto status = [cell] { return findItem(cell, u"loopStatus"_s)->property("text").toString(); };
        QCOMPARE(status(), u"4 bars"_s); // empty: how long a loop will be
        press(findItem(cell, u"loopRecord"_s)); // the pad: record...
        QTRY_COMPARE(status(), u"REC"_s);
        press(findItem(cell, u"loopRecord"_s)); // ... and close: it plays
        QTRY_COMPARE(status(), u"1/4"_s);
        QVERIFY(findItem(cell, u"loopRing"_s)->isVisible());
        shoot(u"looper"_s);

        // The pill shows only while the strip is out of sight.
        auto* pill = w->findChild<QQuickItem*>(u"loopsPill"_s);
        QVERIFY(pill != nullptr);
        QVERIFY(!pill->isVisible());
        auto* loops = m_qml->rootObjects().value(0)->property("loops").value<QObject*>();
        QVERIFY(loops != nullptr);
        const qreal withLooper = strip->height();
        QVERIFY(loops->setProperty("stripVisible", false));
        QTRY_VERIFY(pill->isVisible());
        QTRY_COMPARE(strip->height(), withLooper); // the looper strip adds room, it does not squeeze the strips
        QCOMPARE(findItem(pill, u"loopsPillCount"_s)->property("text").toString(), u"1"_s);
        shoot(u"loops-pill"_s);
        QVERIFY(loops->setProperty("stripVisible", true));
        QTRY_VERIFY(!pill->isVisible());
        settle(); // laid out again

        // Loop: stops it.
        press(findItem(cell, u"loopPlay"_s));
        QTRY_COMPARE(status(), u"stopped"_s);

        // The Loops menu and the keyboard controls.
        click(u"loopsMenuButton"_s);
        auto* menu = w->findChild<QObject*>(u"loopsMenu"_s);
        QVERIFY(menu != nullptr);
        QTRY_VERIFY(menu->property("visible").toBool());
        QTest::keyClick(w, Qt::Key_Escape);
        auto* dialog = w->findChild<QObject*>(u"loopControlsDialog"_s);
        QVERIFY(dialog != nullptr);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTRY_COMPARE(findAll(qobject_cast<QQuickItem*>(dialog->property("contentItem").value<QObject*>()), u"loopControlLearn"_s).size(), 6);
        shoot(u"loop-controls"_s);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        settle();
    }

    // The on-screen keyboard keeps real key proportions at any window width:
    // on a very wide screen it grows a little taller, then sits in the
    // middle instead of stretching the keys.
    void theKeyboardKeepsItsKeysInShape()
    {
        QQuickWindow* w = window();
        QVERIFY(QTest::qWaitForWindowExposed(w));
        auto* keys = w->findChild<QQuickItem*>(u"keyboardKeys"_s);
        auto* board = w->findChild<QQuickItem*>(u"keyboardView"_s);
        QVERIFY(keys != nullptr && board != nullptr);
        const auto whiteKey = [keys] { // middle C
            const QList<QQuickItem*> all = keys->childItems();
            const auto it = std::ranges::find_if(all, [](const QQuickItem* key) { return key->objectName() == u"key60"_s; });
            return it != all.end() ? *it : nullptr;
        };
        for (const int width : {1440, 3440}) {
            w->resize(width, 900);
            QTRY_COMPARE(w->width(), width);
            settle();
            QQuickItem* c = whiteKey();
            QVERIFY(c != nullptr);
            const double ratio = c->height() / (c->width() + 1); // (+1: the gap between keys)
            QVERIFY2(ratio > 3.9 && ratio < 4.5, qPrintable(u"%1 wide: key %2 x %3"_s.arg(width).arg(c->width()).arg(c->height())));
            QVERIFY(board->height() >= 96 && board->height() <= 160);
            // Centred in the room it has.
            const double keysCentre = keys->mapToScene(QPointF(keys->width() / 2, 0)).x();
            const double roomCentre = keys->parentItem()->mapToScene(QPointF(keys->parentItem()->width() / 2, 0)).x();
            QVERIFY2(qAbs(keysCentre - roomCentre) <= 1.0, qPrintable(QString::number(keysCentre - roomCentre)));
        }
        shoot(u"keyboard-wide"_s);
        w->resize(1440, 880);
        settle();
    }

    // The on-screen keyboard: a key clicked plays and lights, and lets go.
    void theKeyboardLightsTheKeysPlayed()
    {
        window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(window()));
        auto* keyboard = window()->findChild<QQuickItem*>(u"keyboardView"_s);
        QVERIFY(keyboard != nullptr);
        QVERIFY(keyboard->isVisible());
        // The keys are the key area's child items (made by a Repeater).
        auto* keys = window()->findChild<QQuickItem*>(u"keyboardKeys"_s);
        QVERIFY(keys != nullptr);
        QQuickItem* middleC = nullptr;
        for (QQuickItem* key : keys->childItems()) {
            if (key->objectName() == u"key60"_s) middleC = key;
        }
        QVERIFY(middleC != nullptr);
        QCOMPARE(middleC->property("velocity").toInt(), 0);
        const QPoint at = middleC->mapToScene(QPointF(middleC->width() / 2, middleC->height() * 0.8)).toPoint();
        QTest::mousePress(window(), Qt::LeftButton, {}, at);
        QCOMPARE(int(m_engine->keyboardActivity().velocity.at(60)), 100); // played
        QTRY_COMPARE(middleC->property("velocity").toInt(), 100);         // and lit
        shoot(u"keyboard"_s);
        QTest::mouseRelease(window(), Qt::LeftButton, {}, at);
        QTRY_COMPARE(middleC->property("velocity").toInt(), 0);
        // Hidden and shown from the toolbar.
        click(u"keyboardButton"_s);
        QVERIFY(!keyboard->isVisible());
        click(u"keyboardButton"_s);
        QVERIFY(keyboard->isVisible());
        settle();
    }

    // The keys held, named in the toolbar: the chord while it is
    // held; let go, the last one stays, dimmed, until the next is played.
    void theToolbarNamesTheChordHeld()
    {
        window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(window()));
        auto* chord = window()->findChild<QQuickItem*>(u"chordHeld"_s);
        QVERIFY(chord != nullptr);
        QVERIFY(chord->isVisible());
        const auto play = [this](std::initializer_list<int> keys, int velocity) {
            for (const int key : keys) m_engine->injectNote(1, key, velocity);
        };
        // (Each key on its own poll of the keyboard, as hands play.)
        const auto oneByOne = [this](std::initializer_list<int> keys, int velocity) {
            for (const int key : keys) {
                m_engine->injectNote(1, key, velocity);
                QTest::qWait(100); // (three polls of the keyboard)
            }
        };
        play({60, 64, 67}, 100);
        QTRY_COMPARE(chord->property("text").toString(), u"C"_s);
        QVERIFY(chord->property("held").toBool());
        play({60, 64, 67}, 0);
        QTRY_VERIFY(!chord->property("held").toBool());
        QCOMPARE(chord->property("text").toString(), u"C"_s); // (kept, dimmed)
        // Built up a key at a time, let go a key at a time, root first: what
        // is left on the way up (E G B: Em) is not a chord played.
        oneByOne({60, 64, 67, 71}, 100);
        QCOMPARE(chord->property("text").toString(), u"Cmaj7"_s);
        oneByOne({60, 64, 67, 71}, 0);
        QCOMPARE(chord->property("text").toString(), u"Cmaj7"_s);
        QVERIFY(!chord->property("held").toBool());
        play({54, 62, 69}, 100); // over F#: D/F#
        QTRY_COMPARE(chord->property("text").toString(), u"D/F#"_s);
        play({69}, 0); // a key let go, two still held: still the chord played
        QTest::qWait(100);
        QCOMPARE(chord->property("text").toString(), u"D/F#"_s);
        QVERIFY(chord->property("held").toBool());
        play({67}, 100); // a key pressed that makes no chord (F# D G): the last one kept, dimmed
        QTRY_VERIFY(!chord->property("held").toBool());
        QCOMPARE(chord->property("text").toString(), u"D/F#"_s);
        play({54, 62, 67}, 0);
        settle();
    }

    // The chord display hovered: a picture of the keys just played; clicked:
    // History, where what was played shows once it goes quiet, drawn.
    void theChordDisplayShowsTheKeysAndOpensHistory()
    {
        window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(window()));
        auto* chord = window()->findChild<QQuickItem*>(u"chordHeld"_s);
        QVERIFY(chord != nullptr);
        auto* kept = m_qml->rootObjects().value(0)->property("keyHistory").value<ui::KeyHistory*>();
        QVERIFY(kept != nullptr);
        QTest::qWait(ui::KeyHistory::kPhraseGapMs + 200); // (what earlier tests played: kept, then cleared)
        kept->clearAll();
        for (const int key : {57, 60, 64}) m_engine->playKey(1, key, 100); // A C E: Am (the player's keys: kept)
        QTRY_COMPARE(chord->property("text").toString(), u"Am"_s);
        for (const int key : {57, 60, 64}) m_engine->playKey(1, key, 0);
        QTRY_VERIFY(!chord->property("held").toBool());
        auto* lcd = chord->parentItem();
        const QPoint middle = lcd->mapToScene(QPointF(lcd->width() / 2, lcd->height() / 2)).toPoint();
        QTest::mouseMove(window(), middle);
        auto* tip = window()->findChild<QObject*>(u"chordKeysTip"_s);
        QVERIFY(tip != nullptr);
        QTRY_VERIFY(tip->property("visible").toBool());
        QTRY_COMPARE(findAll(window()->contentItem(), u"keysPictureLit"_s).size(), 3); // A C E
        QTest::mouseClick(window(), Qt::LeftButton, {}, middle);
        auto* history = window()->findChild<QObject*>(u"keyHistoryWindow"_s);
        QVERIFY(history != nullptr);
        QTRY_VERIFY(history->property("opened").toBool());
        auto* phrases = findItem(window()->contentItem(), u"historyPhrases"_s);
        QVERIFY(phrases != nullptr);
        // (Kept once quiet for the gap: a few seconds.)
        QTRY_VERIFY_WITH_TIMEOUT(phrases->property("count").toInt() >= 1, 8000);
        QTRY_VERIFY(history->property("chosen").toInt() >= 0);
        // The phrase shown: its chords, and its keys drawn.
        auto* chords = findItem(window()->contentItem(), u"historyChords"_s);
        QVERIFY(chords != nullptr);
        QTRY_VERIFY(chords->isVisible());
        QVERIFY2(chords->property("text").toString().contains(u"Am"_s), qPrintable(chords->property("text").toString()));
        QVERIFY(findItem(window()->contentItem(), u"historyRoll"_s)->isVisible());
        QMetaObject::invokeMethod(history, "close");
        QTRY_VERIFY(!history->property("visible").toBool());
        settle();
    }

    // Tempo typed and the click switched on in the toolbar; an edit undone.
    void toolbarTempoClickAndUndo()
    {
        window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(window()));
        type(u"tempoField"_s, u"96"_s);
        QCOMPARE(m_engine->tempo(), 96.0);
        click(u"clickButton"_s);
        QVERIFY(m_engine->clickOn());
        // #29: its menu (right-click): only while playing; #28: the big count-in.
        auto* whilePlaying = window()->findChild<QObject*>(u"clickWhilePlaying"_s);
        auto* bigCountIn = window()->findChild<QObject*>(u"bigCountInItem"_s);
        QVERIFY(whilePlaying != nullptr && bigCountIn != nullptr && window()->findChild<QObject*>(u"clickVolumeSlider"_s) != nullptr);
        QVERIFY(QMetaObject::invokeMethod(whilePlaying, "triggered"));
        QVERIFY(m_engine->clickOnlyWhilePlaying());
        QVERIFY(QMetaObject::invokeMethod(whilePlaying, "triggered"));
        QVERIFY(!m_engine->clickOnlyWhilePlaying());
        auto* status = window()->findChild<QObject*>(u"clickMenu"_s);
        QVERIFY(status != nullptr);

        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.renameSong(0, u"Renamed"_s));
        settle();
        click(u"undoButton"_s);
        QCOMPARE(doc.currentSongName(), u"Song 1"_s);
        QVERIFY(item(u"trackPlayButton"_s) == nullptr || !item(u"trackPlayButton"_s)->isVisible()); // no backing track
        settle();
    }

    // The old red bar is gone: messages are notifications now.
    void thereIsNoRedBar() { QVERIFY(window()->findChild<QQuickItem*>(u"messageBanner"_s) == nullptr); }

    // The open instrument window (InstrumentWindow.qml), if any.
    static QQuickWindow* instrumentWindow()
    {
        const QWindowList all = QGuiApplication::topLevelWindows();
        const auto it = std::ranges::find_if(all, [](const QWindow* w) { return w->objectName().startsWith(u"instrumentWindow"_s) && w->isVisible(); });
        return it != all.end() ? qobject_cast<QQuickWindow*>(*it) : nullptr;
    }

    // Detach: the instrument leaves the main window for one of its own (to
    // drag to a second screen), with its header (Link, which channel, MIDI
    // Learn, On top, Reattach); the Instrument tab says where it went.
    // Reattach puts it back.
    void anInstrumentDetachesIntoItsOwnWindowAndReattaches()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"builtin:saw-stack-pro"_s, u"Saw Stack Pro"_s));
        doc.setSelectedChannel(0);
        auto* tabs = window()->findChild<QObject*>(u"mainTabs"_s);
        QVERIFY(tabs != nullptr);
        tabs->setProperty("currentIndex", 1); // the Instrument tab
        settle();
        QTRY_VERIFY(item(u"instrumentPopOut"_s) != nullptr && item(u"instrumentPopOut"_s)->isVisible());
        QVERIFY(instrumentWindow() == nullptr);
        click(u"instrumentPopOut"_s);
        settle();
        QTRY_VERIFY(instrumentWindow() != nullptr);
        QQuickWindow* own = instrumentWindow();
        QCOMPARE(own->objectName(), u"instrumentWindowLinked"_s);
        const auto inOwn = [own](const QString& name) { return own->findChild<QQuickItem*>(name); };
        QVERIFY(inOwn(u"instrumentWindowChannel"_s) != nullptr);
        QCOMPARE(inOwn(u"instrumentWindowChannel"_s)->property("text").toString(), doc.currentPatch()->channels.at(0).name);
        QVERIFY(inOwn(u"instrumentLink"_s)->property("checked").toBool());
        QTRY_VERIFY(inOwn(u"sawStackPanel"_s) != nullptr && inOwn(u"sawStackPanel"_s)->isVisible());
        // Not in the main window any more: the tab says where it is.
        QVERIFY(item(u"instrumentDetached"_s)->isVisible());
        for (QQuickItem* panel : window()->findChildren<QQuickItem*>(u"sawStackPanel"_s)) {
            if (panel->window() == window()) QVERIFY(!panel->isVisible()); // (the window's own is a child too)
        }
        if (const QString folder = qEnvironmentVariable("GIGCHAIN_SCREENSHOTS"); !folder.isEmpty()) {
            QVERIFY(own->grabWindow().save(folder + u"/instrument-window.png"_s));
            shoot(u"instrument-detached"_s);
        }
        // Reattach: back in the tab, the window gone.
        QVERIFY(QMetaObject::invokeMethod(inOwn(u"instrumentDock"_s), "clicked"));
        QTRY_VERIFY(instrumentWindow() == nullptr);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); // the window and its panel really gone, quietly
        settle();
        QTRY_VERIFY(item(u"sawStackPanel"_s) != nullptr && item(u"sawStackPanel"_s)->isVisible());
        QVERIFY(!item(u"instrumentDetached"_s)->isVisible());
        // The key does both.
        auto* key = window()->findChild<QObject*>(u"keyInstrumentWindow"_s);
        QVERIFY(key != nullptr);
        QVERIFY(QMetaObject::invokeMethod(key, "activated"));
        QTRY_VERIFY(instrumentWindow() != nullptr);
        QVERIFY(QMetaObject::invokeMethod(key, "activated"));
        QTRY_VERIFY(instrumentWindow() == nullptr);
        settle();
    }

    // Dropping an instrument on the mixer loads it and shows it.
    // The app's own effects (Squash, Enhance, Sidechain) are offered with the
    // effects, and clicking one opens its own window (drawn by the app),
    // which closes by itself when the effect is removed.
    void theAppsOwnEffectsOpenTheirOwnWindows()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        const std::array<std::pair<QString, QString>, 3> effects{
            {{u"builtin:ott"_s, u"SQUASH"_s}, {u"builtin:enhance"_s, u"ENHANCE"_s}, {u"builtin:sidechain"_s, u"SIDECHAIN"_s}}};
        for (const auto& [id, heading] : effects) QVERIFY(doc.addEffect(0, id, heading));
        settle();
        auto* windows = m_qml->rootObjects().value(0)->property("effectWindows").value<QObject*>();
        QVERIFY(windows != nullptr);
        const auto fxWindowNamed = [](const QString& heading) -> QQuickWindow* {
            for (QWindow* w : QGuiApplication::topLevelWindows()) {
                auto* quick = qobject_cast<QQuickWindow*>(w);
                // (Only the effects' own windows: they are the main window's children too.)
                if (quick == nullptr || !quick->isVisible() || !quick->property("pluginId").isValid()) continue;
                const auto* name = quick->findChild<QQuickItem*>(u"builtinFxName"_s);
                if (name != nullptr && name->property("text").toString() == heading) return quick;
            }
            return nullptr;
        };
        for (int i = 0; i < 3; ++i) {
            bool opened = false;
            QVERIFY(QMetaObject::invokeMethod(windows, "open", Q_RETURN_ARG(bool, opened), Q_ARG(int, 0), Q_ARG(int, i),
                                              Q_ARG(QWindow*, window())));
            QVERIFY(opened);
            QTRY_VERIFY2(fxWindowNamed(effects.at(static_cast<std::size_t>(i)).second) != nullptr,
                         qPrintable(effects.at(static_cast<std::size_t>(i)).second));
        }
        // Its controls are there.
        QQuickWindow* ott = fxWindowNamed(u"SQUASH"_s);
        QVERIFY(ott->findChild<QQuickItem*>(u"ottDepth"_s) != nullptr);
        QQuickWindow* sidechain = fxWindowNamed(u"SIDECHAIN"_s);
        QVERIFY(sidechain->findChild<QQuickItem*>(u"sidechainDisplay"_s) != nullptr);
        if (const QString folder = qEnvironmentVariable("GIGCHAIN_SCREENSHOTS"); !folder.isEmpty()) {
            QTest::qWait(300); // (the knobs and curves paint after they show)
            for (const auto& [id, heading] : effects) {
                if (QQuickWindow* w = fxWindowNamed(heading)) QVERIFY(w->grabWindow().save(folder + u"/fx-%1.png"_s.arg(heading.toLower())));
            }
        }
        // The effect removed: its window goes.
        QVERIFY(doc.removeEffect(0, 2));
        QTRY_VERIFY(fxWindowNamed(u"SIDECHAIN"_s) == nullptr);
        QVERIFY(fxWindowNamed(u"SQUASH"_s) != nullptr);

        // #94: another strip with a Squash of its own moved in front: the
        // open window stays with its own strip's Squash (it never turns
        // another strip's knobs), and the other's opens a window of its own.
        QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Second Piano"_s));
        QVERIFY(doc.addEffect(1, u"builtin:ott"_s, u"Squash"_s));
        QVERIFY(doc.moveChannel(1, 0));
        settle();
        QTRY_COMPARE(ott->property("channel").toInt(), 1);
        QVERIFY(ott->isVisible());
        bool opened = false;
        QVERIFY(QMetaObject::invokeMethod(windows, "open", Q_RETURN_ARG(bool, opened), Q_ARG(int, 0), Q_ARG(int, 0),
                                          Q_ARG(QWindow*, window())));
        QVERIFY(opened);
        const auto squashes = [] {
            const QWindowList all = QGuiApplication::topLevelWindows();
            return static_cast<int>(std::ranges::count_if(all, [](const QWindow* w) {
                return w->isVisible() && w->property("pluginId").toString() == u"builtin:ott";
            }));
        };
        QTRY_COMPARE(squashes(), 2); // its own window, beside the moved one's
        // Its strip removed: it goes.
        const QPointer<QQuickWindow> moved = ott;
        QVERIFY(doc.removeChannel(1));
        QTRY_VERIFY(moved.isNull() || !moved->isVisible());
    }

    // Saw Stack Pro (the app's own instrument) shows its window in the main
    // area: its types as keys, the one playing lit and on the display, and
    // its five knobs; a key picks that type.
    void sawStackProShowsItsTypesAndKnobs()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"builtin:saw-stack-pro"_s, u"Saw Stack Pro"_s));
        doc.setSelectedChannel(0);
        auto* tabs = window()->findChild<QObject*>(u"mainTabs"_s);
        QVERIFY(tabs != nullptr);
        tabs->setProperty("currentIndex", 1); // the Instrument tab
        settle();
        QTRY_VERIFY(item(u"sawStackPanel"_s) != nullptr && item(u"sawStackPanel"_s)->isVisible());
        QQuickItem* display = item(u"sawStackTypeShown"_s);
        QVERIFY(display != nullptr);
        QCOMPARE(display->property("text").toString(), u"Supersaw Chords"_s);
        for (const char* knob : {"Cutoff", "Resonance", "Attack", "Release", "Spread"}) {
            QVERIFY2(item(u"sawStackKnob_%1"_s.arg(QLatin1StringView(knob))) != nullptr, knob);
        }
        shoot(u"saw-stack-pro"_s);
        // (For looking at: the whole panel, as big as it is drawn.)
        if (const QString folder = qEnvironmentVariable("GIGCHAIN_SCREENSHOTS"); !folder.isEmpty()) {
            const QSharedPointer<QQuickItemGrabResult> grab = item(u"sawStackPanel"_s)->grabToImage();
            QVERIFY(grab);
            QSignalSpy ready(grab.data(), &QQuickItemGrabResult::ready);
            QVERIFY(ready.wait(5000));
            QVERIFY(grab->image().save(folder + u"/saw-stack-pro-full.png"_s));
        }
        for (const char* knob : {"Reverb", "Delay", "Width", "Master"}) {
            QVERIFY2(item(u"sawStackKnob_%1"_s.arg(QLatin1StringView(knob))) != nullptr, knob);
        }
        // Squash, Enhance and the sidechain are effects of their own now: not here.
        for (const char* gone : {"sawStackKnob_OTT", "sawStackKnob_Sidechain", "sawStackEnhance", "sawStackSidechainDisplay"}) {
            QVERIFY2(item(QString::fromLatin1(gone)) == nullptr, gone);
        }
        // Its family over its own picture; a layer's light switches it.
        QQuickItem* family = item(u"sawStackFamily"_s);
        QVERIFY(family != nullptr);
        QCOMPARE(family->property("text").toString(), u"CHORDS"_s);
        // (The stack's strips are made again as a layer changes: each looked up afresh.)
        const auto lit = [&] {
            QQuickItem* light = item(u"sawStackLayerOn_0"_s);
            return light != nullptr && light->property("lit").toBool();
        };
        QQuickItem* scroll = item(u"sawStackScroll"_s);
        QVERIFY(scroll != nullptr);
        auto* content = scroll->property("contentItem").value<QQuickItem*>();
        QVERIFY(content != nullptr);
        QVERIFY(item(u"sawStackLayerOn_0"_s) != nullptr);
        // Scrolled to, as a player would when the panel is shown small.
        scroll->setProperty("contentY", std::max(0.0, item(u"sawStackLayerOn_0"_s)->mapToItem(content, QPointF(0, 0)).y() - 40.0));
        settle();
        QVERIFY(lit());
        click(u"sawStackLayerOn_0"_s);
        QTRY_VERIFY(!lit());
        settle();
        click(u"sawStackLayerOn_0"_s);
        QTRY_VERIFY(lit());
        // The browser's arrow (back at the top) steps to the next type.
        scroll->setProperty("contentY", 0.0);
        settle();
        click(u"sawStackNext"_s);
        QTRY_COMPARE(display->property("text").toString(), u"Future Bass Chords"_s);
        settle();
    }

    // The SoundFont Player: FL Studio's SoundFont Player's layout (the file;
    // patch, bank, name; reverb and chorus; the envelope's four sliders; LFO
    // and Misc; the options), asking for a file until it has one.
    void soundFontPlayerShowsFlsLayout()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"builtin:soundfont"_s, u"SoundFont Player"_s));
        doc.setSelectedChannel(static_cast<int>(doc.currentPatch()->channels.size()) - 1);
        auto* tabs = window()->findChild<QObject*>(u"mainTabs"_s);
        QVERIFY(tabs != nullptr);
        tabs->setProperty("currentIndex", 1); // the Instrument tab
        settle();
        QTRY_VERIFY(item(u"soundFontPanel"_s) != nullptr && item(u"soundFontPanel"_s)->isVisible());
        QVERIFY(item(u"pianoProPanel"_s) == nullptr || !item(u"pianoProPanel"_s)->isVisible()); // one window at a time
        QCOMPARE(item(u"soundFontFileName"_s)->property("text").toString(), u"No SoundFont loaded"_s);
        QVERIFY(item(u"soundFontLoadBig"_s) != nullptr && item(u"soundFontLoadBig"_s)->isVisible());
        QVERIFY(item(u"soundFontLoad"_s) != nullptr);
        for (const char* knob : {"ReverbLevel", "ChorusLevel", "LfoDelay", "LfoAmount", "LfoSpeed", "Cutoff", "CutoffMod"}) {
            QVERIFY2(item(u"soundFontKnob_%1"_s.arg(QLatin1StringView(knob))) != nullptr, knob);
        }
        for (const char* fader : {"A", "D", "S", "R"}) {
            QVERIFY2(item(u"soundFontFader_%1"_s.arg(QLatin1StringView(fader))) != nullptr, fader);
        }
        QVERIFY(item(u"soundFontReverbLight"_s) != nullptr && item(u"soundFontReverbLight"_s)->property("lit").toBool());
        QVERIFY(item(u"soundFontChorusLight"_s) != nullptr);
        // The options are read back from the player: Standard quality, Auto, velocity to cutoff on.
        QTRY_VERIFY(item(u"soundFontChoice_QUALITY_1"_s) != nullptr && item(u"soundFontChoice_QUALITY_1"_s)->property("on").toBool());
        QVERIFY(item(u"soundFontChoice_MODE_0"_s)->property("on").toBool());
        scrollIntoView(item(u"soundFontChoice_QUALITY_2"_s)); // (at the bottom: scrolled to, as a player would)
        settle();
        click(u"soundFontChoice_QUALITY_2"_s);
        QTRY_VERIFY(item(u"soundFontChoice_QUALITY_2"_s)->property("on").toBool());
        scrollIntoView(item(u"soundFontReverbLight"_s));
        settle();
        click(u"soundFontReverbLight"_s);
        QTRY_VERIFY(!item(u"soundFontReverbLight"_s)->property("lit").toBool());
        click(u"soundFontReverbLight"_s);
        // A SoundFont chosen: its name, its first preset's (patch, bank, name), the arrows step through them.
        QTemporaryDir dir;
        const QString file = testing::makeSoundFont(dir.path());
        QVERIFY(!file.isEmpty());
        QVERIFY(m_engine->setInstrumentFile(doc.currentPatch()->channels.back().id, file));
        QTRY_COMPARE(item(u"soundFontFileName"_s)->property("text").toString(), u"Test Tone.sf2"_s);
        QTRY_VERIFY(!item(u"soundFontLoadBig"_s)->isVisible());
        QTRY_COMPARE(item(u"soundFontName"_s)->property("shown").toString(), u"Tone"_s);
        click(u"soundFontPatchNext"_s);
        QTRY_COMPARE(item(u"soundFontName"_s)->property("shown").toString(), u"Kit"_s);
        click(u"soundFontBankNext"_s);
        QTRY_COMPARE(item(u"soundFontName"_s)->property("shown").toString(), u"Tone"_s);
        shoot(u"soundfont-player"_s);
        if (const QString folder = qEnvironmentVariable("GIGCHAIN_SCREENSHOTS"); !folder.isEmpty()) {
            const QSharedPointer<QQuickItemGrabResult> grab = item(u"soundFontPanel"_s)->grabToImage();
            QVERIFY(grab);
            QSignalSpy ready(grab.data(), &QQuickItemGrabResult::ready);
            QVERIFY(ready.wait(5000));
            QVERIFY(grab->image().save(folder + u"/soundfont-player-full.png"_s));
        }
    }

    void pianoProShowsItsPianosByFamilyItsLayersKnobsAndKeyboard()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"builtin:piano-pro"_s, u"Piano Pro"_s));
        doc.setSelectedChannel(static_cast<int>(doc.currentPatch()->channels.size()) - 1);
        auto* tabs = window()->findChild<QObject*>(u"mainTabs"_s);
        QVERIFY(tabs != nullptr);
        tabs->setProperty("currentIndex", 1); // the Instrument tab
        settle();
        QTRY_VERIFY(item(u"pianoProPanel"_s) != nullptr && item(u"pianoProPanel"_s)->isVisible());
        QVERIFY(item(u"sawStackPanel"_s) == nullptr || !item(u"sawStackPanel"_s)->isVisible()); // one window at a time
        QQuickItem* display = item(u"pianoProTypeShown"_s);
        QVERIFY(display != nullptr);
        QCOMPARE(display->property("text").toString(), u"Concert Grand"_s);
        // Its family in big letters over its own picture.
        QQuickItem* family = item(u"pianoProFamily"_s);
        QVERIFY(family != nullptr);
        QCOMPARE(family->property("text").toString(), u"ACOUSTIC"_s);
        QQuickItem* art = item(u"pianoProArt"_s);
        QVERIFY(art != nullptr);
        QTRY_COMPARE(art->property("status").toInt(), 1); // Image.Ready: the picture is in the app
        for (const char* knob : {"Tone", "Resonance", "Attack", "Release", "Width", "Reverb", "Delay", "Tape", "Master"}) {
            QVERIFY2(item(u"pianoProKnob_%1"_s.arg(QLatin1StringView(knob))) != nullptr, knob);
        }
        // Squash, Enhance and the sidechain are effects of their own now: not here.
        QVERIFY(item(u"pianoProKnob_OTT"_s) == nullptr);
        QVERIFY(item(u"pianoProEnhance"_s) == nullptr);
        for (int layer = 0; layer < 4; ++layer) {
            QVERIFY(item(u"pianoProLayerOn_%1"_s.arg(layer)) != nullptr);
            QVERIFY(item(u"pianoProLayerLevel_%1"_s.arg(layer)) != nullptr);
        }
        QVERIFY(item(u"pianoProKeyboard"_s) != nullptr);
        // It says what plays (here, with no recordings in the test app: that they are missing).
        QQuickItem* status = item(u"pianoProStatus"_s);
        QVERIFY(status != nullptr);
        QTRY_VERIFY(!status->property("text").toString().isEmpty());
        shoot(u"piano-pro"_s);
        if (const QString folder = qEnvironmentVariable("GIGCHAIN_SCREENSHOTS"); !folder.isEmpty()) {
            const QSharedPointer<QQuickItemGrabResult> grab = item(u"pianoProPanel"_s)->grabToImage();
            QVERIFY(grab);
            QSignalSpy ready(grab.data(), &QQuickItemGrabResult::ready);
            QVERIFY(ready.wait(5000));
            QVERIFY(grab->image().save(folder + u"/piano-pro-full.png"_s));
        }
        click(u"pianoProNext"_s);
        QTRY_COMPARE(display->property("text").toString(), u"Bright Grand"_s);
        // The browser: every piano, by family; choosing one from it.
        click(u"pianoProMenu"_s);
        QTRY_VERIFY(item(u"pianoProType_12"_s) != nullptr && item(u"pianoProType_12"_s)->isVisible());
        click(u"pianoProType_12"_s);
        QTRY_COMPARE(display->property("text").toString(), u"Poly Keys"_s);
        QTRY_COMPARE(family->property("text").toString(), u"SYNTH"_s);
        settle();
    }

    void droppingAnInstrumentOnTheMixerShowsTheInstrumentTab()
    {
        auto* tabs = window()->findChild<QObject*>(u"mainTabs"_s);
        auto* drop = window()->findChild<QObject*>(u"mixerDrop"_s);
        QVERIFY(tabs != nullptr);
        QVERIFY(drop != nullptr);
        tabs->setProperty("currentIndex", 0); // on the chart
        const QVariantMap payload{{u"pluginId"_s, u"fake.grand-piano"_s}, {u"name"_s, u"Grand Piano"_s}};
        QVERIFY(QMetaObject::invokeMethod(drop, "acceptDrop", Q_ARG(QVariant, payload)));
        settle();
        QCOMPARE(m_session->document().currentPatch()->channels.size(), std::size_t{1});
        QCOMPARE(tabs->property("currentIndex").toInt(), 1); // the Instrument tab
    }

    void settingsOpensEveryPage()
    {
        auto* dialog = m_qml->rootObjects().value(0)->findChild<QObject*>(u"settingsDialog"_s);
        QVERIFY(dialog != nullptr);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        for (int page = 0; page < 4; ++page) {
            QVERIFY(dialog->setProperty("page", page));
            settle(); // no warnings from any page
            shoot(u"settings-%1"_s.arg(page));
        }
        auto* device = dialog->findChild<QObject*>(u"deviceBox"_s);
        QVERIFY(device != nullptr);
        QCOMPARE(device->property("currentText").toString(), u"Demo output"_s); // loaded from the engine
        auto* ok = dialog->findChild<QObject*>(u"settingsOk"_s);
        QVERIFY(ok != nullptr);
        QVERIFY(QMetaObject::invokeMethod(ok, "clicked"));
        settle();
        QVERIFY(!dialog->property("visible").toBool()); // nothing failed: closed
    }

    void splashShowsStartupProgress()
    {
        ui::StartupProgress startup;
        QQmlApplicationEngine splash;
        QStringList warnings;
        connect(&splash, &QQmlEngine::warnings, this, [&](const QList<QQmlError>& list) {
            for (const QQmlError& w : list) warnings << w.toString();
        });
        splash.setInitialProperties({{u"startup"_s, QVariant::fromValue(&startup)}});
        splash.loadFromModule(u"GigChain.Ui"_s, u"Splash"_s);
        QCOMPARE(splash.rootObjects().size(), 1);
        startup.report(u"Scanning plugins (3 of 63)"_s, u"Test Plugin C"_s, 2.0 / 63.0);
        auto* step = splash.rootObjects().value(0)->findChild<QObject*>(u"splashStep"_s);
        QVERIFY(step != nullptr);
        QCOMPARE(step->property("text").toString(), u"Scanning plugins (3 of 63)"_s);
        auto* detail = splash.rootObjects().value(0)->findChild<QObject*>(u"splashDetail"_s);
        QVERIFY(detail != nullptr);
        QCOMPARE(detail->property("text").toString(), u"Test Plugin C"_s); // the plugin being scanned
        auto* image = splash.rootObjects().value(0)->findChild<QObject*>(u"splashImage"_s);
        QVERIFY(image != nullptr);
        QCOMPARE(image->property("status").toInt(), 1); // Image.Ready: the branding picture is built in
        QVERIFY(splash.rootObjects().value(0)->property("flags").toInt() & Qt::WindowStaysOnTopHint); // in front

        // Loaded early: while it stays up, the splash names each plugin the
        // scanner reported (made-up names here), the bar filling from the
        // left, then says "Ready". The position in the list is set directly
        // so the test does not depend on animation timing.
        startup.addPlugin(u"Test Plugin A"_s);
        startup.addPlugin(u"Test Plugin B"_s);
        startup.finish(600, u"Test line check"_s, u"Test ready"_s);
        QObject* root = splash.rootObjects().value(0);
        auto* fill = root->findChild<QObject*>(u"splashFill"_s);
        QVERIFY(fill != nullptr);
        QVERIFY(root->setProperty("playhead", 0.5));
        QCOMPARE(detail->property("text").toString(), u"Test Plugin A"_s);
        QCOMPARE(step->property("text").toString(), u"Test line check"_s);
        QCOMPARE(fill->property("fraction").toDouble(), 0.25);
        QVERIFY(root->setProperty("playhead", 1.5));
        QCOMPARE(detail->property("text").toString(), u"Test Plugin B"_s);
        QCOMPARE(fill->property("fraction").toDouble(), 0.75);
        QVERIFY(root->setProperty("playhead", 2.0));
        QCOMPARE(step->property("text").toString(), u"Test ready"_s);
        QCOMPARE(fill->property("fraction").toDouble(), 1.0);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    void instrumentCardShowsMakerDetailsAndFavourite()
    {
        QObject* root = m_qml->rootObjects().value(0);
        auto* tabs = root->findChild<QObject*>(u"sidePanelTabs"_s);
        QVERIFY(tabs != nullptr);
        tabs->setProperty("currentIndex", 1); // Instruments
        settle();
        QQuickItem* scene = window()->contentItem();
        auto* maker = findItem(scene, u"cardMaker"_s);
        QVERIFY(maker != nullptr);
        QVERIFY(!maker->property("text").toString().isEmpty()); // the maker, up front

        auto* word = findItem(scene, u"ratingWord"_s);
        QVERIFY(word != nullptr);
        QCOMPARE(word->property("text").toString(), u"Rate it"_s); // not rated yet

        auto* details = findItem(scene, u"cardDetails"_s);
        auto* info = findItem(scene, u"infoButton"_s);
        QVERIFY(details != nullptr && info != nullptr);
        QVERIFY(!details->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(info, "clicked"));
        settle();
        QVERIFY(details->property("visible").toBool()); // ⓘ expands the card

        auto* favorite = findItem(scene, u"favoriteButton"_s);
        QVERIFY(favorite != nullptr);
        QVERIFY(QMetaObject::invokeMethod(favorite, "clicked"));
        settle();
        auto* star = findItem(scene, u"favoriteButton"_s); // the list is re-sorted
        QVERIFY(star != nullptr);
        QVERIFY(star->property("active").toBool()); // a favourite is listed first, its star lit
        QVERIFY(star->property("activeIconSource").toString().endsWith(u"star-filled.svg"_s));
    }

    void chartTabShowsThePastedChart()
    {
        QQuickItem* scene = window()->contentItem();
        auto* empty = findItem(scene, u"chartEmpty"_s);
        QVERIFY(empty != nullptr);
        QVERIFY(empty->isVisible()); // no chart yet: says how to add one
        QVERIFY(m_session->document().pasteChart(0, u"C        G\nHello my   friend\n"_s));
        settle();
        QVERIFY(!empty->isVisible());
        auto* lines = findItem(scene, u"chartLines"_s);
        QVERIFY(lines != nullptr);
        QCOMPARE(lines->property("count").toInt(), 1);
    }

    // A chord tapped on stage shows how to play it: a dot on each key (the
    // slash note in the left hand), its inversions to look through, and the
    // one kept for the song (Practice then plays it).
    void aChordTappedOnStageShowsHowToPlayIt()
    {
        QObject* root = m_qml->rootObjects().value(0);
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.setSongChart(0, u"{comment: Verse}\n[E/D#]Slow [C#m]down\n"_s));
        QVERIFY(root->setProperty("performMode", true));
        settle();
        QQuickWindow* w = window();
        QQuickItem* scene = w->contentItem();
        auto* stage = findItem(scene, u"performView"_s);
        QVERIFY(stage != nullptr && stage->isVisible());
        // The E/D# chord's text in the stage chart.
        QList<QQuickItem*> texts;
        findAll(stage, QString(), texts);
        QQuickItem* chordText = nullptr;
        for (QQuickItem* t : texts) {
            if (t->property("text").toString() == u"E/D#"_s && t->isVisible()) chordText = t;
        }
        QVERIFY(chordText != nullptr);
        QTest::mouseClick(w, Qt::LeftButton, {}, chordText->mapToScene(QPointF(chordText->width() / 2, chordText->height() / 2)).toPoint());
        // (One diagram in each view: Perform's is the one that opens.)
        const auto shownDiagram = [root]() -> QObject* {
            const QList<QObject*> all = root->findChildren<QObject*>(u"chordDiagram"_s);
            const auto it = std::ranges::find_if(all, [](QObject* d) { return d->property("visible").toBool(); });
            return it == all.end() ? nullptr : *it;
        };
        QTRY_VERIFY(shownDiagram() != nullptr);
        QObject* diagram = shownDiagram();
        QCOMPARE(diagram->property("chord").toString(), u"E/D#"_s);
        QList<QQuickItem*> dots;
        findAll(scene, u"chordDiagramDot"_s, dots);
        QCOMPARE(dots.size(), 4); // D#; E G# B
        auto* right = findItem(scene, u"chordDiagramRight"_s);
        QVERIFY(right != nullptr);
        QVERIFY2(right->property("text").toString().contains(u"E G# B"_s), qPrintable(right->property("text").toString()));
        shoot(u"chord-diagram"_s);
        // The 1st inversion looked at, then kept for the song.
        auto* first = findItem(scene, u"chordInversion1"_s);
        QVERIFY(first != nullptr);
        QVERIFY(QMetaObject::invokeMethod(first, "clicked"));
        QTRY_VERIFY(findItem(scene, u"chordDiagramRight"_s)->property("text").toString().contains(u"G# B E"_s));
        auto* keep = findItem(scene, u"chordDiagramKeep"_s);
        QVERIFY(keep != nullptr);
        QVERIFY(QMetaObject::invokeMethod(keep, "clicked"));
        QCOMPARE(doc.setlist().songs.at(0).chordInversions.at(u"E/D#"_s), 1);
        QVERIFY(QMetaObject::invokeMethod(diagram, "close"));
        QVERIFY(root->setProperty("performMode", false));
        settle();
    }

    // The flow bar over the chart: the chart's sections in order; a part
    // played once more shows ×2 and is the song's flow (its timeline keeps to it).
    void theFlowBarShowsAndChangesTheSongsOrder()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->setProperty("editMixerOpen", false));
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.setSongChart(0, u"{comment: Verse 1}\n[Am]a [F]b\n{comment: Chorus}\n[C]c [G]d\n{comment: Verse 2}\n[Dm]e [E]f\n"_s));
        settle();
        QQuickWindow* w = window();
        QQuickItem* scene = w->contentItem();
        auto* bar = findItem(scene, u"flowBar"_s);
        QVERIFY(bar != nullptr && bar->isVisible());
        const auto partTexts = [bar] {
            QStringList texts;
            for (QQuickItem* part : findAll(bar, u"flowPart"_s)) texts << part->property("text").toString();
            return texts;
        };
        QCOMPARE(partTexts(), (QStringList{u"Verse 1"_s, u"Chorus"_s, u"Verse 2"_s}));
        // The chorus's menu: play it once more.
        QQuickItem* chorus = findAll(bar, u"flowPart"_s).value(1);
        QVERIFY(QMetaObject::invokeMethod(chorus, "clicked"));
        settle();
        auto* onceMore = chorus->findChild<QObject*>(u"flowOnceMore"_s); // (its own menu)
        QVERIFY(onceMore != nullptr);
        QVERIFY(QMetaObject::invokeMethod(onceMore, "triggered"));
        settle();
        QTRY_COMPARE(partTexts(), (QStringList{u"Verse 1"_s, u"Chorus  ×2"_s, u"Verse 2"_s}));
        QVERIFY(doc.songFlowSet());
        QCOMPARE(doc.songFlow().size(), 4);
        shoot(u"flow-bar"_s);
        // #27: a part dragged along the bar moves there (Verse 2 to the front).
        {
            const QList<QQuickItem*> parts = findAll(bar, u"flowPart"_s);
            QQuickItem* last = parts.value(2);
            QQuickItem* first = parts.value(0);
            const QPoint from = last->mapToScene(QPointF(last->width() / 2, last->height() / 2)).toPoint();
            const QPoint to = first->mapToScene(QPointF(4, first->height() / 2)).toPoint();
            QTest::mousePress(w, Qt::LeftButton, {}, from);
            for (int i = 1; i <= 12; ++i) QTest::mouseMove(w, from + ((to - from) * i / 12), 15);
            QTest::mouseRelease(w, Qt::LeftButton, {}, to);
            QTRY_COMPARE(partTexts(), (QStringList{u"Verse 2"_s, u"Verse 1"_s, u"Chorus  ×2"_s}));
            // #32: the chart being edited moves with it (written once each, as first
            // played); the Chart tab shows it as played (#99: the chorus twice).
            auto* edited = findItem(scene, u"chartView"_s);
            QVERIFY(edited != nullptr);
            QStringList titles;
            for (const QVariant& l : edited->property("lines").toList()) {
                if (l.toMap().value(u"sectionIndex"_s).toInt() >= 0) titles << l.toMap().value(u"label"_s).toString();
            }
            QCOMPARE(titles, (QStringList{u"Verse 2"_s, u"Verse 1"_s, u"Chorus"_s, u"Chorus"_s}));
            QVERIFY(doc.currentChart().startsWith(u"{comment: Verse 2}\n[Dm]e [E]f\n"_s));
            // One undo step brings back the flow and the chart as they were.
            QVERIFY(doc.undo());
            QTRY_COMPARE(partTexts(), (QStringList{u"Verse 1"_s, u"Chorus  ×2"_s, u"Verse 2"_s}));
            QVERIFY(doc.currentChart().startsWith(u"{comment: Verse 1}\n"_s));
            QVERIFY(doc.redo());
            QTRY_COMPARE(partTexts(), (QStringList{u"Verse 2"_s, u"Verse 1"_s, u"Chorus  ×2"_s}));
        }
        // An arrow's menu puts a section in there (between Verse 2 and Verse 1: the chorus).
        {
            QVERIFY(bar->setProperty("insertAt", 1));
            auto* insert = bar->findChild<QObject*>(u"flowInsertMenu"_s);
            QVERIFY(insert != nullptr);
            // (The menu lists the chart's sections in its order, which the drag just changed.)
            QQuickItem* chorusItem = nullptr;
            for (int i = 0; i < insert->property("count").toInt() && chorusItem == nullptr; ++i) {
                QQuickItem* entry = nullptr;
                QVERIFY(QMetaObject::invokeMethod(insert, "itemAt", Q_RETURN_ARG(QQuickItem*, entry), Q_ARG(int, i)));
                if (entry != nullptr && entry->property("text").toString() == u"Put in Chorus"_s) chorusItem = entry;
            }
            QVERIFY(chorusItem != nullptr);
            QVERIFY(QMetaObject::invokeMethod(chorusItem, "triggered"));
            QTRY_COMPARE(partTexts(), (QStringList{u"Verse 2"_s, u"Chorus"_s, u"Verse 1"_s, u"Chorus  ×2"_s}));
        }
        // On stage the chart follows the flow: the chorus shown each time it is played.
        {
            const QVariantList inFlow = doc.chartLinesInFlow(doc.currentChart());
            QStringList titles;
            for (const QVariant& l : inFlow) {
                if (l.toMap().value(u"sectionIndex"_s).toInt() >= 0) titles << l.toMap().value(u"label"_s).toString();
            }
            QCOMPARE(titles, (QStringList{u"Verse 2"_s, u"Chorus"_s, u"Verse 1"_s, u"Chorus"_s, u"Chorus"_s}));
        }
        QVERIFY(doc.setSongFlow({}));
    }

    // The Chart tab shows a section the flow plays twice twice (#99: the
    // + in the flow added B003 and B004 again, the chart showed them once).
    // The repeat says so, and the caret asked for in it goes to it, not to
    // the first copy of the same line.
    void theChartTabShowsTheFlowsRepeats()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->setProperty("editMixerOpen", false));
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.setSongChart(0, u"{start_of_section: B003}\none\n{start_of_section: B004}\ntwo\n"_s));
        const auto part = [](const QString& name) { return QVariantMap{{u"name"_s, name}, {u"occurrence"_s, 1}}; };
        QVERIFY(doc.setSongFlow({part(u"B003"_s), part(u"B004"_s), part(u"B003"_s), part(u"B004"_s)}));
        settle();
        auto* edited = findItem(window()->contentItem(), u"chartView"_s);
        QVERIFY(edited != nullptr && edited->isVisible());
        QStringList titles;
        QStringList notes;
        for (QQuickItem* header : findAll(edited, u"sectionHeader"_s)) {
            titles << header->property("label").toString();
            notes << header->property("note").toString();
        }
        QCOMPARE(titles, (QStringList{u"B003"_s, u"B004"_s, u"B003"_s, u"B004"_s}));
        QVERIFY(notes.at(0).isEmpty() && notes.at(1).isEmpty());
        QVERIFY2(notes.at(2).startsWith(u"Played again"_s), qPrintable(notes.at(2)));
        QList<QQuickItem*> ones;
        const std::function<void(QQuickItem*)> lines = [&](QQuickItem* i) {
            if (QString::fromLatin1(i->metaObject()->className()).startsWith(u"LiveChartLine"_s) && i->property("lyrics").toString() == u"one"_s) ones << i;
            for (QQuickItem* child : i->childItems()) lines(child);
        };
        lines(edited);
        QCOMPARE(ones.size(), 2);
        QQuickItem* second = ones.at(0)->property("copy").toInt() == 1 ? ones.at(0) : ones.at(1);
        QQuickItem* first = second == ones.at(0) ? ones.at(1) : ones.at(0);
        QCOMPARE(second->property("copy").toInt(), 1);
        QVERIFY(edited->setProperty("focusRequest", QVariantMap{{u"line"_s, 1}, {u"cursor"_s, 1}, {u"copy"_s, 1}}));
        QTRY_VERIFY(second->property("typingLine").toBool());
        QVERIFY(!first->property("typingLine").toBool());
        // And back to the first copy: each copy takes only the caret asked of it.
        QVERIFY(edited->setProperty("focusRequest", QVariantMap{{u"line"_s, 1}, {u"cursor"_s, 1}, {u"copy"_s, 0}}));
        QTRY_VERIFY(first->property("typingLine").toBool());
        settle();
        QVERIFY(first->property("typingLine").toBool());
        QVERIFY(!second->property("typingLine").toBool());
        QVERIFY(doc.setSongFlow({}));
        settle();
    }

    // A section copied from one song's flow and pasted into another's (#100):
    // the part's menu copies it, another song's part pastes it after itself.
    void aFlowPartIsCopiedIntoAnotherSong()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->setProperty("editMixerOpen", false));
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.setSongChart(0, u"{comment: Verse}\n[Am]a\n\n{start_of_section: Hook}\n[C]the hook\n"_s));
        settle();
        auto* bar = findItem(window()->contentItem(), u"flowBar"_s);
        QVERIFY(bar != nullptr && bar->isVisible());
        auto* paste = findAll(bar, u"flowPart"_s).value(0)->findChild<QObject*>(u"flowPasteAfter"_s);
        QVERIFY(paste != nullptr);
        QVERIFY(!paste->property("enabled").toBool()); // nothing copied yet
        auto* copy = findAll(bar, u"flowPart"_s).value(1)->findChild<QObject*>(u"flowCopy"_s);
        QVERIFY(copy != nullptr);
        QVERIFY(QMetaObject::invokeMethod(copy, "triggered"));
        QCOMPARE(doc.copiedSection(), u"Hook"_s);

        QVERIFY(doc.addSong());
        const int other = doc.songIndex();
        QVERIFY(doc.setSongChart(other, u"{comment: Intro}\n[F]i\n\n{comment: Outro}\n[G]o\n"_s));
        settle();
        QTRY_COMPARE(findAll(bar, u"flowPart"_s).size(), 2);
        paste = findAll(bar, u"flowPart"_s).value(0)->findChild<QObject*>(u"flowPasteAfter"_s);
        QVERIFY(paste != nullptr && paste->property("enabled").toBool());
        QCOMPARE(paste->property("text").toString(), u"Paste Hook after this"_s);
        QVERIFY(QMetaObject::invokeMethod(paste, "triggered"));
        QCOMPARE(doc.currentChart(), u"{comment: Intro}\n[F]i\n\n{start_of_section: Hook}\n[C]the hook\n\n{comment: Outro}\n[G]o\n"_s);
        QStringList parts;
        QTRY_COMPARE(findAll(bar, u"flowPart"_s).size(), 3);
        for (QQuickItem* part : findAll(bar, u"flowPart"_s)) parts << part->property("text").toString();
        QCOMPARE(parts, (QStringList{u"Intro"_s, u"Hook"_s, u"Outro"_s}));
        QVERIFY(doc.removeSong(other));
        settle();
    }

    // A full song's chart stays light to edit (the tester's log: every edit
    // froze the screen for about a second). Each edit builds the chart's
    // lines again, so what a line is made of is what an edit costs: no menu
    // until one is opened, no box to type in until one is typed in, and
    // Practice (not on screen) draws none of the song's notes. Counted in
    // objects, not milliseconds, so it holds on any machine.
    void aLongChartIsLightToEdit()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->setProperty("editMixerOpen", false));
        ui::DocumentController& doc = m_session->document();
        QString chart = u"{title: Long}\n{comment: Intro}\n[Am] [C] [G] [Am] [Am] [C] [G] [Am]\n\n"_s;
        for (const QString& name : {u"Verse 1"_s, u"Chorus"_s, u"Verse 2"_s, u"Chorus"_s, u"Bridge"_s, u"Verse 3"_s, u"Chorus"_s, u"Chorus"_s}) {
            chart += u"{comment: %1}\n"_s.arg(name);
            for (int i = 0; i < 8; ++i) chart += u"[Am]Words of the [C]line number %1 and [G]more of them\n"_s.arg(i);
            chart += u"\n"_s;
        }
        chart += u"{comment: Outro}\n"_s;
        for (int i = 0; i < 9; ++i) chart += u"[Am] [C] [G] [Dm] [Am]\n"_s;
        QVERIFY(doc.setSongChart(0, chart));
        QVERIFY(doc.renameChordAt(5, 0, u"Em"_s)); // (an edit: the lines built again)
        settle();

        const auto objectsIn = [](QQuickItem* top) {
            int count = 0;
            const std::function<void(QObject*)> objects = [&](QObject* o) {
                ++count;
                for (QObject* child : o->children()) objects(child);
            };
            const std::function<void(QQuickItem*)> items = [&](QQuickItem* i) {
                objects(i);
                for (QQuickItem* child : i->childItems()) items(child);
            };
            items(top);
            return count;
        };
        auto* edited = findItem(window()->contentItem(), u"chartView"_s);
        QVERIFY(edited != nullptr && edited->isVisible());
        QList<QQuickItem*> words;
        QList<QQuickItem*> rows;
        const std::function<void(QQuickItem*)> lines = [&](QQuickItem* i) {
            if (QString::fromLatin1(i->metaObject()->className()).startsWith(u"LiveChartLine"_s)) {
                if (i->property("isRow").toBool()) rows << i;
                else if (!i->property("lyrics").toString().isEmpty()) words << i; // (not the blank lines between sections)
            }
            for (QQuickItem* child : i->childItems()) lines(child);
        };
        lines(edited);
        QCOMPARE(words.size(), 64);
        QCOMPARE(rows.size(), 10);
        // (A line of 10 words, 3 chords: about 600 objects. With a menu per chord and two boxes per word it was 1,200.)
        for (QQuickItem* line : words) QVERIFY2(objectsIn(line) < 800, qPrintable(u"a line of words is %1 objects"_s.arg(objectsIn(line))));
        // (A row of 5 chords: about 750. With a menu per chord it was 3,600.)
        for (QQuickItem* line : rows) QVERIFY2(objectsIn(line) < 1000, qPrintable(u"a row of chords is %1 objects"_s.arg(objectsIn(line))));
        // No menu is there until one is opened.
        int menus = 0;
        const std::function<void(QQuickItem*)> findMenus = [&](QQuickItem* i) {
            menus += static_cast<int>(std::ranges::count_if(i->children(), [](const QObject* child) { return child->inherits("QQuickMenu"); }));
            for (QQuickItem* child : i->childItems()) findMenus(child);
        };
        findMenus(edited);
        QCOMPARE(menus, 0);
        // Practice, shut: none of the song's notes drawn (they were 110,000 objects).
        auto* practice = findItem(window()->contentItem(), u"practiceView"_s);
        QVERIFY(practice != nullptr && !practice->isVisible());
        QVERIFY2(objectsIn(practice) < 10000, qPrintable(u"Practice, shut, is %1 objects"_s.arg(objectsIn(practice))));
    }

    // No song yet (a new setlist): a chart typed as text (⋯ > Edit as text,
    // Done) becomes the first song, as a paste does (the tester's log: "Song
    // 0 does not exist", three times, and the text lost).
    void aChartTypedWithNoSongBecomesTheFirstSong()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.removeSong(0));
        QCOMPARE(doc.songIndex(), -1);
        settle();
        QQuickItem* scene = window()->contentItem();
        click(u"chartMoreButton"_s);
        QTRY_VERIFY(item(u"editAsTextItem"_s) != nullptr && item(u"editAsTextItem"_s)->isVisible());
        QObject* edit = item(u"editAsTextItem"_s);
        QVERIFY(QMetaObject::invokeMethod(edit, "triggered"));
        settle();
        auto* editor = findItem(scene, u"chartEditor"_s);
        QVERIFY(editor != nullptr && editor->isVisible());
        const QString typed = u"{title: First Light}\n{comment: Verse}\n[Am]Here it [C]comes"_s;
        QVERIFY(editor->setProperty("text", typed));
        click(u"chartTextDone"_s);
        QTRY_COMPARE(doc.songIndex(), 0);
        QCOMPARE(doc.currentSongName(), u"First Light"_s);
        QVERIFY2(doc.currentChart().contains(u"[Am]Here it [C]comes"_s), qPrintable(doc.currentChart()));
        QVERIFY(!editor->isVisible());
        QVERIFY(doc.undo()); // (one step: the song and its chart)
        QTRY_COMPARE(doc.songIndex(), -1);
    }

    // ⋯ > Edit as text, and the song changes before Done (a pedal, a program
    // change, a click in the setlist): Done saves into the song the text was
    // opened on, never over the song now shown. That song removed meanwhile:
    // said, and the text stays in the editor.
    void aChartTypedAsTextGoesToItsOwnSong()
    {
        ui::DocumentController& doc = m_session->document();
        const QString first = u"{comment: Verse}\n[Am]First song"_s;
        const QString second = u"{comment: Verse}\n[C]Second song"_s;
        QVERIFY(doc.setSongChart(0, first));
        QVERIFY(doc.addSong());
        QVERIFY(doc.setSongChart(1, second));
        QVERIFY(doc.selectPatch(0, 0));
        settle();
        QQuickItem* scene = window()->contentItem();
        auto* editor = findItem(scene, u"chartEditor"_s);
        QVERIFY(editor != nullptr);
        const auto openEditor = [this] {
            click(u"chartMoreButton"_s);
            QTRY_VERIFY(item(u"editAsTextItem"_s) != nullptr && item(u"editAsTextItem"_s)->isVisible());
            QVERIFY(QMetaObject::invokeMethod(item(u"editAsTextItem"_s), "triggered"));
            settle();
        };
        openEditor();
        QVERIFY(editor->isVisible());
        QCOMPARE(editor->property("text").toString(), first);
        const QString typed = u"{comment: Verse}\n[Am]First song, [F]typed again"_s;
        QVERIFY(editor->setProperty("text", typed));
        QVERIFY(doc.selectPatch(1, 0)); // (no click: as a pedal does)
        settle();
        click(u"chartTextDone"_s);
        settle();
        QCOMPARE(doc.currentChart(), second);
        QVERIFY(!editor->isVisible());
        QVERIFY(doc.selectPatch(0, 0));
        QCOMPARE(doc.currentChart(), typed);

        // The song removed while its text is open: Done refuses, the text stays.
        openEditor();
        const QString again = u"{comment: Verse}\n[G]Kept here"_s;
        QVERIFY(editor->setProperty("text", again));
        QVERIFY(doc.removeSong(0));
        settle();
        QCOMPARE(doc.currentChart(), second);
        click(u"chartTextDone"_s);
        settle();
        QCOMPARE(doc.currentChart(), second);
        QVERIFY(editor->isVisible());
        QCOMPARE(editor->property("text").toString(), again);
        // Cancel: out of the editor, nothing saved.
        click(u"chartTextCancel"_s);
        settle();
        QVERIFY(!editor->isVisible());
        QCOMPARE(doc.currentChart(), second);
    }

    // Import file…, and the song changes while the file is being chosen (a
    // pedal, a program change): the chart goes into the song it was chosen
    // for, not the one shown when the file is picked.
    void anImportedChartGoesToItsOwnSong()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.setSongChart(0, u"[Am]First"_s));
        QVERIFY(doc.addSong());
        QVERIFY(doc.setSongChart(1, u"[C]Second"_s));
        QVERIFY(doc.selectPatch(0, 0));
        settle();
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QFile file(folder.filePath(u"imported.txt"_s));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("{comment: Verse}\n[G]Imported words\n") > 0);
        file.close();
        auto* dialog = window()->findChild<QObject*>(u"chartImportDialog"_s);
        QVERIFY(dialog != nullptr);
        click(u"importChartButton"_s);
        settle();
        QVERIFY(doc.selectPatch(1, 0)); // (while the file is chosen)
        QVERIFY(dialog->setProperty("selectedFile", QUrl::fromLocalFile(file.fileName())));
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "accepted"));
        settle();
        QCOMPARE(doc.currentChart(), u"[C]Second"_s);
        QVERIFY(doc.selectPatch(0, 0));
        QVERIFY2(doc.currentChart().contains(u"[G]Imported words"_s), qPrintable(doc.currentChart()));
    }

    // Stems… > Add stems…, and the song changes while the files are chosen:
    // they go to the song they were chosen for.
    void stemsGoToTheSongTheyWereChosenFor()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addSong());
        QVERIFY(doc.selectPatch(0, 0));
        QVERIFY(doc.saveAs(m_dir->filePath(u"Stems.gigchain.json"_s))); // (stems are kept in its folder)
        QFile wav(m_dir->filePath(u"click.wav"_s));
        QVERIFY(wav.open(QIODevice::WriteOnly));
        QVERIFY(wav.write(QByteArray(64, '\0')) == 64);
        wav.close();
        settle();
        auto* stems = window()->findChild<QObject*>(u"stemsDialog"_s);
        auto* files = window()->findChild<QObject*>(u"stemFilesDialog"_s);
        QVERIFY(stems != nullptr && files != nullptr);
        QVERIFY(QMetaObject::invokeMethod(stems, "open"));
        settle();
        click(u"addStem"_s);
        settle();
        QVERIFY(doc.selectPatch(1, 0)); // (while the files are chosen)
        QVERIFY(QMetaObject::invokeMethod(files, "close"));
        const QVariantList chosen{QUrl::fromLocalFile(wav.fileName())};
        QVERIFY(QMetaObject::invokeMethod(files, "addChosen", Q_ARG(QVariant, QVariant(chosen))));
        settle();
        QCOMPARE(doc.songStems().size(), 0);
        QVERIFY(doc.selectPatch(0, 0));
        QCOMPARE(doc.songStems().size(), 1);
        QVERIFY(QMetaObject::invokeMethod(stems, "close"));
        settle();
    }

    // Editing far down a long chart keeps the chart where it is (the lines
    // are built again with each edit: the view must not jump back up).
    void anEditDownAChartKeepsItsPlace()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->setProperty("editMixerOpen", false));
        QVERIFY(root->setProperty("editKeyboardOpen", false));
        ui::DocumentController& doc = m_session->document();
        QString text = u"{comment: Verse}\n"_s;
        for (int i = 0; i < 60; ++i) text += u"[Am]Line %1 of the [C]song\n"_s.arg(i);
        QVERIFY(doc.setSongChart(0, text));
        settle();
        auto* scroll = findItem(window()->contentItem(), u"chartScroll"_s);
        QVERIFY(scroll != nullptr);
        auto* flick = scroll->property("contentItem").value<QQuickItem*>();
        QVERIFY(flick != nullptr && flick->inherits("QQuickFlickable"));
        const qreal most = flick->property("contentHeight").toReal() - flick->height();
        QVERIFY(most > 500);
        flick->setProperty("contentY", most - 100);
        settle();
        const qreal before = flick->property("contentY").toReal();
        QVERIFY(doc.renameChordAt(55, 0, u"Em"_s)); // (line 55: near the end)
        settle();
        QCOMPARE(flick->property("contentY").toReal(), before);
        QVERIFY(doc.undo());
        settle();
        QCOMPARE(flick->property("contentY").toReal(), before);
    }

    // #33: a right-click on a chord (in a row of chords, or over a word)
    // opens the chord's menu alone, not the line's over it; a right-click
    // on the line beside its chords still opens the line's.
    void aChordsRightClickOpensOnlyItsMenu()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->setProperty("editMixerOpen", false));
        QVERIFY(root->setProperty("editKeyboardOpen", false));
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.setSongChart(0, u"{comment: Intro}\n[Am] [C] [G]\n{comment: Verse}\n[F]Sing it [G]loud\n"_s));
        settle();
        QQuickWindow* w = window();
        QQuickItem* scene = w->contentItem();
        // Every menu open (each by its name; one without a name: "?"). A menu
        // belongs to the item it is declared in (a Repeater's delegate has no
        // QObject parent, so the items are walked, not the objects).
        const auto openMenus = [scene] {
            QStringList open;
            const std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
                for (QObject* child : item->children()) {
                    if (child->inherits("QQuickMenu") && child->property("visible").toBool()) {
                        open << (child->objectName().isEmpty() ? u"?"_s : child->objectName());
                    }
                }
                for (QQuickItem* child : item->childItems()) walk(child);
            };
            walk(scene);
            open.sort();
            return open;
        };
        const auto rightClick = [w](QQuickItem* target, qreal fx) {
            QTest::mouseClick(w, Qt::RightButton, {}, target->mapToScene(QPointF(target->width() * fx, target->height() / 2)).toPoint());
        };
        const auto closeAll = [w, &openMenus] {
            QTest::keyClick(w, Qt::Key_Escape);
            QTRY_VERIFY(openMenus().isEmpty());
        };
        QQuickItem* rowChord = findItem(scene, u"chartRowChord"_s);
        QVERIFY(rowChord != nullptr && rowChord->isVisible());
        scrollIntoView(rowChord);
        settle();
        const QPointF chordAt = rowChord->mapToScene(QPointF(rowChord->width() / 2, rowChord->height() / 2));
        QVERIFY2(QRectF(QPointF(0, 0), QSizeF(w->size())).contains(chordAt),
                 qPrintable(u"the chord is at %1,%2, off the %3x%4 window"_s.arg(chordAt.x()).arg(chordAt.y()).arg(w->width()).arg(w->height())));
        rightClick(rowChord, 0.5);
        QTRY_COMPARE(openMenus(), QStringList{u"rowChordMenu"_s});
        QTest::qWait(100); // (nothing opens late over it)
        QCOMPARE(openMenus(), QStringList{u"rowChordMenu"_s});
        shoot(u"chord-menu"_s);
        closeAll();

        const QList<QQuickItem*> lyricChords = findAll(scene, u"chartChordChip"_s);
        const auto shownChord = std::ranges::find_if(lyricChords, &QQuickItem::isVisible);
        QVERIFY2(shownChord != lyricChords.end(), qPrintable(u"%1 chord chips, none shown"_s.arg(lyricChords.size())));
        QQuickItem* lyricChord = *shownChord;
        scrollIntoView(lyricChord);
        settle();
        rightClick(lyricChord, 0.5);
        QTRY_COMPARE(openMenus(), QStringList{u"lyricChordMenu"_s});
        QTest::qWait(100);
        QCOMPARE(openMenus(), QStringList{u"lyricChordMenu"_s});
        closeAll();

        // Beside the row's chords: the line's own menu (the chord's last click left nothing behind).
        QQuickItem* row = findItem(scene, u"chartChordRow"_s);
        QVERIFY(row != nullptr);
        QQuickItem* line = row->parentItem();
        QTest::mouseClick(w, Qt::RightButton, {}, line->mapToScene(QPointF(8, line->height() / 2)).toPoint());
        QTRY_COMPARE(openMenus(), QStringList{u"lineMenu"_s});
        closeAll();

        // What the menus do (each made when opened): an entry of the menu open, by its name.
        const auto openMenu = [scene]() -> QObject* {
            QObject* found = nullptr;
            const std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
                for (QObject* child : item->children()) {
                    if (child->inherits("QQuickMenu") && child->property("visible").toBool()) found = child;
                }
                for (QQuickItem* child : item->childItems()) walk(child);
            };
            walk(scene);
            return found;
        };
        const auto pick = [&openMenu](const QString& entry) {
            QObject* menu = openMenu();
            QVERIFY2(menu != nullptr, qPrintable(u"no menu open for %1"_s.arg(entry)));
            auto* entryItem = menu->findChild<QObject*>(entry);
            QVERIFY2(entryItem != nullptr, qPrintable(entry));
            QVERIFY(QMetaObject::invokeMethod(entryItem, "triggered"));
        };
        const auto rowChordAt = [scene](int i) { return findAll(scene, u"chartRowChord"_s).value(i); };
        // Length: the row's C lasts 2 bars, written as bar lines.
        rightClick(rowChordAt(1), 0.5);
        QTRY_COMPARE(openMenus(), QStringList{u"rowChordMenu"_s});
        pick(u"rowChordLength4"_s);
        const auto barsOfC = [&doc]() -> double {
            for (const QVariant& l : doc.chartLines(doc.currentChart())) {
                const QVariantList chords = l.toMap().value(u"rowChords"_s).toList();
                const auto c = std::ranges::find_if(chords, [](const QVariant& v) { return v.toMap().value(u"name"_s).toString() == u"C"_s; });
                if (c != chords.end()) return c->toMap().value(u"bars"_s).toDouble();
            }
            return -1.0;
        };
        QTRY_COMPARE(barsOfC(), 2.0);
        QTRY_VERIFY(openMenus().isEmpty());
        settle(); // (the chart's lines, built again, laid out before the next click, as a player's eye would see them)
        // Change: its box opens to type in.
        rightClick(rowChordAt(0), 0.5);
        QTRY_VERIFY2(openMenus() == QStringList{u"rowChordMenu"_s}, qPrintable(openMenus().join(u", "_s)));
        pick(u"chordChange"_s);
        QTRY_VERIFY(openMenus().isEmpty());
        QTRY_VERIFY(findItem(scene, u"rowChordInput"_s) != nullptr && findItem(scene, u"rowChordInput"_s)->hasActiveFocus());
        QCOMPARE(findItem(scene, u"rowChordInput"_s)->property("text").toString(), u"Am"_s);
        QTest::keyClick(w, Qt::Key_Escape);
        QTRY_VERIFY(findItem(scene, u"rowChordInput"_s) == nullptr); // (gone with the typing)
        // How to play: the chord's diagram.
        rightClick(rowChordAt(0), 0.5);
        QTRY_COMPARE(openMenus(), QStringList{u"rowChordMenu"_s});
        pick(u"chordHowToPlay"_s);
        const auto diagramOf = [root]() -> QString {
            const QList<QObject*> diagrams = root->findChildren<QObject*>(u"chordDiagram"_s);
            const auto d = std::ranges::find_if(diagrams, [](const QObject* o) { return o->property("visible").toBool(); });
            return d != diagrams.end() ? (*d)->property("chord").toString() : QString();
        };
        QTRY_COMPARE(diagramOf(), u"Am"_s);
        QTest::keyClick(w, Qt::Key_Escape);
        // Remove, over the words: the F goes, the words stay.
        const QList<QQuickItem*> chips = findAll(scene, u"chartChordChip"_s);
        const auto f = std::ranges::find_if(chips, [](QQuickItem* c) { return c->isVisible() && c->property("chordName").toString() == u"F"_s; });
        QVERIFY(f != chips.end());
        rightClick(*f, 0.5);
        QTRY_COMPARE(openMenus(), QStringList{u"lyricChordMenu"_s});
        pick(u"chordRemove"_s);
        QTRY_VERIFY2(doc.currentChart().contains(u"Sing it [G]loud"_s) && !doc.currentChart().contains(u"[F]"_s), qPrintable(doc.currentChart()));
        settle();
    }

    // A long chart scrolls with the mouse wheel (the page itself is not
    // dragged: dragging moves chords).
    void aLongChartScrollsWithTheWheel()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->setProperty("editMixerOpen", false));
        QVERIFY(root->setProperty("editKeyboardOpen", false));
        QString chart = u"{comment: Verse}\n"_s;
        for (int i = 0; i < 80; ++i) chart += u"[C]Line number %1 of the song\n"_s.arg(i);
        QVERIFY(m_session->document().setSongChart(0, chart));
        settle();
        QQuickWindow* w = window();
        auto* scroll = findItem(w->contentItem(), u"chartScroll"_s);
        QVERIFY(scroll != nullptr);
        auto* page = scroll->property("contentItem").value<QQuickItem*>();
        QVERIFY(page != nullptr);
        QCOMPARE(page->property("contentY").toDouble(), 0.0);
        const QPointF at = scroll->mapToScene(QPointF(scroll->width() / 2, scroll->height() / 2));
        for (int i = 0; i < 3; ++i) {
            QWheelEvent wheel(at, w->mapToGlobal(at), QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(w, &wheel);
        }
        QTRY_VERIFY2(page->property("contentY").toDouble() > 50.0, qPrintable(page->property("contentY").toString()));
    }

    // A song pasted from a chord site (chords on their own lines over the
    // words), then its chords dragged along their lines, one line after
    // another, as a player tidies it: each lands where it is dropped and
    // stays there (none snaps back), and Ctrl+Z takes back the last drag
    // only.
    void theChordsOfAPastedSongAreDragged()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->setProperty("editMixerOpen", false));
        QVERIFY(root->setProperty("editKeyboardOpen", false));
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.pasteChart(0, u"[Verse 1]\n"
                                   "G              D\n"
                                   "I found a love for me\n"
                                   "Em                C\n"
                                   "Darling just dive right in\n"_s));
        QCOMPARE(doc.currentChart(), u"{comment: Verse 1}\n[G]I found a love [D]for me\n[Em]Darling just dive [C]right in\n"_s);
        settle();
        QQuickItem* scene = w->contentItem();
        const auto centre = [](QQuickItem* item) { return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint(); };
        // The cell of the word `text`, its box, its chip.
        const auto cellOf = [scene](const QString& text) -> QQuickItem* {
            QList<QQuickItem*> all;
            findAll(scene, u"chartCell"_s, all);
            const auto it = std::ranges::find_if(all, [&text](QQuickItem* c) { return c->property("modelData").toMap().value(u"text"_s).toString() == text; });
            return it == all.end() ? nullptr : *it;
        };
        const auto boxOf = [&cellOf](const QString& text) { QQuickItem* c = cellOf(text); return c != nullptr ? findItem(c, u"chordBox"_s) : nullptr; };
        const auto chipNamed = [scene](const QString& name) -> QQuickItem* {
            QList<QQuickItem*> chips;
            findAll(scene, u"chartChordChip"_s, chips);
            const auto it = std::ranges::find_if(chips, [&name](QQuickItem* c) { return c->property("chordName").toString() == name; });
            return it == chips.end() ? nullptr : *it;
        };
        const auto drag = [w](QPoint from, QPoint to) {
            QTest::mousePress(w, Qt::LeftButton, {}, from);
            for (int i = 1; i <= 12; ++i) {
                QTest::mouseMove(w, from + (to - from) * i / 12);
                QTest::qWait(10);
            }
            QTest::mouseRelease(w, Qt::LeftButton, {}, to);
            QTest::qWait(50);
        };

        // Line 1: D from "for" to "love".
        QQuickItem* d = chipNamed(u"D"_s);
        QVERIFY(d != nullptr && boxOf(u"love"_s) != nullptr);
        drag(centre(d), centre(boxOf(u"love"_s)));
        QCOMPARE(doc.currentChart(), u"{comment: Verse 1}\n[G]I found a [D]love for me\n[Em]Darling just dive [C]right in\n"_s);
        settle();

        // Line 2: C from "right" to "in"; line 1 keeps its move.
        QQuickItem* c = chipNamed(u"C"_s);
        QVERIFY(c != nullptr && boxOf(u"in"_s) != nullptr);
        drag(centre(c), centre(boxOf(u"in"_s)));
        QCOMPARE(doc.currentChart(), u"{comment: Verse 1}\n[G]I found a [D]love for me\n[Em]Darling just dive right [C]in\n"_s);
        settle();
        // Every chip is drawn over its word (not swept to the line's start).
        for (const auto& [chord, wordText] : {std::pair{u"G"_s, u"I"_s}, {u"D"_s, u"love"_s}, {u"Em"_s, u"Darling"_s}, {u"C"_s, u"in"_s}}) {
            QQuickItem* chip = chipNamed(chord);
            QQuickItem* cell = cellOf(wordText);
            QVERIFY(chip != nullptr && cell != nullptr);
            const double chipX = chip->mapToScene(QPointF(0, 0)).x();
            const double cellX = cell->mapToScene(QPointF(0, 0)).x();
            QVERIFY2(qAbs(chipX - cellX) < 2.0, qPrintable(u"%1 drawn at %2, its word at %3"_s.arg(chord).arg(chipX).arg(cellX)));
        }

        // Ctrl+Z: the last drag only, the chart as it looked before it.
        QTest::keyClick(w, Qt::Key_Z, Qt::ControlModifier);
        settle();
        QCOMPARE(doc.currentChart(), u"{comment: Verse 1}\n[G]I found a [D]love for me\n[Em]Darling just dive [C]right in\n"_s);
        QTest::keyClick(w, Qt::Key_Z, Qt::ControlModifier);
        settle();
        QCOMPARE(doc.currentChart(), u"{comment: Verse 1}\n[G]I found a love [D]for me\n[Em]Darling just dive [C]right in\n"_s);
    }

    // A chord being typed when the song changes with no click (a pedal, a
    // program change, a key): what was typed goes to its own song, or
    // nowhere, never into the next song's chart at the same line.
    void aBoxOpenWhenTheSongChangesKeepsToItsSong()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->setProperty("editMixerOpen", false));
        QVERIFY(root->setProperty("editKeyboardOpen", false));
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        ui::DocumentController& doc = m_session->document();
        const QString first = u"{comment: Verse}\nI need your love"_s;
        const QString second = u"{comment: Verse}\nOther words go here"_s;
        QVERIFY(doc.setSongChart(0, first));
        QVERIFY(doc.addSong());
        QVERIFY(doc.setSongChart(1, second));
        QVERIFY(doc.selectPatch(0, 0));
        settle();
        QQuickItem* scene = w->contentItem();
        const auto part = [scene](const QString& text, const QString& name) -> QQuickItem* {
            QList<QQuickItem*> all;
            findAll(scene, u"chartCell"_s, all);
            const auto it = std::ranges::find_if(all, [&text](QQuickItem* c) { return c->property("modelData").toMap().value(u"text"_s).toString() == text; });
            return it == all.end() ? nullptr : findItem(*it, name);
        };
        for (const bool word : {false, true}) {
            QVERIFY(part(u"love"_s, u"chartWord"_s) != nullptr);
            QTest::mouseClick(w, Qt::LeftButton, {}, centre(part(u"love"_s, u"chartWord"_s)).toPoint());
            settle();
            if (word) {
                QTest::mouseDClick(w, Qt::LeftButton, {}, centre(part(u"love"_s, u"chartWord"_s)).toPoint());
                QTRY_VERIFY(part(u"love"_s, u"wordEditInput"_s) != nullptr && part(u"love"_s, u"wordEditInput"_s)->hasActiveFocus());
            } else {
                QTest::mouseClick(w, Qt::LeftButton, {}, centre(part(u"love"_s, u"chordBox"_s)).toPoint());
                QTRY_VERIFY(part(u"love"_s, u"chordEditInput"_s) != nullptr && part(u"love"_s, u"chordEditInput"_s)->hasActiveFocus());
            }
            for (const QChar c : u"Em"_s) QTest::keyClick(w, c.toLatin1());
            QVERIFY(doc.selectPatch(1, 0)); // (no click: the box still has the keys)
            settle();
            QCOMPARE(doc.currentChart(), second);
            QVERIFY(doc.selectPatch(0, 0));
            settle();
            const QString kept = doc.currentChart();
            QVERIFY2(kept == first || kept == (word ? u"{comment: Verse}\nI need your Em"_s : u"{comment: Verse}\nI need your [Em]love"_s),
                     qPrintable(kept));
            QVERIFY(doc.setSongChart(0, first));
            settle();
        }
    }

    // The Chart tab edited as a player does it, with the mouse and keys, as
    // cells: a click opens a line (a bar over each word without a chord); a
    // word double-clicked and changed where it is; a chord typed in a word's
    // box, Tab on to the next box; a chord clicked and changed; chords
    // dragged onto other words, from the chart and from the palette; one
    // dragged to Remove; a section renamed; new lines typed at the end.
    void theChartIsEditedWhereItIsRead()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->setProperty("editMixerOpen", false)); // (room for the chart)
        QVERIFY(root->setProperty("editKeyboardOpen", false));
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.setSongChart(0, u"{comment: Verse}\nI need your love"_s));
        settle();
        QQuickItem* scene = w->contentItem();
        QVERIFY(findItem(scene, u"editChartButton"_s) == nullptr); // no Edit / Done
        const auto centre = [](QQuickItem* item) { return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint(); };
        const auto cellOf = [scene](const QString& text) -> QQuickItem* {
            QList<QQuickItem*> all;
            findAll(scene, u"chartCell"_s, all);
            const auto it = std::ranges::find_if(all, [&text](QQuickItem* c) { return c->property("modelData").toMap().value(u"text"_s).toString() == text; });
            return it == all.end() ? nullptr : *it;
        };
        const auto part = [&cellOf](const QString& text, const QString& name) { QQuickItem* c = cellOf(text); return c != nullptr ? findItem(c, name) : nullptr; };
        const auto visibleCount = [scene](const QString& name) {
            QList<QQuickItem*> all;
            findAll(scene, name, all);
            return std::ranges::count_if(all, [](QQuickItem* i) { return i->isVisible(); });
        };
        // Typed key by key, as a player types (QTest has no keyClicks for a window).
        const auto typeKeys = [w](const QString& text) {
            for (const QChar c : text) QTest::keyClick(w, c.toLatin1());
        };
        const auto drag = [w](QPoint from, QPoint to) {
            QTest::mousePress(w, Qt::LeftButton, {}, from);
            for (int i = 1; i <= 12; ++i) {
                QTest::mouseMove(w, from + (to - from) * i / 12);
                QTest::qWait(10);
            }
            QTest::mouseRelease(w, Qt::LeftButton, {}, to);
            QTest::qWait(50);
        };

        // A click on the line opens it: a bar over each word (no chords yet).
        QCOMPARE(visibleCount(u"chordBar"_s), 0);
        QVERIFY(part(u"love"_s, u"chartWord"_s) != nullptr);
        QTest::mouseClick(w, Qt::LeftButton, {}, centre(part(u"love"_s, u"chartWord"_s)));
        QTRY_COMPARE(visibleCount(u"chordBar"_s), 4);

        // "love" double-clicked and changed where it is: "love baby".
        QTest::mouseDClick(w, Qt::LeftButton, {}, centre(part(u"love"_s, u"chartWord"_s)));
        QTRY_VERIFY(part(u"love"_s, u"wordEditInput"_s) != nullptr && part(u"love"_s, u"wordEditInput"_s)->isVisible());
        typeKeys(u"love baby"_s); // (the word is selected: typed over)
        QTest::keyClick(w, Qt::Key_Return);
        QCOMPARE(doc.currentChart(), u"{comment: Verse}\nI need your love baby"_s);
        settle();

        // A chord typed in the box over "love"; Tab: the next box ("baby").
        QTest::mouseClick(w, Qt::LeftButton, {}, centre(part(u"love"_s, u"chordBox"_s)));
        QTRY_VERIFY(part(u"love"_s, u"chordEditInput"_s) != nullptr && part(u"love"_s, u"chordEditInput"_s)->isVisible());
        typeKeys(u"Gm"_s);
        QTest::keyClick(w, Qt::Key_Tab);
        QCOMPARE(doc.currentChart(), u"{comment: Verse}\nI need your [Gm]love baby"_s);
        QTRY_VERIFY(part(u"baby"_s, u"chordEditInput"_s) != nullptr && part(u"baby"_s, u"chordEditInput"_s)->isVisible());
        typeKeys(u"C"_s);
        QTest::keyClick(w, Qt::Key_Return);
        QCOMPARE(doc.currentChart(), u"{comment: Verse}\nI need your [Gm]love [C]baby"_s);
        settle();

        // A chord clicked and changed: Gm to Gm7.
        QList<QQuickItem*> chips;
        findAll(scene, u"chartChordChip"_s, chips);
        QCOMPARE(chips.size(), 2);
        QTest::mouseClick(w, Qt::LeftButton, {}, centre(chips.at(0)));
        QTRY_VERIFY(part(u"love"_s, u"chordEditInput"_s) != nullptr && part(u"love"_s, u"chordEditInput"_s)->isVisible());
        QTest::keyClick(w, Qt::Key_A, Qt::ControlModifier);
        typeKeys(u"Gm7"_s);
        QTest::keyClick(w, Qt::Key_Return);
        QCOMPARE(doc.currentChart(), u"{comment: Verse}\nI need your [Gm7]love [C]baby"_s);
        settle();

        // Dragged from "love" to "your"; the C to Remove.
        chips.clear();
        findAll(scene, u"chartChordChip"_s, chips);
        drag(centre(chips.at(0)), centre(part(u"your"_s, u"chordBox"_s)));
        QCOMPARE(doc.currentChart(), u"{comment: Verse}\nI need [Gm7]your love [C]baby"_s);
        settle();
        chips.clear();
        findAll(scene, u"chartChordChip"_s, chips);
        auto* bin = findItem(scene, u"chordRemoveZone"_s);
        QVERIFY(bin != nullptr && chips.size() == 2);
        drag(centre(chips.at(1)), centre(bin));
        QCOMPARE(doc.currentChart(), u"{comment: Verse}\nI need [Gm7]your love baby"_s);
        settle();

        // From the palette: typed in the chord field, dropped on "I".
        auto* field = findItem(scene, u"chordField"_s);
        QVERIFY(field != nullptr);
        QTest::mouseClick(w, Qt::LeftButton, {}, centre(field));
        typeKeys(u"D"_s);
        settle();
        QList<QQuickItem*> palette;
        findAll(scene, u"paletteChord"_s, palette);
        QCOMPARE(palette.size(), 2); // the typed D, and the song's Gm7
        QCOMPARE(palette.at(0)->property("chordName").toString(), u"D"_s);
        drag(centre(palette.at(0)), centre(part(u"I"_s, u"chordBox"_s)));
        QCOMPARE(doc.currentChart(), u"{comment: Verse}\n[D]I need [Gm7]your love baby"_s);
        settle();

        // The section renamed: double-click its title, type, Enter.
        auto* title = findItem(scene, u"sectionTitle"_s);
        QVERIFY(title != nullptr);
        QTest::mouseDClick(w, Qt::LeftButton, {}, centre(title));
        QTest::qWait(50);
        auto* titleInput = findItem(scene, u"sectionTitleInput"_s);
        QVERIFY(titleInput != nullptr && titleInput->isVisible());
        QTest::keyClick(w, Qt::Key_A, Qt::ControlModifier);
        typeKeys(u"Verse 1"_s);
        QTest::keyClick(w, Qt::Key_Return);
        QCOMPARE(doc.currentChart(), u"{comment: Verse 1}\n[D]I need [Gm7]your love baby"_s);
        settle();
        shoot(u"chart-live-edit"_s);

        // A new line typed at the end; Enter in it saves it and starts another.
        auto* newLine = findItem(scene, u"newChartLine"_s);
        QVERIFY(newLine != nullptr && newLine->isVisible());
        QTest::mouseClick(w, Qt::LeftButton, {}, centre(newLine));
        typeKeys(u"Hold me"_s);
        QTest::keyClick(w, Qt::Key_Return);
        QCOMPARE(doc.currentChart(), u"{comment: Verse 1}\n[D]I need [Gm7]your love baby\nHold me\n"_s);
        typeKeys(u"tight"_s);
        // Backspace at the start of a line: saved, then joined to the one above.
        QTest::keyClick(w, Qt::Key_Home);
        QTest::keyClick(w, Qt::Key_Backspace);
        QCOMPARE(doc.currentChart(), u"{comment: Verse 1}\n[D]I need [Gm7]your love baby\nHold metight"_s);

        // Ctrl+V while typing a line pastes into it, not a new chart.
        QVERIFY(QGuiApplication::clipboard() != nullptr);
        QGuiApplication::clipboard()->setText(u"X"_s);
        QTest::keyClick(w, Qt::Key_V, Qt::ControlModifier);
        auto* lineText = findItem(scene, u"lineTextInput"_s);
        QList<QQuickItem*> typed;
        findAll(scene, u"lineTextInput"_s, typed);
        const auto shown = std::ranges::find_if(typed, [](QQuickItem* i) { return i->isVisible(); });
        QVERIFY(lineText != nullptr && shown != typed.end());
        QCOMPARE((*shown)->property("text").toString(), u"Hold meXtight"_s);
        QCOMPARE(doc.currentChart(), u"{comment: Verse 1}\n[D]I need [Gm7]your love baby\nHold metight"_s); // (saved on Enter)
    }

    // The README's pictures (docs/images), with GIGCHAIN_README_SHOTS set to
    // the folder to write them to: a small made-up setlist on the demo
    // engine, in Edit, Perform (playing), the fader's MIDI Learn menu,
    // Practice and a warm-up run played note by note (its score). Skipped
    // otherwise.
    // The demo video. With GIGCHAIN_DEMO_VIDEO set to the video's folder
    // (subs.json: each scene's voice length and its timed lines, made from
    // the voice clips; Director.qml: the pointer, spotlight and subtitles
    // drawn over the app; splash.png), the app is played through scene by
    // scene, each recorded to scene_NN.mp4 (ffmpeg on the PATH).
    // GIGCHAIN_DEMO_SCENES=03,05 records only those. Off otherwise.
    void demoVideo()
    {
        const QString folder = qEnvironmentVariable("GIGCHAIN_DEMO_VIDEO");
        if (folder.isEmpty()) QSKIP("Set GIGCHAIN_DEMO_VIDEO to the video's folder to record the demo video");
        const QStringList only = qEnvironmentVariable("GIGCHAIN_DEMO_SCENES").split(u',', Qt::SkipEmptyParts);
        QFile subsFile(folder + u"/subs.json"_s);
        QVERIFY2(subsFile.open(QIODevice::ReadOnly), qPrintable(subsFile.errorString()));
        const QJsonObject scenes = QJsonDocument::fromJson(subsFile.readAll()).object();
        QVERIFY(!scenes.isEmpty());

        QObject* root = m_qml->rootObjects().value(0);
        QQuickWindow* w = window();
        w->resize(SceneRecorder::kWindowWidth, SceneRecorder::kWindowHeight);
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        QTest::qWait(300);
        qInfo() << "window" << w->size() << "frames" << w->grabWindow().size();
        ui::DocumentController& doc = m_session->document();
        auto* loops = root->property("loops").value<QObject*>();
        QVERIFY(loops != nullptr && loops->setProperty("stripVisible", false));

        // The overlay, over everything (popups too): in the window's popup layer.
        QQuickItem* layer = nullptr;
        for (QQuickItem* level = w->contentItem(); level != nullptr && layer == nullptr; level = level->parentItem()) {
            for (QQuickItem* child : level->childItems()) {
                if (child->inherits("QQuickOverlay")) layer = child;
            }
        }
        QQmlComponent component(m_qml.get(), QUrl::fromLocalFile(folder + u"/Director.qml"_s));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> overlayObject(component.beginCreate(m_qml->rootContext()));
        auto* overlay = qobject_cast<QQuickItem*>(overlayObject.get());
        QVERIFY(overlay != nullptr);
        component.setInitialProperties(overlay, {{u"logoSource"_s, QUrl::fromLocalFile(folder + u"/splash.png"_s)}});
        overlay->setParentItem(layer != nullptr ? layer : w->contentItem());
        component.completeCreate();
        m_overlay = overlay;
        SceneRecorder recorder(w, overlay, root->findChild<QQuickWindow*>(u"notificationWindow"_s));
        m_recorder = &recorder;
        const auto cleanUp = qScopeGuard([this] {
            m_recorder = nullptr;
            m_overlay = nullptr;
        });

        buildDemoSetlist();
        if (QTest::currentTestFailed()) return;
        // The song pasted in scene 7, as a chord website shows it.
        const QString pasted = demoPastedSong();

        auto* tabs = w->findChild<QObject*>(u"mainTabs"_s);
        auto* sideTabs = findItem(w->contentItem(), u"sidePanelTabs"_s);
        QVERIFY(tabs != nullptr && sideTabs != nullptr);
        auto* warmup = root->property("warmup").value<ui::WarmupController*>();
        QVERIFY(warmup != nullptr);
        ui::PracticeController& practice = m_session->practice();
        // Each scene starts from Edit, the song stopped, the setlist showing.
        const auto toEdit = [&](int song) {
            // Whatever menu or box the last scene left open, closed.
            for (QObject* popup : root->findChildren<QObject*>()) {
                if (popup->inherits("QQuickPopup") && popup->property("visible").toBool()) QMetaObject::invokeMethod(popup, "close");
            }
            doc.stopSong();
            if (practice.playing()) QVERIFY(QMetaObject::invokeMethod(&practice, "stop"));
            warmup->setActive(false);
            practice.setMode(1);
            practice.setSpeed(1.0);
            // Every key let go, and the last scene's key presses forgotten (a warm-up would count them).
            for (int note = 0; note < 128; ++note) m_engine->injectNote(1, note, 0);
            (void)m_engine->takeKeyPresses();
            QVERIFY(root->setProperty("performMode", false));
            QVERIFY(root->setProperty("practiceMode", false));
            QVERIFY(doc.selectPatch(song, 0));
            sideTabs->setProperty("currentIndex", 0);
            tabs->setProperty("currentIndex", 0);
            doc.setSelectedChannel(0);
            m_overlay->setProperty("pointer", QPointF(-60, -60));
            m_overlay->setProperty("caption", QString());
            m_overlay->setProperty("logo", 0.0);
            unspot();
            w->setVisibility(QWindow::Windowed);
            w->setGeometry(0, 0, SceneRecorder::kWindowWidth, SceneRecorder::kWindowHeight);
            QTest::qWait(600);
        };
        // Perform: full screen in the app; here the window keeps the video's size (the hidden screen is smaller).
        const auto perform = [&] {
            QVERIFY(root->setProperty("performMode", true));
            w->setVisibility(QWindow::Windowed);
            w->setGeometry(0, 0, SceneRecorder::kWindowWidth, SceneRecorder::kWindowHeight);
        };
        // (The status line's engine name is the demo's, not the app's: hidden.)
        auto* engineName = w->findChild<QQuickItem*>(u"statusAudio"_s);
        QVERIFY(engineName != nullptr);
        engineName->setVisible(false);
        QJsonObject scene;
        const auto begin = [&](const QString& key) {
            if (!only.isEmpty() && !only.contains(key)) return false;
            scene = scenes.value(key).toObject();
            if (scene.isEmpty()) return false;
            if (!recorder.start(folder + u"/scene_"_s + key + u".mp4"_s, scene.value(u"lines"_s).toArray())) {
                qWarning().noquote() << recorder.problem();
                return false;
            }
            return true;
        };
        const auto end = [&] {
            at(scene.value(u"duration"_s).toDouble() + 0.45);
            QVERIFY2(recorder.stop(), qPrintable(recorder.problem()));
        };
        const auto rowOf = [&](int song) { return shown(u"setlistRow"_s).value(song); };
        const auto spotMixer = [&] {
            QTest::qWait(60); // (the strips of a song just chosen, laid out)
            spot(stripsArea(static_cast<int>(doc.currentPatch()->channels.size())));
        };

        // ---- 01: the hook. The song playing on stage. ------------------------
        toEdit(0);
        if (only.isEmpty() || only.contains(u"01"_s)) {
            perform();
            QTest::qWait(500);
            doc.playSongFromTop();
            QTest::qWait(1500);
            if (begin(u"01"_s)) {
                at(8.9);
                press(shownOne(u"performNextPart"_s));
                at(10.6);
                m_overlay->setProperty("caption", u"Free · Open source"_s);
                end();
            }
        }

        // ---- 02: meet it ------------------------------------------------------
        toEdit(0);
        m_overlay->setProperty("logo", 1.0);
        QTest::qWait(600);
        if (begin(u"02"_s)) {
            at(1.8);
            m_overlay->setProperty("logoLine2", u"Windows"_s);
            at(3.1);
            m_overlay->setProperty("logoLine2", u"Windows  ·  Mac"_s);
            at(3.7);
            m_overlay->setProperty("logoLine2", u"Windows  ·  Mac  ·  Linux"_s);
            at(4.6);
            m_overlay->setProperty("logo", 0.0);
            end();
        }
        m_overlay->setProperty("logoLine2", QString());

        // ---- 03: your sounds ---------------------------------------------------
        toEdit(0);
        if (begin(u"03"_s)) {
            // The side panel's Instruments tab (its right half).
            const QRectF tabsArea = rectOf(sideTabs);
            glide(QPointF(tabsArea.x() + (tabsArea.width() * 0.75), tabsArea.center().y()));
            QVERIFY(QMetaObject::invokeMethod(m_overlay, "click"));
            QTest::mouseClick(w, Qt::LeftButton, {}, QPoint(static_cast<int>(tabsArea.x() + (tabsArea.width() * 0.75)), static_cast<int>(tabsArea.center().y())));
            QTest::qWait(300);
            const QQuickItem* list = shownOne(u"pluginList"_s);
            QVERIFY(list != nullptr);
            spot(list);
            at(2.5);
            const QRectF listArea = rectOf(list);
            for (int i = 0; i < 4; ++i) glide(QPointF(listArea.x() + 120, listArea.y() + 40 + (i * 46)), 520);
            at(5.6);
            unspot();
            const QRectF back = rectOf(sideTabs);
            glide(QPointF(back.x() + (back.width() * 0.25), back.center().y()));
            QVERIFY(QMetaObject::invokeMethod(m_overlay, "click"));
            QTest::mouseClick(w, Qt::LeftButton, {}, QPoint(static_cast<int>(back.x() + (back.width() * 0.25)), static_cast<int>(back.center().y())));
            at(7.3);
            press(rowOf(1), Qt::LeftButton, 450);
            spotMixer();
            at(9.3);
            press(rowOf(2), Qt::LeftButton, 400);
            at(10.4);
            press(rowOf(0), Qt::LeftButton, 400);
            at(11.8);
            unspot();
            spot(shownOne(u"keyboardView"_s));
            for (const int note : {48, 60, 64, 67}) m_engine->injectNote(1, note, 100); // a chord, held
            at(13.2);
            press(rowOf(3), Qt::LeftButton, 450);
            at(15.0);
            spotMixer();
            at(18.6);
            for (const int note : {48, 60, 64, 67}) m_engine->injectNote(1, note, 0);
            end();
        }

        // ---- 04: mixer and splits ---------------------------------------------
        toEdit(0);
        QVERIFY(doc.setChannelKeyRange(3, 0, 127));
        if (begin(u"04"_s)) {
            spot(stripsArea(1));
            at(3.0);
            spot(strip(0)->findChild<QQuickItem*>(u"effectList"_s));
            at(4.2);
            spot(strip(0)->findChild<QQuickItem*>(u"panKnob"_s));
            at(5.2);
            spot(strip(0)->findChild<QQuickItem*>(u"faderKnobArea"_s));
            at(6.2);
            spotMixer();
            at(7.6);
            unspot();
            QVERIFY(QMetaObject::invokeMethod(&doc, "editChannel", Q_ARG(int, 3), Q_ARG(QString, u"zone"_s)));
            at(8.6);
            QVERIFY(doc.setChannelKeyRange(3, 24, 47)); // the bass: the left hand
            at(10.2);
            QVERIFY(QMetaObject::invokeMethod(w->findChild<QObject*>(u"zoneDialog"_s), "close"));
            QVERIFY(doc.setChannelKeyRange(0, 48, 108)); // piano and strings: the right hand
            QVERIFY(doc.setChannelKeyRange(2, 48, 108));
            QTest::qWait(250);
            {
                QRectF zones;
                for (const QQuickItem* zone : shown(u"zoneText"_s)) zones = zones.united(rectOf(zone));
                spot(zones);
            }
            at(12.4);
            spotMixer();
            end();
        }

        // ---- 05: MIDI Learn -----------------------------------------------------
        toEdit(0);
        if (begin(u"05"_s)) {
            const auto* fader = strip(0)->findChild<QQuickItem*>(u"faderKnobArea"_s);
            QVERIFY(fader != nullptr);
            at(0.4);
            glide(centre(fader), 900);
            at(1.9);
            spot(fader);
            at(4.2);
            unspot();
            press(fader, Qt::RightButton, 300);
            QTRY_VERIFY(!shown(u"learnKnob"_s).isEmpty());
            at(5.6);
            press(shownOne(u"learnKnob"_s), Qt::LeftButton, 400);
            at(7.4);
            // A knob on the keyboard turned: learnt, then it moves the fader.
            m_engine->injectController(1, 21, 96);
            QTest::qWait(120);
            for (int step = 0; step <= 60; ++step) {
                const double phase = step / 60.0;
                m_engine->injectController(1, 21, static_cast<int>(96 - (50 * std::sin(phase * std::numbers::pi))));
                QTest::qWait(55);
            }
            spot(fader);
            at(11.8);
            unspot();
            press(strip(0)->findChild<QQuickItem*>(u"panKnob"_s), Qt::RightButton, 400);
            at(13.2);
            QTest::keyClick(w, Qt::Key_Escape);
            press(strip(0)->findChild<QQuickItem*>(u"instrumentSlot"_s), Qt::RightButton, 400);
            end();
            QTest::keyClick(w, Qt::Key_Escape);
        }

        // ---- 06: the keyboard's buttons -----------------------------------------
        toEdit(0);
        perform();
        QTest::qWait(500);
        if (begin(u"06"_s)) {
            spot(shownOne(u"performTransport"_s));
            at(0.6);
            QVERIFY(QMetaObject::invokeMethod(m_overlay, "pressKey", Q_ARG(QVariant, u"▶  Play"_s)));
            doc.playSongFromTop();
            at(4.0);
            QVERIFY(QMetaObject::invokeMethod(m_overlay, "pressKey", Q_ARG(QVariant, u"▶▶  Next"_s)));
            doc.nextPart();
            at(5.3);
            QVERIFY(QMetaObject::invokeMethod(m_overlay, "pressKey", Q_ARG(QVariant, u"■  Stop"_s)));
            doc.stopSong();
            end();
        }

        // ---- 07: chord charts ----------------------------------------------------
        toEdit(1);
        if (begin(u"07"_s)) {
            QGuiApplication::clipboard()->setText(pasted);
            const QQuickItem* paste = shownOne(u"pasteChartButton"_s);
            QVERIFY(paste != nullptr);
            press(paste, Qt::LeftButton, 700);
            QTRY_VERIFY(!doc.setlist().songs.at(1).chart.isEmpty());
            at(1.5);
            m_overlay->setProperty("pointer", QPointF(-60, -60));
            perform(); // the chart as it is read on stage: each chord on its word
            QTest::qWait(300);
            spot(shownOne(u"performChart"_s));
            at(4.0);
            unspot();
            at(5.2);
            const QList<QQuickItem*> chords = tappableChords();
            QVERIFY(chords.size() > 2);
            press(chords.at(2), Qt::LeftButton, 400);
            at(6.6);
            for (QObject* diagram : w->findChildren<QObject*>(u"chordDiagram"_s)) {
                auto* content = diagram->property("contentItem").value<QQuickItem*>();
                if (diagram->property("visible").toBool() && content != nullptr && content->parentItem() != nullptr) spot(content->parentItem());
            }
            end();
            QTest::keyClick(w, Qt::Key_Escape);
        }

        // ---- 08: on stage -------------------------------------------------------
        toEdit(0);
        if (begin(u"08"_s)) {
            spot(shownOne(u"flowBar"_s));
            const QList<QQuickItem*> flow = shown(u"flowPart"_s);
            at(0.8);
            for (int i = 0; i < std::min<qsizetype>(5, flow.size()); ++i) {
                if (i == 1) at(1.6);
                if (i == 2) at(2.5);
                if (i == 4) at(3.2);
                glide(centre(flow.at(i)), 380);
            }
            at(4.4);
            unspot();
            press(shownOne(u"songPlayButton"_s), Qt::LeftButton, 500);
            at(7.2);
            spotMixer();
            at(11.5);
            unspot();
            m_overlay->setProperty("pointer", QPointF(-60, -60));
            perform();
            at(14.5);
            spot(shownOne(u"performTransport"_s));
            at(15.9);
            press(shownOne(u"performNextPart"_s), Qt::LeftButton, 450);
            end();
        }

        // ---- 09: practice -------------------------------------------------------
        toEdit(0);
        QVERIFY(QMetaObject::invokeMethod(w->findChild<QObject*>(u"practiceButton"_s), "clicked"));
        QTest::qWait(500);
        practice.setMode(1);
        practice.setSpeed(1.0);
        if (begin(u"09"_s)) {
            QList<QVariantMap> toPlay;
            for (const QVariant& n : practice.notes()) toPlay << n.toMap();
            QList<std::pair<int, double>> held;
            at(1.5);
            press(shownOne(u"practicePlay"_s), Qt::LeftButton, 500);
            playAlong(toPlay, held, 7.5);
            spot(shownOne(u"practiceSpeed"_s));
            m_overlay->setProperty("pointer", centre(shownOne(u"practiceSpeed"_s)));
            practice.setSpeed(0.6);
            playAlong(toPlay, held, 9.0);
            spot(shownOne(u"practiceMode2"_s));
            press(shownOne(u"practiceMode2"_s), Qt::LeftButton, 350);
            playAlong(toPlay, held, scene.value(u"duration"_s).toDouble() + 0.4);
            for (const auto& [pitch, until] : held) m_engine->injectNote(1, pitch, 0);
            end();
        }

        // ---- 10: warm-ups -------------------------------------------------------
        toEdit(0);
        if (only.isEmpty() || only.contains(u"10"_s)) {
            QVERIFY(QMetaObject::invokeMethod(w->findChild<QObject*>(u"practiceButton"_s), "clicked"));
            QTest::qWait(400);
            warmup->setActive(true);
            QTest::qWait(300);
            warmup->startExercise(1, static_cast<int>(core::WarmupHands::Both));
            QList<QVariantMap> toPlay;
            for (const QVariant& n : practice.notes()) toPlay << n.toMap();
            QList<std::pair<int, double>> held;
            // Played along until the run's last few seconds: the scene ends on its score.
            const auto secondsLeft = [&practice] { return (practice.length() - practice.position()) * 60.0 / practice.tempo(); };
            // (ffmpeg started first: starting it while playing would make the notes late.)
            QVERIFY2(recorder.prepare(folder + u"/scene_10.mp4"_s), qPrintable(recorder.problem()));
            playAlong(toPlay, held, [&] { return secondsLeft() <= 4.6; });
            if (begin(u"10"_s)) {
                playAlong(toPlay, held, 2.2); // (still playing: waiting here would miss the notes)
                m_overlay->setProperty("caption", u"Beginner  ·  Intermediate  ·  Pro"_s);
                playAlong(toPlay, held, [&] { return !practice.playing(); });
                m_overlay->setProperty("caption", QString());
                QTRY_VERIFY(!shown(u"warmupStars"_s).isEmpty());
                at(5.0);
                QRectF score;
                for (const QString& name : {u"warmupStars"_s, u"warmupNotesScore"_s, u"warmupTip"_s, u"warmupNext"_s}) {
                    if (const QQuickItem* piece = shownOne(name)) score = score.united(rectOf(piece));
                }
                spot(score);
                end();
            }
        }

        // ---- 11: the close ------------------------------------------------------
        toEdit(0);
        m_overlay->setProperty("logo", 1.0);
        m_overlay->setProperty("logoLine", u"Free  ·  Open source"_s);
        m_overlay->setProperty("logoLine2", u"github.com/xDarkzx/GigChain-Keys"_s);
        QTest::qWait(600);
        if (begin(u"11"_s)) end();
    }

    // The Shorts (vertical, about a minute each). With GIGCHAIN_SHORT_VIDEO
    // set to a short's folder (features\<n>-<name>-short: its subs.json from
    // make_subs.py; splash.png in the folder above), the scenes are played and
    // recorded to scene_NN.mp4, each action on its word of the narration.
    // The frame is two screens stacked: the main window on the top one, the
    // second screen below, where an instrument's own window is drawn where
    // the scene puts it; the pointer, its clicks and the captions over them.
    // GIGCHAIN_DEMO_SCENES=03,05 records only those. Off otherwise.
    void shortVideo()
    {
        const QString folder = qEnvironmentVariable("GIGCHAIN_SHORT_VIDEO");
        if (folder.isEmpty()) QSKIP("Set GIGCHAIN_SHORT_VIDEO to a short's folder to record it");
        const QStringList only = qEnvironmentVariable("GIGCHAIN_DEMO_SCENES").split(u',', Qt::SkipEmptyParts);
        QFile subsFile(folder + u"/subs.json"_s);
        QVERIFY2(subsFile.open(QIODevice::ReadOnly), qPrintable(subsFile.errorString()));
        const QJsonObject scenes = QJsonDocument::fromJson(subsFile.readAll()).object();
        QVERIFY(!scenes.isEmpty());
        const QImage splash(QFileInfo(folder).absolutePath() + u"/../splash.png"_s);
        QVERIFY2(!splash.isNull(), "splash.png is not in the folder above the short's");
        // Which: Detach and Reattach (two screens), or Enhance (the app and a close-up of its dial).
        const bool enhanceShort = QFileInfo(folder).fileName().contains(u"enhance"_s);
        // Or the SoundFont Player (the app and a close-up of its window), playing GIGCHAIN_SHORT_SOUNDFONT.
        const bool soundFontShort = QFileInfo(folder).fileName().contains(u"soundfont"_s);
        const QString soundFont = qEnvironmentVariable("GIGCHAIN_SHORT_SOUNDFONT");
        if (soundFontShort) QVERIFY2(QFileInfo::exists(soundFont), "Set GIGCHAIN_SHORT_SOUNDFONT to the .sf2 the short plays");
        const bool closeUpShort = enhanceShort || soundFontShort;

        QQuickWindow* w = window();
        w->setGeometry(0, 0, SceneRecorder::kWindowWidth, SceneRecorder::kWindowHeight);
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        QObject* root = m_qml->rootObjects().value(0);
        ui::DocumentController& doc = m_session->document();
        QVERIFY(root->setProperty("editKeyboardOpen", false)); // (the room goes to the instrument)
        QVERIFY(root->setProperty("editPanelOpen", false));
        // Enhance: the whole instrument in sight, Enhance's row too (no mixer: nothing is picked in it).
        if (closeUpShort) QVERIFY(root->setProperty("editMixerOpen", false));
        if (auto* engineName = w->findChild<QQuickItem*>(u"statusAudio"_s)) engineName->setVisible(false);
        QVERIFY(doc.renameSong(0, u"Saturday Night"_s));
        if (soundFontShort) {
            QVERIFY(doc.addChannel(u"builtin:soundfont"_s, u"SoundFont Player"_s));
            QVERIFY(m_engine->setInstrumentFile(doc.currentPatch()->channels.back().id, soundFont));
        } else {
            QVERIFY(doc.addChannel(u"builtin:saw-stack-pro"_s, u"Saw Stack Pro"_s));
        }
        if (!closeUpShort) QVERIFY(doc.addChannel(u"builtin:piano-pro"_s, u"Piano Pro"_s));
        QVERIFY(doc.saveAs(m_dir->filePath(u"Saturday Gig.gigchain.json"_s))); // (the title bar names it)
        doc.setSelectedChannel(0);
        auto* tabs = w->findChild<QObject*>(u"mainTabs"_s);
        QVERIFY(tabs != nullptr);
        tabs->setProperty("currentIndex", 1); // the Instrument tab
        QTest::qWait(1500);
        // The close-up (Enhance): the Enhance button and its dial, as big as they go (16:9, the window's units).
        QRectF crop;
        if (enhanceShort) {
            click(u"sawStackNext"_s); // Future Bass Chords, as the sound plays
            const QQuickItem* face = item(u"sawStackEnhance"_s);
            auto* dial = w->findChild<QObject*>(u"sawStackEnhanceDial"_s);
            QVERIFY(face != nullptr && dial != nullptr);
            // Where the dial will open (it sits above the button), from its size: it stays closed until the scene opens it.
            const auto* dialParent = dial->property("parent").value<QQuickItem*>();
            QVERIFY(dialParent != nullptr);
            const QSizeF dialSize(dial->property("width").toDouble(), dial->property("implicitHeight").toDouble());
            QVERIFY2(dialSize.height() > 0, "the dial's height is not known while it is closed");
            const QRectF dialRect(dialParent->mapToScene(QPointF((dialParent->width() - dialSize.width()) / 2, -dialSize.height() - 8)), dialSize);
            const QRectF both = dialRect.united(rectOf(face)).adjusted(-60, -70, 60, 40);
            const double h = std::max(both.height(), both.width() * 9.0 / 16.0);
            crop = QRectF(0, 0, h * 16.0 / 9.0, h);
            crop.moveCenter(both.center());
        }
        // The close-up (SoundFont): the part of the player's window in sight, wherever the scene has it
        // (shaped as the close-up below: 1040 x 760).
        constexpr double kCloseUpShape = 1040.0 / 760.0;
        QPointer<QQuickItem> soundFontFrame;
        QPointer<QQuickItem> soundFontView;
        const auto soundFontCrop = [&]() {
            if (!soundFontFrame || !soundFontFrame->isVisible()) soundFontFrame = item(u"soundFontPanel"_s);
            if (!soundFontView || !soundFontView->isVisible()) soundFontView = item(u"soundFontScroll"_s);
            if (!soundFontFrame || !soundFontView) return crop;
            const QRectF shown = rectOf(soundFontFrame).intersected(rectOf(soundFontView)).adjusted(-14, -14, 14, 14);
            const double h = std::max(shown.height(), shown.width() / kCloseUpShape);
            QRectF fitted(0, 0, h * kCloseUpShape, h);
            fitted.moveCenter(shown.center());
            return fitted;
        };
        if (soundFontShort) {
            QTRY_VERIFY(item(u"soundFontPanel"_s) != nullptr && item(u"soundFontPanel"_s)->isVisible());
            QTRY_COMPARE(item(u"soundFontName"_s)->property("shown").toString(), u"Grand Piano"_s);
            crop = soundFontCrop();
        }

        // ---- The frame: two screens, the windows on them ------------------
        constexpr QSize kFrame(1080, 1920);
        // (SoundFont: its window is nearly square, so a smaller app and a taller close-up.)
        const QRectF top = soundFontShort ? QRectF(130, 290, 820, 461.25) : QRectF(20, 300, 1040, 585);
        const QRectF bottom = soundFontShort ? QRectF(20, 830, 1040, 760) : QRectF(20, 990, 1040, 585);
        const double kScale = top.width() / SceneRecorder::kWindowWidth; // the windows' units to the frame's (1600 x 900: 1040 x 585)
        QObject captions; // the line being said ("sub", set by the recorder)
        QPointer<QQuickWindow> own; // the instrument's own window, drawn at ownRect
        QRectF ownRect;
        QPointF pointer(kFrame.width() + 60.0, 1200.0);
        QRectF ring; // a highlight round a control (frame units), empty: none
        double clickedAt = -10.0;
        QString keys; // a key combination shown, until keysUntil
        double keysUntil = -1.0;
        QString badge; // what the close-up shows (Enhance: off, A, B...)
        double logo = 0.0;
        SceneRecorder recorder(w, &captions, nullptr);
        m_recorder = &recorder;
        const auto cleanUp = qScopeGuard([this] { m_recorder = nullptr; });

        const auto font = [](int pixels, bool bold) {
            QFont f(u"Segoe UI"_s);
            f.setPixelSize(pixels);
            f.setBold(bold);
            return f;
        };
        const auto screen = [&font](QPainter& p, const QRectF& area, const QString& label) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0x05, 0x06, 0x0a));
            p.drawRoundedRect(area.adjusted(-8, -8, 8, 8), 14, 14);
            p.setPen(QColor(0x85, 0x90, 0xa2));
            p.setFont(font(26, true));
            p.drawText(QRectF(area.left() + 4, area.top() - 54, area.width(), 36), Qt::AlignLeft | Qt::AlignVCenter, label);
        };
        recorder.setCompose(kFrame, [&]() -> QImage {
            QImage frame(kFrame, QImage::Format_RGB32);
            QPainter p(&frame);
            p.setRenderHint(QPainter::Antialiasing);
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            QLinearGradient back(0, 0, 0, kFrame.height());
            back.setColorAt(0, QColor(0x0b, 0x0d, 0x12));
            back.setColorAt(1, QColor(0x16, 0x1b, 0x26));
            p.fillRect(frame.rect(), back);
            p.setPen(Qt::white);
            p.setFont(font(58, true));
            p.drawText(QRectF(0, 80, kFrame.width(), 76), Qt::AlignCenter,
                       soundFontShort ? u"Play any SoundFont"_s
                                      : (enhanceShort ? u"One knob, a bigger sound"_s : u"Your instrument on a second screen"_s));
            p.setPen(QColor(0x4c, 0xc3, 0xff));
            p.setFont(font(30, true));
            p.drawText(QRectF(0, 160, kFrame.width(), 44), Qt::AlignCenter,
                       soundFontShort ? u"GigChain Keys  ·  SoundFont Player"_s
                                      : (enhanceShort ? u"GigChain Keys  ·  Enhance"_s : u"GigChain Keys  ·  Detach & Reattach"_s));
            const QImage app = w->grabWindow();
            screen(p, top, closeUpShort ? u"THE APP"_s : u"SCREEN 1  ·  THE APP"_s);
            p.drawImage(top, app);
            screen(p, bottom, closeUpShort ? u"CLOSE-UP"_s : u"SCREEN 2"_s);
            if (soundFontShort) crop = soundFontCrop();
            if (closeUpShort) {
                const double ratio = app.width() / static_cast<double>(w->width()); // (the grab is in pixels)
                p.drawImage(bottom, app, QRectF(crop.topLeft() * ratio, crop.size() * ratio));
                if (!badge.isEmpty()) {
                    p.setFont(font(40, true));
                    // (Under the close-up: nothing of the dial covered.)
                    const QRectF used = p.boundingRect(QRectF(bottom.left(), bottom.bottom() + 24, bottom.width(), 64), Qt::AlignCenter, badge);
                    p.setPen(Qt::NoPen);
                    p.setBrush(QColor(0xb2, 0x8c, 0xff));
                    p.drawRoundedRect(used.adjusted(-18, -8, 18, 8), 14, 14);
                    p.setPen(QColor(0x10, 0x0a, 0x1c));
                    p.drawText(used, Qt::AlignCenter, badge);
                }
            } else {
                QLinearGradient desk(bottom.topLeft(), bottom.bottomRight());
                desk.setColorAt(0, QColor(0x1b, 0x26, 0x38));
                desk.setColorAt(1, QColor(0x0d, 0x12, 0x1b));
                p.fillRect(bottom, desk);
            }
            if (own && own->isVisible() && !ownRect.isEmpty()) {
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(0, 0, 0, 140));
                p.drawRoundedRect(ownRect.translated(0, 12).adjusted(-8, -8, 8, 8), 12, 12); // its shadow
                p.drawImage(ownRect, own->grabWindow());
                p.setPen(QPen(QColor(0x4c, 0xc3, 0xff), 2));
                p.setBrush(Qt::NoBrush);
                p.drawRect(ownRect);
            }
            if (!ring.isEmpty()) {
                p.setPen(QPen(QColor(0xff, 0xc8, 0x3d), 5));
                p.setBrush(Qt::NoBrush);
                p.drawRoundedRect(ring.adjusted(-8, -8, 8, 8), 10, 10);
            }
            if (recorder.now() < keysUntil) {
                p.setFont(font(54, true));
                const QRectF keyCap(140, 1610, 800, 96);
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(0x4c, 0xc3, 0xff));
                p.drawRoundedRect(keyCap, 20, 20);
                p.setPen(QColor(0x06, 0x12, 0x1f));
                p.drawText(keyCap, Qt::AlignCenter, keys);
            }
            // The pointer: a ring spreading out where it clicked, then the arrow
            // (in the close-up too, bigger, when it is in there).
            const double since = recorder.now() - clickedAt;
            const auto drawPointer = [&p, since](QPointF at, double size) {
                if (since >= 0.0 && since < 0.45) {
                    const double grown = since / 0.45;
                    p.setPen(QPen(QColor(255, 255, 255, static_cast<int>(220 * (1.0 - grown))), 5));
                    p.setBrush(Qt::NoBrush);
                    p.drawEllipse(at, (12 + (48 * grown)) * size, (12 + (48 * grown)) * size);
                }
                QPolygonF arrow({QPointF(0, 0), QPointF(0, 40), QPointF(10, 31), QPointF(18, 49), QPointF(25, 46),
                                 QPointF(17, 28), QPointF(31, 28)});
                std::ranges::transform(arrow, arrow.begin(), [size](QPointF corner) { return corner * size; });
                p.setPen(QPen(Qt::black, 3));
                p.setBrush(Qt::white);
                p.drawPolygon(arrow.translated(at));
            };
            drawPointer(pointer, 1.0);
            if (closeUpShort && top.contains(pointer)) {
                const QPointF inWindow = (pointer - top.topLeft()) / kScale;
                if (crop.contains(inWindow)) drawPointer(bottom.topLeft() + ((inWindow - crop.topLeft()) * (bottom.width() / crop.width())), 1.4);
            }
            // The line being said, big, under the screens.
            if (const QString sub = captions.property("sub").toString(); !sub.isEmpty() && logo < 0.5) {
                p.setFont(font(60, true));
                const QRectF room(60, 1720, kFrame.width() - 120.0, 170);
                const QRectF used = p.boundingRect(room, Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, sub);
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(0, 0, 0, 170));
                p.drawRoundedRect(used.adjusted(-24, -10, 24, 10), 16, 16);
                p.setPen(Qt::white);
                p.drawText(room, Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, sub);
            }
            if (logo > 0.0) {
                p.setOpacity(logo);
                p.fillRect(frame.rect(), QColor(0x0b, 0x0d, 0x12));
                const QSizeF logoSize = QSizeF(splash.size()).scaled(900, 900, Qt::KeepAspectRatio);
                p.drawImage(QRectF(QPointF((kFrame.width() - logoSize.width()) / 2, 560), logoSize), splash);
                p.setPen(Qt::white);
                p.setFont(font(56, true));
                p.drawText(QRectF(0, 1240, kFrame.width(), 80), Qt::AlignCenter, u"Free  ·  Open source"_s);
                p.setPen(QColor(0x4c, 0xc3, 0xff));
                p.setFont(font(40, true));
                p.drawText(QRectF(0, 1330, kFrame.width(), 60), Qt::AlignCenter, u"github.com/xDarkzx/GigChain-Keys"_s);
                p.setOpacity(1.0);
            }
            return frame;
        });

        // ---- The scene machinery (as featureVideo's) ------------------------
        QJsonObject scene;
        const auto begin = [&](const QString& key) {
            if (!only.isEmpty() && !only.contains(key)) return false;
            scene = scenes.value(key).toObject();
            if (scene.isEmpty()) return false;
            if (!recorder.start(folder + u"/scene_"_s + key + u".mp4"_s, scene.value(u"lines"_s).toArray())) {
                qWarning().noquote() << recorder.problem();
                return false;
            }
            return true;
        };
        const auto end = [&](double hold = 0.0) {
            at(scene.value(u"duration"_s).toDouble() + 0.45 + hold);
            QVERIFY2(recorder.stop(), qPrintable(recorder.problem()));
        };
        const auto word = [&](const QString& wanted, double fallback, int nth = 1) {
            int seen = 0;
            for (const auto& v : scene.value(u"words"_s).toArray()) {
                const QString said = v.toObject().value(u"word"_s).toString().toLower().remove(QRegularExpression(u"[^a-z0-9']"_s));
                if (said.startsWith(wanted.toLower()) && ++seen == nth) return v.toObject().value(u"start"_s).toDouble();
            }
            qWarning().noquote() << "Scene: the narration does not say" << wanted << "- at" << fallback << "of it";
            return fallback * scene.value(u"duration"_s).toDouble();
        };
        const auto atWord = [&](const QString& wanted, double fallback, int nth = 1) { at(word(wanted, fallback, nth)); };
        // The pointer glides there (frame units), easing in and out.
        const auto glideTo = [&](QPointF to, int ms = 600) {
            const QPointF from = pointer;
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < ms) {
                const double x = static_cast<double>(t.elapsed()) / ms;
                const double eased = x < 0.5 ? 2 * x * x : 1 - (std::pow((-2 * x) + 2, 2) / 2);
                pointer = from + ((to - from) * eased);
                QTest::qWait(4);
            }
            pointer = to;
        };
        // The own window moves (and grows) to `to`; the pointer, holding it at `grip` (from its corner), moves with it.
        const auto moveOwn = [&](const QRectF& to, int ms, bool held) {
            const QRectF from = ownRect;
            const QPointF grip = pointer - from.topLeft();
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < ms) {
                const double x = static_cast<double>(t.elapsed()) / ms;
                const double eased = x < 0.5 ? 2 * x * x : 1 - (std::pow((-2 * x) + 2, 2) / 2);
                ownRect = QRectF(from.topLeft() + ((to.topLeft() - from.topLeft()) * eased),
                                 from.size() + ((to.size() - from.size()) * eased));
                if (held) pointer = ownRect.topLeft() + grip;
                QTest::qWait(4);
            }
            ownRect = to;
            if (held) pointer = ownRect.topLeft() + grip;
        };
        const auto onMain = [&](QPointF scenePoint) { return top.topLeft() + (scenePoint * kScale); };
        const auto onOwn = [&](QPointF scenePoint) { return ownRect.topLeft() + (scenePoint * (ownRect.width() / own->width())); };
        const auto inOwn = [&](const QString& name) { return own ? own->findChild<QQuickItem*>(name) : nullptr; };

        // ================= The SoundFont Player =================
        if (soundFontShort) {
            const auto clickOn = [&](const QQuickItem* target) {
                QVERIFY(target != nullptr);
                glideTo(onMain(centre(target)), 450);
                clickedAt = recorder.now();
                QTest::mouseClick(w, Qt::LeftButton, {}, centre(target).toPoint());
            };
            // The player's window (it picks a preset by its place in the list, as its menu does).
            const auto player = [&]() -> QObject* {
                for (QQuickItem* up = item(u"soundFontPanel"_s); up != nullptr; up = up->parentItem()) {
                    if (up->metaObject()->indexOfMethod("choosePreset(QVariant)") >= 0) return up;
                }
                return nullptr;
            };
            const auto preset = [&](int index, const QString& name) {
                QObject* panel = player();
                QVERIFY(panel != nullptr);
                QVERIFY(QMetaObject::invokeMethod(panel, "choosePreset", Q_ARG(QVariant, index)));
                QTRY_COMPARE(item(u"soundFontName"_s)->property("shown").toString(), name);
            };
            // A fader or knob dragged up (more) until it reaches `target`, the pointer with it.
            const auto drag = [&](const QString& name, double target) {
                QQuickItem* control = item(name);
                QVERIFY2(control != nullptr, qPrintable(name));
                scrollIntoView(control);
                QTest::qWait(60);
                // (The knob holds its drag; a fader's is held by the fader round its mouse area.)
                QObject* holder = control->property("dragging").isValid() ? static_cast<QObject*>(control) : control->parentItem();
                QVERIFY(holder != nullptr && holder->property("dragging").isValid());
                glideTo(onMain(centre(control)), 450);
                const QPoint from = centre(control).toPoint();
                QTest::mousePress(w, Qt::LeftButton, {}, from);
                QPoint now = from;
                for (int step = 0; step < 400 && holder->property("dragging").toDouble() < target; ++step) {
                    now -= QPoint(0, 2);
                    QTest::mouseMove(w, now);
                    pointer = onMain(QPointF(now));
                    QTest::qWait(16);
                }
                QTest::mouseRelease(w, Qt::LeftButton, {}, now);
                QTest::qWait(30);
            };
            // ---- 01: the hook: a SoundFont playing ------------------------------
            if (begin(u"01"_s)) {
                badge = u"GENERALUSER GS  ·  GRAND PIANO"_s;
                atWord(u"listen"_s, 0.6);
                glideTo(onMain(centre(item(u"soundFontName"_s))) + QPointF(40, 60), 800);
                end();
            }
            // ---- 02: one added, its file picked ---------------------------------
            if (begin(u"02"_s)) {
                badge = QString();
                atWord(u"add"_s, 0.05);
                QVERIFY(root->setProperty("editPanelOpen", true));
                auto* sideTabs = w->findChild<QObject*>(u"sidePanelTabs"_s);
                QVERIFY(sideTabs != nullptr);
                sideTabs->setProperty("currentIndex", 1); // the Instruments tab
                QTest::qWait(250);
                auto* search = w->findChild<QQuickItem*>(u"pluginSearch"_s);
                QVERIFY(search != nullptr);
                for (const QChar letter : u"SoundFont"_s) {
                    QVERIFY(search->setProperty("text", search->property("text").toString() + letter));
                    QTest::qWait(60);
                }
                const QQuickItem* list = item(u"pluginList"_s);
                QVERIFY(list != nullptr);
                const QRectF listArea = rectOf(list);
                glideTo(onMain(QPointF(listArea.x() + 120, listArea.y() + 40)), 500);
                ring = QRectF(onMain(listArea.topLeft()), QSizeF(listArea.width(), 84) * kScale);
                atWord(u"player"_s, 0.25);
                clickedAt = recorder.now();
                QVERIFY(doc.addChannel(u"builtin:soundfont"_s, u"SoundFont Player 2"_s)); // (what a double-click on it does)
                doc.setSelectedChannel(1);
                ring = QRectF();
                QVERIFY(search->setProperty("text", QString()));
                QVERIFY(root->setProperty("editPanelOpen", false));
                QTRY_VERIFY(item(u"soundFontLoadBig"_s) != nullptr && item(u"soundFontLoadBig"_s)->isVisible());
                atWord(u"folder"_s, 0.4);
                glideTo(onMain(centre(item(u"soundFontLoadBig"_s))), 500);
                clickedAt = recorder.now(); // (the file dialog is the system's: the file picked as it would be)
                atWord(u"pick"_s, 0.5);
                badge = u"GeneralUser-GS.sf2"_s;
                QVERIFY(m_engine->setInstrumentFile(doc.currentPatch()->channels.back().id, soundFont));
                QTRY_VERIFY(!item(u"soundFontLoadBig"_s)->isVisible());
                atWord(u"nearly"_s, 0.75);
                ring = QRectF(onMain(rectOf(item(u"soundFontStatus"_s)).topLeft()), rectOf(item(u"soundFontStatus"_s)).size() * kScale);
                badge = u"287 SOUNDS"_s;
                end();
                ring = QRectF();
            }
            // ---- 03: Patch and Bank --------------------------------------------
            if (begin(u"03"_s)) {
                badge = QString();
                atWord(u"patch"_s, 0.15);
                clickOn(item(u"soundFontPatchNext"_s));
                QTest::qWait(500);
                clickOn(item(u"soundFontPatchNext"_s));
                atWord(u"strings"_s, 0.3);
                clickOn(item(u"soundFontPatchNext"_s));
                preset(49, u"Slow Strings"_s);
                badge = u"PATCH 49  ·  SLOW STRINGS"_s;
                atWord(u"warm"_s, 0.5);
                clickOn(item(u"soundFontPatchNext"_s));
                preset(89, u"Warm Pad"_s);
                badge = u"PATCH 89  ·  WARM PAD"_s;
                atWord(u"drum"_s, 0.7);
                clickOn(item(u"soundFontBankNext"_s));
                preset(274, u"Standard 1"_s);
                badge = u"BANK 128  ·  DRUM KITS"_s;
                end();
            }
            // ---- 04: shaped: attack, vibrato, filter (on the piano) --------------
            if (begin(u"04"_s)) {
                preset(0, u"Grand Piano"_s);
                badge = u"GRAND PIANO"_s;
                atWord(u"attack"_s, 0.15);
                badge = u"ATTACK  ·  A SLOW SWELL"_s;
                drag(u"soundFontFader_A"_s, 0.7); // about 0.6 s
                atWord(u"vibrato"_s, 0.45);
                badge = u"LFO  ·  VIBRATO"_s;
                drag(u"soundFontKnob_LfoAmount"_s, 0.72); // about 30 cents
                drag(u"soundFontKnob_LfoSpeed"_s, 0.72);  // about 5 Hz
                atWord(u"close"_s, 0.75);
                badge = u"CUT  ·  DARKER"_s;
                drag(u"soundFontKnob_Cutoff"_s, 0.4); // about 300 Hz
                end();
            }
            // ---- 05: the close: the logo -----------------------------------------
            if (begin(u"05"_s)) {
                badge = QString();
                atWord(u"free"_s, 0.3);
                for (int step = 1; step <= 20; ++step) {
                    logo = step / 20.0;
                    QTest::qWait(20);
                }
                end(1.5);
            }
            logo = 0.0;
            return;
        }

        // ================= Enhance =================
        if (enhanceShort) {
            // A rect of the window, where the close-up shows it (frame units).
            const auto closeUp = [&](const QRectF& inWindow) {
                const double zoom = bottom.width() / crop.width();
                return QRectF(bottom.topLeft() + ((inWindow.topLeft() - crop.topLeft()) * zoom), inWindow.size() * zoom);
            };
            QQuickItem* face = item(u"sawStackEnhance"_s);
            auto* dial = w->findChild<QObject*>(u"sawStackEnhanceDial"_s);
            QVERIFY(face != nullptr && dial != nullptr);
            const auto clickOn = [&](QQuickItem* target) {
                glideTo(onMain(centre(target)), 450);
                clickedAt = recorder.now();
                QTest::mouseClick(w, Qt::LeftButton, {}, centre(target).toPoint());
            };
            const auto mode = [&](int index, const QString& said, double fallback, const QString& shown) {
                QQuickItem* pill = item(u"sawStackEnhanceMode_%1"_s.arg(index));
                QVERIFY(pill != nullptr);
                atWord(said, fallback);
                clickOn(pill);
                badge = shown;
            };
            // ---- 01: the hook: before, after ----------------------------------
            if (begin(u"01"_s)) {
                badge = u"ENHANCE  OFF"_s;
                atWord(u"listen"_s, 0.3);
                glideTo(onMain(centre(face)) + QPointF(-70, 50), 700);
                atWord(u"after"_s, 0.75);
                clickOn(face); // on, A, and its dial opens
                QTRY_VERIFY(dial->property("opened").toBool());
                badge = u"ENHANCE  ON  ·  A"_s;
                end();
            }
            QVERIFY(QMetaObject::invokeMethod(dial, "close"));
            // ---- 02: where it is: beside OTT -----------------------------------
            if (begin(u"02"_s)) {
                badge = QString();
                const QQuickItem* ott = item(u"sawStackKnob_OTT"_s);
                QVERIFY(ott != nullptr);
                atWord(u"next"_s, 0.4);
                ring = closeUp(rectOf(ott));
                glideTo(onMain(centre(ott)) + QPointF(30, 40), 500);
                atWord(u"click"_s, 0.65);
                ring = QRectF();
                clickOn(face);
                QTRY_VERIFY(dial->property("opened").toBool());
                badge = u"ENHANCE  ·  A"_s;
                end();
            }
            // ---- 03: A, B, C, D -------------------------------------------------
            if (begin(u"03"_s)) {
                mode(0, u"tightens"_s, 0.1, u"A  ·  TIGHT LOWS, BRIGHT TOP"_s);
                mode(1, u"adds"_s, 0.35, u"B  ·  WARMTH & GRIT"_s);
                mode(2, u"pushes"_s, 0.6, u"C  ·  THE MIDDLE FORWARD"_s);
                mode(3, u"glues"_s, 0.85, u"D  ·  GLUE"_s);
                end();
            }
            // ---- 04: Amount: dragged up (as a knob is) --------------------------
            if (begin(u"04"_s)) {
                const QQuickItem* amount = item(u"sawStackKnob_Enhance"_s);
                QVERIFY(amount != nullptr);
                atWord(u"amount"_s, 0.1);
                glideTo(onMain(centre(amount)), 450);
                badge = u"AMOUNT"_s;
                const QPoint from = centre(amount).toPoint();
                QTest::mousePress(w, Qt::LeftButton, {}, from);
                for (int step = 1; step <= 40; ++step) {
                    const QPoint now = from - QPoint(0, step * 2);
                    QTest::mouseMove(w, now);
                    pointer = onMain(QPointF(now));
                    QTest::qWait(30);
                }
                QTest::mouseRelease(w, Qt::LeftButton, {}, from - QPoint(0, 80));
                atWord(u"volume"_s, 0.75);
                badge = u"SAME VOLUME  ·  FULLER"_s;
                end();
            }
            // ---- 05: the close: the logo -----------------------------------------
            if (begin(u"05"_s)) {
                atWord(u"free"_s, 0.3);
                for (int step = 1; step <= 20; ++step) {
                    logo = step / 20.0;
                    QTest::qWait(20);
                }
                end(1.5);
            }
            logo = 0.0;
            return;
        }

        // ================= Detach and Reattach =================
        // ---- 01: the hook: the instrument on the app's screen ---------------
        QQuickItem* detach = item(u"instrumentPopOut"_s);
        QVERIFY(detach != nullptr && detach->isVisible());
        if (begin(u"01"_s)) {
            atWord(u"second"_s, 0.3);
            glideTo(QPointF(bottom.center().x(), bottom.center().y()), 900);
            atWord(u"watch"_s, 0.8);
            glideTo(onMain(centre(detach)) + QPointF(-90, 60), 700);
            end();
        }
        // ---- 02: Detach: its own window ------------------------------------
        if (begin(u"02"_s)) {
            atWord(u"detach"_s, 0.5);
            glideTo(onMain(centre(detach)), 450);
            clickedAt = recorder.now();
            QTest::mouseClick(w, Qt::LeftButton, {}, centre(detach).toPoint());
            QTRY_VERIFY(instrumentWindow() != nullptr);
            own = instrumentWindow();
            const QSizeF size(own->width() * kScale, own->height() * kScale);
            const QRectF over(top.center() - QPointF(size.width() / 2, size.height() / 2) + QPointF(0, 30), size);
            ownRect = QRectF(over.center() - QPointF(size.width() * 0.45, size.height() * 0.45), size * 0.9);
            moveOwn(over, 220, false);
            end();
        }
        QTRY_VERIFY(own != nullptr);
        // ---- 03: dragged onto the second screen, made big -------------------
        if (begin(u"03"_s)) {
            atWord(u"grab"_s, 0.15);
            glideTo(ownRect.topLeft() + QPointF(ownRect.width() * 0.35, 14), 500);
            atWord(u"drag"_s, 0.3);
            const QRectF onSecond(bottom.center() - QPointF(ownRect.width() / 2, ownRect.height() / 2), ownRect.size());
            moveOwn(onSecond, 1500, true);
            atWord(u"big"_s, 0.8);
            own->resize(SceneRecorder::kWindowWidth, SceneRecorder::kWindowHeight); // maximised on a screen as big as the first
            moveOwn(bottom, 450, false);
            glideTo(bottom.center() + QPointF(220, 120), 500);
            end();
        }
        // ---- 04: Link: it follows the channel picked ------------------------
        if (begin(u"04"_s)) {
            atWord(u"link"_s, 0.1);
            QQuickItem* link = inOwn(u"instrumentLink"_s);
            QVERIFY(link != nullptr);
            glideTo(onOwn(centre(link)), 500);
            ring = QRectF(onOwn(link->mapToScene(QPointF(0, 0))), QSizeF(link->width(), link->height()) * (ownRect.width() / own->width()));
            atWord(u"piano"_s, 0.55);
            ring = QRectF();
            QQuickItem* pianoStrip = strip(1);
            QVERIFY(pianoStrip != nullptr);
            const QPointF stripTop = pianoStrip->mapToScene(QPointF(pianoStrip->width() / 2, 14));
            glideTo(onMain(stripTop), 600);
            clickedAt = recorder.now();
            doc.setSelectedChannel(1); // (what a click on the strip's name does)
            QTRY_VERIFY(inOwn(u"pianoProPanel"_s) != nullptr && inOwn(u"pianoProPanel"_s)->isVisible());
            atWord(u"there"_s, 0.8);
            glideTo(bottom.center() + QPointF(200, 100), 600);
            end();
        }
        // ---- 05: Reattach: back into the main window ------------------------
        if (begin(u"05"_s)) {
            atWord(u"reattach"_s, 0.2);
            QQuickItem* dock = inOwn(u"instrumentDock"_s);
            QVERIFY(dock != nullptr);
            glideTo(onOwn(centre(dock)), 600);
            clickedAt = recorder.now();
            QTest::qWait(150);
            const QQuickItem* area = item(u"pluginEditorHost"_s);
            QVERIFY(area != nullptr);
            moveOwn(QRectF(onMain(area->mapToScene(QPointF(0, 0))), QSizeF(area->width(), area->height()) * kScale), 450, false);
            QVERIFY(QMetaObject::invokeMethod(dock, "clicked"));
            QTRY_VERIFY(instrumentWindow() == nullptr);
            ownRect = QRectF();
            QTRY_VERIFY(item(u"pianoProPanel"_s) != nullptr && item(u"pianoProPanel"_s)->isVisible());
            glideTo(onMain(centre(item(u"instrumentPopOut"_s))) + QPointF(-60, 70), 700);
            atWord(u"control"_s, 0.75);
            keys = u"Ctrl + Shift + D"_s;
            keysUntil = word(u"both"_s, 0.95) + SceneRecorder::kLead + 1.6;
            end();
            keysUntil = -1.0; // (each scene's clock starts again)
        }
        // ---- 06: the close: the logo ----------------------------------------
        if (begin(u"06"_s)) {
            atWord(u"gigchain"_s, 0.4);
            for (int step = 1; step <= 20; ++step) {
                logo = step / 20.0;
                QTest::qWait(20);
            }
            end(1.5);
        }
        logo = 0.0;
    }

    // The feature videos (one feature each, about two minutes). With
    // GIGCHAIN_FEATURE_VIDEO set to a video's folder (features\<n>-<name>:
    // its subs.json from make_subs.py, with every word's time; Director.qml
    // and splash.png in the folder above), the app is played through scene by
    // scene, each recorded to scene_NN.mp4. Each action is timed to a word of
    // the narration, so the scenes follow the voice. GIGCHAIN_DEMO_SCENES=03,05
    // records only those. Off otherwise.
    void featureVideo()
    {
        const QString folder = qEnvironmentVariable("GIGCHAIN_FEATURE_VIDEO");
        if (folder.isEmpty()) QSKIP("Set GIGCHAIN_FEATURE_VIDEO to a feature video's folder to record it");
        const QString feature = QFileInfo(folder).fileName().section(u'-', 0, 0); // "1".."12": the folder's number
        const QStringList only = qEnvironmentVariable("GIGCHAIN_DEMO_SCENES").split(u',', Qt::SkipEmptyParts);
        QFile subsFile(folder + u"/subs.json"_s);
        QVERIFY2(subsFile.open(QIODevice::ReadOnly), qPrintable(subsFile.errorString()));
        const QJsonObject scenes = QJsonDocument::fromJson(subsFile.readAll()).object();
        QVERIFY(!scenes.isEmpty());
        const QString shared = QFileInfo(folder).absolutePath() + u"/.."_s; // Director.qml, splash.png

        QObject* root = m_qml->rootObjects().value(0);
        QQuickWindow* w = window();
        w->resize(SceneRecorder::kWindowWidth, SceneRecorder::kWindowHeight);
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        QTest::qWait(300);
        ui::DocumentController& doc = m_session->document();
        auto* loops = root->property("loops").value<QObject*>();
        QVERIFY(loops != nullptr);

        QQuickItem* layer = nullptr;
        for (QQuickItem* level = w->contentItem(); level != nullptr && layer == nullptr; level = level->parentItem()) {
            for (QQuickItem* child : level->childItems()) {
                if (child->inherits("QQuickOverlay")) layer = child;
            }
        }
        QQmlComponent component(m_qml.get(), QUrl::fromLocalFile(shared + u"/Director.qml"_s));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> overlayObject(component.beginCreate(m_qml->rootContext()));
        auto* overlay = qobject_cast<QQuickItem*>(overlayObject.get());
        QVERIFY(overlay != nullptr);
        component.setInitialProperties(overlay, {{u"logoSource"_s, QUrl::fromLocalFile(shared + u"/splash.png"_s)}});
        overlay->setParentItem(layer != nullptr ? layer : w->contentItem());
        component.completeCreate();
        m_overlay = overlay;
        SceneRecorder recorder(w, overlay, root->findChild<QQuickWindow*>(u"notificationWindow"_s));
        m_recorder = &recorder;
        const auto cleanUp = qScopeGuard([this] {
            m_recorder = nullptr;
            m_overlay = nullptr;
        });
        buildDemoSetlist();
        if (QTest::currentTestFailed()) return;
        if (auto* engineName = w->findChild<QQuickItem*>(u"statusAudio"_s)) engineName->setVisible(false);
        auto* sideTabs = findItem(w->contentItem(), u"sidePanelTabs"_s);
        auto* tabs = w->findChild<QObject*>(u"mainTabs"_s);
        QVERIFY(sideTabs != nullptr && tabs != nullptr);

        // ---- The scene machinery: start, the words, the end ------------------
        QJsonObject scene;
        const auto begin = [&](const QString& key) {
            if (!only.isEmpty() && !only.contains(key)) return false;
            scene = scenes.value(key).toObject();
            if (scene.isEmpty()) return false;
            if (!recorder.start(folder + u"/scene_"_s + key + u".mp4"_s, scene.value(u"lines"_s).toArray())) {
                qWarning().noquote() << recorder.problem();
                return false;
            }
            return true;
        };
        const auto end = [&] {
            at(scene.value(u"duration"_s).toDouble() + 0.45);
            QVERIFY2(recorder.stop(), qPrintable(recorder.problem()));
        };
        // When the narration says `word` (its `nth` time in the scene): the
        // action happens on the word. A word the voice did not say: at
        // `fallback` of the scene (said in the log, to fix the script).
        const auto word = [&](const QString& wanted, double fallback, int nth = 1) {
            int seen = 0;
            for (const auto& v : scene.value(u"words"_s).toArray()) {
                const QString said = v.toObject().value(u"word"_s).toString().toLower().remove(QRegularExpression(u"[^a-z0-9']"_s));
                if (said.startsWith(wanted.toLower()) && ++seen == nth) return v.toObject().value(u"start"_s).toDouble();
            }
            qWarning().noquote() << "Scene: the narration does not say" << wanted << "- at" << fallback << "of it";
            return fallback * scene.value(u"duration"_s).toDouble();
        };
        const auto atWord = [&](const QString& wanted, double fallback, int nth = 1) { at(word(wanted, fallback, nth)); };
        const auto toEdit = [&](int song) {
            for (QObject* popup : root->findChildren<QObject*>()) {
                if (popup->inherits("QQuickPopup") && popup->property("visible").toBool()) QMetaObject::invokeMethod(popup, "close");
            }
            doc.stopSong();
            for (int note = 0; note < 128; ++note) m_engine->injectNote(1, note, 0);
            (void)m_engine->takeKeyPresses();
            QVERIFY(root->setProperty("performMode", false));
            QVERIFY(root->setProperty("practiceMode", false));
            QVERIFY(doc.selectPatch(song, 0));
            sideTabs->setProperty("currentIndex", 0);
            tabs->setProperty("currentIndex", 0);
            doc.setSelectedChannel(0);
            // The loop station's video: always in sight; the others: out of the way (a setting: it outlives a run).
            loops->setProperty("stripVisible", feature == u"1"_s);
            // The charts' video: the chart has the room (the mixer opened where it matters).
            root->setProperty("editMixerOpen", feature != u"2"_s);
            m_overlay->setProperty("pointer", QPointF(-60, -60));
            m_overlay->setProperty("caption", QString());
            m_overlay->setProperty("logo", 0.0);
            unspot();
            w->setVisibility(QWindow::Windowed);
            w->setGeometry(0, 0, SceneRecorder::kWindowWidth, SceneRecorder::kWindowHeight);
            QTest::qWait(600);
        };
        // Notes played on the keyboard for `seconds` (a phrase, over and over).
        const auto playPhrase = [&](const QList<int>& notes, double seconds) {
            QElapsedTimer t;
            t.start();
            for (int i = 0; static_cast<double>(t.elapsed()) < seconds * 1000; ++i) {
                const int note = notes.at(i % notes.size());
                m_engine->injectNote(1, note, 96);
                QTest::qWait(230);
                m_engine->injectNote(1, note, 0);
                QTest::qWait(20);
            }
        };
        // The logo to close on, held `hold` seconds past the narration's end.
        const auto closing = [&](const QString& key, double hold = 0.0) {
            toEdit(0);
            m_overlay->setProperty("logo", 1.0);
            m_overlay->setProperty("logoLine", u"Free  ·  Open source"_s);
            m_overlay->setProperty("logoLine2", u"github.com/xDarkzx/GigChain-Keys"_s);
            QTest::qWait(600);
            if (begin(key)) {
                if (hold > 0.0) at(scene.value(u"duration"_s).toDouble() + 0.45 + hold);
                end();
            }
            m_overlay->setProperty("logo", 0.0);
        };
        // A shown menu entry by the start of its text (a submenu's entry has no name of its own).
        const auto entry = [&](const QString& text) -> QQuickItem* {
            QQuickItem* found = nullptr;
            const std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
                if (found != nullptr) return;
                if (item->inherits("QQuickMenuItem") && item->isVisible() && item->property("text").toString().startsWith(text)) found = item;
                for (QQuickItem* inner : item->childItems()) walk(inner);
            };
            walk(w->contentItem());
            if (found == nullptr && layer != nullptr) walk(layer);
            if (found == nullptr) { // (said: what the menus show, to fix the scene)
                QStringList seen;
                const std::function<void(QQuickItem*)> list = [&](QQuickItem* item) {
                    if (item->inherits("QQuickMenuItem") && item->isVisible()) seen << item->property("text").toString();
                    for (QQuickItem* inner : item->childItems()) list(inner);
                };
                list(w->contentItem());
                if (layer != nullptr) list(layer);
                qWarning().noquote() << "No menu entry" << text << "- shown:" << seen.join(u" | "_s);
            }
            return found;
        };
        const auto cell = [&](int channel) { return shown(u"loopRecord"_s).value(channel); };
        const auto cellPlay = [&](int channel) { return shown(u"loopPlay"_s).value(channel); };
        // A toolbar menu opened and an item in it clicked (the pointer goes there).
        const auto menuItem = [&](const QString& button, const QString& item) {
            press(shownOne(button), Qt::LeftButton, 500);
            QTRY_VERIFY(shownOne(item) != nullptr);
            QTest::qWait(250);
            press(shownOne(item), Qt::LeftButton, 450);
        };

        if (feature == u"1"_s) {
            // ================= 1: the loop station =================
            QVERIFY(root->setProperty("editKeyboardOpen", false)); // (the room goes to the looper and the strips)
            QVERIFY(loops->setProperty("stripVisible", true));
            // ---- 01: the hook: three loops going ------------------------------
            toEdit(0);
            for (const int channel : {0, 3, 2}) {
                QVERIFY(QMetaObject::invokeMethod(loops, "record", Q_ARG(int, channel)));
                QVERIFY(QMetaObject::invokeMethod(loops, "record", Q_ARG(int, channel)));
            }
            QTest::qWait(400);
            if (begin(u"01"_s)) {
                spot(shownOne(u"looperBand"_s));
                atWord(u"loop"_s, 0.3);
                playPhrase({60, 64, 67, 72}, 2.0);
                atWord(u"bass"_s, 0.5);
                playPhrase({36, 43, 41, 38}, 2.0);
                atWord(u"melody"_s, 0.7);
                playPhrase({76, 79, 81, 79}, 2.0);
                end();
            }
            QVERIFY(QMetaObject::invokeMethod(loops, "clearAll"));

            // ---- 02: where it lives -------------------------------------------
            toEdit(0);
            QVERIFY(loops->setProperty("stripVisible", false)); // (turned on in the scene)
            QTest::qWait(300);
            if (begin(u"02"_s)) {
                atWord(u"click"_s, 0.1);
                spot(shownOne(u"loopsMenuButton"_s));
                menuItem(u"loopsMenuButton"_s, u"loopsShowStrip"_s);
                atWord(u"row"_s, 0.5);
                spot(shownOne(u"looperBand"_s));
                atWord(u"every"_s, 0.8);
                spot(stripsArea(4));
                end();
            }

            // ---- 03: record the first loop --------------------------------------
            toEdit(0);
            if (begin(u"03"_s)) {
                atWord(u"piano"_s, 0.1);
                press(strip(0), Qt::LeftButton, 500);
                atWord(u"record"_s, 0.2);
                spot(cell(0));
                press(cell(0), Qt::LeftButton, 450);
                atWord(u"play"_s, 0.35);
                playPhrase({60, 64, 67, 64, 57, 60, 64, 60}, 3.0);
                atWord(u"finish"_s, 0.6);
                press(cell(0), Qt::LeftButton, 300); // closed: it plays round
                atWord(u"round"_s, 0.75);
                spot(cellPlay(0));
                end();
            }

            // ---- 04: always in time --------------------------------------------
            toEdit(0);
            if (begin(u"04"_s)) {
                atWord(u"lock"_s, 0.1);
                spot(shownOne(u"looperBand"_s));
                atWord(u"choose"_s, 0.35);
                press(shownOne(u"loopsMenuButton"_s), Qt::LeftButton, 500);
                QTRY_VERIFY(entry(u"Loop length"_s) != nullptr);
                press(entry(u"Loop length"_s), Qt::LeftButton, 400); // its lengths open beside it
                QTest::qWait(300);
                if (const QQuickItem* lengths = entry(u"4 bars"_s)) spot(rectOf(lengths).united(rectOf(entry(u"Loop length"_s))));
                atWord(u"late"_s, 0.75);
                QTest::keyClick(w, Qt::Key_Escape);
                QTest::keyClick(w, Qt::Key_Escape);
                spot(shownOne(u"looperBand"_s));
                end();
            }

            // ---- 05: stack it up -------------------------------------------------
            toEdit(0);
            if (begin(u"05"_s)) {
                atWord(u"bass"_s, 0.1);
                press(strip(3), Qt::LeftButton, 450);
                press(cell(3), Qt::LeftButton, 350);
                spot(cell(3));
                playPhrase({36, 36, 43, 41}, 2.2);
                press(cell(3), Qt::LeftButton, 300);
                atWord(u"strings"_s, 0.35);
                press(strip(2), Qt::LeftButton, 400);
                press(cell(2), Qt::LeftButton, 300);
                spot(cell(2));
                playPhrase({72, 76, 79, 76}, 2.0);
                press(cell(2), Qt::LeftButton, 300);
                atWord(u"turn"_s, 0.75);
                spot(stripsArea(4));
                for (int step = 0; step <= 20; ++step) {
                    QVERIFY(doc.setChannelVolume(2, -12.0 + (8.0 * std::sin(step / 20.0 * std::numbers::pi))));
                    QTest::qWait(40);
                }
                atWord(u"mute"_s, 0.9);
                QVERIFY(doc.setChannelMute(3, true));
                end();
                QVERIFY(doc.setChannelMute(3, false));
            }

            // ---- 06: made a mistake? --------------------------------------------
            toEdit(0);
            // The piano's loop with a layer on top (whatever scenes ran before).
            QVERIFY(QMetaObject::invokeMethod(loops, "clear", Q_ARG(int, 0)));
            for (int step = 0; step < 4; ++step) QVERIFY(QMetaObject::invokeMethod(loops, "record", Q_ARG(int, 0)));
            QTest::qWait(300);
            if (begin(u"06"_s)) {
                atWord(u"undo"_s, 0.25);
                press(cellPlay(0), Qt::RightButton, 500);
                QTRY_VERIFY(entry(u"Undo last layer"_s) != nullptr);
                spot(rectOf(entry(u"Undo last layer"_s)).united(rectOf(entry(u"Clear this loop"_s))));
                press(entry(u"Undo last layer"_s), Qt::LeftButton, 400);
                atWord(u"clear"_s, 0.75);
                press(cellPlay(0), Qt::RightButton, 400);
                QTRY_VERIFY(entry(u"Clear this loop"_s) != nullptr);
                press(entry(u"Clear this loop"_s), Qt::LeftButton, 400);
                spot(cell(0));
                end();
            }

            // ---- 07: free loops ------------------------------------------------
            toEdit(0);
            if (begin(u"07"_s)) {
                atWord(u"free"_s, 0.15);
                press(shownOne(u"loopsMenuButton"_s), Qt::LeftButton, 500);
                QTRY_VERIFY(entry(u"Free loops"_s) != nullptr && entry(u"Loops follow"_s) != nullptr);
                spot(rectOf(entry(u"Loops follow"_s)).united(rectOf(entry(u"Free loops"_s))));
                atWord(u"length"_s, 0.45);
                QTest::keyClick(w, Qt::Key_Escape);
                press(cell(1), Qt::LeftButton, 400);
                playPhrase({48, 55, 52, 55}, 1.8);
                press(cell(1), Qt::LeftButton, 300);
                atWord(u"tempo"_s, 0.6);
                spot(shownOne(u"tempoField"_s));
                end();
            }

            // ---- 08: hands on the keys --------------------------------------------
            toEdit(0);
            if (begin(u"08"_s)) {
                atWord(u"buttons"_s, 0.3);
                menuItem(u"loopsMenuButton"_s, u"loopsLearn"_s);
                QTest::qWait(400);
                for (QObject* dialog : w->findChildren<QObject*>(u"loopControlsDialog"_s)) {
                    shoot(u"settings-midi-names"_s);
        auto* content = dialog->property("contentItem").value<QQuickItem*>();
                    if (dialog->property("visible").toBool() && content != nullptr && content->parentItem() != nullptr) spot(content->parentItem());
                }
                atWord(u"hands"_s, 0.8);
                end();
            }
            QVERIFY(QMetaObject::invokeMethod(loops, "clearAll"));

            // ---- 09: the close ----------------------------------------------------
            closing(u"09"_s);
        }

        // A mouse drag the viewer sees: the pointer carries it.
        const auto videoDrag = [&](QPointF from, QPointF to) {
            glide(from, 450);
            m_overlay->setProperty("glide", 0);
            QTest::mousePress(w, Qt::LeftButton, {}, from.toPoint());
            for (int i = 1; i <= 24; ++i) {
                const QPointF p = from + ((to - from) * i / 24.0);
                m_overlay->setProperty("pointer", p);
                QTest::mouseMove(w, p.toPoint());
                QTest::qWait(22);
            }
            QTest::mouseRelease(w, Qt::LeftButton, {}, to.toPoint());
            QTest::qWait(80);
        };
        // The chart's word cell showing `text`, and a part of it (its word, its chord box).
        const auto cellOf = [&](const QString& text) -> QQuickItem* {
            const QList<QQuickItem*> all = shown(u"chartCell"_s);
            const auto it = std::ranges::find_if(all, [&text](QQuickItem* c) { return c->property("modelData").toMap().value(u"text"_s).toString() == text; });
            return it == all.end() ? nullptr : *it;
        };
        const auto part = [&](const QString& text, const QString& name) -> QQuickItem* {
            QQuickItem* c = cellOf(text);
            return c != nullptr ? findItem(c, name) : nullptr;
        };
        const auto typeKeys = [&](const QString& text) {
            for (const QChar c : text) {
                QTest::keyClick(w, c.toLatin1());
                QTest::qWait(90); // (as a player types)
            }
        };
        const auto perform = [&] {
            QVERIFY(root->setProperty("performMode", true));
            w->setVisibility(QWindow::Windowed);
            w->setGeometry(0, 0, SceneRecorder::kWindowWidth, SceneRecorder::kWindowHeight);
        };

        if (feature == u"2"_s) {
            // ================= 2: charts and lyrics =================
            // ---- 01: the hook: the chart on stage, following --------------------
            toEdit(0);
            perform();
            QTest::qWait(500);
            doc.playSongFromTop();
            QTest::qWait(1200);
            if (begin(u"01"_s)) {
                atWord(u"sheets"_s, 0.15);
                spot(shownOne(u"performChart"_s));
                atWord(u"songs"_s, 0.7);
                unspot();
                end();
            }

            // ---- 02: just paste it ------------------------------------------------
            toEdit(1);
            QGuiApplication::clipboard()->setText(demoPastedSong());
            if (begin(u"02"_s)) {
                atWord(u"control"_s, 0.4);
                press(shownOne(u"pasteChartButton"_s), Qt::LeftButton, 600);
                QTRY_VERIFY(!doc.setlist().songs.at(1).chart.isEmpty());
                atWord(u"every"_s, 0.7);
                spot(shownOne(u"chartScroll"_s));
                end();
            }

            // ---- 03: fix it right there -----------------------------------------
            toEdit(1);
            if (doc.setlist().songs.at(1).chart.isEmpty()) {
                QGuiApplication::clipboard()->setText(demoPastedSong());
                QVERIFY(QMetaObject::invokeMethod(&doc, "pasteChartFromClipboard", Q_ARG(int, 1)));
            }
            QTest::qWait(300);
            if (begin(u"03"_s)) {
                atWord(u"add"_s, 0.2);
                press(part(u"city"_s, u"chartWord"_s), Qt::LeftButton, 500); // the line opens: a box over each word
                QTest::qWait(250);
                press(part(u"city"_s, u"chordBox"_s), Qt::LeftButton, 350);
                QTRY_VERIFY(part(u"city"_s, u"chordEditInput"_s) != nullptr && part(u"city"_s, u"chordEditInput"_s)->isVisible());
                typeKeys(u"Em"_s);
                QTest::keyClick(w, Qt::Key_Return);
                atWord(u"change"_s, 0.45);
                glide(centre(part(u"sleeping"_s, u"chartWord"_s)), 450);
                QVERIFY(QMetaObject::invokeMethod(m_overlay, "click"));
                QTest::mouseDClick(w, Qt::LeftButton, {}, centre(part(u"sleeping"_s, u"chartWord"_s)).toPoint());
                QTRY_VERIFY(part(u"sleeping"_s, u"wordEditInput"_s) != nullptr && part(u"sleeping"_s, u"wordEditInput"_s)->isVisible());
                typeKeys(u"dreaming"_s);
                QTest::keyClick(w, Qt::Key_Return);
                atWord(u"drag"_s, 0.75);
                if (const QQuickItem* chip = findItem(cellOf(u"city"_s), u"chartChordChip"_s)) {
                    videoDrag(centre(chip), centre(part(u"is"_s, u"chordBox"_s)));
                }
                end();
            }

            // ---- 04: your chords, ready to go -------------------------------------
            toEdit(1);
            QTest::qWait(300);
            if (begin(u"04"_s)) {
                atWord(u"across"_s, 0.1);
                spot(shownOne(u"paletteChords"_s));
                atWord(u"drag"_s, 0.4);
                const QList<QQuickItem*> palette = shown(u"paletteChord"_s);
                QVERIFY(!palette.isEmpty());
                press(part(u"voice"_s, u"chartWord"_s), Qt::LeftButton, 400); // (its line opened: the boxes show)
                QTest::qWait(250);
                unspot();
                videoDrag(centre(palette.at(0)), centre(part(u"voice"_s, u"chordBox"_s)));
                atWord(u"remove"_s, 0.75);
                if (const QQuickItem* chip = findItem(cellOf(u"voice"_s), u"chartChordChip"_s)) {
                    videoDrag(centre(chip), centre(shownOne(u"chordRemoveZone"_s)));
                }
                end();
            }

            // ---- 05: sections ---------------------------------------------------
            toEdit(0);
            if (begin(u"05"_s)) {
                atWord(u"header"_s, 0.3);
                const QList<QQuickItem*> headers = shown(u"sectionHeader"_s);
                QVERIFY(headers.size() >= 2);
                spot(headers.at(0));
                atWord(u"choose"_s, 0.45);
                press(findItem(headers.at(0), u"sectionAdd"_s), Qt::LeftButton, 450);
                QTest::qWait(400);
                if (const QQuickItem* strings = entry(u"Strings"_s)) {
                    press(strings, Qt::LeftButton, 400);
                } else {
                    QVERIFY(doc.addSectionChannel(0, 2)); // what the menu's Strings does (its popup: not drawn offscreen)
                }
                atWord(u"verse"_s, 0.7, 2);
                spot(shown(u"sectionHeader"_s).value(0));
                atWord(u"chorus"_s, 0.85, 2);
                spot(shown(u"sectionHeader"_s).value(1));
                end();
            }

            // ---- 06: the song's flow ---------------------------------------------
            toEdit(0);
            if (begin(u"06"_s)) {
                atWord(u"order"_s, 0.15);
                spot(shownOne(u"flowBar"_s));
                const QList<QQuickItem*> flow = shown(u"flowPart"_s);
                for (const QQuickItem* flowPart : flow) glide(centre(flowPart), 380);
                atWord(u"press"_s, 0.55);
                unspot();
                press(shownOne(u"songPlayButton"_s), Qt::LeftButton, 500);
                atWord(u"sounds"_s, 0.75);
                QVERIFY(root->setProperty("editMixerOpen", true)); // (the sounds changing, on the strips)
                QTest::qWait(250);
                spot(stripsArea(4));
                end();
            }

            // ---- 07: already got charts? ----------------------------------------
            toEdit(0);
            if (begin(u"07"_s)) {
                atWord(u"import"_s, 0.2);
                glide(centre(shownOne(u"importChartButton"_s)), 600);
                spot(shownOne(u"importChartButton"_s));
                atWord(u"edit"_s, 0.8);
                spot(shownOne(u"chartScroll"_s));
                end();
            }

            // ---- 08: on stage -------------------------------------------------
            toEdit(0);
            perform();
            QTest::qWait(400);
            doc.playSongFromTop();
            QTest::qWait(800);
            if (begin(u"08"_s)) {
                atWord(u"perform"_s, 0.05);
                spot(shownOne(u"performChart"_s));
                atWord(u"tap"_s, 0.7);
                unspot();
                const QList<QQuickItem*> chords = tappableChords();
                QVERIFY(chords.size() > 2);
                press(chords.at(2), Qt::LeftButton, 400);
                atWord(u"exactly"_s, 0.85);
                for (QObject* diagram : w->findChildren<QObject*>(u"chordDiagram"_s)) {
                    auto* content = diagram->property("contentItem").value<QQuickItem*>();
                    if (diagram->property("visible").toBool() && content != nullptr && content->parentItem() != nullptr) spot(content->parentItem());
                }
                end();
                QTest::keyClick(w, Qt::Key_Escape);
            }

            // ---- 09: the close ----------------------------------------------------
            closing(u"09"_s);
        }

        auto* warmup = root->property("warmup").value<ui::WarmupController*>();
        QVERIFY(warmup != nullptr);
        ui::PracticeController& practice = m_session->practice();
        const auto toPractice = [&] {
            QVERIFY(QMetaObject::invokeMethod(w->findChild<QObject*>(u"practiceButton"_s), "clicked"));
            QTest::qWait(400);
        };
        // An exercise played along (as a player would) for the scene, from now.
        const auto notesOf = [&practice] {
            QList<QVariantMap> toPlay;
            for (const QVariant& n : practice.notes()) toPlay << n.toMap();
            return toPlay;
        };

        if (feature == u"3"_s) {
            // ================= 3: warm-ups =================
            // ---- 01: the hook: a warm-up running ---------------------------------
            toEdit(0);
            toPractice();
            warmup->setActive(true);
            QTest::qWait(300);
            warmup->startExercise(0, static_cast<int>(core::WarmupHands::Both));
            if (begin(u"01"_s)) {
                QList<QVariantMap> toPlay = notesOf();
                QList<std::pair<int, double>> held;
                playAlong(toPlay, held, scene.value(u"duration"_s).toDouble() + 0.4);
                for (const auto& [pitch, until] : held) m_engine->injectNote(1, pitch, 0);
                end();
            }
            QVERIFY(QMetaObject::invokeMethod(warmup, "stop"));

            // ---- 02: choose your level --------------------------------------------
            toEdit(0);
            toPractice();
            warmup->setActive(false);
            QTest::qWait(300);
            if (begin(u"02"_s)) {
                atWord(u"warm"_s, 0.15);
                press(shownOne(u"practiceWarmupMode"_s), Qt::LeftButton, 500);
                atWord(u"beginner"_s, 0.45);
                spot(shownOne(u"warmupLevel0"_s));
                glide(centre(shownOne(u"warmupLevel0"_s)), 350);
                atWord(u"intermediate"_s, 0.55);
                spot(shownOne(u"warmupLevel1"_s));
                glide(centre(shownOne(u"warmupLevel1"_s)), 350);
                atWord(u"pro"_s, 0.65);
                spot(shownOne(u"warmupLevel2"_s));
                glide(centre(shownOne(u"warmupLevel2"_s)), 350);
                end();
            }

            // ---- 03: which finger? -----------------------------------------------
            toEdit(0);
            toPractice();
            warmup->setActive(true);
            QTest::qWait(300);
            warmup->startExercise(0, static_cast<int>(core::WarmupHands::Right));
            if (begin(u"03"_s)) {
                QList<QVariantMap> toPlay = notesOf();
                QList<std::pair<int, double>> held;
                playAlong(toPlay, held, word(u"every"_s, 0.05));
                spot(shownOne(u"practiceFalls"_s));
                playAlong(toPlay, held, word(u"thumb"_s, 0.35));
                if (const QQuickItem* finger = shownOne(u"practiceFinger"_s)) spot(finger);
                playAlong(toPlay, held, word(u"right"_s, 0.6));
                spot(shownOne(u"practiceFalls"_s));
                playAlong(toPlay, held, scene.value(u"duration"_s).toDouble() + 0.4);
                for (const auto& [pitch, until] : held) m_engine->injectNote(1, pitch, 0);
                end();
            }
            QVERIFY(QMetaObject::invokeMethod(warmup, "stop"));

            // ---- 04: one hand, then both ----------------------------------------
            toEdit(0);
            toPractice();
            warmup->setActive(true);
            QTest::qWait(300);
            if (begin(u"04"_s)) {
                for (const auto& [said, hands, fallback] : {std::tuple{u"right"_s, core::WarmupHands::Right, 0.1},
                                                             std::tuple{u"left"_s, core::WarmupHands::Left, 0.35},
                                                             std::tuple{u"both"_s, core::WarmupHands::Both, 0.6}}) {
                    atWord(said, fallback);
                    warmup->startExercise(0, static_cast<int>(hands));
                    QTest::qWait(200);
                    spot(shownOne(u"warmupHands"_s + QString::number(static_cast<int>(hands))));
                    QList<QVariantMap> toPlay = notesOf();
                    QList<std::pair<int, double>> held;
                    const double until = said == u"both"_s ? scene.value(u"duration"_s).toDouble() + 0.4
                                                           : word(said == u"right"_s ? u"left"_s : u"both"_s, fallback + 0.25) - 0.2;
                    playAlong(toPlay, held, until);
                    for (const auto& [pitch, when] : held) m_engine->injectNote(1, pitch, 0);
                }
                end();
            }
            QVERIFY(QMetaObject::invokeMethod(warmup, "stop"));

            // ---- 05: how did you do? (a run played to its end, then its score) ----
            toEdit(0);
            toPractice();
            warmup->setActive(true);
            QTest::qWait(300);
            if (only.isEmpty() || only.contains(u"05"_s)) {
                warmup->startExercise(0, static_cast<int>(core::WarmupHands::Both));
                QList<QVariantMap> toPlay = notesOf();
                QList<std::pair<int, double>> held;
                const auto secondsLeft = [&practice] { return (practice.length() - practice.position()) * 60.0 / practice.tempo(); };
                QVERIFY2(recorder.prepare(folder + u"/scene_05.mp4"_s), qPrintable(recorder.problem()));
                playAlong(toPlay, held, [&] { return secondsLeft() <= 2.5; });
                if (begin(u"05"_s)) {
                    playAlong(toPlay, held, [&] { return !practice.playing(); });
                    QTRY_VERIFY(!shown(u"warmupStars"_s).isEmpty());
                    atWord(u"notes"_s, 0.3);
                    spot(shownOne(u"warmupNotesScore"_s));
                    atWord(u"tip"_s, 0.8);
                    spot(shownOne(u"warmupTip"_s));
                    end();
                }
            }

            // ---- 06: it grows with you ------------------------------------------
            if (begin(u"06"_s)) {
                atWord(u"three"_s, 0.1);
                if (const QQuickItem* stars = shownOne(u"warmupStars"_s)) spot(stars);
                atWord(u"level"_s, 0.45); // ("Pass the level": heard as "past" too)
                spot(shownOne(u"warmupLevel1"_s) != nullptr ? rectOf(shownOne(u"warmupLevel1"_s)) : QRectF());
                atWord(u"pushing"_s, 0.75);
                unspot();
                end();
            }
            QVERIFY(QMetaObject::invokeMethod(warmup, "stop"));
            warmup->setActive(false);

            // ---- 07: then onto real songs ------------------------------------------
            toEdit(0);
            toPractice();
            practice.setMode(1);
            practice.setSpeed(1.0);
            if (begin(u"07"_s)) {
                QList<QVariantMap> toPlay = notesOf();
                QList<std::pair<int, double>> held;
                at(word(u"song"_s, 0.15));
                press(shownOne(u"practiceSongMode"_s), Qt::LeftButton, 500); // (back from the warm-ups)
                QTRY_VERIFY(shownOne(u"practicePlay"_s) != nullptr);
                at(word(u"fall"_s, 0.25));
                press(shownOne(u"practicePlay"_s), Qt::LeftButton, 450);
                playAlong(toPlay, held, word(u"slow"_s, 0.45));
                spot(shownOne(u"practiceSpeed"_s));
                practice.setSpeed(0.6);
                playAlong(toPlay, held, word(u"loop"_s, 0.6));
                spot(shownOne(u"practiceLoop"_s));
                playAlong(toPlay, held, word(u"wait"_s, 0.8));
                spot(shownOne(u"practiceMode2"_s)); // Wait for me
                playAlong(toPlay, held, scene.value(u"duration"_s).toDouble() + 0.4);
                for (const auto& [pitch, until] : held) m_engine->injectNote(1, pitch, 0);
                end();
            }
            if (practice.playing()) QVERIFY(QMetaObject::invokeMethod(&practice, "stop"));

            // ---- 08: the close ----------------------------------------------------
            closing(u"08"_s);
        }

        if (feature == u"4"_s) {
            // ================= 4: layers, splits and effects =================
            // City Rain: one organ to start from.
            const int song = 4;
            const auto chord = [&](bool down) {
                for (const int note : {48, 60, 64, 67}) m_engine->injectNote(1, note, down ? 100 : 0);
            };
            // ---- 01: the hook: a full sound -----------------------------------------
            toEdit(0);
            if (begin(u"01"_s)) {
                spot(stripsArea(4));
                chord(true);
                atWord(u"reverb"_s, 0.7);
                chord(false);
                end();
            }

            // ---- 02: add an instrument ------------------------------------------
            toEdit(song);
            if (begin(u"02"_s)) {
                atWord(u"instruments"_s, 0.05);
                const QRectF tabsArea = rectOf(sideTabs);
                const QPointF instrumentsTab(tabsArea.x() + (tabsArea.width() * 0.75), tabsArea.center().y());
                glide(instrumentsTab, 500);
                QVERIFY(QMetaObject::invokeMethod(m_overlay, "click"));
                QTest::mouseClick(w, Qt::LeftButton, {}, instrumentsTab.toPoint());
                QTest::qWait(300);
                spot(shownOne(u"pluginList"_s));
                atWord(u"drag"_s, 0.45);
                const QRectF list = rectOf(shownOne(u"pluginList"_s));
                const QPointF from(list.x() + 110, list.y() + 40);
                const QRectF mixer = stripsArea(1);
                glide(from, 450);
                glide(QPointF(mixer.right() + 120, mixer.center().y()), 900); // (carried to the mixer)
                QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
                QTest::qWait(250);
                atWord(u"click"_s, 0.8);
                spot(stripsArea(2));
                press(strip(1)->findChild<QQuickItem*>(u"instrumentSlot"_s), Qt::LeftButton, 450);
                end();
            }

            // ---- 03: layer them up ------------------------------------------------
            toEdit(song);
            if (doc.currentPatch()->channels.size() < 2) QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
            if (begin(u"03"_s)) {
                atWord(u"strings"_s, 0.15);
                QVERIFY(doc.addChannel(u"fake.string-ensemble"_s, u"String Ensemble"_s));
                QTest::qWait(250);
                spot(stripsArea(3));
                atWord(u"chord"_s, 0.35);
                chord(true);
                atWord(u"fader"_s, 0.7);
                const QQuickItem* fader = strip(2)->findChild<QQuickItem*>(u"faderKnobArea"_s);
                spot(fader);
                glide(centre(fader), 400);
                for (int step = 0; step <= 24; ++step) {
                    QVERIFY(doc.setChannelVolume(2, -(10.0 * step / 24.0)));
                    QTest::qWait(35);
                }
                chord(false);
                end();
            }

            // ---- 04: or one at a time ----------------------------------------------
            toEdit(song);
            if (begin(u"04"_s)) {
                atWord(u"button"_s, 0.25);
                spot(shownOne(u"playModeButton"_s));
                press(shownOne(u"playModeButton"_s), Qt::LeftButton, 500);
                atWord(u"strip"_s, 0.55);
                unspot();
                press(strip(1), Qt::LeftButton, 450);
                chord(true);
                QTest::qWait(700);
                chord(false);
                atWord(u"switching"_s, 0.8);
                press(strip(0), Qt::LeftButton, 450);
                chord(true);
                QTest::qWait(600);
                chord(false);
                end();
            }
            doc.setPlayMode(0);

            // ---- 05: split your keyboard ---------------------------------------------
            toEdit(song);
            QVERIFY(root->setProperty("editKeyboardOpen", true));
            if (begin(u"05"_s)) {
                atWord(u"keyboard"_s, 0.25);
                QVERIFY(QMetaObject::invokeMethod(&doc, "editChannel", Q_ARG(int, 0), Q_ARG(QString, u"zone"_s)));
                QTest::qWait(300);
                atWord(u"lowest"_s, 0.45);
                QVERIFY(doc.setChannelKeyRange(0, 24, 47)); // the organ: the bass, the left hand
                atWord(u"piano"_s, 0.6, 2);
                QVERIFY(QMetaObject::invokeMethod(w->findChild<QObject*>(u"zoneDialog"_s), "close"));
                QVERIFY(doc.setChannelKeyRange(1, 48, 108));
                QVERIFY(doc.setChannelKeyRange(2, 48, 108));
                QTest::qWait(250);
                QRectF zones;
                for (const QQuickItem* zone : shown(u"zoneText"_s)) zones = zones.united(rectOf(zone));
                spot(zones);
                atWord(u"hit"_s, 0.85);
                spot(shownOne(u"keyboardView"_s));
                end();
            }
            for (int channel = 0; std::cmp_less(channel, doc.currentPatch()->channels.size()); ++channel) {
                QVERIFY(doc.setChannelKeyRange(channel, 0, 127));
            }

            // ---- 06: add some effects -------------------------------------------
            toEdit(song);
            if (begin(u"06"_s)) {
                atWord(u"slots"_s, 0.1);
                const QQuickItem* add = strip(1)->findChild<QQuickItem*>(u"addEffectSlot"_s);
                spot(add);
                atWord(u"empty"_s, 0.25);
                press(add, Qt::LeftButton, 450);
                QTest::qWait(500);
                QTest::keyClick(w, Qt::Key_Escape);
                QVERIFY(doc.addEffect(1, u"fake.reverb"_s, u"Reverb"_s));
                QTest::qWait(250);
                spot(strip(1)->findChild<QQuickItem*>(u"effectList"_s));
                atWord(u"power"_s, 0.75);
                QVERIFY(doc.setEffectBypass(1, 0, true));
                QTest::qWait(600);
                QVERIFY(doc.setEffectBypass(1, 0, false));
                end();
            }

            // ---- 07: one reverb for everything -------------------------------------
            toEdit(song);
            auto* auxBus = root->property("auxBus").value<QObject*>();
            QVERIFY(auxBus != nullptr);
            if (begin(u"07"_s)) {
                atWord(u"aux"_s, 0.15);
                spot(shownOne(u"auxStrip"_s));
                QVERIFY(QMetaObject::invokeMethod(auxBus, "addEffect", Q_ARG(QString, u"fake.reverb"_s), Q_ARG(QString, u"Hall Reverb"_s)));
                atWord(u"send"_s, 0.35);
                for (int channel = 0; channel < 2; ++channel) {
                    const QQuickItem* send = strip(channel)->findChild<QQuickItem*>(u"sendKnob"_s);
                    spot(send);
                    glide(centre(send), 400);
                    for (int step = 0; step <= 16; ++step) {
                        QVERIFY(doc.setChannelSend(channel, -40.0 + (30.0 * step / 16.0)));
                        QTest::qWait(35);
                    }
                }
                atWord(u"room"_s, 0.85);
                spot(stripsArea(3).united(rectOf(shownOne(u"auxStrip"_s))));
                end();
            }

            // ---- 08: a proper mixer ----------------------------------------------
            toEdit(song);
            if (begin(u"08"_s)) {
                atWord(u"mute"_s, 0.2);
                spot(stripsArea(3));
                QVERIFY(doc.setChannelMute(2, true));
                atWord(u"solo"_s, 0.35);
                QVERIFY(doc.setChannelMute(2, false));
                QVERIFY(doc.setChannelSolo(1, true));
                chord(true);
                atWord(u"limiter"_s, 0.75);
                QVERIFY(doc.setChannelSolo(1, false));
                chord(false);
                spot(shownOne(u"limiterLight"_s));
                end();
            }

            // ---- 09: the close ----------------------------------------------------
            closing(u"09"_s);
        }

        if (feature == u"5"_s) {
            // ================= 5: set it up like your keyboard: sounds, splits, pads =================
            ui::PanelController& panel = m_session->panel();
            QVERIFY(root->setProperty("editKeyboardOpen", false)); // (the room goes to the panel and the strips)
            // A pad on the keyboard (channel 10, where pads are), pressed and let go.
            const auto hitPad = [&](int note) {
                m_engine->injectNote(10, note, 100);
                QTest::qWait(120);
                m_engine->injectNote(10, note, 0);
                QTest::qWait(250); // (the panel takes it on its next look)
            };
            const auto key = [&](int note) {
                m_engine->injectNote(1, note, 100);
                QTest::qWait(150);
                m_engine->injectNote(1, note, 0);
                QTest::qWait(250);
            };
            const auto chord = [&](bool down) {
                for (const int note : {48, 60, 64, 67}) m_engine->injectNote(1, note, down ? 100 : 0);
            };
            // Pads… (or Done) clicked, and the mouse taken off it: its tooltip must not hang over the panel.
            const auto pressPads = [&](int ms) {
                press(shownOne(u"panelAssign"_s), Qt::LeftButton, ms);
                QTest::mouseMove(w, QPoint(w->width() / 2, w->height() - 40));
            };
            const auto soundKey = [&](int i) { return shownOne(u"panelSound%1"_s.arg(i)); };
            const auto partKey = [&](int i) { return shownOne(u"panelPart%1"_s.arg(i)); };
            // A dialog's item (dialogs sit in the overlay, not the window's content).
            const auto inDialog = [&](const QString& name) -> QQuickItem* {
                const QList<QQuickItem*> named = findAll(layer != nullptr ? layer : w->contentItem(), name);
                const auto shownItem = std::ranges::find_if(named, &QQuickItem::isVisible);
                return shownItem != named.end() ? *shownItem : nullptr;
            };
            // A name typed where the keyboard focus is, then Enter.
            const auto typeName = [&](const QString& text) {
                QTest::keyClick(w, Qt::Key_A, Qt::ControlModifier);
                for (const QChar c : text) {
                    QTest::keyClick(w, c.toLatin1());
                    QTest::qWait(45);
                }
                QTest::keyClick(w, Qt::Key_Return);
                QTest::qWait(200);
            };
            // + on a section, and its menu's entry picked (an instrument: added as the picker would, if its menu hides it).
            const auto addPart = [&](const QString& pluginId, const QString& name) {
                press(shownOne(u"panelAddPart"_s), Qt::LeftButton, 450);
                QTest::qWait(500);
                // (The instruments are grouped by maker: the demo's are in its own.)
                if (const QQuickItem* maker = entry(u"GigChain Demo"_s)) {
                    press(maker, Qt::LeftButton, 400);
                    QTest::qWait(400);
                }
                if (const QQuickItem* pick = entry(name)) {
                    press(pick, Qt::LeftButton, 400);
                } else {
                    QTest::keyClick(w, Qt::Key_Escape);
                    QTest::keyClick(w, Qt::Key_Escape);
                    QVERIFY(doc.addChannel(pluginId, name));
                }
                QTest::qWait(300);
            };
            const auto addSound = [&](const QString& which, const QString& name) {
                press(shownOne(u"panelAddSound"_s), Qt::LeftButton, 450);
                QTRY_VERIFY(entry(which) != nullptr);
                QTest::qWait(350);
                press(entry(which), Qt::LeftButton, 400);
                QTest::qWait(300);
                typeName(name);
            };
            // Keyboard Zone > Set by playing, the two ends pressed (a key or a pad on `channel`).
            const auto zoneByPlaying = [&](int channel, int midiChannel, int low, int high, const QString& lowWord, const QString& highWord) {
                QVERIFY(QMetaObject::invokeMethod(&doc, "editChannel", Q_ARG(int, channel), Q_ARG(QString, u"zone"_s)));
                QTRY_VERIFY(inDialog(u"setZoneByPlaying"_s) != nullptr);
                QTest::qWait(400);
                spot(inDialog(u"setZoneByPlaying"_s));
                press(inDialog(u"setZoneByPlaying"_s), Qt::LeftButton, 450);
                atWord(lowWord, 0.5);
                if (midiChannel == 10) hitPad(low); else key(low);
                atWord(highWord, 0.65);
                if (midiChannel == 10) hitPad(high); else key(high);
                QTRY_COMPARE(doc.currentPatch()->channels.at(static_cast<std::size_t>(channel)).keyHigh, high);
            };
            const auto closeZone = [&] {
                if (auto* zone = root->findChild<QObject*>(u"zoneDialog"_s)) QMetaObject::invokeMethod(zone, "close");
                QTest::qWait(300);
            };
            const auto setPads = [&](bool on) {
                core::PanelControls pads;
                if (on) {
                    for (int i = 0; i < 3; ++i) pads.sounds.at(static_cast<std::size_t>(i)) = core::LearnedControl{.kind = 0x90, .channel = 10, .number = 36 + i};
                    pads.parts.at(1) = core::LearnedControl{.kind = 0x90, .channel = 10, .number = 39};
                }
                QVERIFY(doc.setPanelControls(pads));
            };

            // Two songs of its own: "Sunday Evening" built already (the hook), "Sunday Morning" built in the video.
            QVERIFY(doc.addSong());
            const int built = static_cast<int>(doc.setlist().songs.size()) - 1;
            QVERIFY(doc.renameSong(built, u"Sunday Evening"_s));
            QVERIFY(doc.selectPatch(built, 0));
            QVERIFY(doc.renamePatch(built, 0, u"Piano"_s));
            QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
            QVERIFY(doc.duplicatePatch(built, 0));
            QVERIFY(doc.renamePatch(built, 1, u"Piano and Strings"_s));
            QVERIFY(doc.selectPatch(built, 1));
            QVERIFY(doc.addChannel(u"fake.string-ensemble"_s, u"String Ensemble"_s));
            QVERIFY(doc.addPatch(built));
            QVERIFY(doc.renamePatch(built, 2, u"Organ"_s));
            QVERIFY(doc.selectPatch(built, 2));
            QVERIFY(doc.addChannel(u"fake.tonewheel-organ"_s, u"Tonewheel Organ"_s));
            QVERIFY(doc.addSong());
            const int song = static_cast<int>(doc.setlist().songs.size()) - 1;
            QVERIFY(doc.renameSong(song, u"Sunday Morning"_s));

            // ---- 01: the question: the finished song, its sounds on the pads -------------
            toEdit(built);
            setPads(true);
            QTest::qWait(300);
            if (begin(u"01"_s)) {
                QVERIFY2(shownOne(u"panelBar"_s) != nullptr, "the panel is not in sight (the window is too short for it)");
                spot(shownOne(u"panelBar"_s));
                atWord(u"several"_s, 0.25);
                chord(true);
                atWord(u"pads"_s, 0.45);
                chord(false);
                hitPad(37);
                chord(true);
                atWord(u"step"_s, 0.75);
                chord(false);
                hitPad(38);
                chord(true);
                end();
                chord(false);
            }
            setPads(false);

            // ---- 02: how it compares to your keyboard ----------------------------------
            toEdit(built);
            QVERIFY(doc.selectPatch(built, 1));
            if (begin(u"02"_s)) {
                atWord(u"several"_s, 0.45);
                spot(soundKey(0) != nullptr ? rectOf(soundKey(0)).united(rectOf(soundKey(2))) : QRectF());
                atWord(u"parts"_s, 0.7);
                spot(rectOf(partKey(0)).united(rectOf(partKey(1))));
                end();
            }

            // ---- 03: the panel -------------------------------------------------------------
            toEdit(built);
            if (begin(u"03"_s)) {
                spot(shownOne(u"panelBar"_s));
                atWord(u"grid"_s, 0.2);
                spot(shownOne(u"panelButton"_s));
                atWord(u"left"_s, 0.45);
                spot(soundKey(0));
                atWord(u"blue"_s, 0.55);
                spot(soundKey(doc.cursor().patch));
                atWord(u"green"_s, 0.8);
                spot(partKey(0));
                end();
            }

            // ---- 04: the first sound: a piano ----------------------------------------------
            toEdit(song);
            if (begin(u"04"_s)) {
                atWord(u"double"_s, 0.25);
                spot(soundKey(0));
                glide(centre(soundKey(0)), 450);
                QVERIFY(QMetaObject::invokeMethod(m_overlay, "click"));
                QTest::mouseDClick(w, Qt::LeftButton, {}, centre(soundKey(0)).toPoint());
                QTest::qWait(300);
                typeName(u"Piano"_s);
                atWord(u"plus"_s, 0.55);
                spot(shownOne(u"panelAddPart"_s));
                addPart(u"fake.grand-piano"_s, u"Grand Piano"_s);
                atWord(u"play"_s, 0.85);
                spot(stripsArea(1));
                chord(true);
                end();
                chord(false);
            }

            // ---- 05: a second sound, copied --------------------------------------------------
            toEdit(song);
            if (begin(u"05"_s)) {
                atWord(u"plus"_s, 0.2);
                spot(shownOne(u"panelAddSound"_s));
                atWord(u"copy"_s, 0.45, 2);
                addSound(u"Copy of"_s, u"Piano and Strings"_s);
                atWord(u"call"_s, 0.85);
                spot(soundKey(1));
                end();
            }

            // ---- 06: add the strings -----------------------------------------------------------
            toEdit(song);
            QVERIFY(doc.selectPatch(song, 1));
            if (begin(u"06"_s)) {
                atWord(u"strings"_s, 0.1);
                spot(shownOne(u"panelAddPart"_s));
                addPart(u"fake.string-ensemble"_s, u"String Ensemble"_s);
                atWord(u"chord"_s, 0.35);
                spot(rectOf(partKey(0)).united(rectOf(partKey(1))));
                chord(true);
                atWord(u"notice"_s, 0.65);
                chord(false);
                press(soundKey(0), Qt::LeftButton, 450);
                atWord(u"own"_s, 0.85);
                press(soundKey(1), Qt::LeftButton, 450);
                end();
            }

            // ---- 07: a part on and off -----------------------------------------------------------
            toEdit(song);
            QVERIFY(doc.selectPatch(song, 1));
            if (begin(u"07"_s)) {
                spot(partKey(1));
                chord(true);
                atWord(u"click"_s, 0.15);
                press(partKey(1), Qt::LeftButton, 450);
                atWord(u"again"_s, 0.5);
                press(partKey(1), Qt::LeftButton, 450);
                atWord(u"right"_s, 0.75);
                chord(false);
                end();
            }

            // ---- 08: a third sound: the organ ----------------------------------------------------
            toEdit(song);
            QVERIFY(doc.selectPatch(song, 1));
            if (begin(u"08"_s)) {
                atWord(u"empty"_s, 0.15);
                addSound(u"Empty sound"_s, u"Organ"_s);
                atWord(u"organ"_s, 0.4, 2);
                addPart(u"fake.tonewheel-organ"_s, u"Tonewheel Organ"_s);
                atWord(u"three"_s, 0.6);
                spot(rectOf(soundKey(0)).united(rectOf(soundKey(2))));
                atWord(u"holding"_s, 0.75);
                chord(true);
                press(soundKey(0), Qt::LeftButton, 400);
                QTest::qWait(500);
                press(soundKey(1), Qt::LeftButton, 400);
                end();
                chord(false);
            }

            // ---- 09: a bass in your left hand ------------------------------------------------------
            toEdit(song);
            QVERIFY(doc.selectPatch(song, 1));
            if (begin(u"09"_s)) {
                atWord(u"bass"_s, 0.1, 2);
                addPart(u"fake.synth-lead"_s, u"Bass"_s);
                atWord(u"zone"_s, 0.3);
                zoneByPlaying(2, 1, 24, 47, u"lowest"_s, u"highest"_s);
                atWord(u"done"_s, 0.8);
                closeZone();
                spot(partKey(2));
                end();
            }
            closeZone();

            // ---- 10: sounds on your pads ---------------------------------------------------------------
            toEdit(song);
            setPads(false);
            if (begin(u"10"_s)) {
                atWord(u"pads"_s, 0.1);
                spot(shownOne(u"panelAssign"_s));
                pressPads(450);
                atWord(u"tap"_s, 0.3);
                press(soundKey(0), Qt::LeftButton, 400);
                spot(soundKey(0));
                atWord(u"hit"_s, 0.45);
                hitPad(36);
                atWord(u"second"_s, 0.65);
                press(soundKey(1), Qt::LeftButton, 350);
                hitPad(37);
                atWord(u"third"_s, 0.8);
                press(soundKey(2), Qt::LeftButton, 350);
                hitPad(38);
                atWord(u"done"_s, 0.92);
                pressPads(400);
                end();
            }
            if (panel.assigning()) panel.setAssigning(false);

            // ---- 11: what the pads do now ---------------------------------------------------------------
            toEdit(song);
            if (begin(u"11"_s)) {
                spot(rectOf(soundKey(0)).united(rectOf(soundKey(2))));
                chord(true);
                atWord(u"hit"_s, 0.1);
                hitPad(37);
                QTest::qWait(500);
                hitPad(38);
                QTest::qWait(500);
                hitPad(36);
                chord(false);
                atWord(u"every"_s, 0.45);
                QVERIFY(doc.selectPatch(built, 0)); // another song: the same pads
                QTest::qWait(400);
                hitPad(37);
                QTest::qWait(400);
                hitPad(38);
                atWord(u"never"_s, 0.85);
                end();
            }

            // ---- 12: parts on pads too -------------------------------------------------------------------
            toEdit(song);
            QVERIFY(doc.selectPatch(song, 1));
            if (begin(u"12"_s)) {
                atWord(u"pads"_s, 0.15);
                pressPads(450);
                atWord(u"strings"_s, 0.25);
                press(partKey(1), Qt::LeftButton, 400);
                spot(partKey(1));
                atWord(u"hit"_s, 0.35);
                hitPad(39);
                pressPads(400); // Done
                atWord(u"chorus"_s, 0.5);
                chord(true);
                hitPad(39);
                atWord(u"again"_s, 0.65);
                hitPad(39);
                chord(false);
                atWord(u"right"_s, 0.85);
                spot(partKey(1));
                end();
            }
            if (panel.assigning()) panel.setAssigning(false);

            // ---- 13: pads that play their own sound -----------------------------------------------------------
            toEdit(song);
            if (begin(u"13"_s)) {
                atWord(u"drum"_s, 0.12, 2);
                addPart(u"fake.analog-pad"_s, u"Drum Kit"_s);
                atWord(u"zone"_s, 0.3);
                const int drums = static_cast<int>(doc.currentPatch()->channels.size()) - 1;
                zoneByPlaying(drums, 10, 40, 47, u"first"_s, u"last"_s);
                atWord(u"keep"_s, 0.85);
                if (const QQuickItem* keep = inDialog(u"keepOthersOnKeys"_s)) {
                    spot(keep);
                    press(keep, Qt::LeftButton, 400);
                }
                end();
            }
            closeZone();

            // ---- 14: the close ----------------------------------------------------------------------------------
            closing(u"14"_s, 3.0); // the logo and links stay a little after the last word
            setPads(false);
        }

        if (feature == u"12"_s) {
            // ================= 12: the sound update: Piano Pro, Saw Stack Pro, Pads Pro, the effects =================
            // Every scene from plan.json (make_plan.py), as its sound (sound_NN.wav,
            // rendered by tst_piano_pro from the same plan) plays it: each
            // preset, knob and effect changed on its beat; the pointer there just before.
            QFile planFile(folder + u"/plan.json"_s);
            QVERIFY2(planFile.open(QIODevice::ReadOnly), qPrintable(planFile.errorString()));
            const QJsonObject plan = QJsonDocument::fromJson(planFile.readAll()).object();
            const double beatSeconds = 60.0 / plan.value(u"tempo"_s).toDouble(124.0);
            const QJsonObject planned = plan.value(u"scenes"_s).toObject();
            // The three instruments, each on a channel of the first song.
            toEdit(0);
            const std::map<QString, std::pair<QString, QString>> kinds{{u"piano"_s, {u"builtin:piano-pro"_s, u"Piano Pro"_s}},
                                                                        {u"saw"_s, {u"builtin:saw-stack-pro"_s, u"Saw Stack Pro"_s}},
                                                                        {u"pads"_s, {u"builtin:pads-pro"_s, u"Pads Pro"_s}}};
            std::map<QString, int> channelOf;
            for (const auto& [kind, plugin] : kinds) {
                QVERIFY(doc.addChannel(plugin.first, plugin.second));
                channelOf[kind] = static_cast<int>(doc.currentPatch()->channels.size()) - 1;
            }
            const auto idOf = [&](int channel) { return doc.currentPatch()->channels.at(static_cast<std::size_t>(channel)).id; };
            const auto prefixOf = [](const QString& kind) {
                return kind == u"piano" ? u"pianoPro"_s : (kind == u"saw" ? u"sawStack"_s : u"padsPro"_s);
            };
            const auto pidOf = [&](int channel, int target, const QString& name) -> uint32_t {
                const std::vector<engine::PluginParameter> params = m_engine->pluginParameters(idOf(channel), target);
                const auto found = std::ranges::find_if(params, [&](const engine::PluginParameter& p) { return p.name == name; });
                if (found != params.end()) return found->id;
                qWarning().noquote() << "Scene: no parameter" << name;
                return 0;
            };
            const auto setType = [&](int channel, const QString& name) {
                const QStringList types = m_engine->pluginParameters(idOf(channel), -1).front().choices;
                const auto index = types.indexOf(name);
                QVERIFY2(index >= 0, qPrintable(name));
                (void)m_engine->setPluginParameter(idOf(channel), -1, pidOf(channel, -1, u"Type"_s),
                                                   static_cast<double>(index) / static_cast<double>(types.size() - 1));
            };
            // The effects' own windows (each a window of its own: drawn into the frames where it sits).
            auto* fxWindows = root->property("effectWindows").value<QObject*>();
            QVERIFY(fxWindows != nullptr);
            const auto openFx = [&]() {
                QList<QQuickWindow*> open;
                for (QWindow* top : QGuiApplication::topLevelWindows()) {
                    auto* quick = qobject_cast<QQuickWindow*>(top);
                    if (quick != nullptr && quick->isVisible() && quick->property("pluginId").isValid()) open << quick;
                }
                return open;
            };
            recorder.setExtras(openFx);
            bool spreadFx = false; // (a scene with several effects: side by side)
            const auto showFx = [&](int channel, int effect) {
                bool opened = false;
                QVERIFY(QMetaObject::invokeMethod(fxWindows, "open", Q_RETURN_ARG(bool, opened), Q_ARG(int, channel), Q_ARG(int, effect),
                                                  Q_ARG(QWindow*, w)));
                QTest::qWait(150);
                // One effect: to the right, the instrument still in sight. Three:
                // side by side across the window, each one's name in sight.
                for (QQuickWindow* fx : openFx()) {
                    if (fx->property("effect").toInt() != effect) continue;
                    const int x = !spreadFx ? SceneRecorder::kWindowWidth - fx->width() - 60 : 40 + (effect * 450);
                    fx->setPosition(w->x() + x, w->y() + 110 + (effect * 40));
                }
            };
            const auto fxIndex = [](const QJsonArray& chain, const QString& name) {
                for (qsizetype i = 0; i < chain.size(); ++i) {
                    if (chain.at(i).toObject().value(u"fx"_s).toString() == name) return static_cast<int>(i);
                }
                return -1;
            };
            const std::map<QString, std::pair<QString, QString>> effects{{u"squash"_s, {u"builtin:ott"_s, u"Squash"_s}},
                                                                          {u"enhance"_s, {u"builtin:enhance"_s, u"Enhance"_s}},
                                                                          {u"sidechain"_s, {u"builtin:sidechain"_s, u"Sidechain"_s}}};

            for (const QString& key : planned.keys()) {
                const QJsonObject s = planned.value(key).toObject();
                const QString kind = s.value(u"instrument"_s).toString();
                const int channel = channelOf.at(kind);
                const QString prefix = prefixOf(kind);
                const QJsonArray events = s.value(u"events"_s).toArray();
                const QJsonArray chain = s.value(u"fx"_s).toArray();
                const double length = s.value(u"beats"_s).toDouble() * beatSeconds;
                spreadFx = chain.size() > 1;
                // The instrument's window, as big as it gets, at the scene's first preset.
                toEdit(0);
                root->setProperty("editMixerOpen", false);
                QVERIFY(root->setProperty("editKeyboardOpen", false));
                doc.setSelectedChannel(channel);
                tabs->setProperty("currentIndex", 1);
                setType(channel, events.at(0).toObject().value(u"type"_s).toString());
                if (kind == u"piano") (void)m_engine->setPluginParameter(idOf(channel), -1, engine::readings::kPianoRecordings, 1.0);
                // Its effects, from where the scene starts them.
                for (const auto& v : chain) {
                    const QJsonObject e = v.toObject();
                    const auto& [id, name] = effects.at(e.value(u"fx"_s).toString());
                    QVERIFY(doc.addEffect(channel, id, name));
                }
                QTest::qWait(300);
                for (qsizetype i = 0; i < chain.size(); ++i) {
                    const QJsonObject e = chain.at(i).toObject();
                    for (auto it = e.begin(); it != e.end(); ++it) {
                        if (it.key() != u"fx") (void)m_engine->setPluginParameter(idOf(channel), static_cast<int>(i), pidOf(channel, static_cast<int>(i), it.key()), it.value().toDouble());
                    }
                }
                QTest::qWait(400);
                const bool lastScene = key == u"14";
                if (!begin(key)) continue;
                // The effects a scene is about, open from its start (the effects' scene opens them on their names).
                if (key != u"10") {
                    for (qsizetype i = 0; i < chain.size(); ++i) showFx(channel, static_cast<int>(i));
                }
                // What happens when: the pointer aimed just before, the change on the beat.
                struct Action
                {
                    Action(double when, std::function<void()> what) : at(when), run(std::move(what)) {}
                    double at = 0.0;
                    std::function<void()> run;
                };
                std::vector<Action> actions;
                struct Turn
                {
                    Turn(double fromSeconds, double toSeconds, std::function<void(double)> setter, double first, double last)
                        : from(fromSeconds), to(toSeconds), set(std::move(setter)), start(first), end(last)
                    {
                    }
                    double from = 0.0, to = 0.0;
                    std::function<void(double)> set;
                    double start = 0.0, end = 0.0;
                };
                std::vector<Turn> turns;
                const auto aim = [&](const QString& name, double atSeconds) {
                    actions.emplace_back(std::max(0.0, atSeconds - 0.7), [this, name, prefix] {
                        if (const QQuickItem* target = shownOne(prefix + name)) {
                            m_overlay->setProperty("glide", 500);
                            m_overlay->setProperty("pointer", centre(target));
                        }
                    });
                };
                const auto ripple = [this] { QMetaObject::invokeMethod(m_overlay, "click"); };
                for (const auto& v : events) {
                    const QJsonObject e = v.toObject();
                    const double t = e.value(u"beat"_s).toDouble() * beatSeconds;
                    if (e.contains(u"type"_s) && t > 0.0) {
                        aim(u"TypeShown"_s, t);
                        const QString preset = e.value(u"type"_s).toString();
                        actions.emplace_back(t, [&, preset] {
                            ripple();
                            setType(channel, preset);
                        });
                    }
                    if (e.contains(u"knob"_s)) {
                        const QString knob = e.value(u"knob"_s).toString();
                        aim(u"Knob_"_s + knob, t);
                        const double value = e.value(u"value"_s).toDouble();
                        actions.emplace_back(t, [&, knob, value] { (void)m_engine->setPluginParameter(idOf(channel), -1, pidOf(channel, -1, knob), value); });
                    }
                    if (e.contains(u"sweep"_s)) {
                        const QString knob = e.value(u"sweep"_s).toString();
                        aim(u"Knob_"_s + knob, t);
                        const uint32_t id = pidOf(channel, -1, knob);
                        turns.emplace_back(t, t + (e.value(u"beats"_s).toDouble() * beatSeconds),
                                           [&, id](double x) { (void)m_engine->setPluginParameter(idOf(channel), -1, id, x); }, e.value(u"from"_s).toDouble(),
                                           e.value(u"to"_s).toDouble());
                    }
                    if (e.contains(u"layer"_s)) {
                        const int l = e.value(u"layer"_s).toInt();
                        aim(u"LayerOn_%1"_s.arg(l), t);
                        const double on = e.value(u"on"_s).toDouble();
                        constexpr uint32_t kLayerParams = 18; // (sawstack::paramId(layer, LayerParam::On))
                        actions.emplace_back(t, [&, l, on] {
                            ripple();
                            (void)m_engine->setPluginParameter(idOf(channel), -1, static_cast<uint32_t>(l) * kLayerParams, on);
                        });
                    }
                    if (e.contains(u"fx"_s) && e.contains(u"param"_s)) {
                        const int index = fxIndex(chain, e.value(u"fx"_s).toString());
                        const uint32_t id = pidOf(channel, index, e.value(u"param"_s).toString());
                        if (e.contains(u"sweepTo"_s)) {
                            const double start = m_engine->pluginParameterValue(idOf(channel), index, id);
                            turns.emplace_back(t, t + (e.value(u"beats"_s).toDouble() * beatSeconds),
                                               [&, index, id](double x) { (void)m_engine->setPluginParameter(idOf(channel), index, id, x); }, start,
                                               e.value(u"sweepTo"_s).toDouble());
                        } else {
                            const double value = e.value(u"value"_s).toDouble();
                            actions.emplace_back(t, [&, index, id, value] { (void)m_engine->setPluginParameter(idOf(channel), index, id, value); });
                        }
                    }
                    if (e.contains(u"show"_s)) {
                        const int index = fxIndex(chain, e.value(u"show"_s).toString());
                        actions.emplace_back(t, [&, index] { showFx(channel, index); });
                    }
                    if (e.contains(u"browse"_s)) {
                        aim(u"Menu"_s, t);
                        actions.emplace_back(t, [&, prefix] {
                            ripple();
                            if (const QQuickItem* menu = shownOne(prefix + u"Menu"_s)) QTest::mouseClick(w, Qt::LeftButton, {}, centre(menu).toPoint());
                        });
                        actions.emplace_back(t + 3.0, [&, prefix] {
                            for (QObject* popup : root->findChildren<QObject*>(prefix + u"Browser"_s)) QMetaObject::invokeMethod(popup, "close");
                        });
                    }
                }
                if (lastScene) { // the logo over the piano as the last chord rings
                    const double voiceEnd = s.value(u"voiceEndBeat"_s).toDouble() * beatSeconds;
                    actions.emplace_back(voiceEnd, [this] {
                        unspot();
                        m_overlay->setProperty("logo", 1.0);
                        m_overlay->setProperty("logoLine", u"Free  ·  Open source"_s);
                        m_overlay->setProperty("logoLine2", u"github.com/xDarkzx/GigChain-Keys"_s);
                    });
                }
                std::ranges::stable_sort(actions, {}, &Action::at);
                std::size_t next = 0;
                const int sidechain = fxIndex(chain, u"sidechain"_s);
                while (recorder.now() < length) {
                    const double now = recorder.now();
                    for (; next < actions.size() && actions.at(next).at <= now; ++next) actions.at(next).run();
                    // The demo engine plays nothing: the sidechain's playhead moved here with the beat (its rate's length).
                    if (sidechain >= 0) {
                        const double rate = m_engine->pluginParameterValue(idOf(channel), sidechain, pidOf(channel, sidechain, u"Rate"_s));
                        const auto r = static_cast<std::size_t>(std::lround(rate * static_cast<double>(engine::sidechain::kRates.size() - 1)));
                        const double beats = engine::sidechain::kRates.at(std::min(r, engine::sidechain::kRates.size() - 1)).beats;
                        constexpr uint32_t kPlayhead = 0x5C00; // (BuiltinEffectNode::kReadings: where it is in its cycle)
                        (void)m_engine->setPluginParameter(idOf(channel), sidechain, kPlayhead, std::fmod(now / beatSeconds, beats) / beats);
                    }
                    for (const Turn& turn : turns) {
                        if (now >= turn.from && now <= turn.to + 0.05) {
                            const double x = std::clamp((now - turn.from) / std::max(turn.to - turn.from, 1e-6), 0.0, 1.0);
                            turn.set(turn.start + ((turn.end - turn.start) * x));
                        }
                    }
                    QTest::qWait(15);
                }
                QVERIFY2(recorder.stop(), qPrintable(recorder.problem()));
                m_overlay->setProperty("logo", 0.0);
                unspot();
                // Its effects away again (their windows close with them).
                while (!doc.currentPatch()->channels.at(static_cast<std::size_t>(channel)).effects.empty()) QVERIFY(doc.removeEffect(channel, 0));
                QTest::qWait(300);
            }
            return;
        }

        if (feature == u"6"_s || feature == u"7"_s) {
            // ================= 6, 7: Saw Stack Pro, Piano Pro: the app's own instruments =================
            // The sound under each scene is the instrument itself (sound_NN.wav,
            // rendered by tst_saw_stack / tst_piano_pro at 124 BPM from the
            // scene's start): what changes in it (a type, a layer, a knob)
            // changes here on that beat; the rest follows the narration.
            const bool saw = feature == u"6"_s;
            const QString pluginId = saw ? u"builtin:saw-stack-pro"_s : u"builtin:piano-pro"_s;
            const QString prefix = saw ? u"sawStack"_s : u"pianoPro"_s;
            constexpr double kBeat = 60.0 / 124.0; // seconds (the sounds' tempo)
            toEdit(0);
            QVERIFY(doc.addChannel(pluginId, saw ? u"Saw Stack Pro"_s : u"Piano Pro"_s));
            const int channel = static_cast<int>(doc.currentPatch()->channels.size()) - 1;
            const core::ChannelId instrument = doc.currentPatch()->channels.at(static_cast<std::size_t>(channel)).id;
            const std::vector<engine::PluginParameter> params = m_engine->pluginParameters(instrument, -1);
            QVERIFY(!params.empty() && params.front().name == u"Type"_s);
            const auto pid = [&](const QString& name) {
                const auto found = std::ranges::find_if(params, [&](const engine::PluginParameter& p) { return p.name == name; });
                if (found == params.end()) qWarning().noquote() << "Scene: no parameter" << name;
                return found != params.end() ? found->id : 0U;
            };
            const auto setValue = [&](const QString& name, double value) {
                QVERIFY(m_engine->setPluginParameter(instrument, -1, pid(name), value).has_value());
            };
            // The type, fresh: its layers and knobs where it starts them (by way of
            // another type: choosing the type it already is changes nothing).
            const auto setType = [&](const QString& name) {
                const QStringList types = params.front().choices;
                QVERIFY2(types.contains(name), qPrintable(name));
                const auto index = types.indexOf(name);
                const auto value = [&](qsizetype i) { return static_cast<double>(i) / static_cast<double>(types.size() - 1); };
                setValue(u"Type"_s, value(index == 0 ? 1 : 0));
                setValue(u"Type"_s, value(index));
            };
            const auto choiceValue = [](int index, std::size_t count) { return static_cast<double>(index) / static_cast<double>(count - 1); };
            const auto piece = [&](const QString& name) -> QQuickItem* { return shownOne(prefix + name); };
            // The demo engine plays nothing: the sidechain's playhead is moved here with the beat.
            const auto tick = [&] {
                const double rate = m_engine->pluginParameterValue(instrument, -1, pid(u"Sidechain Rate"_s));
                const auto index = static_cast<std::size_t>(std::lround(rate * static_cast<double>(engine::sidechain::kRates.size() - 1)));
                const double beats = engine::sidechain::kRates.at(std::min(index, engine::sidechain::kRates.size() - 1)).beats;
                const double beat = m_recorder->now() / kBeat;
                (void)m_engine->setPluginParameter(instrument, -1, engine::sidechain::kPositionParameter, std::fmod(beat, beats) / beats);
            };
            // Waits until `seconds` into the voice, the playhead moving meanwhile.
            const auto runTo = [&](double seconds) {
                while (m_recorder->now() < seconds + SceneRecorder::kLead) {
                    tick();
                    QTest::qWait(25);
                }
            };
            const auto onWord = [&](const QString& wanted, double fallback, int nth = 1) { runTo(word(wanted, fallback, nth)); };
            // Beat `beat` of the scene's sound (which starts with the picture, before the voice).
            const auto onBeat = [&](double beat) { runTo((beat * kBeat) - SceneRecorder::kLead); };
            // The beat of the sound on or after `wanted` is said: where the sound
            // changes for it (video::Cues::beatOf, which made the sound).
            const auto cue = [&](const QString& wanted, int nth = 1) {
                return std::ceil((word(wanted, 0.5, nth) + SceneRecorder::kLead) / kBeat);
            };
            // A knob turned from `from` to `to` between two beats of the sound.
            const auto turn = [&](const QString& name, double from, double to, double fromBeat, double toBeat) {
                if (const QQuickItem* knob = piece(u"Knob_"_s + QString(name).remove(u' '))) glide(centre(knob), 400);
                onBeat(fromBeat);
                while (m_recorder->now() < (toBeat * kBeat)) {
                    const double t = std::clamp(((m_recorder->now() / kBeat) - fromBeat) / (toBeat - fromBeat), 0.0, 1.0);
                    setValue(name, from + ((to - from) * t));
                    tick();
                    QTest::qWait(25);
                }
                setValue(name, to);
            };
            // The scene ends a little after the voice: the instrument heard on its own.
            const auto finish = [&] {
                runTo(scene.value(u"duration"_s).toDouble() + 2.6);
                QVERIFY2(recorder.stop(), qPrintable(recorder.problem()));
            };
            // The instrument's window, as big as it gets (no mixer, no keyboard).
            const auto showWindow = [&] {
                toEdit(0);
                root->setProperty("editMixerOpen", false);
                QVERIFY(root->setProperty("editKeyboardOpen", false));
                doc.setSelectedChannel(channel);
                tabs->setProperty("currentIndex", 1);
                if (!saw) { // the recorded pianos are read (the demo engine reads none): its card says so
                    (void)m_engine->setPluginParameter(instrument, -1, engine::readings::kPianoRecordings, 1.0);
                }
                QTest::qWait(700);
            };
            // An item shown in a popup (the type list), by name.
            const auto popupPart = [&](const QString& name) -> QQuickItem* {
                const QList<QQuickItem*> named = findAll(layer != nullptr ? layer : w->contentItem(), prefix + name);
                const auto found = std::ranges::find_if(named, &QQuickItem::isVisible);
                return found != named.end() ? *found : nullptr;
            };
            // The type picked from the list that drops down (pressed on the sound's beat).
            const auto pickType = [&](const QString& name, double beat) {
                onBeat(beat - 2.0);
                press(piece(u"Menu"_s), Qt::LeftButton, 400);
                const int index = static_cast<int>(params.front().choices.indexOf(name));
                QTRY_VERIFY(popupPart(u"Type_%1"_s.arg(index)) != nullptr);
                const QQuickItem* entryItem = popupPart(u"Type_%1"_s.arg(index));
                glide(centre(entryItem), 500);
                onBeat(beat);
                press(entryItem, Qt::LeftButton, 60);
            };
            const auto nextTypeOn = [&](double beat) {
                glide(centre(piece(u"Next"_s)), 500);
                onBeat(beat);
                press(piece(u"Next"_s), Qt::LeftButton, 60);
            };
            const auto pressOn = [&](QQuickItem* target, double beat) {
                QVERIFY(target != nullptr);
                glide(centre(target), 500);
                onBeat(beat);
                press(target, Qt::LeftButton, 60);
            };
            // The instrument in the Instruments list, pointed at and double-clicked (shown, not added again).
            const auto inTheList = [&](double atSeconds, double clickSeconds) {
                runTo(atSeconds);
                sideTabs->setProperty("currentIndex", 1);
                QTest::qWait(400);
                QQuickItem* card = nullptr;
                const std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
                    if (card == nullptr && item->isVisible() && item->property("pluginId").toString() == pluginId) card = item;
                    for (QQuickItem* inner : item->childItems()) walk(inner);
                };
                walk(w->contentItem());
                if (card == nullptr) {
                    qWarning("Scene: the instrument is not in the Instruments list");
                    return;
                }
                spot(card);
                glide(centre(card), 600);
                runTo(clickSeconds);
                QVERIFY(QMetaObject::invokeMethod(m_overlay, "click"));
                QTest::qWait(120);
                QVERIFY(QMetaObject::invokeMethod(m_overlay, "click"));
                QTest::qWait(250);
                unspot();
            };
            const auto layerRows = [&](int first, int last) {
                QRectF area = rectOf(piece(u"LayerOn_%1"_s.arg(first)));
                for (int l = first; l <= last; ++l) area = area.united(rectOf(piece(u"LayerLevel_%1"_s.arg(l))));
                return area.adjusted(-8, -6, 8, 6);
            };

            if (saw) {
                // ---- 01: welcome back: the drop --------------------------------------------------------
                showWindow();
                setType(u"Future Bass Chords"_s);
                if (begin(u"01"_s)) {
                    onWord(u"synth"_s, 0.25);
                    spot(piece(u"Panel"_s));
                    onWord(u"listen"_s, 0.85);
                    spot(piece(u"SidechainDisplay"_s));
                    finish();
                }
                // ---- 02: where to find it ----------------------------------------------------------------
                showWindow();
                setType(u"Supersaw Chords"_s);
                if (begin(u"02"_s)) {
                    inTheList(word(u"instruments"_s, 0.05), word(u"double"_s, 0.4));
                    doc.setSelectedChannel(channel);
                    tabs->setProperty("currentIndex", 1);
                    onWord(u"window"_s, 0.5);
                    spot(piece(u"Panel"_s));
                    finish();
                }
                // ---- 03: pick a type: Supersaw Chords, then "switch to Future Bass Chords" -------------------------
                showWindow();
                setType(u"Supersaw Chords"_s);
                if (begin(u"03"_s)) {
                    onWord(u"top"_s, 0.1);
                    spot(piece(u"Menu"_s)->parentItem());
                    nextTypeOn(cue(u"switch"_s));
                    finish();
                }
                // ---- 04: the leads, each on its name ------------------------------------------------------------
                showWindow();
                setType(u"Supersaw Lead"_s);
                if (begin(u"04"_s)) {
                    spot(piece(u"Menu"_s)->parentItem());
                    pickType(u"Trance Lead"_s, cue(u"trance"_s));
                    pickType(u"Anthem Lead"_s, cue(u"anthem"_s));
                    pickType(u"Big Room Lead"_s, cue(u"big"_s));
                    finish();
                }
                // ---- 05: pad, pluck, reese, each on its name ------------------------------------------------------
                showWindow();
                setType(u"Supersaw Pad"_s);
                if (begin(u"05"_s)) {
                    spot(piece(u"Menu"_s)->parentItem());
                    nextTypeOn(cue(u"pluck"_s));
                    nextTypeOn(cue(u"dark"_s) - 1.0); // ("Reese Bass is that dark...")
                    finish();
                }
                // ---- 06: a whole stack: "switch a layer off": the air off, then on again ----------------------------
                showWindow();
                setType(u"Supersaw Chords"_s);
                if (begin(u"06"_s)) {
                    spot(layerRows(0, 7));
                    const double off = cue(u"switch"_s);
                    pressOn(piece(u"LayerOn_7"_s), off);
                    pressOn(piece(u"LayerOn_7"_s), std::max(cue(u"doing"_s), off + 2.0));
                    finish();
                }
                // ---- 07: "turn it down", "open it up", then "resonance" -------------------------------------------
                showWindow();
                setType(u"Supersaw Chords"_s);
                if (begin(u"07"_s)) {
                    spot(piece(u"Knob_Cutoff"_s));
                    const double up = cue(u"open"_s);
                    const double resonance = cue(u"resonance"_s);
                    turn(u"Cutoff"_s, 1.0, 0.3, cue(u"down"_s), up - 0.5);
                    turn(u"Cutoff"_s, 0.3, 1.0, up, resonance - 0.5);
                    setValue(u"Cutoff"_s, 0.62);
                    spot(piece(u"Knob_Resonance"_s));
                    turn(u"Resonance"_s, 0.0, 0.8, resonance, resonance + 4.0);
                    finish();
                }
                // ---- 08: spread, attack, release, each on its name ---------------------------------------------------
                showWindow();
                setType(u"Supersaw Chords"_s);
                if (begin(u"08"_s)) {
                    for (const auto& [name, value] : {std::pair{u"Spread"_s, 1.0}, std::pair{u"Attack"_s, 0.69}, std::pair{u"Release"_s, 0.88}}) {
                        const double beat = std::max(1.0, cue(name));
                        spot(piece(u"Knob_"_s + name));
                        turn(name, m_engine->pluginParameterValue(instrument, -1, pid(name)), value, beat - 1.0, beat);
                    }
                    finish();
                }
                // ---- 09: the effects: dry, then OTT, width, delay, reverb, each on its name --------------------------
                showWindow();
                setType(u"Supersaw Chords"_s);
                for (const QString& fx : {u"Reverb"_s, u"Delay"_s, u"OTT"_s, u"Width"_s}) setValue(fx, 0.0);
                if (begin(u"09"_s)) {
                    for (const auto& [name, value] : {std::pair{u"OTT"_s, 0.8}, std::pair{u"Width"_s, 0.8}, std::pair{u"Delay"_s, 0.35},
                                                      std::pair{u"Reverb"_s, 0.5}}) {
                        const double beat = cue(name);
                        spot(piece(u"Knob_"_s + name));
                        turn(name, 0.0, value, beat - 1.0, beat);
                    }
                    finish();
                }
                // ---- 10: the sidechain's curves, each on its name -----------------------------------------------------
                showWindow();
                setType(u"Supersaw Chords"_s);
                setValue(u"Sidechain"_s, 0.85);
                if (begin(u"10"_s)) {
                    spot(piece(u"SidechainDisplay"_s));
                    pressOn(piece(u"Curve_1"_s), cue(u"softer"_s));
                    pressOn(piece(u"Curve_8"_s), cue(u"reverse"_s));
                    pressOn(piece(u"Curve_10"_s), cue(u"rhythmic"_s));
                    finish();
                }
                // ---- 11: timing and feel: "dotted" 1/8D, note, "click the light": off ---------------------------------
                showWindow();
                setType(u"Supersaw Chords"_s);
                setValue(u"Sidechain"_s, 0.85);
                if (begin(u"11"_s)) {
                    spot(piece(u"Rate_4"_s));
                    pressOn(piece(u"Rate_4"_s), cue(u"dotted"_s));
                    onWord(u"note"_s, 0.6);
                    spot(piece(u"Trigger_1"_s));
                    spot(piece(u"SidechainOn"_s));
                    pressOn(piece(u"SidechainOn"_s), cue(u"light"_s));
                    finish();
                }
                // ---- 12: on your keyboard: MIDI Learn, the filter swept by hand into the drop -------------------------
                showWindow();
                setType(u"Future Bass Chords"_s);
                setValue(u"Cutoff"_s, 0.3);
                if (begin(u"12"_s)) {
                    const QQuickItem* learn = shownOne(u"pluginMidiLearn"_s);
                    spot(learn);
                    glide(centre(learn), 500);
                    const double sweep = cue(u"sweep"_s);
                    spot(piece(u"Knob_Cutoff"_s));
                    turn(u"Cutoff"_s, 0.3, 1.0, sweep, std::max(cue(u"drop"_s), sweep + 4.0));
                    finish();
                }
                // ---- 13: thanks for watching -------------------------------------------------------------------
                setType(u"Future Bass Chords"_s);
                closing(u"13"_s, 3.0);
            } else {
                // ---- 01: welcome back: the house riff ------------------------------------------------------------
                showWindow();
                setType(u"Big House Piano"_s);
                if (begin(u"01"_s)) {
                    onWord(u"piano"_s, 0.2);
                    spot(piece(u"Panel"_s));
                    onWord(u"listen"_s, 0.85);
                    spot(piece(u"SidechainDisplay"_s));
                    finish();
                }
                // ---- 02: a real piano: the grand, then "a real upright" ----------------------------------------
                showWindow();
                setType(u"Grand Piano"_s);
                if (begin(u"02"_s)) {
                    inTheList(word(u"instruments"_s, 0.05), word(u"saw"_s, 0.2));
                    doc.setSelectedChannel(channel);
                    tabs->setProperty("currentIndex", 1);
                    onWord(u"acoustic"_s, 0.3);
                    spot(piece(u"Status"_s));
                    nextTypeOn(cue(u"upright"_s));
                    spot(piece(u"Status"_s));
                    finish();
                }
                // ---- 03: it plays like a piano --------------------------------------------------------------------
                showWindow();
                setType(u"Grand Piano"_s);
                if (begin(u"03"_s)) {
                    spot(piece(u"Panel"_s));
                    onWord(u"pedal"_s, 0.75);
                    spot(layerRows(0, 0));
                    finish();
                }
                // ---- 04-06: House, Big House, Prog House --------------------------------------------------------------
                showWindow();
                setType(u"House Piano"_s);
                if (begin(u"04"_s)) {
                    onWord(u"octave"_s, 0.6);
                    spot(layerRows(0, 1));
                    finish();
                }
                showWindow();
                setType(u"Big House Piano"_s);
                if (begin(u"05"_s)) {
                    onWord(u"octave"_s, 0.25);
                    spot(layerRows(0, 2));
                    finish();
                }
                showWindow();
                setType(u"Prog House Piano"_s);
                if (begin(u"06"_s)) {
                    onWord(u"cuts"_s, 0.2);
                    spot(piece(u"Knob_Tone"_s));
                    finish();
                }
                // ---- 07: Emotional, then "felt piano" -----------------------------------------------------------------
                showWindow();
                setType(u"Emotional Piano"_s);
                if (begin(u"07"_s)) {
                    spot(piece(u"Menu"_s)->parentItem());
                    nextTypeOn(cue(u"felt"_s));
                    spot(piece(u"Knob_Tape"_s));
                    finish();
                }
                // ---- 08: Electric Piano ---------------------------------------------------------------------------
                showWindow();
                setType(u"Electric Piano"_s);
                if (begin(u"08"_s)) {
                    spot(piece(u"Status"_s));
                    finish();
                }
                // ---- 09: DX, then "Lo-fi Keys" -------------------------------------------------------------------
                showWindow();
                setType(u"DX Piano"_s);
                if (begin(u"09"_s)) {
                    spot(piece(u"Menu"_s)->parentItem());
                    nextTypeOn(cue(u"lo"_s));
                    finish();
                }
                // ---- 10: layers: octave, strings, sub, each on its name ---------------------------------------------------
                showWindow();
                setType(u"House Piano"_s);
                for (const QString& l : {u"Octave On"_s, u"Strings On"_s, u"Sub On"_s}) setValue(l, 0.0);
                if (begin(u"10"_s)) {
                    spot(layerRows(0, 3));
                    pressOn(piece(u"LayerOn_1"_s), cue(u"octave"_s));
                    pressOn(piece(u"LayerOn_2"_s), cue(u"strings"_s));
                    pressOn(piece(u"LayerOn_3"_s), cue(u"sub"_s));
                    finish();
                }
                // ---- 11: shape it: tone, release, width, then tape in on its name -------------------------------------------
                showWindow();
                setType(u"Felt Piano"_s);
                setValue(u"Tape"_s, 0.0);
                if (begin(u"11"_s)) {
                    onWord(u"tone"_s, 0.1);
                    spot(piece(u"Knob_Tone"_s));
                    onWord(u"release"_s, 0.3);
                    spot(piece(u"Knob_Release"_s));
                    onWord(u"width"_s, 0.5);
                    spot(piece(u"Knob_Width"_s));
                    spot(piece(u"Knob_Tape"_s));
                    turn(u"Tape"_s, 0.0, 0.85, cue(u"tape"_s) - 1.0, cue(u"tape"_s));
                    finish();
                }
                // ---- 12: the pump: 1/4, then 1/8D at "timings" ----------------------------------------------------------------
                showWindow();
                setType(u"House Piano"_s);
                setValue(u"Sidechain"_s, 0.75);
                setValue(u"Sidechain Rate"_s, choiceValue(5, engine::sidechain::kRates.size()));
                if (begin(u"12"_s)) {
                    spot(piece(u"SidechainDisplay"_s));
                    pressOn(piece(u"Rate_4"_s), cue(u"timings"_s));
                    onWord(u"midi"_s, 0.8);
                    spot(shownOne(u"pluginMidiLearn"_s));
                    finish();
                }
                // ---- 13: thanks for watching -------------------------------------------------------------------------------
                setType(u"Big House Piano"_s);
                closing(u"13"_s, 3.0);
            }
            QVERIFY(doc.removeChannel(channel));
        }
    }

    void readmeScreenshots()
    {
        const QString folder = qEnvironmentVariable("GIGCHAIN_README_SHOTS");
        if (folder.isEmpty()) QSKIP("Set GIGCHAIN_README_SHOTS to a folder to take the README's pictures");
        const auto snap = [&](const QString& name) {
            QTest::qWait(400);
            QVERIFY(window()->grabWindow().save(folder + u'/' + name + u".png"_s));
        };
        QObject* root = m_qml->rootObjects().value(0);
        QQuickWindow* w = window();
        w->resize(1600, 1000);
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        ui::DocumentController& doc = m_session->document();
        // (The loop station's row out of the way: the chart has the room.)
        auto* loops = root->property("loops").value<QObject*>();
        QVERIFY(loops != nullptr && loops->setProperty("stripVisible", false));

        // The setlist: three songs, the first with sections, a flow, three instruments named for their sound.
        QVERIFY(doc.renameSong(0, u"Morning Light"_s));
        QVERIFY(doc.addSong());
        QVERIFY(doc.renameSong(1, u"Blue Harbour"_s));
        QVERIFY(doc.addSong());
        QVERIFY(doc.renameSong(2, u"Silver Line"_s));
        QVERIFY(doc.selectPatch(0, 0));
        QVERIFY(doc.setSongTempo(0, 96));
        QVERIFY(doc.setSongChart(0, u"{comment: Verse 1}\n"
                                  "[C]Down by the [G]water we [Am]wait for the [F]morning\n"
                                  "[C]Every small [G]light on the [F]harbour wall\n"
                                  "{comment: Chorus}\n"
                                  "[F]Hold on, [G]hold on, the [Am]night is nearly [F]over\n"
                                  "[C]We are [G]almost [F]home\n"
                                  "{comment: Verse 2}\n"
                                  "[C]Out on the [G]road where the [Am]rain keeps on [F]falling\n"
                                  "[C]Every old [G]song brings me [F]back again\n"_s));
        const auto part = [](const QString& name) { return QVariantMap{{u"name"_s, name}, {u"occurrence"_s, 1}}; };
        QVERIFY(doc.setSongFlow({part(u"Verse 1"_s), part(u"Chorus"_s), part(u"Verse 2"_s), part(u"Chorus"_s)}));
        QVERIFY(doc.addChannel(u"fake.grand-piano"_s, u"Grand Piano"_s));
        QVERIFY(doc.setChannelName(0, u"Warm Piano"_s));
        QVERIFY(doc.addEffect(0, u"fake.reverb"_s, u"Reverb"_s));
        QVERIFY(doc.addChannel(u"fake.analog-pad"_s, u"Analog Pad"_s));
        QVERIFY(doc.setChannelName(1, u"Soft Pad"_s));
        QVERIFY(doc.setChannelVolume(1, -8.0));
        QVERIFY(doc.addChannel(u"fake.string-ensemble"_s, u"String Ensemble"_s));
        QVERIFY(doc.setChannelName(2, u"Strings"_s));
        QVERIFY(doc.setChannelVolume(2, -12.0));
        QVERIFY(doc.removeSectionChannel(0, 2)); // the strings wait for the chorus
        auto* tabs = w->findChild<QObject*>(u"mainTabs"_s);
        QVERIFY(tabs != nullptr && tabs->setProperty("currentIndex", 0));
        doc.setSelectedChannel(0);
        settle();
        snap(u"edit"_s);

        // MIDI Learn from a fader's right-click.
        QQuickItem* fader = stripChild(u"faderKnobArea"_s);
        QVERIFY(fader != nullptr);
        QTest::mouseClick(w, Qt::RightButton, {}, fader->mapToScene(QPointF(fader->width() / 2, fader->height() / 3)).toPoint());
        snap(u"midi-learn"_s);
        QTest::keyClick(w, Qt::Key_Escape);
        settle();

        // Perform, the song playing.
        QVERIFY(root->setProperty("performMode", true));
        settle();
        auto* play = findItem(w->contentItem(), u"performPlay"_s);
        QVERIFY(play != nullptr);
        QVERIFY(QMetaObject::invokeMethod(play, "clicked"));
        QTest::qWait(2500);
        snap(u"perform"_s);
        QVERIFY(QMetaObject::invokeMethod(play, "clicked"));
        QVERIFY(root->setProperty("performMode", false));
        settle();

        // Practice: the song's chords falling.
        auto* practiceButton = w->findChild<QObject*>(u"practiceButton"_s);
        QVERIFY(QMetaObject::invokeMethod(practiceButton, "clicked"));
        settle();
        QVERIFY(QMetaObject::invokeMethod(findItem(w->contentItem(), u"practiceMode1"_s), "clicked"));
        QVERIFY(QMetaObject::invokeMethod(findItem(w->contentItem(), u"practicePlay"_s), "clicked"));
        QTest::qWait(3000);
        snap(u"practice"_s);
        QVERIFY(QMetaObject::invokeMethod(findItem(w->contentItem(), u"practicePlay"_s), "clicked"));

        // The warm-up: five fingers from C with both hands, played on time
        // (each note sent as it lands), then its score.
        auto* warmup = root->property("warmup").value<ui::WarmupController*>();
        QVERIFY(warmup != nullptr);
        warmup->setActive(true);
        warmup->startExercise(1, static_cast<int>(core::WarmupHands::Both));
        const ui::PracticeController& practice = m_session->practice();
        QList<QVariantMap> toPlay;
        for (const QVariant& n : practice.notes()) toPlay << n.toMap();
        QList<std::pair<int, double>> held; // (pitch, the beat it lets go at)
        bool shotPlaying = false;
        for (int i = 0; i < 4000 && practice.playing(); ++i) {
            QTest::qWait(4);
            for (auto it = held.begin(); it != held.end();) {
                if (practice.position() < it->second) {
                    ++it;
                    continue;
                }
                m_engine->injectNote(1, it->first, 0);
                it = held.erase(it);
            }
            for (auto it = toPlay.begin(); it != toPlay.end();) {
                const double start = it->value(u"start"_s).toDouble();
                if (practice.position() + 0.01 < start) {
                    ++it;
                    continue;
                }
                m_engine->injectNote(1, it->value(u"pitch"_s).toInt(), 96);
                held << std::pair{it->value(u"pitch"_s).toInt(), start + (it->value(u"length"_s).toDouble() * 0.9)};
                it = toPlay.erase(it);
            }
            if (!shotPlaying && practice.position() > 6.2) {
                shotPlaying = true;
                QVERIFY(w->grabWindow().save(folder + u"/warmup.png"_s));
            }
        }
        QTRY_VERIFY(findItem(w->contentItem(), u"warmupStars"_s)->isVisible());
        snap(u"warmup-score"_s);
    }

    // The Practice tab's warm-up: the level's exercises and Start; Start
    // runs the first exercise, right hand, its notes falling with their
    // fingers; back to Song, the song's notes return.
    void theWarmupStartsFromThePracticeTab()
    {
        window()->resize(1500, 900);
        QQuickItem* scene = window()->contentItem();
        auto* practiceButton = window()->findChild<QObject*>(u"practiceButton"_s);
        QVERIFY(practiceButton != nullptr);
        QVERIFY(QMetaObject::invokeMethod(practiceButton, "clicked"));
        settle();
        auto* warmupMode = findItem(scene, u"practiceWarmupMode"_s);
        QVERIFY(warmupMode != nullptr);
        QVERIFY(QMetaObject::invokeMethod(warmupMode, "clicked"));
        settle();
        auto* panel = findItem(scene, u"warmupPanel"_s);
        QVERIFY(panel != nullptr);
        QTRY_VERIFY(panel->isVisible()); // the level's exercises, and Start
        QVERIFY(findItem(scene, u"warmupBar"_s)->isVisible());
        shoot(u"warmup-start"_s);

        auto* begin = findItem(scene, u"warmupBegin"_s);
        QVERIFY(begin != nullptr && begin->isVisible());
        QVERIFY(QMetaObject::invokeMethod(begin, "clicked"));
        settle();
        QVERIFY(m_session->practice().exercise());
        QVERIFY(m_session->practice().playing());
        QTRY_VERIFY(findItem(scene, u"warmupPlaying"_s)->isVisible()); // what to play, and how
        QVERIFY(!panel->isVisible());
        const QList<QQuickItem*> fingers = findAll(scene, u"practiceFinger"_s);
        QCOMPARE(fingers.size(), 33); // the warm-up run, right hand: C to G and back, four times, and the C
        QTest::qWait(1200);           // (the count-in: the notes come into view)
        shoot(u"warmup-playing"_s);
        // To the end with nothing played (the demo has no keyboard): scored,
        // no stars, and the tip says what to check.
        m_session->practice().advance(60000.0);
        QTRY_VERIFY(panel->isVisible());
        auto* stars = findItem(scene, u"warmupStars"_s);
        QVERIFY(stars != nullptr && stars->isVisible());
        QCOMPARE(stars->property("text").toString(), u"☆☆☆"_s);
        QVERIFY(findItem(scene, u"warmupTip"_s)->property("text").toString().contains(u"Nothing was heard"_s));
        QVERIFY(findItem(scene, u"warmupNext"_s)->isVisible());
        shoot(u"warmup-result"_s);

        auto* songMode = findItem(scene, u"practiceSongMode"_s);
        QVERIFY(QMetaObject::invokeMethod(songMode, "clicked"));
        settle();
        QVERIFY(!m_session->practice().exercise());
        QVERIFY(!m_session->practice().playing());
    }

    // The Practice tab: the song's chords falling onto the keyboard, each
    // note over its key; Play moves them down; the modes are buttons.
    // Practice is a mode of its own beside Edit and Perform (the top bar's
    // switch), not a tab of the Edit view.
    void thePracticeModeShowsTheNotesFalling()
    {
        QObject* root = m_qml->rootObjects().value(0);
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.setSongChart(0, u"{comment: Verse}\n[C]a [F]b [G]c [Am]d\n{comment: Chorus}\n[F]e [G]f [C]g\n"_s));
        QQuickItem* scene = window()->contentItem();
        QVERIFY(findItem(scene, u"practiceTab"_s) == nullptr);
        auto* practiceButton = window()->findChild<QObject*>(u"practiceButton"_s);
        QVERIFY(practiceButton != nullptr);
        QVERIFY(QMetaObject::invokeMethod(practiceButton, "clicked"));
        settle();
        QVERIFY(root->property("practiceMode").toBool());
        QVERIFY(!root->property("performMode").toBool());
        auto* view = findItem(scene, u"practiceView"_s);
        QVERIFY(view != nullptr && view->isVisible());
        auto* chartTabs = findItem(scene, u"mainTabs"_s);
        QVERIFY(chartTabs == nullptr || !chartTabs->isVisible()); // the Edit view is gone
        auto* bottomKeys = findItem(scene, u"keyboardView"_s);
        QVERIFY(bottomKeys == nullptr || !bottomKeys->isVisible()); // its own keyboard instead
        QList<QQuickItem*> notes;
        findAll(scene, u"practiceNote"_s, notes);
        QCOMPARE(notes.size(), 28); // 7 chords, 4 notes each
        // The first chord's middle C falls over the C4 key.
        auto* key = findItem(scene, u"practiceKey60"_s);
        QVERIFY(key != nullptr);
        // The keys keep a piano's shape: a wide window shows more of them, not wider ones.
        QVERIFY2(key->width() <= 40.0 && key->height() >= key->width() * 3.5,
                 qPrintable(u"key %1 x %2"_s.arg(key->width()).arg(key->height())));
        QVERIFY(findItem(scene, u"practiceKey35"_s) != nullptr); // below C2: the window is filled
        QQuickItem* middleC = nullptr;
        for (QQuickItem* note : notes) {
            const QVariantMap data = note->property("modelData").toMap();
            if (data.value(u"pitch"_s).toInt() == 60 && data.value(u"chord"_s).toInt() == 0) middleC = note;
        }
        QVERIFY(middleC != nullptr && middleC->isVisible());
        const double noteCentre = middleC->mapToScene(QPointF(middleC->width() / 2, 0)).x();
        const double keyCentre = key->mapToScene(QPointF(key->width() / 2, 0)).x();
        QVERIFY2(qAbs(noteCentre - keyCentre) <= 2.0, qPrintable(u"%1 vs %2"_s.arg(noteCentre).arg(keyCentre)));
        shoot(u"practice"_s);

        // Play: the notes come down; the chord now is shown.
        const double before = middleC->y();
        auto* play = findItem(scene, u"practicePlay"_s);
        QVERIFY(play != nullptr);
        auto* listen = findItem(scene, u"practiceMode1"_s); // Play along: the demo engine plays nothing anyway
        QVERIFY(QMetaObject::invokeMethod(listen, "clicked"));
        QVERIFY(QMetaObject::invokeMethod(play, "clicked"));
        QTRY_VERIFY(middleC->y() > before + 20);
        QTRY_COMPARE(findItem(scene, u"practiceNow"_s)->property("text").toString(), u"C"_s);
        // The notes landing now sparkle where they hit the keys (YouTube-style).
        QList<QQuickItem*> sparks;
        findAll(scene, u"practiceSpark"_s, sparks);
        const auto shown = std::ranges::count_if(sparks, [](QQuickItem* s) { return s->isVisible(); });
        QCOMPARE(shown, 4); // the C chord: C2; C4, E4, G4
        shoot(u"practice-playing"_s);
        // #29: the song's parts above the notes, the one playing lit; a click goes to another.
        QList<QQuickItem*> parts;
        findAll(scene, u"practicePart"_s, parts);
        QCOMPARE(parts.size(), 2);
        QTRY_VERIFY(parts.value(0)->property("checked").toBool());
        const double chorusStart = m_session->practice().sections().at(1).toMap().value(u"start"_s).toDouble();
        QVERIFY(QMetaObject::invokeMethod(parts.value(1), "clicked"));
        QTRY_VERIFY(m_session->practice().position() >= chorusStart);
        QVERIFY(m_session->practice().playing());
        QTRY_VERIFY(parts.value(1)->property("checked").toBool());
        // Back to Edit: it pauses.
        auto* editButton = window()->findChild<QObject*>(u"editButton"_s);
        QVERIFY(editButton != nullptr);
        QVERIFY(QMetaObject::invokeMethod(editButton, "clicked"));
        settle();
        QVERIFY(!root->property("practiceMode").toBool());
        QVERIFY(!m_session->practice().playing());
    }

    // Help > User guide: the guide opens at a page, finds pages by their
    // words and follows the links between them; Help > About names the app.
    void theHelpMenuOpensTheGuideAndAbout()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->findChild<QObject*>(u"helpButton"_s) != nullptr);

        QVERIFY(QMetaObject::invokeMethod(root, "openHelp", Q_ARG(QVariant, u"practice"_s)));
        settle();
        auto* guide = root->findChild<QQuickWindow*>(u"helpWindow"_s);
        QVERIFY(guide != nullptr);
        QTRY_VERIFY(guide->isVisible());
        auto* page = root->findChild<QObject*>(u"helpPage"_s);
        QVERIFY(page != nullptr);
        QVERIFY(page->property("markdown").toString().startsWith(u"# Practice mode"_s));
        QVERIFY(page->property("text").toString().contains(u"Practice mode"_s)); // shown
        auto* topicList = root->findChild<QObject*>(u"helpTopics"_s);
        QVERIFY(topicList != nullptr);
        QVERIFY(topicList->property("count").toInt() >= 10);
        if (qEnvironmentVariableIsSet("GIGCHAIN_SCREENSHOTS")) {
            guide->grabWindow().save(qEnvironmentVariable("GIGCHAIN_SCREENSHOTS") + u"/help.png"_s);
        }

        // A link to another page goes there.
        QVERIFY(QMetaObject::invokeMethod(page, "linkActivated", Q_ARG(QString, u"charts.md"_s)));
        QTRY_VERIFY(page->property("markdown").toString().startsWith(u"# Chord charts"_s));

        // Search lists the pages holding the words; picking one opens it.
        auto* search = root->findChild<QObject*>(u"helpSearch"_s);
        QVERIFY(search != nullptr);
        QVERIFY(search->setProperty("text", u"wait for me"_s));
        auto* results = root->findChild<QObject*>(u"helpResults"_s);
        QVERIFY(results != nullptr);
        QTRY_VERIFY(results->property("count").toInt() >= 1);
        QVERIFY(results->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(root->findChild<QObject*>(u"helpWindowRoot"_s), "openTopic", Q_ARG(QVariant, u"looper"_s)));
        QTRY_VERIFY(page->property("markdown").toString().startsWith(u"# Loop station"_s));
        guide->close();

        // About: the splash picture, the name and the version.
        QVERIFY(QMetaObject::invokeMethod(root, "openAbout"));
        settle();
        auto* about = root->findChild<QObject*>(u"aboutDialog"_s);
        QVERIFY(about != nullptr);
        QTRY_VERIFY(about->property("visible").toBool());
        auto* version = root->findChild<QObject*>(u"aboutVersion"_s);
        QVERIFY(version != nullptr);
        QVERIFY(version->property("text").toString().contains(gigchain::branding::version()));
        shoot(u"about"_s);
        QVERIFY(QMetaObject::invokeMethod(about, "close"));

        // Help > Get free instruments: each with its download page.
        auto* menuItem = root->findChild<QObject*>(u"freeInstrumentsItem"_s);
        QVERIFY(menuItem != nullptr);
        QVERIFY(QMetaObject::invokeMethod(menuItem, "triggered"));
        auto* free = root->findChild<QObject*>(u"freeInstrumentsDialog"_s); // (a popup, not an item)
        QVERIFY(free != nullptr);
        QTRY_VERIFY(free->property("visible").toBool());
        settle();
        const QList<QQuickItem*> entries = findAll(window()->contentItem(), u"freeInstrument"_s); // (dialogs sit in the overlay, under it)
        QStringList urls;
        for (QQuickItem* entry : entries) {
            if (entry->isVisible()) urls << entry->property("url").toString();
        }
        urls.removeDuplicates();
        QVERIFY2(urls.size() >= 5, qPrintable(urls.join(u", "_s)));
        QVERIFY(urls.contains(u"https://splice.com/instrument/labs-instrument"_s));
        QVERIFY(urls.contains(u"https://surge-synthesizer.github.io/"_s));
        for (const QString& url : urls) QVERIFY2(url.startsWith(u"https://"_s), qPrintable(url));
        shoot(u"free-instruments"_s);
        QVERIFY(QMetaObject::invokeMethod(free, "close"));
    }

    // No instruments installed: the Instruments panel shows free ones to
    // get instead of an empty list; with some, the list.
    void noInstrumentsShowsFreeOnesToGet()
    {
        QQuickWindow* w = window();
        auto* tabs = m_qml->rootObjects().value(0)->findChild<QObject*>(u"sidePanelTabs"_s);
        QVERIFY(tabs != nullptr);
        tabs->setProperty("currentIndex", 1); // the Instruments tab
        settle();
        auto* none = w->findChild<QQuickItem*>(u"noInstruments"_s);
        auto* list = w->findChild<QQuickItem*>(u"pluginList"_s);
        QVERIFY(none != nullptr && list != nullptr);
        QVERIFY(list->property("count").toInt() > 0); // (the demo engine has instruments)
        QVERIFY(!none->isVisible());
        QVERIFY(list->isVisible());
        // A search with no match is not "none installed".
        auto* search = w->findChild<QQuickItem*>(u"pluginSearch"_s);
        QVERIFY(search->setProperty("text", u"zzzz no such instrument"_s));
        settle();
        QCOMPARE(list->property("count").toInt(), 0);
        QVERIFY(!none->isVisible());
        QVERIFY(search->setProperty("text", QString()));
    }

    // The computer keyboard plays: Space plays and stops the song, the
    // arrows change sounds and songs, single letters for the rest. Never
    // while typing.
    void theComputerKeyboardPlaysTheSong()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addPatch(0));
        QVERIFY(doc.addSong());
        QVERIFY(doc.setSongChart(0, u"{c: Verse}\n[C]a [G]b\n{c: Chorus}\n[F]c\n"_s));
        QVERIFY(doc.selectPatch(0, 0));
        QQuickWindow* w = window();
        QVERIFY(w != nullptr);
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        auto* status = m_qml->rootObjects().value(0)->property("engineStatus").value<QObject*>();
        QVERIFY(status != nullptr);

        // Typing: a space is a space.
        auto* tabs = m_qml->rootObjects().value(0)->findChild<QObject*>(u"sidePanelTabs"_s);
        QVERIFY(tabs != nullptr);
        tabs->setProperty("currentIndex", 1); // Plugins tab
        QTest::qWait(20);
        auto* field = m_qml->rootObjects().value(0)->findChild<QQuickItem*>(u"pluginSearch"_s);
        QVERIFY(field != nullptr);
        field->forceActiveFocus();
        QTest::keyClick(w, Qt::Key_Space);
        QTest::keyClick(w, Qt::Key_C);
        QVERIFY(!m_engine->songPosition().playing);
        QVERIFY(!status->property("clickOn").toBool());
        QTest::keyClick(w, Qt::Key_Return); // finish editing: focus leaves the field
        QVERIFY(!field->hasActiveFocus());

        QTest::keyClick(w, Qt::Key_Space);
        QVERIFY(m_engine->songPosition().playing);
        QTest::keyClick(w, Qt::Key_Space);
        QVERIFY(!m_engine->songPosition().playing);
        QTest::keyClick(w, Qt::Key_Right);
        QCOMPARE(doc.patchIndex(), 1);
        QTest::keyClick(w, Qt::Key_Left);
        QCOMPARE(doc.patchIndex(), 0);
        QTest::keyClick(w, Qt::Key_Down);
        QCOMPARE(doc.songIndex(), 1);
        QTest::keyClick(w, Qt::Key_Up);
        QCOMPARE(doc.songIndex(), 0);
        QTest::keyClick(w, Qt::Key_N); // the next section
        QCOMPARE(m_engine->songPosition().section, 1);
        QTest::keyClick(w, Qt::Key_C);
        QVERIFY(status->property("clickOn").toBool());
        QTest::keyClick(w, Qt::Key_C);
        QVERIFY(!status->property("clickOn").toBool());
        QTest::keyClick(w, Qt::Key_M);
        QVERIFY(status->property("masterMuted").toBool());
        QTest::keyClick(w, Qt::Key_M);
        QVERIFY(!status->property("masterMuted").toBool());
        QTest::keyClick(w, Qt::Key_N, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(doc.setlist().songs.size(), 3u);
        settle();
    }

    // Shortcuts shown the way each computer names them: Ctrl+Z here, ⌘Z on a Mac.
    void shortcutsAreShownTheMacWayOnAMac()
    {
        QQmlComponent component(m_qml.get());
        component.setData("import QtQuick\nimport GigChain.Ui\nQtObject {\n"
                          "  property string redo: Theme.keys('Ctrl+Shift+Z', true)\n"
                          "  property string settings: Theme.keys('Ctrl+,', true)\n"
                          "  property string help: Theme.keys('F1', true)\n"
                          "  property string space: Theme.keys('Space', true)\n"
                          "  property string here: Theme.keys('Ctrl+Shift+Z', false)\n}",
                          QUrl());
        std::unique_ptr<QObject> keys(component.create());
        QVERIFY2(keys != nullptr, qPrintable(component.errorString()));
        QCOMPARE(keys->property("redo").toString(), u"⇧⌘Z"_s);
        QCOMPARE(keys->property("settings").toString(), u"⌘,"_s);
        QCOMPARE(keys->property("help").toString(), u"⌘?"_s);
        QCOMPARE(keys->property("space").toString(), u"Space"_s);
        QCOMPARE(keys->property("here").toString(), u"Ctrl+Shift+Z"_s);
    }

    // What was clicked last is what Delete, F2 and Ctrl+D act on: a song in
    // the list, a channel strip. Ctrl+Z brings it back.
    void aClickedSongOrChannelIsEditedFromTheKeyboard()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.renameSong(0, u"One"_s));
        QVERIFY(doc.addSong());
        QVERIFY(doc.addSong());
        QVERIFY(doc.selectPatch(0, 0));
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        settle();
        // The second song's row (delegates are visual children only).
        const auto rowOf = [w](int song) -> QQuickItem* {
            QList<QQuickItem*> todo{w->contentItem()};
            while (!todo.isEmpty()) {
                QQuickItem* item = todo.takeLast();
                if (item->objectName() == u"setlistRow"_s && item->isVisible() && item->property("songIndex").toInt() == song) return item;
                todo << item->childItems();
            }
            return nullptr;
        };
        const auto centre = [](QQuickItem* item) { return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint(); };
        QQuickItem* second = rowOf(1);
        QVERIFY(second != nullptr);
        QTest::mouseClick(w, Qt::LeftButton, {}, centre(second));
        settle();
        QCOMPARE(doc.songIndex(), 1);
        QTest::keyClick(w, Qt::Key_Delete);
        QCOMPARE(doc.setlist().songs.size(), 2u);
        QTest::keyClick(w, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(doc.setlist().songs.size(), 3u);
        // A Mac's delete key is Backspace; ⌘delete arrives as Ctrl+Backspace.
        QTest::keyClick(w, Qt::Key_Backspace, Qt::ControlModifier);
        QCOMPARE(doc.setlist().songs.size(), 2u);
        QTest::keyClick(w, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(doc.setlist().songs.size(), 3u);
        QTest::keyClick(w, Qt::Key_D, Qt::ControlModifier);
        QCOMPARE(doc.setlist().songs.size(), 4u);

        // F2: the selected song's name, typed in place.
        QVERIFY(doc.selectPatch(0, 0));
        settle();
        QTest::mouseClick(w, Qt::LeftButton, {}, centre(rowOf(0)));
        QTest::keyClick(w, Qt::Key_F2);
        QTest::keyClick(w, Qt::Key_A, Qt::ControlModifier);
        for (const QChar c : u"Opener"_s) QTest::keyClick(w, c.toLatin1());
        QTest::keyClick(w, Qt::Key_Return);
        QCOMPARE(doc.currentSongName(), u"Opener"_s);

        // A channel strip clicked: Delete removes the channel.
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano"_s));
        settle();
        QQuickItem* slot = stripChild(u"instrumentSlot"_s);
        QVERIFY(slot != nullptr);
        QTest::mouseClick(w, Qt::LeftButton, {}, centre(slot));
        settle();
        QCOMPARE(doc.selectedChannel(), 0);
        QTest::keyClick(w, Qt::Key_Delete);
        settle();
        QVERIFY(doc.currentPatch()->channels.empty());
        QTest::keyClick(w, Qt::Key_Z, Qt::ControlModifier);
        settle();
        QCOMPARE(doc.currentPatch()->channels.size(), 1u);
    }

    // Playing, the chart being edited scrolls to the line holding the chord
    // it has come to, with {title}, {artist} and {key} above it too (lines
    // of the chart that are not shown: chordLine() counts the lines shown).
    void theEditedChartFollowsTheRightLine()
    {
        ui::DocumentController& doc = m_session->document();
        QString text = u"{title: Song}\n{artist: Someone}\n{key: Am}\n{comment: Verse}\n"_s;
        for (int i = 0; i < 12; ++i) text += u"[Am]Line %1 of the verse\n"_s.arg(i);
        text += u"{comment: Chorus}\n[F]Sing it [G]loud\n"_s;
        QVERIFY(doc.setSongChart(0, text));
        settle();
        QQmlComponent component(m_qml.get());
        component.setData("import QtQuick\nimport GigChain.Ui\nChartView { width: 600; liveEdit: true }", QUrl());
        std::unique_ptr<QObject> made(component.create());
        QVERIFY2(made != nullptr, qPrintable(component.errorString()));
        auto* chart = qobject_cast<QQuickItem*>(made.get());
        chart->setParentItem(window()->contentItem());
        chart->setX(-10000); // (laid out and measured, off to the side)
        chart->setProperty("doc", QVariant::fromValue(&doc));
        chart->setProperty("lines", doc.chartLines(doc.currentChart()));
        chart->setProperty("followStarted", true);
        settle();
        const int fStep = 12; // (12 Am, then F)
        const int fShown = doc.chordLine(fStep);
        const QVariantList shownLines = chart->property("lines").toList();
        QVERIFY(fShown >= 0 && fShown < shownLines.size());
        QCOMPARE(shownLines.at(fShown).toMap().value(u"line"_s).toInt(), 17); // (3 directives, the verse's title and 12 lines, the chorus's title)
        chart->setProperty("currentStep", fStep);
        // The line shown with the F on it is where the chart follows to.
        QQuickItem* fItem = nullptr;
        auto* repeater = findItem(chart, u"chartLines"_s);
        QVERIFY(repeater != nullptr);
        QVERIFY(QMetaObject::invokeMethod(repeater, "itemAt", Q_RETURN_ARG(QQuickItem*, fItem), Q_ARG(int, fShown)));
        QVERIFY(fItem != nullptr);
        QTRY_COMPARE(chart->property("followY").toReal(), fItem->y());
        chart->setParentItem(nullptr);
    }

    // Before Play, the song's first chord is outlined and nothing is lit.
    void aChartOutlinesItsFirstChord()
    {
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(w));
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano"_s));
        QVERIFY(doc.setSongChart(0, u"{c: Verse}\n[Am]words [F]more\n{c: Chorus}\n[C]la [G]la\n"_s));
        auto* tabs = w->findChild<QObject*>(u"mainTabs"_s);
        QVERIFY(tabs != nullptr);
        QVERIFY(tabs->setProperty("currentIndex", 0));
        settle();
        auto* chart = w->findChild<QQuickItem*>(u"chartView"_s);
        QVERIFY(chart != nullptr);
        QTRY_VERIFY(!findAll(chart, u"chartChordNext"_s).isEmpty()); // the first chord, outlined
        QVERIFY(findAll(chart, u"chartChordCurrent"_s).isEmpty()); // nothing lit before Play
    }

    // #120: on a touch screen a finger held still opens what a right-click
    // opens, and only that: the strip's menu (Remove Channel), an effect's,
    // the faders' and the pan's MIDI learn. A slow mouse click stays a click.
    void aFingerHeldOnTheMixerOpensWhatARightClickDoes()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano"_s));
        QVERIFY(doc.addEffect(0, u"fake.reverb"_s, u"Reverb"_s));
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano 2"_s));
        doc.setSelectedChannel(0);
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        settle();
        QQuickItem* first = strip(0);
        QVERIFY(first != nullptr);
        const auto inFirst = [first](const QString& name) { return first->findChild<QQuickItem*>(name); };

        // The strip itself (its colour bar, top middle): its menu, nothing chosen besides.
        fingerHold(first, QPointF(first->width() / 2, 14));
        QTRY_COMPARE(openMenus(), QStringList{u"channelMenu"_s});
        QTest::qWait(100); // (nothing opens late over it)
        QCOMPARE(openMenus(), QStringList{u"channelMenu"_s});
        closeMenus();

        // An effect: its menu, its window not opened.
        QQuickItem* effect = findItem(first, u"effectSlot"_s); // (a list's delegate: in the visual tree only)
        QVERIFY(effect != nullptr && effect->isVisible());
        const int windows = windowsShown();
        fingerHold(effect);
        QTRY_COMPARE(openMenus(), QStringList{u"effectMenu"_s});
        QCOMPARE(windowsShown(), windows);
        closeMenus();

        // The fader, the pan, the master's fader: their MIDI learn.
        fingerHold(inFirst(u"channelFader"_s));
        QTRY_COMPARE(openMenus(), QStringList{u"volumeKnobMenu"_s});
        closeMenus();
        fingerHold(inFirst(u"panKnob"_s));
        QTRY_COMPARE(openMenus(), QStringList{u"panKnobMenu"_s});
        closeMenus();
        QQuickItem* master = item(u"masterFader"_s);
        QVERIFY(master != nullptr && master->isVisible());
        fingerHold(master);
        QTRY_COMPARE(openMenus(), QStringList{u"masterKnobMenu"_s});
        closeMenus();

        // The mouse as ever: a slow left click on the other strip chooses it, no menu.
        QQuickItem* second = strip(1);
        QVERIFY(second != nullptr);
        const QPoint pressAt = second->mapToScene(QPointF(second->width() / 2, 14)).toPoint();
        QTest::mousePress(w, Qt::LeftButton, {}, pressAt);
        QTest::qWait(QGuiApplication::styleHints()->mousePressAndHoldInterval() + 400);
        QTest::mouseRelease(w, Qt::LeftButton, {}, pressAt);
        QTRY_COMPARE(doc.selectedChannel(), 1);
        QCOMPARE(openMenus(), QStringList{});
        settle();
    }

    // #120: a finger tap on a strip keeps its ✕ (a finger cannot hover) until
    // another strip is chosen; a second tap on it removes the channel. With
    // a mouse the ✕ shows only while over the strip, as before.
    void aFingerTapKeepsTheStripsRemoveButton()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano"_s));
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano 2"_s));
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        settle();
        const auto removeOf = [this](int channel) { return strip(channel)->findChild<QQuickItem*>(u"removeChannelButton"_s); };
        QVERIFY(removeOf(0) != nullptr);
        QTest::mouseMove(w, QPoint(1, w->height() - 2)); // (the mouse away from the strips)
        QTRY_VERIFY(!removeOf(0)->isVisible());
        // The mouse: shown over the strip, gone when it leaves, a click or not.
        QTest::mouseClick(w, Qt::LeftButton, {}, strip(0)->mapToScene(QPointF(strip(0)->width() / 2, 14)).toPoint());
        QTRY_VERIFY(removeOf(0)->isVisible());
        QTest::mouseMove(w, QPoint(1, w->height() - 2));
        QTRY_VERIFY(!removeOf(0)->isVisible());
        // A finger on the strip (its colour bar): kept after the tap.
        const auto tapStrip = [this, w](int channel) {
            const QPoint tap = strip(channel)->mapToScene(QPointF(strip(channel)->width() / 2, 14)).toPoint();
            QTest::touchEvent(w, m_finger).press(0, tap);
            QTest::touchEvent(w, m_finger).release(0, tap);
        };
        tapStrip(1);
        QTRY_COMPARE(doc.selectedChannel(), 1);
        QTest::qWait(100);
        QVERIFY(removeOf(1)->isVisible());
        QVERIFY(!removeOf(0)->isVisible());
        // Another strip chosen: gone from this one.
        doc.setSelectedChannel(0);
        QTRY_VERIFY(!removeOf(1)->isVisible());
        tapStrip(1);
        QTRY_VERIFY(removeOf(1)->isVisible());
        // The second tap, on the ✕: the channel goes.
        fingerTap(removeOf(1));
        QTRY_COMPARE(static_cast<int>(doc.currentPatch()->channels.size()), 1);
        settle();
    }

    // #120 on the chart: a finger held on a chord, a line, a section's title
    // or a note opens its own menu alone (as a right-click), never the
    // chord's box or the title's editing; a finger tap shows a note's ✕.
    void aFingerHeldOnTheChartOpensWhatARightClickDoes()
    {
        QObject* root = m_qml->rootObjects().value(0);
        QVERIFY(root->setProperty("editMixerOpen", false));
        QVERIFY(root->setProperty("editKeyboardOpen", false));
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.setSongChart(0, u"{comment: Intro}\n[Am] [C] [G]\n{comment: Verse}\n[F]Sing it [G]loud\n{comment: play softly}\n"_s));
        settle();
        QQuickWindow* w = window();
        QQuickItem* scene = w->contentItem();
        const auto held = [&](QQuickItem* target, std::optional<QPointF> where = std::nullopt) {
            QVERIFY(target != nullptr);
            scrollIntoView(target);
            settle();
            fingerHold(target, where);
        };
        held(findItem(scene, u"chartRowChord"_s));
        QTRY_COMPARE(openMenus(), QStringList{u"rowChordMenu"_s});
        QTest::qWait(100);
        QCOMPARE(openMenus(), QStringList{u"rowChordMenu"_s});
        closeMenus();
        const QList<QQuickItem*> lyricChords = findAll(scene, u"chartChordChip"_s);
        const auto shownChord = std::ranges::find_if(lyricChords, &QQuickItem::isVisible);
        QVERIFY(shownChord != lyricChords.end());
        held(*shownChord);
        QTRY_COMPARE(openMenus(), QStringList{u"lyricChordMenu"_s});
        QTest::qWait(100);
        QCOMPARE(openMenus(), QStringList{u"lyricChordMenu"_s});
        closeMenus();
        QQuickItem* row = findItem(scene, u"chartChordRow"_s);
        QVERIFY(row != nullptr);
        held(row->parentItem(), QPointF(8, row->parentItem()->height() / 2));
        QTRY_COMPARE(openMenus(), QStringList{u"lineMenu"_s});
        closeMenus();
        QQuickItem* title = findItem(scene, u"sectionTitle"_s);
        QTest::mouseMove(w, QPoint(w->width() - 2, w->height() - 2)); // (the mouse far away: a finger holds it)
        held(title);
        QTRY_COMPARE(openMenus(), QStringList{u"sectionMenu"_s});
        verifyMenuAt(title); // (at the finger, not where the mouse is)
        QVERIFY(findItem(scene, u"sectionTitleInput"_s) == nullptr || !findItem(scene, u"sectionTitleInput"_s)->isVisible());
        closeMenus();
        QQuickItem* note = findItem(scene, u"chartNote"_s);
        held(note);
        QTRY_COMPARE(openMenus(), QStringList{u"chartNoteMenu"_s});
        verifyMenuAt(note);
        closeMenus();
        // The note's ✕: no hover with a finger, so a tap shows it.
        QQuickItem* noteDelete = findItem(note, u"deleteNoteButton"_s);
        QVERIFY(noteDelete != nullptr);
        QTest::mouseMove(w, QPoint(1, w->height() - 2));
        QTRY_VERIFY(!noteDelete->isVisible());
        fingerTap(note);
        QTRY_VERIFY(noteDelete->isVisible());
        // A fingertip's room (the ✕ drawn small), on the note's own line: a
        // finger a little left of the ✕ still deletes it.
        QVERIFY2(noteDelete->width() >= 48, qPrintable(u"the delete button takes %1 wide"_s.arg(noteDelete->width())));
        QVERIFY(noteDelete->height() <= note->height());
        const QPoint nearX = noteDelete->mapToScene(QPointF(6, noteDelete->height() / 2)).toPoint();
        QTest::touchEvent(w, m_finger).press(0, nearX);
        QTest::qWait(30);
        QTest::touchEvent(w, m_finger).release(0, nearX);
        QTRY_VERIFY(findItem(scene, u"chartNote"_s) == nullptr);
        settle();
    }

    // #120 elsewhere: a finger held on a song in the setlist, a sound on the
    // panel, a plugin in the browser, a part of the flow or the click button
    // opens its menu, and does not also pick the song or the sound, or switch
    // the click.
    void aFingerHeldOnListsAndButtonsOpensTheirMenus()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addSong());
        QVERIFY(doc.addPatch(0));
        QVERIFY(doc.selectPatch(0, 0)); // (the first song, its first sound)
        QVERIFY(doc.setSongChart(0, u"{comment: Verse}\n[Am]a [F]b\n{comment: Chorus}\n[C]c [G]d\n"_s));
        window()->resize(1440, 1040); // (room for the panel, as a full-HD screen)
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        settle();
        QQuickItem* scene = w->contentItem();

        const QQuickItem* song = shown(u"setlistRow"_s).value(1);
        QVERIFY(song != nullptr);
        QTest::mouseMove(w, QPoint(w->width() - 2, w->height() - 2)); // (the mouse far away: a finger holds)
        fingerHold(song);
        QTRY_COMPARE(openMenus(), QStringList{u"setlistRowMenu"_s});
        verifyMenuAt(song);
        QCOMPARE(doc.cursor().song, 0); // (nothing picked by the finger's release)
        QCOMPARE(doc.cursor().patch, 0);
        closeMenus();
        // Then the mouse clicks the same song: picked (the hold was that press only).
        QTest::mouseClick(w, Qt::LeftButton, {}, song->mapToScene(QPointF(song->width() / 2, song->height() / 2)).toPoint());
        QTRY_COMPARE(doc.cursor().song, 1);
        QVERIFY(doc.selectPatch(0, 0)); // (back, for what follows)
        settle();

        QQuickItem* sound = item(u"panelSound1"_s);
        QVERIFY(sound != nullptr && sound->isVisible());
        fingerHold(sound);
        QTRY_COMPARE(openMenus(), QStringList{u"panelButtonMenu"_s});
        QCOMPARE(doc.cursor().patch, 0);
        closeMenus();

        auto* sideTabs = m_qml->rootObjects().value(0)->findChild<QObject*>(u"sidePanelTabs"_s);
        QVERIFY(sideTabs != nullptr);
        QVERIFY(sideTabs->setProperty("currentIndex", 1)); // (the Instruments tab)
        settle();
        const QQuickItem* plugin = shownOne(u"cardName"_s);
        QVERIFY(plugin != nullptr);
        QTest::mouseMove(w, QPoint(w->width() - 2, w->height() - 2));
        fingerHold(plugin);
        QTRY_COMPARE(openMenus(), QStringList{u"pluginCardMenu"_s});
        verifyMenuAt(plugin);
        closeMenus();
        QVERIFY(sideTabs->setProperty("currentIndex", 0));
        settle();

        QQuickItem* part = findAll(findItem(scene, u"flowBar"_s), u"flowPart"_s).value(1);
        QVERIFY(part != nullptr && part->isVisible());
        fingerHold(part);
        QTRY_COMPARE(openMenus(), QStringList{u"flowPartMenu"_s});
        closeMenus();

        const bool clickWasOn = m_engine->clickOn();
        QQuickItem* clickButton = item(u"clickButton"_s);
        fingerHold(clickButton);
        QTRY_COMPARE(openMenus(), QStringList{u"clickMenu"_s});
        QCOMPARE(m_engine->clickOn(), clickWasOn);
        closeMenus();
        settle();
        // A mouse's slow click is still a click (the hold is a finger's), even right after a finger's hold.
        const QPoint middle = clickButton->mapToScene(QPointF(clickButton->width() / 2, clickButton->height() / 2)).toPoint();
        QTest::mousePress(w, Qt::LeftButton, {}, middle);
        QTest::qWait(QGuiApplication::styleHints()->mousePressAndHoldInterval() + 400);
        QTest::mouseRelease(w, Qt::LeftButton, {}, middle);
        QTRY_COMPARE(m_engine->clickOn(), !clickWasOn);
        QVERIFY(openMenus().isEmpty());
        click(u"clickButton"_s); // (back as it was)
        QTRY_COMPARE(m_engine->clickOn(), clickWasOn);
        settle();
    }

    // #128: while a plugin's own window is shown (a native window, above all
    // the app draws in its window), a menu opens as a window of its own, so
    // nothing of it is behind the plugin; with none shown, inside the app's
    // window as ever (as the videos and pictures take it).
    void aMenuOpensAboveAPluginsWindow()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano"_s));
        QQuickWindow* w = window();
        w->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w));
        settle();
        // The strip's menu opened (a right-click): the window it is drawn in.
        const auto openIn = [&](QQuickWindow*& in) {
            in = nullptr;
            QQuickItem* first = strip(0);
            QTest::mouseClick(w, Qt::RightButton, {}, first->mapToScene(QPointF(first->width() / 2, 14)).toPoint());
            QTRY_COMPARE_WITH_TIMEOUT(openMenus(), QStringList{u"channelMenu"_s}, 3000);
            for (QObject* menu : first->findChildren<QObject*>()) {
                if (!menu->inherits("QQuickMenu") || !menu->property("visible").toBool()) continue;
                auto* content = qobject_cast<QQuickItem*>(menu->property("contentItem").value<QObject*>());
                if (content != nullptr) in = content->window();
            }
            closeMenus();
        };
        QQuickWindow* in = nullptr;
        openIn(in);
        if (QTest::currentTestFailed()) return;
        QCOMPARE(in, w); // (no plugin's window: in the app's own)
        const QObject shownPlugin;
        ui::PluginWindows::instance()->setShown(&shownPlugin, true);
        // (The one QML reads: told by C++, never one of its own.)
        QCOMPARE(m_qml->singletonInstance<ui::PluginWindows*>("GigChain.Ui", "PluginWindows"), ui::PluginWindows::instance());
        openIn(in);
        ui::PluginWindows::instance()->setShown(&shownPlugin, false);
        if (QTest::currentTestFailed()) return;
        QVERIFY(in != nullptr);
        QVERIFY2(in != w, "the menu opened inside the app's window, under the plugin's");
        openIn(in);
        if (QTest::currentTestFailed()) return;
        QCOMPARE(in, w);
        settle();
    }

    // #129: while a divider is held, the plugin's window (a native window: a
    // finger dragged over it is lost to it) is hidden, as for a dialog; let go,
    // it is back. Both dividers it sits between: the mixer's and the side panel's.
    void aDividerHeldHidesThePluginsWindow()
    {
        ui::DocumentController& doc = m_session->document();
        QVERIFY(doc.addChannel(u"demo.piano"_s, u"Piano"_s));
        QQuickWindow* w = window();
        auto* tabs = w->findChild<QObject*>(u"mainTabs"_s);
        QVERIFY(tabs != nullptr && tabs->setProperty("currentIndex", 1)); // the Instrument tab (its plugin shown)
        settle();
        QQuickItem* host = item(u"pluginEditorHost"_s);
        QVERIFY(host != nullptr);
        QQuickItem* area = item(u"mainArea"_s);
        QQuickItem* side = item(u"sidePanel"_s);
        QVERIFY(area != nullptr && side != nullptr && side->isVisible());
        const QPoint mixerDivider = area->mapToScene(QPointF(area->width() / 2, area->height() + 4)).toPoint();
        const QPoint sideDivider = side->mapToScene(QPointF(side->width() + 4, side->height() / 2)).toPoint();
        for (const QPoint divider : {mixerDivider, sideDivider}) {
            QVERIFY(!host->property("suspended").toBool());
            QTest::touchEvent(w, m_finger).press(0, divider);
            QTest::touchEvent(w, m_finger).move(0, divider + QPoint(12, 12));
            QTest::touchEvent(w, m_finger).move(0, divider + QPoint(30, 30));
            QTRY_VERIFY2(host->property("suspended").toBool(), qPrintable(u"held at %1,%2: the plugin's window still shown"_s.arg(divider.x()).arg(divider.y())));
            QTest::touchEvent(w, m_finger).release(0, divider + QPoint(30, 30));
            QTRY_VERIFY(!host->property("suspended").toBool());
        }
        QVERIFY(tabs->setProperty("currentIndex", 0));
        settle();
    }

    // #130: a divider is caught by a finger beside it, not only on its thin
    // grip (drawn as ever, its room in the layout as ever); the window's own
    // buttons each answer across the bar's height and the room between them.
    void dividersAndWindowButtonsAreBigEnoughForAFinger()
    {
        QQuickWindow* w = window();
        settle();
        QQuickItem* area = item(u"mainArea"_s);
        QVERIFY(area != nullptr);
        const double before = area->height();
        // 6 px under the 9 px grip: in the mixer's empty margin, a fingertip's miss.
        const QPoint miss = area->mapToScene(QPointF(area->width() / 2, area->height() + 9 + 6)).toPoint();
        QTest::touchEvent(w, m_finger).press(0, miss);
        for (int step = 1; step <= 6; ++step) QTest::touchEvent(w, m_finger).move(0, miss - QPoint(0, step * 10));
        QTest::touchEvent(w, m_finger).release(0, miss - QPoint(0, 60));
        QTRY_VERIFY2(area->height() < before - 40, qPrintable(u"the area is %1 high, was %2: the divider was not caught"_s.arg(area->height()).arg(before)));
        const QList<QQuickItem*> grips = findAll(w->contentItem(), u"splitGrip"_s);
        QVERIFY(!grips.isEmpty());
        for (const QQuickItem* grip : grips) QVERIFY(grip->width() <= 9 || grip->height() <= 9); // (drawn as thin as ever)

        // The window's buttons: each answers a fingertip (Theme.touchTarget high,
        // the room up to its neighbours wide), none over another.
        QRectF previous;
        for (const QString& name : {u"windowMinimise"_s, u"windowZoom"_s, u"windowClose"_s}) {
            QQuickItem* light = item(name);
            QVERIFY(light != nullptr && light->isVisible());
            QCOMPARE(light->width(), 13.0); // (drawn as ever)
            auto* reach = light->findChild<QQuickItem*>(u"lightReach"_s);
            QVERIFY2(reach != nullptr, qPrintable(name));
            const QRectF r = reach->mapRectToScene(QRectF(0, 0, reach->width(), reach->height()));
            QVERIFY2(r.height() >= 44 && r.width() >= 26, qPrintable(u"%1 answers %2x%3"_s.arg(name).arg(r.width()).arg(r.height())));
            QVERIFY2(!r.intersects(previous), qPrintable(name + u" overlaps its neighbour"_s));
            previous = r;
        }
    }
};

QTEST_MAIN(TestQmlSmoke)
#include "tst_qml_smoke.moc"
