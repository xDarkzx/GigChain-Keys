#include "AppLink.h"

#include "McpWire.h"

#include "gigchain/core/Branding.h"

#include <QDir>
#include <QFile>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QSignalBlocker>

#include <utility>

using namespace Qt::StringLiterals;

Q_LOGGING_CATEGORY(lcBridge, "gigchain.mcp.bridge")

namespace gigchain::mcp {
namespace {

constexpr int kConnectMs = 1500;

QString notRunning()
{
    return u"%1 is not running, or its MCP server is off. Ask the player to start %1 and tick Settings > General > "
           "AI control > Enable MCP server, then try again."_s.arg(branding::name());
}

} // namespace

AppLink::AppLink(QString tokenFolder, QString socket, PeerCheck peerCheck, QObject* parent)
    : QObject(parent), m_tokenFolder(std::move(tokenFolder)), m_socketName(std::move(socket)), m_peerCheck(std::move(peerCheck))
{
    connect(&m_socket, &QLocalSocket::readyRead, this, &AppLink::onReadable);
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        m_state = State::Closed;
        failWaiting(u"%1 closed the connection (the player stopped AI control, or quit)."_s.arg(branding::name()));
        const auto calls = std::exchange(m_calls, {});
        for (const auto& [id, done] : calls) done({}, u"%1 closed the connection before answering."_s.arg(branding::name()));
    });
}

void AppLink::setClientName(const QString& name)
{
    if (!name.trimmed().isEmpty()) m_clientName = name.trimmed().left(100);
}

QString AppLink::tokenFile() const
{
    return QDir(m_tokenFolder).filePath(clientKey(m_clientName) + u".token"_s);
}

void AppLink::call(const QString& tool, const QJsonObject& arguments, const McpSession::Done& done)
{
    if (m_state == State::In) {
        sendCall({.tool = tool, .arguments = arguments, .done = done});
        return;
    }
    if (m_state == State::Pairing) {
        done({}, waitingForAllow());
        return;
    }
    m_waiting.push_back({.tool = tool, .arguments = arguments, .done = done});
    if (m_state == State::SayingHello) return;
    QString why;
    if (!connectToApp(why)) {
        failWaiting(why);
        return;
    }
    const QString token = readToken();
    if (token.isEmpty()) {
        pair();
    } else {
        sayHello(token);
    }
}

bool AppLink::connectToApp(QString& why)
{
    if (m_socket.state() == QLocalSocket::ConnectedState) return true;
    m_socket.abort();
    m_socket.connectToServer(m_socketName);
    if (!m_socket.waitForConnected(kConnectMs)) {
        qCInfo(lcBridge).noquote() << "The app did not answer on" << m_socketName << ":" << m_socket.errorString();
        why = notRunning();
        return false;
    }
    // Nothing is said (not the token) until the program answering is known to run as this user.
    QString problem;
    if (!m_peerCheck || !m_peerCheck(m_socket, PeerEnd::Server, problem)) {
        if (problem.isEmpty()) problem = u"no way to tell who it is"_s;
        qCWarning(lcBridge).noquote() << "Not connected:" << problem;
        {
            const QSignalBlocker quiet(m_socket); // (its "disconnected" would answer the AI wrongly: the player quit)
            m_socket.abort();
        }
        why = u"The program answering as %1 is not trusted: %2. Nothing was sent to it. Ask the player to restart %1."_s.arg(
            branding::name(), problem);
        return false;
    }
    return true;
}

void AppLink::send(const QJsonObject& message)
{
    m_socket.write(lineOf(message));
    m_socket.flush();
}

void AppLink::sayHello(const QString& token)
{
    m_state = State::SayingHello;
    m_helloId = m_nextId++;
    send({{u"id"_s, m_helloId}, {u"op"_s, u"hello"_s}, {u"token"_s, token}, {u"name"_s, m_clientName}});
}

