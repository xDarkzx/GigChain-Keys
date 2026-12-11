#include "AiControl.h"

#include "EngineStatus.h"

#include "gigchain/core/Branding.h"

#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QSettings>

#include <algorithm>
#include <exception>
#include <utility>

using namespace Qt::StringLiterals;

Q_LOGGING_CATEGORY(lcAi, "gigchain.ai")

namespace gigchain::ui {
namespace {

const QString kClientsGroup = u"AiControl/clients"_s;

mcp::Level levelOf(int level)
{
    return static_cast<mcp::Level>(std::clamp(level, 0, 2));
}

} // namespace

AiControl::AiControl(Context context, QObject* parent) : QObject(parent), m_context(std::move(context))
{
    m_clock.start();
    m_server.setSocketOptions(QLocalServer::UserAccessOption); // this user only; never the network
    m_server.setMaxPendingConnections(kMaxConnections);
    connect(&m_server, &QLocalServer::newConnection, this, &AiControl::onConnection);
    m_askTimeout.setSingleShot(true);
    m_askTimeout.setInterval(kAskTimeoutMs);
    connect(&m_askTimeout, &QTimer::timeout, this, [this] {
        m_quietForAll.start(); // (the player is away: no new prompts piling up)
        endAsking(u"Nobody pressed Allow in time"_s);
    });
    loadClients();
}

AiControl::~AiControl()
{
    // The app is quitting. A destructor must not throw (the app would be
    // ended on the spot): a failure is logged.
    try {
        closeAll();
    } catch (const std::exception& e) {
        qCWarning(lcAi).noquote() << "AI control: the AI apps could not be disconnected on quitting:" << e.what();
    } catch (...) {
        qCWarning(lcAi).noquote() << "AI control: the AI apps could not be disconnected on quitting (unknown error)";
    }
}

void AiControl::setEnabled(bool on)
{
    if (on == enabled() && m_problem.isEmpty()) return;
    m_problem.clear();
    if (!on) {
        closeAll();
        m_server.close();
        qCInfo(lcAi) << "AI control: the MCP server is off";
        emit enabledChanged();
        emit clientsChanged();
        return;
    }
    const QString name = m_context.socketName.isEmpty() ? mcp::socketName() : m_context.socketName;
    {
        // Something answering there already: another copy of the app (Windows would let both listen).
        QLocalSocket probe;
        probe.connectToServer(name);
        if (probe.waitForConnected(300)) {
            m_problem = tr("Another copy of %1 is already letting AI apps in").arg(branding::name());
        }
    }
    if (m_problem.isEmpty() && !m_server.listen(name)) {
        // A socket file left by a copy that crashed (not Windows): nothing answers on it, so it is taken over.
        if (!QLocalServer::removeServer(name) || !m_server.listen(name)) {
            m_problem = tr("The MCP server could not start: %1").arg(m_server.errorString());
        }
    }
    if (m_problem.isEmpty()) {
        qCInfo(lcAi).noquote() << "AI control: the MCP server is listening on" << m_server.fullServerName() << "(this user only)";
    } else {
        qCWarning(lcAi).noquote() << "AI control:" << m_problem;
    }
    emit enabledChanged();
}

int AiControl::connectedCount() const
{
    return static_cast<int>(std::ranges::count_if(m_peers, [](const Peer& p) { return p.socket && !p.key.isEmpty(); }));
}

QVariantList AiControl::clients() const
{
    QVariantList list;
    for (const Client& c : m_clients) {
        const bool connected =
            std::ranges::any_of(m_peers, [&c](const Peer& p) { return p.socket && p.key == c.key; });
        list.append(QVariantMap{{u"key"_s, c.key},
                                {u"name"_s, c.name},
                                {u"level"_s, static_cast<int>(c.level)},
                                {u"connected"_s, connected},
                                {u"lastSeen"_s, c.lastSeen.isValid() ? QLocale().toString(c.lastSeen, QLocale::ShortFormat) : QString()}});
    }
    return list;
}

QVariantList AiControl::activity() const
{
    QVariantList list;
    for (const QVariantMap& entry : m_activity) list.append(entry);
    return list;
}

QVariantList AiControl::suggestions() const
{
    QVariantList list;
    for (const Suggestion& s : m_suggestions) {
        QStringList changes;
        for (const auto& [tool, arguments] : s.changes) changes << describe(tool, arguments);
        list.append(QVariantMap{{u"id"_s, s.id}, {u"client"_s, s.client}, {u"reason"_s, s.reason}, {u"changes"_s, changes}});
    }
    return list;
}

QString AiControl::setupJson() const
{
    const QJsonObject server{{u"command"_s, QDir::toNativeSeparators(m_context.bridgePath)}};
    const QJsonObject setup{{u"mcpServers"_s, QJsonObject{{branding::executable().toLower(), server}}}};
    return QString::fromUtf8(QJsonDocument(setup).toJson(QJsonDocument::Indented)).trimmed();
}

void AiControl::copySetup() const
{
    if (QClipboard* clipboard = QGuiApplication::clipboard()) clipboard->setText(setupJson());
}

// ---- the player's answers

void AiControl::allow(int level)
{
    if (!m_asking) return;
    Asking asking = *std::exchange(m_asking, std::nullopt);
    m_askTimeout.stop();
    emit askingChanged();
    if (!asking.socket) {
        note(asking.name, tr("Left before it was let in"), false);
        return;
    }
    const QString token = mcp::makeToken();
    Client* client = clientOf(asking.key);
    if (client == nullptr) {
        m_clients.push_back({.key = asking.key, .name = asking.name, .level = levelOf(level), .tokenHash = {}, .lastSeen = {}});
        client = &m_clients.back();
    }
    client->name = asking.name;
    client->level = levelOf(level);
    client->tokenHash = mcp::tokenHash(token);
    client->lastSeen = QDateTime::currentDateTime();
    saveClients();
    if (Peer* peer = peerOf(asking.socket)) peer->key = asking.key;
    answer(asking.socket, asking.id, {{u"token"_s, token}, {u"level"_s, mcp::levelName(client->level)}});
    qCInfo(lcAi).noquote() << "AI control:" << asking.name << "let in to" << mcp::levelName(client->level);
    note(asking.name, tr("Let in"), true);
    emit clientsChanged();
}

void AiControl::deny()
{
    if (!m_asking) return;
    m_denied[m_asking->key].start();
    m_quietForAll.start();
    endAsking(u"The player pressed Deny"_s);
}

void AiControl::endAsking(const QString& why)
{
    if (!m_asking) return;
    const Asking asking = *std::exchange(m_asking, std::nullopt);
    m_askTimeout.stop();
    refuse(asking.socket, asking.id, u"denied"_s, why);
    qCInfo(lcAi).noquote() << "AI control:" << asking.name << "not let in:" << why;
    note(asking.name, tr("Not let in"), false);
    emit askingChanged();
}

void AiControl::setClientLevel(const QString& key, int level)
{
    Client* client = clientOf(key);
    if (client == nullptr || client->level == levelOf(level)) return;
    client->level = levelOf(level);
    saveClients();
    qCInfo(lcAi).noquote() << "AI control:" << client->name << "may now" << mcp::levelName(client->level);
    emit clientsChanged();
}

void AiControl::removeClient(const QString& key)
{
    const auto found = std::ranges::find(m_clients, key, &Client::key);
    if (found == m_clients.end()) return;
    const QString name = found->name;
    m_clients.erase(found);
    m_calls.erase(key);
    saveClients();
    for (Peer& peer : m_peers) {
        if (peer.key == key && peer.socket) peer.socket->disconnectFromServer();
    }
    qCInfo(lcAi).noquote() << "AI control:" << name << "removed";
    note(name, tr("Removed"), true);
    emit clientsChanged();
}

void AiControl::stopAll()
{
    qCWarning(lcAi) << "AI control: Stop all AI pressed: every AI cut off, the MCP server off";
    note(tr("You"), tr("Stopped all AI"), true);
    setEnabled(false);
    m_suggestions.clear();
    emit suggestionsChanged();
    emit stoppedAll();
}

void AiControl::applySuggestion(int id)
{
    const auto found = std::ranges::find(m_suggestions, id, &Suggestion::id);
    if (found == m_suggestions.end()) return;
    const Suggestion suggestion = std::move(*found); // (erased next)
    m_suggestions.erase(found);
    emit suggestionsChanged();
    // The player's own choice: the live rules do not hold it back. A change
    // that cannot be made stops it there (the rest may have counted on it).
    const QString who = tr("You (from %1)").arg(suggestion.client);
    const auto count = static_cast<int>(suggestion.changes.size());
    for (int i = 0; i < count; ++i) {
        const auto& [tool, arguments] = suggestion.changes.at(static_cast<std::size_t>(i));
        QString error;
        run(tool, arguments, false, who, error);
        if (!error.isEmpty()) {
            note(who, tr("The suggestion stopped at change %1 of %2: %3").arg(i + 1).arg(count).arg(error), false);
            return;
        }
    }
}

void AiControl::dismissSuggestion(int id)
{
    const auto found = std::ranges::find(m_suggestions, id, &Suggestion::id);
    if (found == m_suggestions.end()) return;
    m_suggestions.erase(found);
    emit suggestionsChanged();
}

// ---- the socket

void AiControl::onConnection()
{
    while (QLocalSocket* socket = m_server.nextPendingConnection()) {
        std::erase_if(m_peers, [](const Peer& p) { return !p.socket; });
        if (static_cast<int>(m_peers.size()) >= kMaxConnections) {
            refuse(socket, QJsonValue::Null, u"busy"_s, u"Too many AI apps are connected"_s);
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        // Only this user's programs are answered (the socket's access list says so too).
        QString why;
        const bool thisUser = m_context.peerCheck ? m_context.peerCheck(*socket, mcp::PeerEnd::Client, why)
                                                  : mcp::peerIsThisUser(*socket, mcp::PeerEnd::Client, why);
        if (!thisUser) {
            qCWarning(lcAi).noquote() << "AI control: a connection refused:" << why;
            refuse(socket, QJsonValue::Null, u"not_this_user"_s, why);
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        m_peers.push_back({.socket = socket, .key = {}, .hellos = {}});
        QTimer::singleShot(m_context.helloTimeoutMs, socket, [this, socket] { closeIfSilent(socket); });
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] { onReadable(socket); });
        connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
            if (m_asking && m_asking->socket == socket) endAsking(u"The AI app went away"_s);
            std::erase_if(m_peers, [socket](const Peer& p) { return p.socket == socket || !p.socket; });
            socket->deleteLater();
            emit clientsChanged();
        });
    }
}

