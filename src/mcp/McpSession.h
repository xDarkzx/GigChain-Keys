#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <functional>

namespace gigchain::mcp {

// The bridge's side of MCP (the Model Context Protocol): JSON-RPC 2.0, one
// message per line on stdin/stdout, as an AI app speaks it. It answers
// initialize, ping and tools/list itself (the list is built in, so it works
// before the app is started) and hands tools/call on. Pure: no event loop.
class McpSession
{
public:
    // A tool's answer: its result, or (non-empty) why it failed.
    using Done = std::function<void(const QJsonObject& result, const QString& error)>;
    using CallTool = std::function<void(const QString& tool, const QJsonObject& arguments, Done done)>;
    using Send = std::function<void(const QByteArray& line)>;

    McpSession(CallTool call, Send send);

    // One line from the AI app. Every request is answered (now, or when the
    // tool is done); notifications are not.
    void handleLine(QByteArrayView line);

    // The AI app's name, from initialize (its title, else its name); empty before.
    [[nodiscard]] QString clientName() const { return m_clientName; }

    // The protocol versions spoken, newest first.
    [[nodiscard]] static QStringList protocolVersions();

private:
    void reply(const QJsonValue& id, const QJsonObject& result) const;
    void replyError(const QJsonValue& id, int code, const QString& message) const;
    void initialize(const QJsonValue& id, const QJsonObject& params);
    void callTool(const QJsonValue& id, const QJsonObject& params);

    CallTool m_call;
    Send m_send;
    QString m_clientName;
};

} // namespace gigchain::mcp
