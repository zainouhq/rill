#include "sources/MinifluxKeyring.h"
#include <QScopeGuard>
#include <QUuid>
#include <QtTest>

using namespace rill;

class tst_minifluxkeyring_windows : public QObject {
    Q_OBJECT
private slots:
    void windowsKeyringRoundTrip() {
        AccountRecord account;
        account.endpoint = "https://example.invalid/reader";
        account.username = "7";
        account.authToken = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto slot = MinifluxKeyring::slotFor(account);
        account.username = "8";
        const auto other = MinifluxKeyring::slotFor(account);
        auto store = MinifluxKeyring::platform();
        const auto cleanup = qScopeGuard([&] {
            store->remove(slot);
            store->remove(other);
        });

        const auto sample = QUuid::createUuid().toByteArray();
        const auto second = QUuid::createUuid().toByteArray();
        QVERIFY(store->read(slot).isEmpty());
        QVERIFY(store->write(slot, sample));
        QVERIFY(store->read(other).isEmpty());
        QVERIFY(store->write(other, second));

        store = MinifluxKeyring::platform();
        QCOMPARE(store->read(slot), sample);
        // A rejected write must leave the existing credential intact.
        QVERIFY(!store->write(slot, {}));
        QVERIFY(!store->write(slot, QByteArray(4096, 'x')));
        QCOMPARE(store->read(slot), sample);
        QVERIFY(store->remove(slot));
        QVERIFY(store->read(slot).isEmpty());
        QVERIFY(store->remove(slot));
        QCOMPARE(store->read(other), second);
        QVERIFY(store->remove(other));
    }
};

QTEST_GUILESS_MAIN(tst_minifluxkeyring_windows)
#include "tst_minifluxkeyring_windows.moc"
