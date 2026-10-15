#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QLocalSocket>
#include <QThread>
#include <cstdlib>
#include <memory>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include "SingleInstance.h"

class tst_singleinstance : public QObject {
    Q_OBJECT
private slots:
    void firstListensSecondForwards() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        SingleInstance b(sock);
        QCOMPARE(b.tryListen(), SingleInstance::Forward);
        QSignalSpy spy(&a, &SingleInstance::messageReceived);
        QVERIFY(SingleInstance::sendToPrimary(sock, "raise"));
        QTRY_COMPARE(spy.count(), 1);
    }
    void heldLockForwardsEvenBeforeTheSocketExists() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        QLockFile held(sock + ".lock");
        QVERIFY(held.tryLock());
        SingleInstance b(sock);
        QCOMPARE(b.tryListen(), SingleInstance::Forward);
        QVERIFY(!QFileInfo::exists(sock));
    }
    void concurrentLaunchesElectOnePrimary() {
        // Regression: probe → remove → listen without a lock let every simultaneous launch become primary.
        for (int round = 0; round < 5; ++round) {
            QTemporaryDir dir;
            const QString sock = dir.path() + "/rill.sock";
            int go[2]; QCOMPARE(::pipe(go), 0);
            QList<pid_t> children;
            for (int i = 0; i < 6; ++i) {
                const pid_t pid = ::fork();
                QVERIFY(pid >= 0);
                if (pid == 0) {
                    ::close(go[1]);
                    char c; (void)!::read(go[0], &c, 1);   // released together when the parent closes the pipe
                    SingleInstance s(sock);
                    const SingleInstance::Role role = s.tryListen();
                    ::usleep(500 * 1000);                    // hold the role while the others race
                    ::_exit(int(role));
                }
                children << pid;
            }
            ::close(go[0]); ::close(go[1]);
            int primaries = 0, forwards = 0;
            for (const pid_t pid : children) {
                int status = 0;
                QCOMPARE(::waitpid(pid, &status, 0), pid);
                QVERIFY(WIFEXITED(status));
                primaries += WEXITSTATUS(status) == SingleInstance::Primary;
                forwards += WEXITSTATUS(status) == SingleInstance::Forward;
            }
            QCOMPARE(primaries, 1);
            QCOMPARE(forwards, int(children.size()) - 1);
        }
    }
    void crashedPrimaryIsReplaced() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        const pid_t pid = ::fork();
        QVERIFY(pid >= 0);
        if (pid == 0) {
            SingleInstance s(sock);
            ::_exit(s.tryListen() == SingleInstance::Primary ? 0 : 1);   // dies without releasing anything
        }
        int status = 0;
        QCOMPARE(::waitpid(pid, &status, 0), pid);
        QCOMPARE(WEXITSTATUS(status), 0);
        QVERIFY(QFileInfo::exists(sock + ".lock"));
        QVERIFY(QFileInfo::exists(sock));
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
    }
    void sendRetriesUntilPrimaryListens() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        bool sent = false;
        std::unique_ptr<QThread> sender(QThread::create([&] { sent = SingleInstance::sendToPrimary(sock, "raise", 3000); }));
        sender->start();
        QTest::qWait(300);   // the sender is already retrying
        SingleInstance a(sock);
        QSignalSpy spy(&a, &SingleInstance::messageReceived);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QVERIFY(sender->wait(5000));
        QVERIFY(sent);
        QTRY_COMPARE(spy.count(), 1);
    }
    void deliversMessagesLineByLine() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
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
    void staleSocketIsReplaced() {
        // A bound socket nobody listens on: what a crashed instance leaves behind.
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        qstrncpy(addr.sun_path, QFile::encodeName(sock).constData(), sizeof addr.sun_path);
        QCOMPARE(::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr), 0);
        ::close(fd);
        QVERIFY(QFileInfo::exists(sock));
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
    }
    void regularFileAtSocketPathIsKept() {
        QTemporaryDir dir;
        const QString path = dir.path() + "/notes.txt";
        QFile notes(path); QVERIFY(notes.open(QIODevice::WriteOnly)); notes.write("keep me"); notes.close();
        SingleInstance a(path);
        QCOMPARE(a.tryListen(), SingleInstance::Error);
        QVERIFY(a.errorString().contains("not a socket"));
        QVERIFY(notes.open(QIODevice::ReadOnly));
        QCOMPARE(notes.readAll(), QByteArray("keep me"));
    }
    void unusablePathIsAnErrorNotAnotherInstance() {
        SingleInstance missingDir("/nonexistent-rill-dir/rill.sock");
        QCOMPARE(missingDir.tryListen(), SingleInstance::Error);
        QVERIFY(!missingDir.errorString().isEmpty());
        QTemporaryDir dir;
        SingleInstance tooLong(dir.path() + '/' + QString(120, 'x') + ".sock");   // past sockaddr_un's 108 bytes
        QCOMPARE(tooLong.tryListen(), SingleInstance::Error);
        QVERIFY(!tooLong.errorString().isEmpty());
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
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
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
    void sendRefusesWhatThePrimaryWouldDrop() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QSignalSpy spy(&a, &SingleInstance::messageReceived);
        QVERIFY(!SingleInstance::sendToPrimary(sock, QByteArray(SingleInstance::MaxMessageSize + 1, 'x')));
        const QByteArray longest(SingleInstance::MaxMessageSize, 'y');
        QVERIFY(SingleInstance::sendToPrimary(sock, longest));
        QTRY_COMPARE(spy.count(), 1);
        QCOMPARE(spy[0][0].toByteArray(), longest);
    }
    void socketIsOwnerOnly() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        const auto perms = QFileInfo(sock).permissions();
        QVERIFY(!perms.testFlag(QFileDevice::ReadGroup));
        QVERIFY(!perms.testFlag(QFileDevice::WriteGroup));
        QVERIFY(!perms.testFlag(QFileDevice::ReadOther));
        QVERIFY(!perms.testFlag(QFileDevice::WriteOther));
    }
};
QTEST_GUILESS_MAIN(tst_singleinstance)
#include "tst_singleinstance.moc"