void AiControl::closeIfSilent(QLocalSocket* socket)
{
    const Peer* peer = peerOf(socket);
    if (peer == nullptr || !peer->key.isEmpty()) return; // (gone, or let in)
    if (m_asking && m_asking->socket == socket) { // waiting for the player: looked at again later
        QTimer::singleShot(m_context.helloTimeoutMs, socket, [this, socket] { closeIfSilent(socket); });
        return;
    }
    qCInfo(lcAi) << "AI control: a connection said nothing in time: closed";
    refuse(socket, QJsonValue::Null, u"timeout"_s, u"Nothing said in time: the connection is closed"_s);
    socket->disconnectFromServer();
}

bool AiControl::withinRate(std::deque<qint64>& stamps, int most)
{
    const qint64 now = m_clock.elapsed();
    while (!stamps.empty() && now - stamps.front() > kRateWindowMs) stamps.pop_front();
    if (std::cmp_greater_equal(stamps.size(), most)) return false;
    stamps.push_back(now);
    return true;
}

void AiControl::onReadable(QLocalSocket* socket)
{
    while (socket->canReadLine()) {
        QByteArray line = socket->readLine(mcp::kMaxLine + 2);
        if (!line.endsWith('\n')) {
            refuse(socket, QJsonValue::Null, u"too_long"_s, u"The line is too long: the connection is closed"_s);
            socket->disconnectFromServer();
            return;
        }
        auto request = mcp::parseLine(line);
        if (!request) {
            refuse(socket, QJsonValue::Null, u"unreadable"_s, request.error().message);
            if (mcp::looksLikeHttp(line)) {
                qCWarning(lcAi) << "AI control: an HTTP request came to the MCP server: refused, connection closed";
                socket->disconnectFromServer();
                return;
            }
            continue;
        }
        handle(socket, *request);
        if (socket->state() != QLocalSocket::ConnectedState) return;
    }
    if (socket->bytesAvailable() > mcp::kMaxLine) {
        refuse(socket, QJsonValue::Null, u"too_long"_s, u"The line is too long: the connection is closed"_s);
        socket->disconnectFromServer();
    }
}

