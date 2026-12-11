#include "PeerCheck.h"

#include <QLocalSocket>

#include <windows.h>

#include <bit>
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
    // TOKEN_USER is followed by its SID: whole TOKEN_USERs enough to hold `size` bytes (aligned as one).
    std::vector<TOKEN_USER> buffer((size + sizeof(TOKEN_USER) - 1) / sizeof(TOKEN_USER));
    const auto bytes = static_cast<DWORD>(buffer.size() * sizeof(TOKEN_USER));
    if (size == 0 || GetTokenInformation(token.get(), TokenUser, buffer.data(), bytes, &size) == 0) {
        why = u"its account could not be read (%1)"_s.arg(lastError());
        return false;
    }
    const PSID user = buffer.front().User.Sid;
    const DWORD length = GetLengthSid(user);
    sid.resize(length);
    if (CopySid(length, sid.data(), user) == 0) {
        why = u"its account could not be read (%1)"_s.arg(lastError());
        return false;
    }
    return true;
}

} // namespace

bool peerIsThisUser(const QLocalSocket& socket, PeerEnd other, QString& why)
{
    // Qt gives the pipe's handle as a number the size of a pointer: the same bits, as a HANDLE.
    static_assert(sizeof(qintptr) == sizeof(HANDLE));
    auto* const pipe = std::bit_cast<HANDLE>(socket.socketDescriptor());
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
