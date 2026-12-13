#include "McpWire.h"

#include "PeerCheck.h"

#include "gigchain/core/Branding.h"

#include <QCryptographicHash>
#include <QDir>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRandomGenerator>

#include <algorithm>
#include <array>

using namespace Qt::StringLiterals;

namespace gigchain::mcp {

QString levelName(Level level)
{
    switch (level) {
    case Level::Watch: return u"watch"_s;
    case Level::Suggest: return u"suggest"_s;
    case Level::Change: return u"change"_s;
    }
    return u"watch"_s;
}

std::optional<Level> levelFromName(const QString& name)
{
    if (name == u"watch"_s) return Level::Watch;
    if (name == u"suggest"_s) return Level::Suggest;
    if (name == u"change"_s) return Level::Change;
    return std::nullopt;
}

QString socketName()
{
    const QString name = branding::organization() + u'-' + branding::executable() + u"-ai"_s;
    // (Linux and macOS: in this user's private folder, so no other user can take the name first.)
    const QString folder = privateSocketFolder();
    return folder.isEmpty() ? name : QDir(folder).filePath(name);
}

bool looksLikeHttp(QByteArrayView line)
{
    static constexpr std::array<QByteArrayView, 10> kMethods{"GET ",     "POST ",    "PUT ",   "DELETE ", "HEAD ",
                                                             "OPTIONS ", "PATCH ",   "CONNECT ", "TRACE ", "PRI "};
    const QByteArrayView start = line.trimmed();
    if (start.startsWith('{')) return false; // a JSON object (a chart's lyrics may say anything)
    const auto startsWithMethod = [start](QByteArrayView method) {
        return start.size() >= method.size() && start.first(method.size()).compare(method, Qt::CaseInsensitive) == 0;
    };
    if (std::ranges::any_of(kMethods, startsWithMethod)) return true;
    // A header line ("Host: ...", "Content-Type: ...") or a request line anywhere.
    return start.contains(" HTTP/1.") || start.contains(" HTTP/2") || start.startsWith("Host:") || start.startsWith("host:");
}

core::Result<QJsonObject> parseLine(QByteArrayView line)
{
    if (looksLikeHttp(line)) {
        return core::fail(core::ErrorCode::ParseFailed, u"An HTTP request is not taken here: the connection is closed"_s);
    }
    if (line.size() > kMaxLine) {
        return core::fail(core::ErrorCode::LimitExceeded, u"The line is too long (at most %1 bytes)"_s.arg(kMaxLine));
    }
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(line.toByteArray(), &error);
    if (error.error != QJsonParseError::NoError) {
        return core::fail(core::ErrorCode::ParseFailed, u"Not JSON (%1 at %2)"_s.arg(error.errorString()).arg(error.offset));
    }
    if (!document.isObject()) return core::fail(core::ErrorCode::ParseFailed, u"Not a JSON object"_s);
    return document.object();
}

QByteArray lineOf(const QJsonObject& object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

QString makeToken()
{
    std::array<quint32, 8> words{};
    QRandomGenerator::system()->fillRange(words.data(), words.size());
    QByteArray bytes;
    bytes.reserve(static_cast<qsizetype>(words.size() * 4));
    for (const quint32 word : words) {
        for (int shift = 24; shift >= 0; shift -= 8) bytes.append(static_cast<char>((word >> shift) & 0xFF)); // (each word's 4 bytes)
    }
    return QString::fromLatin1(bytes.toHex());
}

QByteArray tokenHash(const QString& token)
{
    return QCryptographicHash::hash(token.toUtf8(), QCryptographicHash::Sha256).toHex();
}

bool sameHash(QByteArrayView a, QByteArrayView b)
{
    if (a.size() != b.size() || a.isEmpty()) return false;
    unsigned char differ = 0;
    for (qsizetype i = 0; i < a.size(); ++i) differ |= static_cast<unsigned char>(a.at(i) ^ b.at(i));
    return differ == 0;
}

QString clientKey(const QString& name)
{
    QString key;
    bool dash = false;
    for (const QChar c : name.toLower()) {
        if ((c >= u'a' && c <= u'z') || (c >= u'0' && c <= u'9')) {
            if (dash && !key.isEmpty()) key += u'-';
            dash = false;
            key += c;
        } else {
            dash = true;
        }
        if (key.size() >= 64) break;
    }
    return key.isEmpty() ? u"ai"_s : key.left(64);
}

} // namespace gigchain::mcp
