#pragma once

#include "McpSession.h"
#include "PeerCheck.h"

#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>
#include <QString>

#include <map>
#include <vector>

namespace gigchain::mcp {

// The bridge's line to the app: connects when a tool is called (the app may
// start after the AI app), says who it is with this AI's token, or asks the
// player to allow it in when it has none (or the app no longer knows it).
// Main thread.
class AppLink : public QObject
{
    Q_OBJECT

public:
    // `tokenFolder`: where this AI's token is kept (one file per AI app);
    // `socket`: the app's socket name (tests use their own); `peerCheck`:
    // whether the app at the other end runs as this user (tests give their own).
    AppLink(QString tokenFolder, QString socket, PeerCheck peerCheck = peerIsThisUser, QObject* parent = nullptr);

    // Who is asking (MCP's clientInfo; "AI" until the AI app says).
    void setClientName(const QString& name);
    // Calls a tool in the app; `done` once, with its result or why not.
    void call(const QString& tool, const QJsonObject& arguments, const McpSession::Done& done);

    [[nodiscard]] QString tokenFile() const;

private:
    struct Waiting
    {
        QString tool;
        QJsonObject arguments;
        McpSession::Done done;
    };
    enum class State { Closed, SayingHello, Pairing, In };

    bool connectToApp(QString& why);
    void send(const QJsonObject& message);
    void onReadable();
    void onAnswer(const QJsonObject& answer);
    void sayHello(const QString& token);
    void pair();
    void sendCall(const Waiting& waiting);
    void failWaiting(const QString& why);
    [[nodiscard]] QString readToken() const;
    bool saveToken(const QString& token, QString& why) const;
    [[nodiscard]] QString waitingForAllow() const;

    QString m_tokenFolder;
    QString m_socketName;
    PeerCheck m_peerCheck;
    QString m_clientName = QStringLiteral("AI");
    QLocalSocket m_socket;
    State m_state = State::Closed;
    int m_nextId = 1;
    int m_helloId = 0;
    int m_pairId = 0;
    std::vector<Waiting> m_waiting;      // calls held until hello is answered
    std::map<int, McpSession::Done> m_calls; // calls sent, by id
};

} // namespace gigchain::mcp
