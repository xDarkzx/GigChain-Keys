#include "PeerCheck.h"

#include <QLocalSocket>
#include <QStandardPaths>

#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

using namespace Qt::StringLiterals;

namespace gigchain::mcp {

bool peerIsThisUser(const QLocalSocket& socket, PeerEnd /*other*/, QString& why)
{
    const auto fd = static_cast<int>(socket.socketDescriptor());
    if (fd < 0) {
        why = u"The other program could not be told: the connection has no socket"_s;
        return false;
    }
    ucred peer{};
    socklen_t size = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0) {
        why = u"The other program could not be told (%1)"_s.arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }
    if (peer.uid != geteuid()) {
        why = u"The program at the other end (process %1) runs as another user"_s.arg(peer.pid);
        return false;
    }
    return true;
}

QString privateSocketFolder()
{
    // (XDG_RUNTIME_DIR, 0700; Qt makes a private one where there is none.)
    return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
}

} // namespace gigchain::mcp