void AiControl::handle(QLocalSocket* socket, const QJsonObject& request)
{
    Peer* peer = peerOf(socket);
    if (peer == nullptr) return;
    const QJsonValue id = request.value(u"id"_s);
    const QString op = request.value(u"op"_s).toString();
    if ((op == u"hello"_s || op == u"pair"_s) && !withinRate(peer->hellos, kMaxHellos)) {
        refuse(socket, id, u"rate"_s, u"Too many hellos: at most %1 in %2 seconds"_s.arg(kMaxHellos).arg(kRateWindowMs / 1000));
        return;
    }
    if (op == u"hello"_s) {
        const QByteArray hash = mcp::tokenHash(request.value(u"token"_s).toString());
        Client* found = nullptr;
        for (Client& c : m_clients) { // (every one compared, each in constant time)
            if (mcp::sameHash(c.tokenHash, hash)) found = &c;
        }
        if (found == nullptr) {
            refuse(socket, id, u"unknown_token"_s, u"%1 does not know this AI (removed, or never let in)"_s.arg(branding::name()));
            return;
        }
        peer->key = found->key;
        found->lastSeen = QDateTime::currentDateTime();
        saveClients();
        answer(socket, id, {{u"client"_s, found->name}, {u"level"_s, mcp::levelName(found->level)}});
        qCInfo(lcAi).noquote() << "AI control:" << found->name << "connected";
        emit clientsChanged();
        return;
    }
    if (op == u"pair"_s) {
        const QString name = request.value(u"name"_s).toString().trimmed().left(100);
        const QString key = mcp::clientKey(request.value(u"key"_s).toString().isEmpty() ? name : request.value(u"key"_s).toString());
        if (m_asking) {
            refuse(socket, id, u"busy"_s, u"Another AI app is asking to be let in: try again in a minute"_s);
            return;
        }
        if (const auto denied = m_denied.find(key); denied != m_denied.end() && denied->second.elapsed() < kQuietAfterDenyMs) {
            refuse(socket, id, u"denied"_s, u"The player pressed Deny a moment ago"_s);
            return;
        }
        if (m_quietForAll.isValid() && m_quietForAll.elapsed() < kQuietForAllMs) { // (whatever name: no flood of prompts)
            refuse(socket, id, u"denied"_s, u"An AI app was just turned away: try again in a few seconds"_s);
            return;
        }
        if (std::ranges::any_of(m_peers, [&key](const Peer& p) { return p.socket && p.key == key; })) {
            refuse(socket, id, u"in_use"_s, u"An AI app of that name is connected now"_s);
            return;
        }
        m_asking = Asking{.socket = socket, .id = id, .name = name.isEmpty() ? u"AI"_s : name, .key = key};
        m_askTimeout.start();
        qCInfo(lcAi).noquote() << "AI control:" << m_asking->name << "asks to be let in";
        emit askingChanged();
        return;
    }
    if (op != u"call"_s) {
        refuse(socket, id, u"unknown_op"_s, u"No such request: %1"_s.arg(op));
        return;
    }
    Client* client = peer->key.isEmpty() ? nullptr : clientOf(peer->key);
    if (client == nullptr) {
        refuse(socket, id, u"not_in"_s, u"Not let in: say hello with a token first"_s);
        return;
    }
    if (!withinRate(m_calls[client->key], kMaxCalls)) { // (per AI: more connections give it no more)
        refuse(socket, id, u"rate"_s, u"Too many calls: at most %1 in %2 seconds"_s.arg(kMaxCalls).arg(kRateWindowMs / 1000));
        return;
    }
    client->lastSeen = QDateTime::currentDateTime();
    QString error;
    const QJsonObject result =
        call(request.value(u"tool"_s).toString(), request.value(u"args"_s).toObject(), client->level, client->name, error);
    if (!error.isEmpty()) {
        refuse(socket, id, u"refused"_s, error);
    } else {
        answer(socket, id, result);
    }
}

