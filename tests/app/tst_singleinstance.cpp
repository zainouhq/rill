#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include "SingleInstance.h"

class tst_singleinstance : public QObject {
    Q_OBJECT
private slots:
    void firstListensSecondDoesNot() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QVERIFY(a.tryListen());
        SingleInstance b(sock);
        QVERIFY(!b.tryListen());
    }
    void deliversMessagesLineByLine() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QVERIFY(a.tryListen());
        QSignalSpy spy(&a, &SingleInstance::messageReceived);
        QVERIFY(SingleInstance::sendToPrimary(sock, "add https://example.com/post\n"));
        QVERIFY(SingleInstance::sendToPrimary(sock, "raise\n"));
        QTRY_COMPARE(spy.count(), 2);
        QCOMPARE(spy[0][0].toByteArray(), QByteArray("add https://example.com/post"));
        QCOMPARE(spy[1][0].toByteArray(), QByteArray("raise"));
    }
    void sendFailsWithoutPrimary() {
        QTemporaryDir dir;
        QVERIFY(!SingleInstance::sendToPrimary(dir.path() + "/none.sock", "raise\n", 200));
    }
    void staleSocketFileIsReplaced() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        QFile stale(sock); QVERIFY(stale.open(QIODevice::WriteOnly)); stale.close();
        SingleInstance a(sock);
        QVERIFY(a.tryListen());
    }
};
QTEST_GUILESS_MAIN(tst_singleinstance)
#include "tst_singleinstance.moc"
