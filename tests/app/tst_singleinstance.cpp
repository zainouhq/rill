#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QProcess>
#include <QThread>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include "SingleInstance.h"

namespace {
// Launches this test binary in its --contend helper mode (see main()). Real processes rather than fork():
// on macOS a forked child of a process that has touched CoreFoundation must not use it before exec().
std::unique_ptr<QProcess> contender(const QString& sock, int holdMs, const QString& aliasRoot = QDir::tempPath()) {
    auto p = std::make_unique<QProcess>();
    p->start(QCoreApplication::applicationFilePath(), {"--contend", sock, QString::number(holdMs), aliasRoot});
    return p;
}

// The longest socket path Qt accepts (sun_path less two bytes), and a path of exactly `length` bytes.
constexpr qsizetype kMaxSocketPath = qsizetype(sizeof(sockaddr_un::sun_path)) - 2;
QString pathOfLength(const QString& dir, qsizetype length) {
    Q_ASSERT(length > dir.size() + 1);
    return dir + '/' + QString(length - dir.size() - 1, 'x');
}

// A short private root under /tmp, whatever TMPDIR says, holding both the alias directory (rill-<uid>)
// and the long socket paths built for a test: the real /tmp/rill-<uid> is never touched.
struct AliasRoot {
    QTemporaryDir dir{QStringLiteral("/tmp/rsi-XXXXXX")};
    QString base = QFileInfo(dir.path()).canonicalFilePath();   // /private/tmp/... on macOS: lengths count from here
    AliasRoot() { SingleInstance::setAliasRootForTesting(dir.path()); }
    ~AliasRoot() { SingleInstance::setAliasRootForTesting(QDir::tempPath()); }   // the suite's root
    QString aliasDir() const { return dir.path() + QStringLiteral("/rill-%1").arg(::getuid()); }
    QStringList aliases() const { return QDir(aliasDir()).entryList(QDir::System | QDir::NoDotAndDotDot); }
    QString subdir(const QString& name) const {   // a directory under the root
        const QString path = base + '/' + name;
        QDir().mkpath(path);
        return path;
    }
};
}

