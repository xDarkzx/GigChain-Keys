#pragma once

#include <QString>

#include <functional>

class QLocalSocket;

namespace gigchain::mcp {

// AI control (docs/help/ai-control.md): who is at the other end of the local
// socket. The app and its bridge each check the other runs as this same
// user before anything is said: a token never goes to another user's program
// that took the socket's name first (Windows' named pipes are one name for
// the whole computer), and no other user's program is answered.

// Which end the other process holds: the bridge asks about the server (the
// app), the app about each client (a bridge).
enum class PeerEnd { Server, Client };

// Whether the process at the other end of `socket` runs as this same user
// (Windows: its account; Linux and macOS: its user id). False, with `why`,
// when it does not, or when that cannot be told (never assumed).
[[nodiscard]] bool peerIsThisUser(const QLocalSocket& socket, PeerEnd other, QString& why);

// The check the app and the bridge use (tests give their own).
using PeerCheck = std::function<bool(const QLocalSocket& socket, PeerEnd other, QString& why)>;

// The folder this user's local sockets go in, only this user may enter it
// (Linux: the runtime folder; macOS: the per-user temporary folder). Empty
// on Windows: a named pipe has no folder (its access list keeps other users
// out, and peerIsThisUser catches one that took the name first).
[[nodiscard]] QString privateSocketFolder();

} // namespace gigchain::mcp
