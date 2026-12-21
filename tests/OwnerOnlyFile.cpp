#include "OwnerOnlyFile.h"
#include <QtTest>
#ifdef Q_OS_WIN
#include <QScopeGuard>
#include <qt_windows.h>
#include <aclapi.h>
#endif

// Inspect the actual file ACL on Windows. QFile's group/other bits there are
// inferred from the read-only attribute unless NTFS permission checks are enabled.
void verifyOwnerOnlyFile(const QString& path) {
#ifdef Q_OS_WIN
    auto native = QDir::toNativeSeparators(path);
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const auto status = GetNamedSecurityInfoW(reinterpret_cast<wchar_t*>(native.data()), SE_FILE_OBJECT,
                                               DACL_SECURITY_INFORMATION, nullptr, nullptr, &acl, nullptr, &descriptor);
    QCOMPARE(status, DWORD(ERROR_SUCCESS));
    const auto freeDescriptor = qScopeGuard([&] { LocalFree(descriptor); });
    QVERIFY(acl);
    SECURITY_DESCRIPTOR_CONTROL control;
    DWORD revision;
    QVERIFY(GetSecurityDescriptorControl(descriptor, &control, &revision));
    QVERIFY(control & SE_DACL_PROTECTED);
    QCOMPARE(acl->AceCount, WORD(1));
    void* entry = nullptr;
    QVERIFY(GetAce(acl, 0, &entry));
    auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(entry);
    QCOMPARE(ace->Header.AceType, BYTE(ACCESS_ALLOWED_ACE_TYPE));
    QVERIFY(ace->Mask & FILE_READ_DATA);
    QVERIFY(ace->Mask & FILE_WRITE_DATA);
    HANDLE token;
    QVERIFY(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token));
    const auto closeToken = qScopeGuard([&] { CloseHandle(token); });
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size;
    QVERIFY(GetTokenInformation(token, TokenUser, user, sizeof user, &size));
    QVERIFY(EqualSid(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, &ace->SidStart));
#else
    const auto perms = QFileInfo(path).permissions();
    QCOMPARE(perms & (QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup |
                      QFile::ReadOther | QFile::WriteOther | QFile::ExeOther), QFile::Permissions());
    QVERIFY(perms & QFile::ReadOwner);
    QVERIFY(perms & QFile::WriteOwner);
#endif
}
