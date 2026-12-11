#pragma once

#include "gigchain/core/Error.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QString>

#include <optional>

namespace gigchain::mcp {

// AI control (docs/help/ai-control.md): the wire between the app and the
// bridge an AI app starts (<exe>Mcp). One JSON object per line each way, over
// this user's local socket, never the network. Pure functions, no event loop.

// What an AI was allowed when the player pressed Allow.
enum class Level : int {
    Watch = 0,   // reads only
    Suggest = 1, // reads, and proposes changes the player applies
    Change = 2,  // reads and changes (within the live rules)
};
[[nodiscard]] QString levelName(Level level); // "watch", "suggest", "change"
[[nodiscard]] std::optional<Level> levelFromName(const QString& name);

// The local socket the app listens on: this user's, named after the app
// (Linux and macOS: a path in this user's private folder; Windows: a pipe's name).
[[nodiscard]] QString socketName();

// The longest line taken (a song's chart fits many times over); a longer
// one is refused and its connection closed.
inline constexpr qsizetype kMaxLine = qsizetype{1024} * 1024;

// A web page can send a request to a local port (no preflight for text/plain),
// and its body would be just another line: anything that looks like HTTP is
// refused and the connection closed. A local socket is not a port, but the
// check costs nothing and closes the door for good.
[[nodiscard]] bool looksLikeHttp(QByteArrayView line);

// One line as a JSON object; HTTP, non-JSON and non-objects each say what is wrong.
[[nodiscard]] core::Result<QJsonObject> parseLine(QByteArrayView line);
// One object as a line, ending in '\n'.
[[nodiscard]] QByteArray lineOf(const QJsonObject& object);

// A new token for an AI: 32 random bytes from the system's secure source, as hex.
[[nodiscard]] QString makeToken();
// What the app keeps of it: its SHA-256, as hex (the token itself is never stored there).
[[nodiscard]] QByteArray tokenHash(const QString& token);
// Two hashes compared in a time that does not depend on where they differ.
[[nodiscard]] bool sameHash(QByteArrayView a, QByteArrayView b);

// A file-safe key for an AI app's name ("Claude Desktop" -> "claude-desktop"):
// a-z, 0-9 and '-', at most 64; "ai" when nothing is left.
[[nodiscard]] QString clientKey(const QString& name);

} // namespace gigchain::mcp
