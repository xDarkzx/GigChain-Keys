#pragma once

#include "McpCatalog.h"
#include "McpWire.h"
#include "PeerCheck.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QLocalServer>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QTimer>
#include <QVariantList>

#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <vector>

class QLocalSocket;
class QSettings;

namespace gigchain::engine {
class IEngine;
}

namespace gigchain::ui {

class ChannelModel;
class DocumentController;
class EngineStatus;

// AI control (docs/help/ai-control.md): AI apps on this computer (Claude
// Desktop, Claude Code, Cursor...) watch the rig and, when the player allows
// it, change it, through the MCP bridge next to the app (<exe>Mcp).
//
// Off until the player ticks Settings > General > Enable MCP server: then it
// listens on this user's local socket (never the network). Each AI app is let
// in once, by the player pressing Allow, at a level (watch, suggest, change);
// it gets a token, of which only a hash is kept. While a song or backing track
// plays, an AI may only make small level and knob moves; switching sounds,
// loading plugins and the like wait until between songs. Every change is an
// undo step and goes in the activity list; Stop all AI cuts every AI off and
// switches the server off. Main thread.
class AiControl : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Created by the application")

    Q_PROPERTY(bool enabled READ enabled NOTIFY enabledChanged)
    Q_PROPERTY(QString problem READ problem NOTIFY enabledChanged)
    Q_PROPERTY(int connectedCount READ connectedCount NOTIFY clientsChanged)
    Q_PROPERTY(QVariantList clients READ clients NOTIFY clientsChanged)
    Q_PROPERTY(QString askingName READ askingName NOTIFY askingChanged)
    Q_PROPERTY(QVariantList activity READ activity NOTIFY activityChanged)
    Q_PROPERTY(QVariantList suggestions READ suggestions NOTIFY suggestionsChanged)
    Q_PROPERTY(QString bridgePath READ bridgePath CONSTANT)
    Q_PROPERTY(QString setupJson READ setupJson CONSTANT)

public:
    // A connection that has not said who it is (hello) or asked (pair) by
    // then is closed: it does not hold one of the kMaxConnections places.
    static constexpr int kHelloTimeoutMs = 10'000;

    struct Context
    {
        engine::IEngine* engine = nullptr;
        DocumentController* document = nullptr;
        EngineStatus* status = nullptr;
        ChannelModel* channels = nullptr; // the meters (read, not taken)
        QSettings* settings = nullptr;
        QString socketName;           // empty: mcp::socketName()
        QString bridgePath;           // the bridge, for the setup the player copies
        std::function<bool()> live;   // empty: a song or backing track playing
        mcp::PeerCheck peerCheck;     // empty: mcp::peerIsThisUser
        int helloTimeoutMs = kHelloTimeoutMs;
    };

    // The most each tool may move in one call while live.
    static constexpr double kLiveVolumeStepDb = 6.0;
    static constexpr double kLivePanStep = 0.5;
    static constexpr double kLiveMasterStepDb = 3.0;
    static constexpr double kLiveKnobStep = 0.25;
    // Calls an AI may make in kRateWindowMs (however many connections it
    // opens); hellos and asks one connection may make in that time; changes
    // while live, per second.
    static constexpr int kMaxCalls = 60;
    static constexpr int kMaxHellos = 10;
    static constexpr int kRateWindowMs = 10'000;
    static constexpr int kMaxLiveChangesPerSecond = 2;
    // An unanswered Allow / Deny closes after this; a Deny keeps that AI
    // from asking again for kQuietAfterDenyMs.
    static constexpr int kAskTimeoutMs = 120'000;
    static constexpr int kQuietAfterDenyMs = 30'000;
    // After any Deny (or no answer), no AI app may ask for this long, whatever name it gives.
    static constexpr int kQuietForAllMs = 10'000;
    static constexpr int kMaxActivity = 200;
    static constexpr int kMaxSuggestions = 20;
    static constexpr int kMaxConnections = 8;

    explicit AiControl(Context context, QObject* parent = nullptr);
    ~AiControl() override;
    AiControl(const AiControl&) = delete;
    AiControl& operator=(const AiControl&) = delete;
    AiControl(AiControl&&) = delete;
    AiControl& operator=(AiControl&&) = delete;

