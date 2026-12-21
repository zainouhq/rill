#include "AppController.h"
#include "SignInError.h"
#include "sources/MinifluxClient.h"
#include <QtConcurrentRun>
#include <QUuid>
#include <QScopedValueRollback>

using namespace rill;

namespace {
// The result may be destroyed without running the UI continuation at shutdown.
// Keep ownership of the new slot until the database or explicit cleanup takes it.
struct StagedKey {
    std::shared_ptr<MinifluxKeyring> keys;
    QString slot;
    ~StagedKey() { if (keys) keys->remove(slot); }
};
}

void AppController::cancelMinifluxSetup() {
    ++m_minifluxSession;
}

void AppController::forgetMinifluxKey(const AccountRecord& account) {
    const auto slot = MinifluxKeyring::slotFor(account);
    // Legacy duplicate rows can still reference the same keyring entry.
    for (const auto& other : m_store.accounts())
        if (other.kind == "miniflux" && MinifluxKeyring::slotFor(other) == slot) return;
    QtConcurrent::run([keys = m_minifluxKeys, slot] {
        return keys->remove(slot);
    }).then(this, [this](bool removed) {
        if (!removed) emit toast("Could not remove the old Miniflux key from the keyring. Revoke it on the server.");
    });
}

void AppController::setupMiniflux(qint64 accountId, const QString& name, const QString& endpoint,
                                  const QString& key, bool testOnly) {
    const auto session = ++m_minifluxSession;
    const auto previous = m_store.account(accountId);
    if (accountId && (!previous || previous->kind != "miniflux"))
        return emit minifluxSetupFinished("Miniflux account no longer exists.");

    auto* client = new MinifluxClient(this);
    const auto secret = key.toUtf8();
    client->authenticate(previous ? previous->endpoint : endpoint, secret,
        [this, client, session, previous, name, testOnly, secret](Result<QString> result) {
        client->deleteLater();
        if (session != m_minifluxSession) return;
        if (!result.ok) {
            using Invalid = MinifluxClient::InvalidInput;
            if (client->invalidInput() != Invalid::None)
                return emit minifluxSetupFinished(result.error, client->invalidInput() == Invalid::Endpoint);
            const auto error = signInError("Miniflux", client->lastStatus(), client->timedOut());
            return emit minifluxSetupFinished(error.message, error.serverField);
        }
        if (previous && result.value != previous->username)
            return emit minifluxSetupFinished("This key belongs to a different Miniflux user.");

        AccountRecord a;
        a.kind = "miniflux";
        a.name = name.trimmed().isEmpty() ? QStringLiteral("Miniflux") : name.trimmed();
        a.endpoint = previous ? previous->endpoint : client->endpoint(); // keyring slots bind the stored spelling
        a.username = result.value; // immutable server user ID
        if (!previous) {
            if (const auto existing = m_store.matchingAccount(a))
                return emit accountAlreadyConnected(a.kind, existing);
        }
        if (testOnly) return emit minifluxSetupFinished({});
        // Stage a new slot so a failed rotation leaves the old credential usable.
        a.authToken = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QtConcurrent::run([keys = m_minifluxKeys, slot = MinifluxKeyring::slotFor(a), secret] {
            if (!keys->write(slot, secret)) return std::shared_ptr<StagedKey>{};
            return std::make_shared<StagedKey>(keys, slot);
        }).then(this, [this, a, previous, session](const std::shared_ptr<StagedKey>& staged) {
            if (staged) staged->keys.reset(); // From here cleanup uses the worker pool.
            if (session != m_minifluxSession) {
                if (staged) forgetMinifluxKey(a);
                return;
            }
            if (!staged) return emit minifluxSetupFinished("Could not save the key. Check that the system keyring is available and unlocked.");
            qint64 id = 0;
            qint64 duplicate = 0;
            if (!previous) id = m_store.addAccount(a, &duplicate);
            else {
                // Rotation synchronously cancels the outstanding network job.
                // Its replacement is already scheduled by this continuation.
                QScopedValueRollback rotating(m_rotatingMiniflux, previous->id);
                if (m_store.replaceCredential(*previous, a.authToken)) id = previous->id;
            }
            if (!id) {
                forgetMinifluxKey(a);
                if (duplicate) return emit accountAlreadyConnected(a.kind, duplicate);
                return emit minifluxSetupFinished("Could not save the Miniflux account.");
            }
            if (previous) forgetMinifluxKey(*previous);
            emit minifluxSetupFinished({});
            emit accountSetupSucceeded(id);
            refreshAccount(id);
        });
    });
}