class tst_singleinstance : public QObject {
    Q_OBJECT
    // Every QTemporaryDir and the default alias root live in a short private directory under /tmp, so
    // the paths the tests build keep their intended lengths whatever TMPDIR the runner sets (macOS, CI).
    QTemporaryDir m_root{QStringLiteral("/tmp/rsi-XXXXXX")};
    QByteArray m_oldTmp = qgetenv("TMPDIR"), m_oldRuntime = qgetenv("XDG_RUNTIME_DIR");
private slots:
    void initTestCase() {
        QVERIFY(m_root.isValid());
        qputenv("TMPDIR", m_root.path().toLocal8Bit());
        qputenv("XDG_RUNTIME_DIR", m_root.path().toLocal8Bit());   // library locks: never the user's own
        SingleInstance::setAliasRootForTesting(m_root.path());
    }
    void cleanupTestCase() {
        if (m_oldTmp.isEmpty()) qunsetenv("TMPDIR"); else qputenv("TMPDIR", m_oldTmp);
        if (m_oldRuntime.isEmpty()) qunsetenv("XDG_RUNTIME_DIR"); else qputenv("XDG_RUNTIME_DIR", m_oldRuntime);
        SingleInstance::setAliasRootForTesting(QStringLiteral("/tmp"));
    }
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
    }
    void longPathIsReachedThroughAPrivateAlias() {
        // Regression: past sun_path the primary only warned and kept the lock, so every later launch,
        // --add and feed: link failed with "cannot reach the running Rill instance".
        AliasRoot root;
        const QString sock = pathOfLength(root.subdir(QString(60, 'd')), 160);
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QVERIFY2(a.errorString().isEmpty(), qPrintable(a.errorString()));
        QVERIFY(QFileInfo::exists(sock + ".lock"));   // the election still runs on the configured path
        QVERIFY(!QFileInfo::exists(sock));
        QCOMPARE(root.aliases().size(), 1);
        QVERIFY(root.aliases().first().endsWith(".sock"));
        const auto open = QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                        | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther;
        QCOMPARE(QFileInfo(root.aliasDir()).permissions() & open, QFileDevice::Permissions());
        SingleInstance b(sock);
        QCOMPARE(b.tryListen(), SingleInstance::Forward);
        QSignalSpy spy(&a, &SingleInstance::messageReceived);
        QVERIFY(SingleInstance::sendToPrimary(sock, "add https://example.com/post"));
        QTRY_COMPARE(spy.count(), 1);
        QCOMPARE(spy[0][0].toByteArray(), QByteArray("add https://example.com/post"));
        // Another long path gets its own socket rather than reaching this primary.
        QVERIFY(!SingleInstance::sendToPrimary(sock + "2", "raise", 200));
    }
    void aliasIgnoresTheSendersTempDir() {
        // Regression: the alias once lived under each process's TMPDIR, so a launch from a shell with
        // another TMPDIR (nix-shell, pam_tmpdir) looked in the wrong directory.
        AliasRoot root;
        const QString sock = pathOfLength(root.base, 150);
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QSignalSpy spy(&a, &SingleInstance::messageReceived);
        QTemporaryDir other;
        const QByteArray old = qgetenv("TMPDIR");
        qputenv("TMPDIR", other.path().toLocal8Bit());
        const bool sent = SingleInstance::sendToPrimary(sock, "raise");
        if (old.isEmpty()) qunsetenv("TMPDIR"); else qputenv("TMPDIR", old);
        QVERIFY(sent);
        QTRY_COMPARE(spy.count(), 1);
    }
    void symlinkedSpellingReachesTheSameAlias() {
        // Both spellings open the same lock file, so the second must forward to the first's socket.
        AliasRoot root;
        const QString real = root.subdir("real"), link = root.base + "/link";
        QVERIFY(QFile::link(real, link));
        const QString name = QString(120, 'n');
        SingleInstance a(real + '/' + name);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        SingleInstance b(link + '/' + name);
        QCOMPARE(b.tryListen(), SingleInstance::Forward);
        QSignalSpy spy(&a, &SingleInstance::messageReceived);
        QVERIFY(SingleInstance::sendToPrimary(link + '/' + name, "raise"));
        QTRY_COMPARE(spy.count(), 1);
    }
    void shortAndLongSpellingsOfOneSocketMeet() {
        // A short real directory and a long symlink to it: one spelling fits, the other is past the
        // limit or inside the 9-byte band. Each must reach the other as primary, in either order.
        AliasRoot root;
        const QString real = root.subdir("r");
        for (const qsizetype linkLength : {kMaxSocketPath - 6, kMaxSocketPath + 20}) {
            const QString link = pathOfLength(root.base, linkLength);
            QVERIFY(QFile::link(real, link));
            for (const bool shortFirst : {true, false}) {
                const QString shortSock = real + "/s", longSock = link + "/s";
                SingleInstance a(shortFirst ? shortSock : longSock);
                QCOMPARE(a.tryListen(), SingleInstance::Primary);
                const QString other = shortFirst ? longSock : shortSock;
                SingleInstance b(other);
                QCOMPARE(b.tryListen(), SingleInstance::Forward);
                QSignalSpy spy(&a, &SingleInstance::messageReceived);
                QVERIFY2(SingleInstance::sendToPrimary(other, "raise"),
                         qPrintable(QStringLiteral("link %1 bytes, short first %2").arg(linkLength).arg(shortFirst)));
                QTRY_COMPARE(spy.count(), 1);
            }
            QVERIFY(QFile::remove(link));
        }
    }
    void socketPathAtTheLimitIsUsedAsIs() {
        AliasRoot root;
        const QString fits = pathOfLength(root.base, kMaxSocketPath);
        SingleInstance a(fits);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QVERIFY(QFileInfo::exists(fits));
        QVERIFY(!QFileInfo::exists(root.aliasDir()));
        const QString over = pathOfLength(root.base, kMaxSocketPath + 1);
        SingleInstance b(over);
        QCOMPARE(b.tryListen(), SingleInstance::Primary);
        QVERIFY(!QFileInfo::exists(over));
        QCOMPARE(root.aliases().size(), 1);
    }
    void shortNameInADeepDirectoryIsAliased() {
        // Qt binds <parent>/XXXXXX/s first, so a parent past the limit less 9 bytes fails even when
        // the whole path fits: `--socket <98-byte dir>/s` is 100 bytes and still cannot be bound.
        AliasRoot root;
        const QString parent = pathOfLength(root.base, kMaxSocketPath - 8);
        QVERIFY(QDir().mkpath(parent));
        const QString sock = parent + "/s";
        QVERIFY(sock.size() <= kMaxSocketPath);
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QCOMPARE(root.aliases().size(), 1);
        QSignalSpy spy(&a, &SingleInstance::messageReceived);
        QVERIFY(SingleInstance::sendToPrimary(sock, "raise"));
        QTRY_COMPARE(spy.count(), 1);
        const QString roomy = pathOfLength(root.base, kMaxSocketPath - 9) + "/s";   // parent leaves the 9 bytes
        QVERIFY(QDir().mkpath(QFileInfo(roomy).path()));
        SingleInstance b(roomy);
        QCOMPARE(b.tryListen(), SingleInstance::Primary);
        QVERIFY(QFileInfo::exists(roomy));
    }
    void crashedLongPathPrimaryIsReplaced() {
        AliasRoot root;
        const QString sock = pathOfLength(root.base, 150);
        const auto c = contender(sock, 0, root.dir.path());   // leaves its lock and alias socket behind
        QVERIFY(c->waitForStarted(5000));
        c->write("g");
        QVERIFY(c->waitForFinished(10000));
        QCOMPARE(c->exitCode(), int(SingleInstance::Primary));
        QCOMPARE(root.aliases().size(), 1);
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QSignalSpy spy(&a, &SingleInstance::messageReceived);
        QVERIFY(SingleInstance::sendToPrimary(sock, "raise"));
        QTRY_COMPARE(spy.count(), 1);
    }
    void regularFileAtTheAliasIsKept() {
        AliasRoot root;
        const QString sock = pathOfLength(root.base, 150);
        QString alias;
        {
            SingleInstance first(sock);
            QCOMPARE(first.tryListen(), SingleInstance::Primary);
            QCOMPARE(root.aliases().size(), 1);
            alias = root.aliasDir() + '/' + root.aliases().first();
        }   // a clean exit removes the socket
        QVERIFY(!QFileInfo::exists(alias));
        QFile notes(alias); QVERIFY(notes.open(QIODevice::WriteOnly)); notes.write("keep me"); notes.close();
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Error);
        QVERIFY2(a.errorString().contains("not a socket"), qPrintable(a.errorString()));
        QVERIFY(notes.open(QIODevice::ReadOnly));
        QCOMPARE(notes.readAll(), QByteArray("keep me"));
    }
    void sharedAliasDirectoryIsRefusedButStillLocks() {
        // Someone else's or a world-writable directory could hold an impostor socket that reads the URLs.
        AliasRoot root;
        const QString sock = pathOfLength(root.base, 150);
        QVERIFY(QDir().mkpath(root.aliasDir()));
        QVERIFY(QFile::setPermissions(root.aliasDir(), QFileDevice::Permissions(0x7777)));
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Error);
        QVERIFY2(a.errorString().contains("not a private directory"), qPrintable(a.errorString()));
        SingleInstance b(sock);
        QCOMPARE(b.tryListen(), SingleInstance::Forward);   // the lock still keeps a second Rill off the library
        QVERIFY(!SingleInstance::sendToPrimary(sock, "raise", 200));
        QVERIFY(root.aliases().isEmpty());
        QVERIFY(QDir().rmdir(root.aliasDir()));
        QVERIFY(QFile::link(root.base, root.aliasDir()));   // a symlink, even to a private directory of ours
        SingleInstance c(pathOfLength(root.base, 151));
        QCOMPARE(c.tryListen(), SingleInstance::Error);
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

    // Versioned requests: the primary acknowledges at once and answers when the work is done.
    void requestIsAcknowledgedThenAnswered() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QJsonObject seen;
        connect(&a, &SingleInstance::requestReceived, this, [&](InstanceRequest* request) {
            seen = request->body();
            QTimer::singleShot(200, request, [request] { request->finish({{"exit", 0}, {"result", QJsonObject{{"changed", 2}}}}); });
        });
        QStringList ids;
        for (int i = 1; i <= 1000; ++i) ids << QString::number(9007199254740993LL + i);   // far above the legacy line limit
        SingleInstance::Response response;
        const QJsonObject body{{"command", "read"}, {"ids", QJsonArray::fromStringList(ids)}};
        std::unique_ptr<QThread> client(QThread::create([&] { response = SingleInstance::request(sock, body, 5000); }));
        client->start();
        QTRY_VERIFY(client->isFinished());
        QCOMPARE(response.status, SingleInstance::Response::Done);
        QCOMPARE(response.body.value("result").toObject().value("changed").toInt(), 2);
        QCOMPARE(seen.value("command").toString(), "read");
        QCOMPARE(seen.value("ids").toArray().size(), 1000);
        QCOMPARE(seen.value("version").toInt(), SingleInstance::ProtocolVersion);
    }
    void requestTimeoutAbandonsTheWork() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QPointer<InstanceRequest> pending;
        int abandoned = 0;
        connect(&a, &SingleInstance::requestReceived, this, [&](InstanceRequest* request) {
            pending = request;
            connect(request, &InstanceRequest::abandoned, this, [&] { ++abandoned; });
        });
        SingleInstance::Response response;
        QElapsedTimer timer;
        timer.start();
        std::unique_ptr<QThread> client(QThread::create([&] { response = SingleInstance::request(sock, {{"command", "refresh"}}, 400); }));
        client->start();
        QTRY_VERIFY(client->isFinished());
        QCOMPARE(response.status, SingleInstance::Response::TimedOut);
        QVERIFY(timer.elapsed() < 3000);
        QTRY_COMPARE(abandoned, 1);
        if (pending) {
            QVERIFY(!pending->isOpen());
            pending->finish({{"exit", 0}});   // a late answer goes nowhere
        }
    }
    void requestReadAfterTheClientGaveUpIsNotRun() {
        // The primary's event loop is stalled (here: blocked in wait()) past the client's acknowledgement
        // timeout. When it runs again, the buffered request must not start.
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QSignalSpy spy(&a, &SingleInstance::requestReceived);
        SingleInstance::Response response;
        std::unique_ptr<QThread> client(QThread::create([&] {
            response = SingleInstance::request(sock, {{"command", "unsubscribe"}}, 5000, 300);
        }));
        client->start();
        QVERIFY(client->wait(5000));
        QCOMPARE(response.status, SingleInstance::Response::NoAck);
        QTest::qWait(300);
        QCOMPARE(spy.count(), 0);
        // A request still within its acknowledgement deadline runs.
        std::unique_ptr<QThread> prompt(QThread::create([&] { response = SingleInstance::request(sock, {{"command", "read"}}, 2000); }));
        prompt->start();
        QTRY_COMPARE(spy.count(), 1);
        QVERIFY(prompt->wait(5000));
    }
    void requestPastItsSteadyClockDeadlineIsRefused() {
        // The client is still connected, so only the deadline, on the steady clock both processes share, refuses it.
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QSignalSpy spy(&a, &SingleInstance::requestReceived);
        QLocalSocket client;
        client.connectToServer(sock);
        QVERIFY(client.waitForConnected(1000));
        const auto now = QDeadlineTimer::current().deadlineNSecs() / 1000000;
        const auto send = [&](const QString& id, qint64 ackBy) -> QJsonObject {
            client.write(QJsonDocument(QJsonObject{{"version", 1}, {"id", id}, {"command", "read"}, {"ackBy", ackBy}})
                             .toJson(QJsonDocument::Compact) + '\n');
            if (!QTest::qWaitFor([&] { return client.canReadLine(); }, 3000)) return {};
            return QJsonDocument::fromJson(client.readLine()).object();
        };
        const auto late = send("late", now - 1000);
        QVERIFY(late.value("done").toBool() && late.value("late").toBool());
        QCOMPARE(late.value("exit").toInt(), 1);
        QCOMPARE(spy.count(), 0);
        QVERIFY(send("timely", now + 5000).value("ack").toBool());
        QCOMPARE(spy.count(), 1);
    }
    void socketErrorDoesNotSurviveLibraryRetry() {
        QTemporaryDir dir;
        const auto socket = dir.filePath("custom.sock"), db = dir.filePath("reader.db");
        QLockFile starting(SingleInstance::libraryFiles(db) + ".lock");
        QVERIFY(starting.tryLock());
        QVERIFY(QFile(socket).open(QIODevice::WriteOnly));
        SingleInstance launcher(socket);
        QCOMPARE(launcher.tryListen(), SingleInstance::Error);
        QVERIFY(!launcher.errorString().isEmpty());
        QString owner;
        QVERIFY(!launcher.claimLibrary(db, &owner));
        QVERIFY(owner.isEmpty());   // the other process hasn't yet published its socket
        QVERIFY(QFile::remove(socket));
        QCOMPARE(launcher.tryListen(), SingleInstance::Primary);
        QVERIFY(!launcher.claimLibrary(db, &owner));
        QVERIFY(owner.isEmpty());
        QVERIFY(launcher.errorString().isEmpty());
        starting.unlock();
        QCOMPARE(launcher.tryListen(), SingleInstance::Primary);
        QVERIFY(launcher.claimLibrary(db, &owner));
    }

    void oneProcessWritesALibraryWhateverItsSocket() {
        // A window started with --socket and a command using the database's own socket take different
        // socket locks. The library's lock still lets only one of them write, and names its socket.
        QTemporaryDir dir;
        const QString db = dir.path() + "/feeds.db";
        QVERIFY(QFile(db).open(QIODevice::WriteOnly));
        auto window = std::make_unique<SingleInstance>(dir.path() + "/custom.sock");
        QCOMPARE(window->tryListen(), SingleInstance::Primary);
        QString owner;
        QVERIFY(window->claimLibrary(db, &owner));
        {
            SingleInstance command(dir.path() + "/derived.sock");
            QCOMPARE(command.tryListen(), SingleInstance::Primary);
            QVERIFY(!command.claimLibrary(QDir(dir.path()).filePath("./feeds.db"), &owner));
            QCOMPARE(owner, QFileInfo(dir.path() + "/custom.sock").absoluteFilePath());
            QVERIFY(!command.ownsLock());   // it gave up its socket, so the next command reaches the owner too
            SingleInstance next(dir.path() + "/derived.sock");
            QCOMPARE(next.tryListen(), SingleInstance::Primary);
            // The record sits beside a library in a directory only this user can write, readable by this
            // user only. One that names no absolute path is not followed.
            const QString record = SingleInstance::libraryFiles(db) + ".socket";
            QCOMPARE(record, QFileInfo(db).canonicalFilePath() + ".rill.socket");
            QCOMPARE(QFileInfo(record).permissions() & ~(QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser),
                     QFile::Permissions());
            QVERIFY(!next.claimLibrary(db, &owner));
            QCOMPARE(owner, QFileInfo(dir.path() + "/custom.sock").absoluteFilePath());
            QFile relative(record);
            QVERIFY(relative.open(QIODevice::WriteOnly | QIODevice::Truncate));
            relative.write("custom.sock");
            relative.close();
            QVERIFY(next.tryListen() == SingleInstance::Primary && !next.claimLibrary(db, &owner));
            QVERIFY(owner.isEmpty());
            // Nor is a link, even to a file of ours that names an absolute socket path.
            QFile target(dir.path() + "/elsewhere");
            QVERIFY(target.open(QIODevice::WriteOnly));
            target.write(QFile::encodeName(dir.path() + "/custom.sock"));
            target.close();
            QVERIFY(QFile::setPermissions(target.fileName(), QFile::ReadOwner | QFile::WriteOwner));
            QVERIFY(QFile::remove(record) && QFile::link(target.fileName(), record));
            QVERIFY(next.tryListen() == SingleInstance::Primary && !next.claimLibrary(db, &owner));
            QVERIFY(owner.isEmpty());
        }
        // Another library is not affected, and the library is free once its writer exits.
        const QString other = dir.path() + "/other.db";
        QVERIFY(QFile(other).open(QIODevice::WriteOnly));
        SingleInstance second(dir.path() + "/other.sock");
        QCOMPARE(second.tryListen(), SingleInstance::Primary);
        QVERIFY(second.claimLibrary(other, &owner));
        {
            SingleInstance gone(dir.path() + "/gone.sock");
            QCOMPARE(gone.tryListen(), SingleInstance::Primary);
            QVERIFY(!gone.claimLibrary(db, &owner));
        }
        window.reset();
        SingleInstance after(dir.path() + "/derived.sock");
        QCOMPARE(after.tryListen(), SingleInstance::Primary);
        QVERIFY(after.claimLibrary(db, &owner));
    }
    void libraryLockIgnoresTheEnvironment() {
        // A window from the desktop session and a command from cron or su see different XDG_RUNTIME_DIR
        // values, and so different sockets. They must still find the same library lock.
        QTemporaryDir dir;
        const QString db = dir.path() + "/feeds.db";
        QVERIFY(QFile(db).open(QIODevice::WriteOnly));
        QVERIFY(QDir(dir.path()).mkdir("session"));
        const QByteArray runtime = qgetenv("XDG_RUNTIME_DIR");
        QString owner;
        qputenv("XDG_RUNTIME_DIR", QFile::encodeName(dir.path() + "/session"));
        SingleInstance window(SingleInstance::socketForDatabase(db, dir.path() + "/default.db"));
        QCOMPARE(window.tryListen(), SingleInstance::Primary);
        QVERIFY(window.claimLibrary(db, &owner));
        qunsetenv("XDG_RUNTIME_DIR");
        const QString elsewhere = SingleInstance::socketForDatabase(db, dir.path() + "/default.db");
        qputenv("XDG_RUNTIME_DIR", runtime);
        SingleInstance command(dir.path() + "/cron.sock");
        QCOMPARE(command.tryListen(), SingleInstance::Primary);
        QVERIFY(!command.claimLibrary(db, &owner));
        QVERIFY(!owner.isEmpty() && owner != elsewhere);
        // A library in a directory others can write to keeps its lock in the private /tmp/rill-<uid> instead.
        QDir(dir.path()).mkdir("shared");
        QVERIFY(QFile::setPermissions(dir.path() + "/shared", QFile::Permissions(0x7777)));
        const QString shared = dir.path() + "/shared/feeds.db";
        QVERIFY(QFile(shared).open(QIODevice::WriteOnly));
        QVERIFY(SingleInstance::libraryFiles(shared).startsWith(m_root.path() + QStringLiteral("/rill-%1/").arg(::getuid())));
        SingleInstance first(dir.path() + "/first.sock"), second(dir.path() + "/second.sock");
        QVERIFY(first.tryListen() == SingleInstance::Primary && first.claimLibrary(shared, &owner));
        QVERIFY(second.tryListen() == SingleInstance::Primary && !second.claimLibrary(shared, &owner));
        QCOMPARE(owner, QFileInfo(dir.path() + "/first.sock").absoluteFilePath());
    }
    void libraryLockSurvivesAHostnameChange() {
        // A hostname can change while the window runs (a new network on a laptop). Its lock still counts.
        QTemporaryDir dir;
        const QString db = dir.path() + "/feeds.db";
        QVERIFY(QFile(db).open(QIODevice::WriteOnly));
        SingleInstance window(dir.path() + "/window.sock");
        QCOMPARE(window.tryListen(), SingleInstance::Primary);
        QString owner;
        QVERIFY(window.claimLibrary(db, &owner));
        QFile lock(SingleInstance::libraryFiles(db) + ".lock");
        QVERIFY(lock.open(QIODevice::ReadWrite));
        auto lines = lock.readAll().split('\n');
        QVERIFY(lines.size() > 3);
        lines[2] = "renamed-host";
        QVERIFY(lock.resize(0) && lock.seek(0));
        lock.write(lines.join('\n'));
        lock.close();
        SingleInstance command(dir.path() + "/command.sock");
        QCOMPARE(command.tryListen(), SingleInstance::Primary);
        QVERIFY(!command.claimLibrary(db, &owner));
        QCOMPARE(owner, QFileInfo(dir.path() + "/window.sock").absoluteFilePath());
    }
    void unusualSocketRecordsAreNotFollowed() {
        // A FIFO would block the reader; a second name for another library's record would misroute it.
        QTemporaryDir dir;
        const QString db = dir.path() + "/feeds.db", other = dir.path() + "/other.db";
        QVERIFY(QFile(db).open(QIODevice::WriteOnly) && QFile(other).open(QIODevice::WriteOnly));
        SingleInstance window(dir.path() + "/window.sock"), second(dir.path() + "/second.sock");
        QString owner;
        QVERIFY(window.tryListen() == SingleInstance::Primary && window.claimLibrary(db, &owner));
        QVERIFY(second.tryListen() == SingleInstance::Primary && second.claimLibrary(other, &owner));
        const QString record = SingleInstance::libraryFiles(db) + ".socket";
        QVERIFY(QFile::remove(record));
        QCOMPARE(::mkfifo(QFile::encodeName(record).constData(), 0600), 0);
        SingleInstance command(dir.path() + "/command.sock");
        QElapsedTimer timer;
        timer.start();
        QVERIFY(command.tryListen() == SingleInstance::Primary && !command.claimLibrary(db, &owner));
        QVERIFY(owner.isEmpty() && timer.elapsed() < 2000);
        QVERIFY(QFile::remove(record));
        QCOMPARE(::link(QFile::encodeName(SingleInstance::libraryFiles(other) + ".socket").constData(),
                        QFile::encodeName(record).constData()), 0);
        QVERIFY(command.tryListen() == SingleInstance::Primary && !command.claimLibrary(db, &owner));
        QVERIFY(owner.isEmpty());
    }
    void libraryLockFromAnotherMachineIsTakenOver() {
        // A synced or network home can carry a lock written on another machine. It never goes stale here
        // and its socket is unreachable from here, so it must not lock the library out. Taking it over
        // keeps one writer on this machine.
        QTemporaryDir dir;
        const QString db = dir.path() + "/feeds.db";
        QVERIFY(QFile(db).open(QIODevice::WriteOnly));
        QFile lock(SingleInstance::libraryFiles(db) + ".lock");
        QVERIFY(lock.open(QIODevice::WriteOnly));
        lock.write("4242\nrill\nanother-machine\n0123456789abcdef0123456789abcdef\nfedcba9876543210fedcba9876543210\n");
        lock.close();
        QLockFile probe(lock.fileName());
        probe.setStaleLockTime(0);
        QVERIFY(!probe.tryLock());   // Qt keeps such a lock: the case this guards against
        SingleInstance here(dir.path() + "/rill.sock");
        QCOMPARE(here.tryListen(), SingleInstance::Primary);
        QString owner;
        QVERIFY(here.claimLibrary(db, &owner));
        QVERIFY(here.ownsLock());
        SingleInstance other(dir.path() + "/other.sock");
        QCOMPARE(other.tryListen(), SingleInstance::Primary);
        QVERIFY(!other.claimLibrary(db, &owner));
        QCOMPARE(owner, QFileInfo(dir.path() + "/rill.sock").absoluteFilePath());
    }
    void unsupportedRequestVersionIsRefused() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QSignalSpy spy(&a, &SingleInstance::requestReceived);
        QLocalSocket client;
        client.connectToServer(sock);
        QVERIFY(client.waitForConnected(1000));
        client.write("{\"version\":2,\"id\":\"x\",\"command\":\"read\"}\n");
        QTRY_VERIFY(client.canReadLine());
        const auto reply = QJsonDocument::fromJson(client.readLine()).object();
        QCOMPARE(reply.value("id").toString(), "x");
        QVERIFY(reply.value("done").toBool());
        QCOMPARE(reply.value("exit").toInt(), 1);
        QCOMPARE(spy.count(), 0);
    }
    void primaryWithoutRequestsGivesNoAcknowledgement() {
        // A Rill from before versioned requests reads the line and ignores it.
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        QLocalServer old;
        QVERIFY(old.listen(sock));
        connect(&old, &QLocalServer::newConnection, this, [&] {
            auto* s = old.nextPendingConnection();
            connect(s, &QLocalSocket::readyRead, s, [s] { s->readAll(); });
        });
        SingleInstance::Response response;
        std::unique_ptr<QThread> client(QThread::create([&] { response = SingleInstance::request(sock, {{"command", "read"}}, 5000, 300); }));
        client->start();
        QTRY_VERIFY(client->isFinished());
        QCOMPARE(response.status, SingleInstance::Response::NoAck);
    }
    void closedBeforeAcknowledgementCanBeRetried() {
        // A command-line primary that is exiting closes without answering: the lock is about to be free.
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        QLocalServer closing;
        QVERIFY(closing.listen(sock));
        connect(&closing, &QLocalServer::newConnection, this, [&] {
            auto* s = closing.nextPendingConnection();
            connect(s, &QLocalSocket::readyRead, s, [s] { s->abort(); s->deleteLater(); });
        });
        SingleInstance::Response response;
        std::unique_ptr<QThread> client(QThread::create([&] { response = SingleInstance::request(sock, {{"command", "read"}}, 3000); }));
        client->start();
        QTRY_VERIFY(client->isFinished());
        QCOMPARE(response.status, SingleInstance::Response::Closed);
        QCOMPARE(SingleInstance::request(dir.path() + "/none.sock", {{"command", "read"}}, 200).status,
                 SingleInstance::Response::Unreachable);
    }
    void oversizedRequestIsDropped() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QSignalSpy spy(&a, &SingleInstance::requestReceived);
        QLocalSocket client;
        client.connectToServer(sock);
        QVERIFY(client.waitForConnected(1000));
        client.write("{\"version\":1,\"pad\":\"" + QByteArray(SingleInstance::MaxRequestSize, 'x'));
        QVERIFY(client.waitForBytesWritten(3000));
        QTRY_VERIFY(client.state() == QLocalSocket::UnconnectedState);
        QCOMPARE(spy.count(), 0);
    }
    // Launch forwarding keeps its one-line messages. A primary that serves only command-line work says so.
    void launchForwardingReportsABusyPrimary() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        SingleInstance a(sock);
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QSignalSpy spy(&a, &SingleInstance::messageReceived);
        SingleInstance::Delivery delivery = SingleInstance::Delivery::Failed;
        const auto forward = [&] {
            std::unique_ptr<QThread> client(QThread::create([&] { delivery = SingleInstance::forward(sock, "raise", 3000); }));
            client->start();
            QTRY_VERIFY(client->isFinished());
        };
        forward();
        QCOMPARE(delivery, SingleInstance::Delivery::Delivered);
        QCOMPARE(spy.count(), 1);
        a.setLegacyMessages(false);
        forward();
        QCOMPARE(delivery, SingleInstance::Delivery::Busy);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(SingleInstance::forward(dir.path() + "/none.sock", "raise", 200), SingleInstance::Delivery::Failed);
    }
    void launchForwardingToAnOlderPrimarySucceedsWithoutReply() {
        QTemporaryDir dir;
        const QString sock = dir.path() + "/rill.sock";
        QLocalServer old;
        QVERIFY(old.listen(sock));
        QByteArray received;
        connect(&old, &QLocalServer::newConnection, this, [&] {
            auto* s = old.nextPendingConnection();
            connect(s, &QLocalSocket::readyRead, s, [s, &received] { received += s->readAll(); });
        });
        SingleInstance::Delivery delivery = SingleInstance::Delivery::Failed;
        std::unique_ptr<QThread> client(QThread::create([&] { delivery = SingleInstance::forward(sock, "add https://example.org", 300); }));
        client->start();
        QTRY_VERIFY(client->isFinished());
        QCOMPARE(delivery, SingleInstance::Delivery::Delivered);
        QCOMPARE(received, QByteArray("add https://example.org\n"));
    }
};
// `tst_singleinstance --contend <socket> <holdMs> <aliasRoot>`: reports "ready", waits for a byte on stdin (the
// release), tries to become primary, holds the role for holdMs, then exits with it via _Exit(), skipping
// every destructor exactly as a crash would.
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc == 5 && qstrcmp(argv[1], "--contend") == 0) {
        SingleInstance::setAliasRootForTesting(QString::fromLocal8Bit(argv[4]));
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
