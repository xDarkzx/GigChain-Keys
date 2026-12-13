#include "PeerCheck.h"

#include <QDir>
#include <QLocalSocket>

#include <sys/types.h>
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
    uid_t uid = 0;
    gid_t gid = 0;
    if (getpeereid(fd, &uid, &gid) != 0) {
        why = u"The other program could not be told (%1)"_s.arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }
    if (uid != geteuid()) {
        why = u"The program at the other end runs as another user"_s;
        return false;
    }
    return true;
}

QString privateSocketFolder()
{
    // ($TMPDIR: this user's own, 0700, and short: socket paths are limited to 104 bytes.)
    return QDir::tempPath();
}

} // namespace gigchain::mcp
