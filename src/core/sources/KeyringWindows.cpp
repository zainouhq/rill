#include "Keyring.h"
#include <QScopeGuard>
#include <qt_windows.h>
#include <string>
#include <wincred.h>

namespace rill {
namespace {
class WindowsKeyring final : public Keyring {
    const QString m_service;

public:
    explicit WindowsKeyring(const QString& service) : m_service(service) {}

private:
    std::wstring targetName(const QString& slot) const {
        return (m_service + u'/' + slot).toStdWString();
    }

    QByteArray read(const QString& slot) override {
        const auto target = targetName(slot);
        PCREDENTIALW credential = nullptr;
        if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &credential)) return {};
        const auto cleanup = qScopeGuard([credential] {
            if (credential->CredentialBlob)
                SecureZeroMemory(credential->CredentialBlob, credential->CredentialBlobSize);
            CredFree(credential);
        });
        return QByteArray(reinterpret_cast<const char*>(credential->CredentialBlob), credential->CredentialBlobSize);
    }

    bool write(const QString& slot, const QByteArray& key) override {
        if (key.isEmpty() || key.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE) return false;
        auto target = targetName(slot);
        CREDENTIALW credential{};
        credential.Type = CRED_TYPE_GENERIC;
        credential.TargetName = target.data();
        credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
        credential.CredentialBlobSize = static_cast<DWORD>(key.size());
        // CredWriteW takes the blob as input only, despite its mutable pointer type.
        credential.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(key.constData()));
        return CredWriteW(&credential, 0);
    }

    bool remove(const QString& slot) override {
        const auto target = targetName(slot);
        return CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND;
    }
};
}

std::shared_ptr<Keyring> Keyring::platform(const QString& service, const QString&) {
    return std::make_shared<WindowsKeyring>(service);
}

}
