// AI control in the app (AiControl): off until ticked, Allow / Deny, tokens,
// levels, the live rules, the tools against a real DocumentController, and
// the socket's refusals.
#include "AiControl.h"
#include "DocumentController.h"
#include "SettingsController.h"
#include "SpyEngine.h"

#include "McpWire.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using namespace gigchain;
using namespace gigchain::ui;
using namespace Qt::StringLiterals;

namespace {

// An AI app's end of the socket: one request, its answer.
class Peer
{
public:
    explicit Peer(const QString& name)
    {
        m_socket.connectToServer(name);
        m_socket.waitForConnected(2000);
    }
    [[nodiscard]] bool connected() const { return m_socket.state() == QLocalSocket::ConnectedState; }
    void sendRaw(const QByteArray& line)
    {
        m_socket.write(line);
        m_socket.flush();
    }
    void send(const QJsonObject& request) { sendRaw(mcp::lineOf(request)); }
    // The next answer (the event loop runs the app's side meanwhile); empty after 3 s.
    QJsonObject next()
    {
        QElapsedTimer waited;
        waited.start();
        while (!m_socket.canReadLine() && waited.elapsed() < 3000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            m_socket.waitForReadyRead(20);
        }
        if (!m_socket.canReadLine()) return {};
        return QJsonDocument::fromJson(m_socket.readLine()).object();
    }
    bool waitClosed()
    {
        QElapsedTimer waited;
        waited.start();
        while (m_socket.state() != QLocalSocket::UnconnectedState && waited.elapsed() < 3000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (m_socket.state() != QLocalSocket::UnconnectedState) m_socket.waitForDisconnected(20);
        }
        return !connected();
    }

private:
    QLocalSocket m_socket;
};

} // namespace

class TestAiControl : public QObject
{
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<QSettings> m_settings;
    std::unique_ptr<test::SpyEngine> m_engine;
    std::unique_ptr<DocumentController> m_doc;
    std::unique_ptr<AiControl> m_ai;
    bool m_live = false;
    QString m_socketName;
    int m_run = 0;

