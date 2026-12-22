#include "MinifluxKeyring.h"
#include <QCryptographicHash>

namespace rill {

QString MinifluxKeyring::slotFor(const AccountRecord& account) {
    // Bind the random reference to the server and user. A changed endpoint
    // must not receive the credential of the previous one.
    const auto identity = account.endpoint + '\n' + account.username + '\n' + account.authToken;
    return QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex());
}

std::shared_ptr<Keyring> MinifluxKeyring::platform() {
    return Keyring::platform(QStringLiteral("org.rill.Rill.Miniflux"), QStringLiteral("Rill Miniflux"));
}

}
