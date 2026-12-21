#pragma once
#include <QByteArray>
#include <QScopeGuard>
#include <qt_windows.h>

namespace rill {

inline QByteArray userSid(HANDLE process) {
    HANDLE token;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return {};
    const auto close = qScopeGuard([&] { CloseHandle(token); });
    alignas(TOKEN_USER) BYTE storage[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size;
    if (!GetTokenInformation(token, TokenUser, storage, sizeof storage, &size)) return {};
    const auto sid = reinterpret_cast<TOKEN_USER*>(storage)->User.Sid;
    return QByteArray(static_cast<const char*>(sid), GetLengthSid(sid));
}

inline const QByteArray& currentUserSid() {
    static const QByteArray sid = userSid(GetCurrentProcess());
    return sid;
}

}