QJsonObject AiControl::call(const QString& tool, const QJsonObject& arguments, mcp::Level level, const QString& who, QString& error)
{
    const mcp::Tool* spec = mcp::findTool(tool);
    if (spec == nullptr) {
        error = u"No such tool: %1"_s.arg(tool);
        return {};
    }
    if (static_cast<int>(level) < static_cast<int>(spec->level)) {
        error = u"The player let this AI %1 only: %2 needs %3. The player can change it in %4's AI control window."_s.arg(
            mcp::levelName(level), tool, mcp::levelName(spec->level), branding::name());
        note(who, tr("Refused: %1").arg(describe(tool, arguments)), false);
        return {};
    }
    if (spec->live == mcp::Live::Never && live()) {
        error = u"Not while a song is playing: %1 waits until between songs."_s.arg(tool);
        note(who, tr("Refused while live: %1").arg(describe(tool, arguments)), false);
        return {};
    }
    return run(tool, arguments, true, who, error);
}

void AiControl::answer(QLocalSocket* socket, const QJsonValue& id, const QJsonObject& result) const
{
    if (!socket || socket->state() != QLocalSocket::ConnectedState) return;
    socket->write(mcp::lineOf({{u"id"_s, id}, {u"ok"_s, true}, {u"result"_s, result}}));
    socket->flush();
}

