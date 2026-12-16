#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QLocalSocket>
#include <QProcess>
#include <QThread>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "SingleInstance.h"

namespace {
// Launches this test binary in its --contend helper mode (see main()). Real processes rather than fork():
// on macOS a forked child of a process that has touched CoreFoundation must not use it before exec().
std::unique_ptr<QProcess> contender(const QString& sock, int holdMs) {
    auto p = std::make_unique<QProcess>();
    p->start(QCoreApplication::applicationFilePath(), {"--contend", sock, QString::number(holdMs)});
    return p;
}
}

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
            std::vector<std::unique_ptr<QProcess>> children;
            for (int i = 0; i < 6; ++i) children.push_back(contender(sock, 500));   // each holds its role 500 ms
            for (auto& c : children) {                                               // all parked at the barrier
                QVERIFY(c->waitForStarted(5000));
                while (!c->canReadLine()) QVERIFY(c->waitForReadyRead(5000));
            }
            for (auto& c : children) c->write("g");                                  // released together
            for (auto& c : children) QVERIFY(c->waitForBytesWritten(1000));
            int primaries = 0, forwards = 0;
            for (auto& c : children) {
                QVERIFY(c->waitForFinished(10000));
                QCOMPARE(c->exitStatus(), QProcess::NormalExit);
                primaries += c->exitCode() == SingleInstance::Primary;
                forwards += c->exitCode() == SingleInstance::Forward;
            }
            QCOMPARE(primaries, 1);
            QCOMPARE(forwards, int(children.size()) - 1);
        }
    }
    void crashedPrimaryIsReplaced() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        const auto c = contender(sock, 0);   // becomes primary, then dies without releasing anything
        QVERIFY(c->waitForStarted(5000));
        c->write("g");
        QVERIFY(c->waitForFinished(10000));
        QCOMPARE(c->exitCode(), int(SingleInstance::Primary));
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
        SingleInstance tooLong(dir.path() + '/' + QString(120, 'x') + ".sock");   // past sun_path (108 bytes; 104 on macOS)
        QCOMPARE(tooLong.tryListen(), SingleInstance::Error);
        QVERIFY(!tooLong.errorString().isEmpty());
    }
    void databaseOverridesUseDistinctSockets() {
        QTemporaryDir dir;
        const auto primary = dir.filePath("primary.db"), other = dir.filePath("other.db");
        QCOMPARE(SingleInstance::socketForDatabase(primary, primary), SingleInstance::defaultSocketPath());
        const auto socket = SingleInstance::socketForDatabase(other, primary);
        QVERIFY(socket != SingleInstance::defaultSocketPath());
        QFile db(other);
        QVERIFY(db.open(QIODevice::WriteOnly));
        db.close();
        QCOMPARE(SingleInstance::socketForDatabase(dir.filePath("./other.db"), primary), socket);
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
// `tst_singleinstance --contend <socket> <holdMs>`: reports "ready", waits for a byte on stdin (the
// release), tries to become primary, holds the role for holdMs, then exits with it via _Exit(), skipping
// every destructor exactly as a crash would.
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc == 4 && qstrcmp(argv[1], "--contend") == 0) {
        std::fputs("ready\n", stdout);
        std::fflush(stdout);
        char go = 0;
        if (std::fread(&go, 1, 1, stdin) != 1) std::_Exit(100);
        SingleInstance s(QString::fromLocal8Bit(argv[2]));
        const int role = int(s.tryListen());
        QThread::msleep(QByteArray(argv[3]).toULong());
        std::_Exit(role);
    }
    tst_singleinstance test;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&test, argc, argv);
}
#include "tst_singleinstance.moc"