void AppLink::pair()
{
    m_state = State::Pairing;
    m_pairId = m_nextId++;
    send({{u"id"_s, m_pairId}, {u"op"_s, u"pair"_s}, {u"name"_s, m_clientName}, {u"key"_s, clientKey(m_clientName)}});
    failWaiting(waitingForAllow());
}

QString AppLink::waitingForAllow() const
{
    return u"%1 is asking the player to let %2 in. Ask the player to press Allow in %1, then call the tool again."_s.arg(
        branding::name(), m_clientName);
}

void AppLink::sendCall(const Waiting& waiting)
{
    const int id = m_nextId++;
    m_calls.emplace(id, waiting.done);
    send({{u"id"_s, id}, {u"op"_s, u"call"_s}, {u"tool"_s, waiting.tool}, {u"args"_s, waiting.arguments}});
}

void AppLink::failWaiting(const QString& why)
{
    const auto waiting = std::exchange(m_waiting, {});
    for (const Waiting& w : waiting) w.done({}, why);
}

void AppLink::onReadable()
{
    while (m_socket.canReadLine()) {
        const QByteArray line = m_socket.readLine(kMaxLine + 2);
        auto answer = parseLine(line);
        if (!answer) {
            qCWarning(lcBridge).noquote() << "An answer from the app could not be read:" << answer.error().message;
            continue;
        }
        onAnswer(*answer);
    }
}

void AppLink::onAnswer(const QJsonObject& answer)
{
    const int id = answer.value(u"id"_s).toInt();
    const bool ok = answer.value(u"ok"_s).toBool();
    const QString error = answer.value(u"error"_s).toString();
    if (id == m_helloId && m_state == State::SayingHello) {
        if (ok) {
            m_state = State::In;
            const auto waiting = std::exchange(m_waiting, {});
            for (const Waiting& w : waiting) sendCall(w);
        } else if (answer.value(u"code"_s).toString() == u"unknown_token"_s) {
            pair(); // (removed in the app, or its settings were reset): asked again
        } else {
            m_state = State::Closed;
            failWaiting(error);
            m_socket.disconnectFromServer();
        }
        return;
    }
    if (id == m_pairId && m_state == State::Pairing) {
        if (!ok) {
            m_state = State::Closed;
            qCInfo(lcBridge).noquote() << "Not let in:" << error;
            m_socket.disconnectFromServer();
            return;
        }
        QString why;
        if (!saveToken(answer.value(u"result"_s).toObject().value(u"token"_s).toString(), why)) qCWarning(lcBridge).noquote() << why; // (in for this run only)
        m_state = State::In;
        return;
    }
    const auto pending = m_calls.find(id);
    if (pending == m_calls.end()) return;
    const McpSession::Done done = pending->second;
    m_calls.erase(pending);
    if (ok) {
        done(answer.value(u"result"_s).toObject(), {});
    } else {
        done({}, error.isEmpty() ? u"%1 refused it without saying why."_s.arg(branding::name()) : error);
    }
}

QString AppLink::readToken() const
{
    QFile file(tokenFile());
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QString::fromLatin1(file.read(256)).trimmed();
}

bool AppLink::saveToken(const QString& token, QString& why) const
{
    if (token.isEmpty()) {
        why = u"The app let this AI in without a token"_s;
        return false;
    }
    if (!QDir().mkpath(m_tokenFolder)) {
        why = u"The token could not be kept: %1 could not be made"_s.arg(QDir::toNativeSeparators(m_tokenFolder));
        return false;
    }
    QSaveFile file(tokenFile());
    if (!file.open(QIODevice::WriteOnly) || file.write(token.toLatin1()) < 0) {
        why = u"The token could not be kept in %1: %2"_s.arg(QDir::toNativeSeparators(tokenFile()), file.errorString());
        return false;
    }
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner); // this user only
    if (!file.commit()) {
        why = u"The token could not be kept in %1: %2"_s.arg(QDir::toNativeSeparators(tokenFile()), file.errorString());
        return false;
    }
    return true;
}

} // namespace gigchain::mcp
