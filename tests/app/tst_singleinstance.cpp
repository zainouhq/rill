#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QLocalSocket>
#include <cstdlib>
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
    void defaultPathAvoidsTmp() {
        const QByteArray oldXdg = qgetenv("XDG_RUNTIME_DIR");
        qunsetenv("XDG_RUNTIME_DIR");
        const QString path = SingleInstance::defaultSocketPath();
        if (!oldXdg.isEmpty()) qputenv("XDG_RUNTIME_DIR", oldXdg);
        QVERIFY(!path.startsWith("/tmp/"));
        QVERIFY(path.endsWith("/rill.sock"));
    }
    void oversizedLineIsDropped() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QVERIFY(a.tryListen());
        QSignalSpy spy(&a, &SingleInstance::messageReceived);
        QLocalSocket client;
        client.connectToServer(sock);
        QVERIFY(client.waitForConnected(1000));
        const QByteArray huge(8192, 'x');
        client.write(huge);
        QVERIFY(client.waitForBytesWritten(1000));
        QTRY_VERIFY(client.state() == QLocalSocket::UnconnectedState);
        QCOMPARE(spy.count(), 0);
    }
    void socketIsOwnerOnly() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QVERIFY(a.tryListen());
        const auto perms = QFileInfo(sock).permissions();
        QVERIFY(!perms.testFlag(QFileDevice::ReadGroup));
        QVERIFY(!perms.testFlag(QFileDevice::WriteGroup));
        QVERIFY(!perms.testFlag(QFileDevice::ReadOther));
        QVERIFY(!perms.testFlag(QFileDevice::WriteOther));
    }
};
QTEST_GUILESS_MAIN(tst_singleinstance)
#include "tst_singleinstance.moc"