void AiControl::refuse(QLocalSocket* socket, const QJsonValue& id, const QString& code, const QString& why) const
{
    if (!socket || socket->state() != QLocalSocket::ConnectedState) return;
    socket->write(mcp::lineOf({{u"id"_s, id}, {u"ok"_s, false}, {u"code"_s, code}, {u"error"_s, why}}));
    socket->flush();
}

void AiControl::closeAll()
{
    if (m_asking) endAsking(u"AI control was switched off"_s);
    const auto peers = std::exchange(m_peers, {});
    for (const Peer& peer : peers) {
        if (peer.socket) peer.socket->disconnectFromServer();
    }
}

AiControl::Peer* AiControl::peerOf(QLocalSocket* socket)
{
    const auto found = std::ranges::find_if(m_peers, [socket](const Peer& p) { return p.socket == socket; });
    return found == m_peers.end() ? nullptr : &*found;
}

AiControl::Client* AiControl::clientOf(const QString& key)
{
    const auto found = std::ranges::find(m_clients, key, &Client::key);
    return found == m_clients.end() ? nullptr : &*found;
}

void AiControl::loadClients()
{
    if (m_context.settings == nullptr) return;
    QSettings& s = *m_context.settings;
    s.beginGroup(kClientsGroup);
    for (const QString& key : s.childGroups()) {
        s.beginGroup(key);
        Client c{.key = mcp::clientKey(key),
                 .name = s.value(u"name"_s).toString().left(100),
                 .level = mcp::levelFromName(s.value(u"level"_s).toString()).value_or(mcp::Level::Watch),
                 .tokenHash = s.value(u"tokenHash"_s).toByteArray(),
                 .lastSeen = s.value(u"lastSeen"_s).toDateTime()};
        s.endGroup();
        if (c.tokenHash.size() == 64) m_clients.push_back(std::move(c)); // (a damaged entry lets nobody in)
    }
    s.endGroup();
}

void AiControl::saveClients() const
{
    if (m_context.settings == nullptr) return;
    QSettings& s = *m_context.settings;
    s.remove(kClientsGroup);
    s.beginGroup(kClientsGroup);
    for (const Client& c : m_clients) {
        s.beginGroup(c.key);
        s.setValue(u"name"_s, c.name);
        s.setValue(u"level"_s, mcp::levelName(c.level));
        s.setValue(u"tokenHash"_s, c.tokenHash);
        s.setValue(u"lastSeen"_s, c.lastSeen);
        s.endGroup();
    }
    s.endGroup();
    s.sync();
    if (s.status() != QSettings::NoError) qCWarning(lcAi) << "AI control: the list of AI apps could not be saved:" << s.status();
}

void AiControl::note(const QString& who, const QString& text, bool ok)
{
    m_activity.push_front({{u"time"_s, QLocale().toString(QTime::currentTime(), QLocale::ShortFormat)},
                           {u"client"_s, who},
                           {u"text"_s, text},
                           {u"ok"_s, ok}});
    while (static_cast<int>(m_activity.size()) > kMaxActivity) m_activity.pop_back();
    qCInfo(lcAi).noquote() << "AI control:" << who << "-" << text;
    emit activityChanged();
}

bool AiControl::live() const
{
    if (m_context.live) return m_context.live();
    return m_context.status != nullptr && (m_context.status->songPlaying() || m_context.status->trackPlaying());
}

QString AiControl::describe(const QString& tool, const QJsonObject& arguments)
{
    const mcp::Tool* spec = mcp::findTool(tool);
    QStringList parts;
    for (auto it = arguments.begin(); it != arguments.end(); ++it) {
        QString value = it.value().isString() ? it.value().toString() : QString::fromUtf8(QJsonDocument(QJsonArray{it.value()}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
        if (value.size() > 60) value = value.left(57) + u"..."_s;
        parts << u"%1 %2"_s.arg(it.key(), value);
    }
    const QString title = spec != nullptr ? spec->title : tool;
    return parts.isEmpty() ? title : u"%1 (%2)"_s.arg(title, parts.join(u", "_s));
}

} // namespace gigchain::ui
