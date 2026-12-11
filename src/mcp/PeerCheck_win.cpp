#include "PeerCheck.h"

#include <QLocalSocket>

#include <windows.h>

#include <memory>
#include <type_traits>
#include <vector>

using namespace Qt::StringLiterals;

namespace gigchain::mcp {
namespace {

struct HandleCloser
{
    void operator()(HANDLE handle) const
    {
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
};
using Handle = std::unique_ptr<std::remove_pointer_t<HANDLE>, HandleCloser>;

QString lastError()
{
    return u"Windows error %1"_s.arg(GetLastError());
}

// The account a process runs as (its token's user), as the bytes of its SID.
bool userOf(HANDLE process, std::vector<BYTE>& sid, QString& why)
{
    HANDLE opened = nullptr;
    if (OpenProcessToken(process, TOKEN_QUERY, &opened) == 0) {
        why = u"its account could not be read (%1)"_s.arg(lastError());
        return false;
    }
    const Handle token(opened);
    DWORD size = 0;
    (void)GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size); // (the size it needs)
    std::vector<BYTE> buffer(size);
    if (size == 0 || GetTokenInformation(token.get(), TokenUser, buffer.data(), size, &size) == 0) {
        why = u"its account could not be read (%1)"_s.arg(lastError());
        return false;
    }
    const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data()); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast) the system's layout
    const DWORD length = GetLengthSid(user->User.Sid);
    sid.resize(length);
    if (CopySid(length, sid.data(), user->User.Sid) == 0) {
        why = u"its account could not be read (%1)"_s.arg(lastError());
        return false;
    }
    return true;
}

} // namespace

bool peerIsThisUser(const QLocalSocket& socket, PeerEnd other, QString& why)
{
    auto* pipe = reinterpret_cast<HANDLE>(socket.socketDescriptor()); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr) Qt gives the pipe's handle
    if (socket.socketDescriptor() == -1 || pipe == nullptr) {
        why = u"The other program could not be told: the connection has no pipe"_s;
        return false;
    }
    ULONG pid = 0;
    const BOOL found = other == PeerEnd::Server ? GetNamedPipeServerProcessId(pipe, &pid) : GetNamedPipeClientProcessId(pipe, &pid);
    if (found == 0) {
        why = u"The other program could not be told (%1)"_s.arg(lastError());
        return false;
    }
    const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process) {
        // (Another account's program, or one with more rights than this one: not to be trusted either way.)
        why = u"The program at the other end (process %1) could not be looked at (%2): it may be another user's"_s.arg(pid).arg(lastError());
        return false;
    }
    std::vector<BYTE> theirs;
    std::vector<BYTE> mine;
    QString problem;
    if (!userOf(process.get(), theirs, problem)) {
        why = u"The program at the other end (process %1): %2"_s.arg(pid).arg(problem);
        return false;
    }
    if (!userOf(GetCurrentProcess(), mine, problem)) {
        why = u"This program: %1"_s.arg(problem);
        return false;
    }
    if (theirs != mine) {
        why = u"The program at the other end (process %1) runs as another user"_s.arg(pid);
        return false;
    }
    return true;
}

QString privateSocketFolder()
{
    return {};
}

} // namespace gigchain::mcp
