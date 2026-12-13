// The real bridge program end to end: an AI app's MCP on its stdin/stdout,
// the app's AI control (a real AiControl and DocumentController) on the other
// side. Let in once, its token kept; the next run gets straight in.
#include "AiControl.h"
#include "DocumentController.h"
#include "SpyEngine.h"

#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using namespace gigchain;
using namespace gigchain::ui;
using namespace Qt::StringLiterals;

class TestMcpBridge : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    std::unique_ptr<QSettings> m_settings;
    std::unique_ptr<test::SpyEngine> m_engine;
    std::unique_ptr<DocumentController> m_doc;
    std::unique_ptr<AiControl> m_ai;
    QString m_socketName;
    int m_nextId = 1;

    [[nodiscard]] QString tokens() const { return m_dir.filePath(u"tokens"_s); }

    void start(QProcess& bridge)
    {
        bridge.setProgram(QStringLiteral(GCK_MCP_BRIDGE));
        bridge.setArguments({u"--socket"_s, m_socketName, u"--tokens"_s, tokens()});
        bridge.setProcessChannelMode(QProcess::SeparateChannels);
        bridge.start();
        QVERIFY2(bridge.waitForStarted(5000), qPrintable(bridge.errorString()));
    }
    // One JSON-RPC request; its answer (the app's side runs meanwhile).
    QJsonObject request(QProcess& bridge, const QString& method, const QJsonObject& params = {})
    {
        const int id = m_nextId++;
        bridge.write(QJsonDocument(QJsonObject{{u"jsonrpc"_s, u"2.0"_s}, {u"id"_s, id}, {u"method"_s, method}, {u"params"_s, params}})
                         .toJson(QJsonDocument::Compact)
                     + '\n');
        QElapsedTimer waited;
        waited.start();
        while (waited.elapsed() < 10'000) {
            while (bridge.canReadLine()) {
                const QJsonObject answer = QJsonDocument::fromJson(bridge.readLine()).object();
                if (answer.value(u"id"_s).toInt() == id) return answer;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            bridge.waitForReadyRead(20);
        }
        qWarning().noquote() << "No answer to" << method << "; stderr:" << bridge.readAllStandardError();
        return {};
    }
    QJsonObject callTool(QProcess& bridge, const QString& tool, const QJsonObject& arguments = {})
    {
        return request(bridge, u"tools/call"_s, {{u"name"_s, tool}, {u"arguments"_s, arguments}}).value(u"result"_s).toObject();
    }
    static QString textOf(const QJsonObject& result)
    {
        return result.value(u"content"_s).toArray().at(0).toObject().value(u"text"_s).toString();
    }
    static void stop(QProcess& bridge)
    {
        bridge.closeWriteChannel(); // (as an AI app ends it: stdin closed)
        if (!bridge.waitForFinished(5000)) bridge.kill();
    }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(m_dir.isValid());
        m_settings = std::make_unique<QSettings>(m_dir.filePath(u"settings.ini"_s), QSettings::IniFormat);
        m_engine = std::make_unique<test::SpyEngine>();
        m_doc = std::make_unique<DocumentController>(*m_engine, *m_settings);
        m_doc->newSetlist();
        QVERIFY(m_doc->addSong());
        QVERIFY(m_doc->addChannel(u"spy/Piano.vst3"_s, u"Piano"_s));
        m_socketName = u"gck-mcp-bridge-test-%1"_s.arg(QCoreApplication::applicationPid());
        m_ai = std::make_unique<AiControl>(AiControl::Context{.engine = m_engine.get(),
                                                              .document = m_doc.get(),
                                                              .status = nullptr,
                                                              .channels = nullptr,
                                                              .settings = m_settings.get(),
                                                              .socketName = m_socketName,
                                                              .bridgePath = QStringLiteral(GCK_MCP_BRIDGE),
                                                              .live = [] { return false; }});
    }

    void cleanupTestCase()
    {
        m_ai.reset();
        m_doc.reset();
    }

    void withTheServerOffItSaysSo()
    {
        QProcess bridge;
        start(bridge);
        const QJsonObject init = request(bridge, u"initialize"_s, {{u"protocolVersion"_s, u"2025-06-18"_s}, {u"clientInfo"_s, QJsonObject{{u"name"_s, u"Test AI"_s}}}});
        QCOMPARE(init.value(u"result"_s).toObject().value(u"protocolVersion"_s).toString(), u"2025-06-18"_s);
        // The tools are listed with the app closed or off (an AI app reads them once, at its start).
        QVERIFY(request(bridge, u"tools/list"_s).value(u"result"_s).toObject().value(u"tools"_s).toArray().size() > 20);
        const QJsonObject status = callTool(bridge, u"get_status"_s);
        QVERIFY(status.value(u"isError"_s).toBool());
        QVERIFY2(textOf(status).contains(u"Enable MCP server"_s), qPrintable(textOf(status)));
        stop(bridge);
    }

    void letInOnceThenStraightIn()
    {
        m_ai->setEnabled(true);
        {
            QProcess bridge;
            start(bridge);
            request(bridge, u"initialize"_s, {{u"protocolVersion"_s, u"2025-06-18"_s}, {u"clientInfo"_s, QJsonObject{{u"name"_s, u"test-ai"_s}, {u"title"_s, u"Test AI"_s}}}});
            QSignalSpy asking(m_ai.get(), &AiControl::askingChanged);
            const QJsonObject waiting = callTool(bridge, u"get_status"_s);
            QVERIFY(waiting.value(u"isError"_s).toBool());
            QVERIFY2(textOf(waiting).contains(u"press Allow"_s), qPrintable(textOf(waiting)));
            QTRY_COMPARE(m_ai->askingName(), u"Test AI"_s);
            m_ai->allow(2);
            QTRY_VERIFY(QFile::exists(QDir(tokens()).filePath(u"test-ai.token"_s)));

            const QJsonObject status = callTool(bridge, u"get_status"_s);
            QVERIFY2(!status.value(u"isError"_s).toBool(), qPrintable(textOf(status)));
            QCOMPARE(status.value(u"structuredContent"_s).toObject().value(u"songs"_s).toInt(), 1);

            const QJsonObject set = callTool(bridge, u"set_channel_volume"_s, {{u"channel"_s, 1}, {u"volume_db"_s, -4.5}});
            QVERIFY2(!set.value(u"isError"_s).toBool(), qPrintable(textOf(set)));
            QCOMPARE(m_doc->currentPatch()->channels.at(0).volumeDb, -4.5);
            stop(bridge);
        }
        // The AI app's next start: the token kept, no asking.
        QProcess bridge;
        start(bridge);
        request(bridge, u"initialize"_s, {{u"protocolVersion"_s, u"2025-06-18"_s}, {u"clientInfo"_s, QJsonObject{{u"name"_s, u"test-ai"_s}, {u"title"_s, u"Test AI"_s}}}});
        const QJsonObject sound = callTool(bridge, u"get_sound"_s);
        QVERIFY2(!sound.value(u"isError"_s).toBool(), qPrintable(textOf(sound)));
        QCOMPARE(sound.value(u"structuredContent"_s).toObject().value(u"channels"_s).toArray().at(0).toObject().value(u"volume_db"_s).toDouble(), -4.5);
        QVERIFY(m_ai->askingName().isEmpty());

        // Stop all AI: cut off at once.
        QTest::ignoreMessage(QtWarningMsg, "AI control: Stop all AI pressed: every AI cut off, the MCP server off");
        m_ai->stopAll();
        const QJsonObject after = callTool(bridge, u"get_status"_s);
        QVERIFY(after.value(u"isError"_s).toBool());
        stop(bridge);
    }
};

QTEST_MAIN(TestMcpBridge)
#include "tst_mcp_bridge.moc"