    QJsonObject call(const QString& tool, const QJsonObject& arguments, QString& error, mcp::Level level = mcp::Level::Change)
    {
        error.clear();
        return m_ai->call(tool, arguments, level, u"Test AI"_s, error);
    }
    AiControl::Context contextFor(const QString& socketName)
    {
        return AiControl::Context{.engine = m_engine.get(),
                                  .document = m_doc.get(),
                                  .status = nullptr,
                                  .channels = nullptr,
                                  .settings = m_settings.get(),
                                  .socketName = socketName,
                                  .bridgePath = u"C:/Apps/Keys/KeysMcp.exe"_s,
                                  .live = [this] { return m_live; }};
    }
    // Let in at `level` through the socket: the token.
    QString letIn(Peer& peer, int level)
    {
        QSignalSpy asking(m_ai.get(), &AiControl::askingChanged);
        peer.send({{u"id"_s, 1}, {u"op"_s, u"pair"_s}, {u"name"_s, u"Claude Desktop"_s}, {u"key"_s, u"claude-ai"_s}});
        if (!asking.wait(2000)) return {};
        if (m_ai->askingName() != u"Claude Desktop"_s) return {};
        m_ai->allow(level);
        const QJsonObject answer = peer.next();
        return answer.value(u"result"_s).toObject().value(u"token"_s).toString();
    }

private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        m_settings = std::make_unique<QSettings>(m_dir->filePath(u"settings.ini"_s), QSettings::IniFormat);
        m_engine = std::make_unique<test::SpyEngine>();
        m_doc = std::make_unique<DocumentController>(*m_engine, *m_settings);
        m_doc->newSetlist();
        QVERIFY(m_doc->addSong());
        QVERIFY(m_doc->addChannel(u"spy/Piano.vst3"_s, u"Piano"_s));
        QVERIFY(m_doc->addChannel(u"spy/Pad.vst3"_s, u"Pad"_s));
        m_live = false;
        m_socketName = u"gck-ai-test-%1-%2"_s.arg(QCoreApplication::applicationPid()).arg(++m_run);
        m_ai = std::make_unique<AiControl>(contextFor(m_socketName));
    }

    void cleanup()
    {
        m_ai.reset();
        m_doc.reset();
    }

    void theServerIsOffUnlessTicked()
    {
        QVERIFY(!SettingsController::mcpServer(*m_settings));
        QVERIFY(!m_ai->enabled());
        Peer peer(m_socketName);
        QVERIFY(!peer.connected()); // nothing listens
        m_ai->setEnabled(true);
        QVERIFY(m_ai->enabled());
        QVERIFY(m_ai->problem().isEmpty());
        Peer now(m_socketName);
        QVERIFY(now.connected());
    }

    void allowGivesATokenWhoseHashAloneIsKept()
    {
        m_ai->setEnabled(true);
        Peer peer(m_socketName);
        const QString token = letIn(peer, 2);
        QCOMPARE(token.size(), 64);
        QCOMPARE(m_ai->clients().size(), 1);
        m_settings->sync();
        QByteArray saved;
        {
            QFile file(m_dir->filePath(u"settings.ini"_s));
            QVERIFY(file.open(QIODevice::ReadOnly));
            saved = file.readAll();
        } // (closed: the app saves it again below)
        QVERIFY(!saved.contains(token.toLatin1()));
        QVERIFY(saved.contains(mcp::tokenHash(token)));

        // Let in: its calls are answered.
        peer.send({{u"id"_s, 2}, {u"op"_s, u"call"_s}, {u"tool"_s, u"get_status"_s}, {u"args"_s, QJsonObject{}}});
        const QJsonObject status = peer.next();
        QVERIFY(status.value(u"ok"_s).toBool());
        QCOMPARE(status.value(u"result"_s).toObject().value(u"app"_s).toString().isEmpty(), false);

        // Next time (another run of the bridge): hello with the token.
        Peer again(m_socketName);
        again.send({{u"id"_s, 1}, {u"op"_s, u"hello"_s}, {u"token"_s, token}});
        QVERIFY(again.next().value(u"ok"_s).toBool());
        Peer wrong(m_socketName);
        wrong.send({{u"id"_s, 1}, {u"op"_s, u"hello"_s}, {u"token"_s, mcp::makeToken()}});
        QCOMPARE(wrong.next().value(u"code"_s).toString(), u"unknown_token"_s);
    }

    void nothingGetsInWithoutAllow()
    {
        m_ai->setEnabled(true);
        Peer peer(m_socketName);
        peer.send({{u"id"_s, 1}, {u"op"_s, u"call"_s}, {u"tool"_s, u"get_status"_s}});
        QCOMPARE(peer.next().value(u"code"_s).toString(), u"not_in"_s);

        QSignalSpy asking(m_ai.get(), &AiControl::askingChanged);
        peer.send({{u"id"_s, 2}, {u"op"_s, u"pair"_s}, {u"name"_s, u"Sneaky"_s}});
        QVERIFY(asking.wait(2000));
        Peer second(m_socketName); // one asks at a time
        second.send({{u"id"_s, 1}, {u"op"_s, u"pair"_s}, {u"name"_s, u"Other"_s}});
        QCOMPARE(second.next().value(u"code"_s).toString(), u"busy"_s);
        m_ai->deny();
        QCOMPARE(peer.next().value(u"code"_s).toString(), u"denied"_s);
        QVERIFY(m_ai->clients().isEmpty());
        // Denied: it may not ask again at once (no prompt flood).
        peer.send({{u"id"_s, 3}, {u"op"_s, u"pair"_s}, {u"name"_s, u"Sneaky"_s}});
        QCOMPARE(peer.next().value(u"code"_s).toString(), u"denied"_s);
        QVERIFY(m_ai->askingName().isEmpty());
    }

    void httpIsRefusedAndTheConnectionClosed()
    {
        m_ai->setEnabled(true);
        Peer peer(m_socketName);
        QTest::ignoreMessage(QtWarningMsg, "AI control: an HTTP request came to the MCP server: refused, connection closed");
        peer.sendRaw("POST /mcp HTTP/1.1\r\n");
        QCOMPARE(peer.next().value(u"ok"_s).toBool(true), false);
        QVERIFY(peer.waitClosed());
    }

    void theLevelSaysWhatItMayDo()
    {
        QString error;
        call(u"get_sound"_s, {}, error, mcp::Level::Watch);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        call(u"set_channel_volume"_s, {{u"channel"_s, 1}, {u"volume_db"_s, -3}}, error, mcp::Level::Watch);
        QVERIFY(error.contains(u"watch"_s));
        call(u"set_channel_volume"_s, {{u"channel"_s, 1}, {u"volume_db"_s, -3}}, error, mcp::Level::Suggest);
        QVERIFY(!error.isEmpty());
        QCOMPARE(m_doc->currentPatch()->channels.at(0).volumeDb, 0.0);
        call(u"suggest"_s, {{u"reason"_s, u"The piano is loud"_s}, {u"changes"_s, QJsonArray{QJsonObject{{u"tool"_s, u"set_channel_volume"_s}, {u"arguments"_s, QJsonObject{{u"channel"_s, 1}, {u"volume_db"_s, -3}}}}}}},
             error, mcp::Level::Suggest);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(m_ai->suggestions().size(), 1);
        QCOMPARE(m_doc->currentPatch()->channels.at(0).volumeDb, 0.0); // nothing until Apply
        m_ai->applySuggestion(m_ai->suggestions().at(0).toMap().value(u"id"_s).toInt());
        QCOMPARE(m_doc->currentPatch()->channels.at(0).volumeDb, -3.0);
        QVERIFY(m_ai->suggestions().isEmpty());
    }

    void changesAreRealAndUndoable()
    {
        QString error;
        const QJsonObject result = call(u"set_channel_volume"_s, {{u"channel"_s, 2}, {u"volume_db"_s, -8.5}}, error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(result.value(u"volume_db"_s).toDouble(), -8.5);
        QCOMPARE(m_doc->currentPatch()->channels.at(1).volumeDb, -8.5);
        QCOMPARE(m_engine->volumes[m_doc->currentPatch()->channels.at(1).id.value()], -8.5);
        QVERIFY(m_doc->undo());
        QCOMPARE(m_doc->currentPatch()->channels.at(1).volumeDb, 0.0);

        call(u"add_effect"_s, {{u"channel"_s, 1}, {u"plugin_id"_s, u"spy/Reverb.vst3"_s}}, error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(m_doc->currentPatch()->channels.at(0).effects.size(), std::size_t{1});
        call(u"add_effect"_s, {{u"channel"_s, 1}, {u"plugin_id"_s, u"spy/Piano.vst3"_s}}, error);
        QVERIFY(error.contains(u"instrument"_s));
        call(u"add_song"_s, {{u"name"_s, u"Encore"_s}}, error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(m_doc->setlist().songs.back().name, u"Encore"_s);
        QVERIFY(!m_ai->activity().isEmpty());
    }

    void badArgumentsAreRefusedWithTheReason()
    {
        QString error;
        call(u"set_channel_volume"_s, {{u"channel"_s, 0}, {u"volume_db"_s, -3}}, error);
        QVERIFY(error.contains(u"channel"_s));
        call(u"set_channel_volume"_s, {{u"channel"_s, 9}, {u"volume_db"_s, -3}}, error);
        QVERIFY(error.contains(u"from 1 to 2"_s));
        call(u"set_channel_volume"_s, {{u"channel"_s, 1}, {u"volume_db"_s, 40}}, error);
        QVERIFY(error.contains(u"volume_db"_s));
        call(u"set_channel_volume"_s, {{u"channel"_s, 1.5}, {u"volume_db"_s, -3}}, error);
        QVERIFY(!error.isEmpty());
        call(u"set_channel_pan"_s, {{u"channel"_s, 1}, {u"pan"_s, u"left"_s}}, error);
        QVERIFY(!error.isEmpty());
        call(u"no_such_tool"_s, {}, error);
        QVERIFY(!error.isEmpty());
        QCOMPARE(m_doc->currentPatch()->channels.at(0).volumeDb, 0.0);
    }

    void liveOnlySmallMovesAndNothingThatSwitches()
    {
        m_live = true;
        QString error;
        call(u"set_channel_volume"_s, {{u"channel"_s, 1}, {u"volume_db"_s, -10}}, error);
        QVERIFY(error.contains(u"at most 6"_s));
        QCOMPARE(m_doc->currentPatch()->channels.at(0).volumeDb, 0.0);
        call(u"set_channel_volume"_s, {{u"channel"_s, 1}, {u"volume_db"_s, -6}}, error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(m_doc->currentPatch()->channels.at(0).volumeDb, -6.0);
        call(u"set_channel_pan"_s, {{u"channel"_s, 1}, {u"pan"_s, 0.4}}, error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        // A third change in the same second: refused (no walking a fader down in a burst).
        call(u"set_channel_pan"_s, {{u"channel"_s, 1}, {u"pan"_s, 0.5}}, error);
        QVERIFY(error.contains(u"changes a second"_s));

        for (const auto& [tool, arguments] :
             std::vector<std::pair<QString, QJsonObject>>{{u"select_sound"_s, {{u"song"_s, 1}}},
                                                          {u"add_effect"_s, {{u"channel"_s, 1}, {u"plugin_id"_s, u"spy/Reverb.vst3"_s}}},
                                                          {u"remove_channel"_s, {{u"channel"_s, 2}}},
                                                          {u"set_channel_mute"_s, {{u"channel"_s, 1}, {u"mute"_s, true}}},
                                                          {u"undo"_s, {}}}) {
            call(tool, arguments, error);
            QVERIFY2(error.contains(u"Not while a song is playing"_s), qPrintable(tool));
        }
        QCOMPARE(m_doc->currentPatch()->channels.size(), std::size_t{2});
        QVERIFY(!m_doc->currentPatch()->channels.at(0).mute);
        // A knob whose value cannot be read cannot be kept small: refused live.
        call(u"set_plugin_parameter"_s, {{u"channel"_s, 1}, {u"parameter"_s, 7}, {u"value"_s, 0.5}}, error);
        QVERIFY(error.contains(u"cannot be read"_s));
    }

    void stopAllCutsEveryoneOff()
    {
        m_ai->setEnabled(true);
        Peer peer(m_socketName);
        QVERIFY(!letIn(peer, 2).isEmpty());
        QCOMPARE(m_ai->connectedCount(), 1);
        QSignalSpy stopped(m_ai.get(), &AiControl::stoppedAll);
        QTest::ignoreMessage(QtWarningMsg, "AI control: Stop all AI pressed: every AI cut off, the MCP server off");
        m_ai->stopAll();
        QCOMPARE(stopped.size(), 1);
        QVERIFY(!m_ai->enabled());
        QVERIFY(peer.waitClosed());
        Peer later(m_socketName);
        QVERIFY(!later.connected());
    }

    void aRemovedAiMustAskAgain()
    {
        m_ai->setEnabled(true);
        Peer peer(m_socketName);
        const QString token = letIn(peer, 0);
        m_ai->removeClient(u"claude-ai"_s);
        QVERIFY(peer.waitClosed());
        Peer again(m_socketName);
        again.send({{u"id"_s, 1}, {u"op"_s, u"hello"_s}, {u"token"_s, token}});
        QCOMPARE(again.next().value(u"code"_s).toString(), u"unknown_token"_s);
    }

    // A program of another user is refused at once, said why, and closed.
    void aProgramOfAnotherUserIsNotAnswered()
    {
        AiControl::Context context = contextFor(m_socketName);
        context.peerCheck = [](const QLocalSocket&, mcp::PeerEnd other, QString& why) {
            if (other != mcp::PeerEnd::Client) return true;
            why = u"The program at the other end runs as another user"_s;
            return false;
        };
        m_ai = std::make_unique<AiControl>(std::move(context));
        m_ai->setEnabled(true);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"AI control: a connection refused: .*another user"_s));
        Peer peer(m_socketName);
        peer.send({{u"id"_s, 1}, {u"op"_s, u"pair"_s}, {u"name"_s, u"Claude Desktop"_s}});
        QCOMPARE(peer.next().value(u"code"_s).toString(), u"not_this_user"_s);
        QVERIFY(peer.waitClosed());
        QVERIFY(m_ai->askingName().isEmpty());
    }

    // The calls an AI may make are counted per AI, however many connections
    // it opens; hellos and asks on one connection are counted too.
    void theRateCountsPerAiNotPerConnection()
    {
        m_ai->setEnabled(true);
        Peer first(m_socketName);
        const QString token = letIn(first, 0);
        QVERIFY(!token.isEmpty());
        Peer second(m_socketName);
        second.send({{u"id"_s, 1}, {u"op"_s, u"hello"_s}, {u"token"_s, token}});
        QVERIFY(second.next().value(u"ok"_s).toBool());
        for (int i = 0; i < AiControl::kMaxCalls; ++i) {
            first.send({{u"id"_s, 10 + i}, {u"op"_s, u"call"_s}, {u"tool"_s, u"get_status"_s}, {u"args"_s, QJsonObject{}}});
            QVERIFY(first.next().value(u"ok"_s).toBool());
        }
        second.send({{u"id"_s, 2}, {u"op"_s, u"call"_s}, {u"tool"_s, u"get_status"_s}, {u"args"_s, QJsonObject{}}});
        QCOMPARE(second.next().value(u"code"_s).toString(), u"rate"_s);

        Peer guesser(m_socketName);
        for (int i = 0; i < AiControl::kMaxHellos; ++i) {
            guesser.send({{u"id"_s, i}, {u"op"_s, u"hello"_s}, {u"token"_s, mcp::makeToken()}});
            QCOMPARE(guesser.next().value(u"code"_s).toString(), u"unknown_token"_s);
        }
        guesser.send({{u"id"_s, 99}, {u"op"_s, u"hello"_s}, {u"token"_s, mcp::makeToken()}});
        QCOMPARE(guesser.next().value(u"code"_s).toString(), u"rate"_s);
    }

    // A connection that never says who it is does not hold a place for ever;
    // one let in, or asking, stays.
    void aSilentConnectionIsClosed()
    {
        AiControl::Context context = contextFor(m_socketName);
        context.helloTimeoutMs = 300;
        m_ai = std::make_unique<AiControl>(std::move(context));
        m_ai->setEnabled(true);
        Peer in(m_socketName);
        QVERIFY(!letIn(in, 0).isEmpty());
        Peer asking(m_socketName);
        QSignalSpy asked(m_ai.get(), &AiControl::askingChanged);
        asking.send({{u"id"_s, 1}, {u"op"_s, u"pair"_s}, {u"name"_s, u"Cursor"_s}});
        QVERIFY(asked.wait(2000));
        Peer silent(m_socketName);
        QVERIFY(silent.waitClosed());
        QTest::qWait(400);
        QVERIFY(in.connected());
        QVERIFY(asking.connected());
        QCOMPARE(m_ai->askingName(), u"Cursor"_s);
    }

    // After a Deny, no AI app asks again for a while, whatever name it gives
    // (no flood of prompts on stage).
    void aDenyQuietsEveryAsker()
    {
        m_ai->setEnabled(true);
        Peer first(m_socketName);
        QSignalSpy asking(m_ai.get(), &AiControl::askingChanged);
        first.send({{u"id"_s, 1}, {u"op"_s, u"pair"_s}, {u"name"_s, u"One"_s}});
        QVERIFY(asking.wait(2000));
        m_ai->deny();
        QCOMPARE(first.next().value(u"code"_s).toString(), u"denied"_s);
        Peer renamed(m_socketName);
        renamed.send({{u"id"_s, 1}, {u"op"_s, u"pair"_s}, {u"name"_s, u"Two"_s}});
        QCOMPARE(renamed.next().value(u"code"_s).toString(), u"denied"_s);
        QVERIFY(m_ai->askingName().isEmpty());
    }

    // An AI connected now cannot be asked for again under its name (taking
    // its place and its token).
    void aConnectedAisNameCannotBeTaken()
    {
        m_ai->setEnabled(true);
        Peer real(m_socketName);
        QVERIFY(!letIn(real, 2).isEmpty());
        Peer copy(m_socketName);
        copy.send({{u"id"_s, 1}, {u"op"_s, u"pair"_s}, {u"name"_s, u"Claude Desktop"_s}, {u"key"_s, u"claude-ai"_s}});
        QCOMPARE(copy.next().value(u"code"_s).toString(), u"in_use"_s);
        QVERIFY(m_ai->askingName().isEmpty());
    }

    // A suggestion applied stops at the first change that cannot be made,
    // and says so; the changes after it are not made.
    void aSuggestionStopsAtTheFirstFailure()
    {
        QString error;
        call(u"suggest"_s,
             {{u"reason"_s, u"Balance"_s},
              {u"changes"_s, QJsonArray{QJsonObject{{u"tool"_s, u"set_channel_volume"_s}, {u"arguments"_s, QJsonObject{{u"channel"_s, 9}, {u"volume_db"_s, -3}}}},
                                         QJsonObject{{u"tool"_s, u"set_channel_volume"_s}, {u"arguments"_s, QJsonObject{{u"channel"_s, 1}, {u"volume_db"_s, -3}}}}}}},
             error, mcp::Level::Suggest);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        m_ai->applySuggestion(m_ai->suggestions().at(0).toMap().value(u"id"_s).toInt());
        QCOMPARE(m_doc->currentPatch()->channels.at(0).volumeDb, 0.0);
        const QVariantMap latest = m_ai->activity().at(0).toMap();
        QVERIFY2(latest.value(u"text"_s).toString().contains(u"stopped"_s), qPrintable(latest.value(u"text"_s).toString()));
        QVERIFY(!latest.value(u"ok"_s).toBool());
    }

    void theSetupNamesTheBridge()
    {
        const QJsonObject setup = QJsonDocument::fromJson(m_ai->setupJson().toUtf8()).object();
        const QJsonObject servers = setup.value(u"mcpServers"_s).toObject();
        QCOMPARE(servers.size(), 1);
        QVERIFY(servers.begin().value().toObject().value(u"command"_s).toString().endsWith(u"KeysMcp.exe"_s));
    }
};

QTEST_MAIN(TestAiControl)
#include "tst_ai_control.moc"
