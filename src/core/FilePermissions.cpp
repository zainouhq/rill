#include "FilePermissions.h"
#include <QFile>
#ifdef Q_OS_WIN
#include "WindowsUser.h"
#include <QDir>
#include <aclapi.h>
#endif

namespace rill {

bool restrictToOwner(const QString& path) {
#ifdef Q_OS_WIN
    // QFile::setPermissions only changes the Windows read-only attribute.
    // Replace inherited grants with a protected ACL for the current user. The
    // file must still support SQLite cleanup and QSettings' atomic replacement.
    auto sid = currentUserSid();
    if (sid.isEmpty()) return false;
    alignas(DWORD) BYTE storage[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE];
    auto acl = reinterpret_cast<PACL>(storage);
    if (!InitializeAcl(acl, sizeof storage, ACL_REVISION)
        || !AddAccessAllowedAce(acl, ACL_REVISION, FILE_GENERIC_READ | FILE_GENERIC_WRITE | DELETE | WRITE_DAC, sid.data()))
        return false;
    const auto native = QDir::toNativeSeparators(path);
    HANDLE file = CreateFileW(qUtf16Printable(native), READ_CONTROL | WRITE_DAC, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const auto close = qScopeGuard([&] { CloseHandle(file); });
    return SetSecurityInfo(file, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                           nullptr, nullptr, acl, nullptr) == ERROR_SUCCESS;
#else
    return QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
#endif
}

}