    // The server on or off (Settings > General). On: listening, or `problem` says why not.
    void setEnabled(bool on);
    [[nodiscard]] bool enabled() const { return m_server.isListening(); }
    [[nodiscard]] QString problem() const { return m_problem; }
    [[nodiscard]] int connectedCount() const;
    // [{key, name, level (0-2), connected, lastSeen}]
    [[nodiscard]] QVariantList clients() const;
    // The AI app waiting for Allow / Deny; empty: none.
    [[nodiscard]] QString askingName() const { return m_asking ? m_asking->name : QString(); }
    // Newest first: [{time, client, text, ok}]
    [[nodiscard]] QVariantList activity() const;
    // [{id, client, reason, changes: [text]}]
    [[nodiscard]] QVariantList suggestions() const;
    [[nodiscard]] QString bridgePath() const { return m_context.bridgePath; }
    // What Claude Desktop's (and most AI apps') MCP settings take, for this app.
    [[nodiscard]] QString setupJson() const;

    // The player's answer to the AI asking: let in at `level` (0 watch, 1 suggest, 2 change), or not.
    Q_INVOKABLE void allow(int level);
    Q_INVOKABLE void deny();
    Q_INVOKABLE void setClientLevel(const QString& key, int level);
    // Forgets an AI app (its token no longer works; connected, it is cut off).
    Q_INVOKABLE void removeClient(const QString& key);
    // Cuts every AI off at once and switches the server off (Settings follows).
    Q_INVOKABLE void stopAll();
    Q_INVOKABLE void applySuggestion(int id);
    Q_INVOKABLE void dismissSuggestion(int id);
    Q_INVOKABLE void copySetup() const;

    // A tool run as the AI asked (tests; the socket's requests come here):
    // its result, or `error` set. `level` is the asker's; `who` names it in the activity.
    QJsonObject call(const QString& tool, const QJsonObject& arguments, mcp::Level level, const QString& who, QString& error);

signals:
    void enabledChanged();
    void clientsChanged();
    void askingChanged();
    void activityChanged();
    void suggestionsChanged();
    // Stop all AI was pressed (Settings' tick follows it).
    void stoppedAll();

private:
    struct Client
    {
        QString key;
        QString name;
        mcp::Level level = mcp::Level::Watch;
        QByteArray tokenHash;
        QDateTime lastSeen;
    };
    struct Peer
    {
        QPointer<QLocalSocket> socket;
        QString key; // empty until let in
        std::deque<qint64> hellos; // when each hello or ask came on it (ms), for the rate limit
    };
    struct Asking
    {
        QPointer<QLocalSocket> socket;
        QJsonValue id;
        QString name;
        QString key;
    };
    struct Suggestion
    {
        int id = 0;
        QString client;
        QString reason;
        std::vector<std::pair<QString, QJsonObject>> changes;
    };

    void onConnection();
    void onReadable(QLocalSocket* socket);
    // A connection that has said nothing yet (nor is asking): closed.
    void closeIfSilent(QLocalSocket* socket);
    // Whether `stamps` (ms) has room for one more in kRateWindowMs under `most`; it is counted when so.
    bool withinRate(std::deque<qint64>& stamps, int most);
    void handle(QLocalSocket* socket, const QJsonObject& request);
    void answer(QLocalSocket* socket, const QJsonValue& id, const QJsonObject& result) const;
    void refuse(QLocalSocket* socket, const QJsonValue& id, const QString& code, const QString& why) const;
    void closeAll();
    void endAsking(const QString& why);
    Peer* peerOf(QLocalSocket* socket);
    Client* clientOf(const QString& key);
    void loadClients();
    void saveClients() const;
    void note(const QString& who, const QString& text, bool ok);
    [[nodiscard]] bool live() const;
    [[nodiscard]] static QString describe(const QString& tool, const QJsonObject& arguments);

    // The tools (AiTools.cpp). Each checks its arguments; `live` applies the live rules.
    QJsonObject run(const QString& tool, const QJsonObject& arguments, bool liveRules, const QString& who, QString& error);

    Context m_context;
    QLocalServer m_server;
    QString m_problem;
    std::vector<Peer> m_peers;
    std::vector<Client> m_clients;
    std::optional<Asking> m_asking;
    QTimer m_askTimeout;
    std::map<QString, QElapsedTimer> m_denied; // key -> when the player pressed Deny
    QElapsedTimer m_quietForAll;               // since the last Deny or unanswered ask (any AI)
    std::map<QString, std::deque<qint64>> m_calls; // key -> when each of its calls came (ms), for the rate limit
    std::deque<QVariantMap> m_activity;
    std::vector<Suggestion> m_suggestions;
    int m_nextSuggestion = 1;
    std::deque<qint64> m_liveChanges; // when each live change was made (ms)
    QElapsedTimer m_clock;
};

} // namespace gigchain::ui
