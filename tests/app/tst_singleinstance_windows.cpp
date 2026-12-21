#include "SingleInstance.h"
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>
#include <qt_windows.h>
#include <cstdio>

namespace {
// Both contenders wait for the parent at the same barrier. Keep the writer serving
// until it is killed, so the test observes delivery and can simulate a crash.
int contend(const QString& database, const QString& socket) {
    std::puts("ready");
    std::fflush(stdout);
    if (std::getchar() != 'g') return 2;
    SingleInstance instance(socket);
    const QDeadlineTimer deadline(5000);
    for (;;) {
        QString target = socket;
        const auto role = instance.tryListen();
        if (role == SingleInstance::Error) return 3;
        if (role == SingleInstance::Primary && instance.claimLibrary(database, &target)) break;
        if (target.isEmpty()) {
            if (!instance.errorString().isEmpty() || deadline.hasExpired()) return 3;
            QThread::msleep(25);
            continue;
        }
        if (SingleInstance::forward(target, "raise", 5000) != SingleInstance::Delivery::Delivered) return 4;
        std::puts("forwarded");
        return 0;
    }
    int raises = 0;
    QObject::connect(&instance, &SingleInstance::messageReceived, [&](const QByteArray& line) {
        if (line == "raise") ++raises;
    });
    QObject::connect(&instance, &SingleInstance::requestReceived, [&](InstanceRequest* request) {
        if (request->body()["command"] == "busy") instance.setLegacyMessages(false);
        request->finish({{"raises", raises}, {"library", SingleInstance::libraryIdentity(database)}});
    });
    std::puts("primary");
    std::fflush(stdout);
    QTimer::singleShot(30000, qApp, &QCoreApplication::quit);
    return QCoreApplication::exec();
}

QByteArray nextLine(QProcess& child) {
    while (!child.canReadLine())
        if (!child.waitForReadyRead(10000)) break;
    return child.readLine().trimmed();
}
}

class tst_singleinstance : public QObject {
    Q_OBJECT
private slots:
    void concurrentWindowsLibraryLaunch_data() {
        QTest::addColumn<QString>("alias");
        QTest::newRow("same socket") << "same";
        QTest::newRow("first creation with different sockets") << "new";
        QTest::newRow("hard link with different sockets") << "link";
        QTest::newRow("different libraries") << "distinct";
        QTest::newRow("different libraries, same socket override") << "shared";
    }

    void concurrentWindowsLibraryLaunch() {
        QFETCH(QString, alias);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto db = dir.filePath("Ríll.db");
        const auto other = dir.filePath("other.db");
        const bool distinct = alias == "distinct" || alias == "shared";
        const bool link = alias == "link";
        const auto second = distinct || link ? other : dir.filePath(alias == "same" ? "./Ríll.db" : "./ríll.DB");
        if (link) {
            QVERIFY(QFile(db).open(QIODevice::WriteOnly));
            QVERIFY(CreateHardLinkW(qUtf16Printable(other), qUtf16Printable(db), nullptr));
            QCOMPARE(SingleInstance::libraryIdentity(db), SingleInstance::libraryIdentity(other));
        }
        const QString paths[] = {db, second};
        const auto defaultDb = dir.filePath("default.db");
        const auto one = alias == "distinct" ? QString() : dir.filePath("one.sock");
        const auto two = distinct || alias == "same" ? one : dir.filePath("two.sock");
        const QString sockets[] = {
            SingleInstance::socketForDatabase(db, defaultDb, one),
            SingleInstance::socketForDatabase(second, defaultDb, two)
        };
        QProcess children[2];
        for (int i = 0; i < 2; ++i) {
            children[i].start(QCoreApplication::applicationFilePath(), {"--contend", paths[i], sockets[i]});
            QVERIFY(children[i].waitForStarted(10000));
            QCOMPARE(nextLine(children[i]), "ready");
        }
        for (auto& child : children) child.write("g\n");
        for (auto& child : children) QVERIFY(child.waitForBytesWritten(5000) || !child.bytesToWrite());
        int primaryCount = 0, forwardedRequestCount = 0;
        for (int i = 0; i < 2; ++i) {
            auto& child = children[i];
            const auto outcome = nextLine(child);
            if (outcome == "primary") {
                ++primaryCount;
            } else {
                QCOMPARE(outcome, "forwarded");
                QVERIFY(child.state() == QProcess::NotRunning || child.waitForFinished(5000));
                QCOMPARE(child.exitCode(), 0);
            }
        }
        for (int i = 0; i < 2; ++i) {
            if (children[i].state() == QProcess::NotRunning) continue;
            const auto reply = SingleInstance::request(sockets[i], {{"command", "count"}}, 5000);
            QCOMPARE(reply.status, SingleInstance::Response::Done);
            QCOMPARE(reply.body["library"].toString(), SingleInstance::libraryIdentity(paths[i]));
            forwardedRequestCount += reply.body["raises"].toInt(-1);
        }
        if (distinct) {
            QVERIFY(SingleInstance::libraryIdentity(db) != SingleInstance::libraryIdentity(second));
            QCOMPARE(primaryCount, 2);
            QCOMPARE(forwardedRequestCount, 0);
        } else {
            QCOMPARE(SingleInstance::libraryIdentity(db), SingleInstance::libraryIdentity(second));
            QCOMPARE(primaryCount, 1);
            QCOMPARE(forwardedRequestCount, 1);
            QString owner;
            SingleInstance third(dir.filePath("three.sock"));
            QCOMPARE(third.tryListen(), SingleInstance::Primary);
            QVERIFY(!third.claimLibrary(second, &owner));
            QVERIFY(!owner.isEmpty());
            QVERIFY(!third.ownsLock());
            QCOMPARE(SingleInstance::request(owner, {}, 5000).body["raises"].toInt(), 1);
            // A command-line primary must explicitly refuse a window launch.
            QCOMPARE(SingleInstance::request(owner, {{"command", "busy"}}, 5000).status, SingleInstance::Response::Done);
            QCOMPARE(SingleInstance::forward(owner, "raise", 5000), SingleInstance::Delivery::Busy);
            QCOMPARE(SingleInstance::request(owner, {}, 5000).body["raises"].toInt(), 1);
            SingleInstance independent(dir.filePath("independent.sock"));
            const bool otherLibraryOwnsLock = independent.tryListen() == SingleInstance::Primary
                && independent.claimLibrary(dir.filePath("independent.db"), &owner);
            QVERIFY(otherLibraryOwnsLock);
        }
        for (auto& child : children) {
            if (child.state() == QProcess::NotRunning) continue;
            child.kill();
            QVERIFY(child.waitForFinished(10000));
        }
        SingleInstance retry(sockets[0]);
        QCOMPARE(retry.tryListen(), SingleInstance::Primary);
        QString owner;
        QVERIFY(retry.claimLibrary(db, &owner));
    }

    void firstLaunchDoesNotAssumeCaseInsensitivity() {
        QTemporaryDir dir;
        const auto a = dir.filePath("notes.db"), b = dir.filePath("Notes.db"), fallback = dir.filePath("default.db");
        QVERIFY(SingleInstance::socketForDatabase(a, fallback) != SingleInstance::socketForDatabase(b, fallback));
        QVERIFY(QFile(a).open(QIODevice::WriteOnly));
        if (QFileInfo::exists(b)) {
            QCOMPARE(SingleInstance::socketForDatabase(a, fallback), SingleInstance::socketForDatabase(b, fallback));
        } else {
            QVERIFY(QFile(b).open(QIODevice::WriteOnly));
            QVERIFY(SingleInstance::libraryIdentity(a) != SingleInstance::libraryIdentity(b));
        }
    }

    void releasingTheLibraryAllowsTheNextWriter() {
        QTemporaryDir dir;
        const auto db = dir.filePath("reader.db");
        const auto other = dir.filePath("second.db");
        const auto firstSocket = SingleInstance::socketForDatabase(db, other);
        SingleInstance first(firstSocket);
        QString owner;
        QCOMPARE(first.tryListen(), SingleInstance::Primary);
        QVERIFY(first.claimLibrary(db, &owner));
        QVERIFY(!QFile::remove(db));   // a writer pins this file until it closes the store
        first.stopListening();
        SingleInstance next(dir.filePath("retry.sock"));
        QCOMPARE(next.tryListen(), SingleInstance::Primary);
        QVERIFY(!next.claimLibrary(db, &owner));
        QCOMPARE(owner, SingleInstance::libraryFiles(db));
        QVERIFY(!next.ownsLock());
        first.release();
        QCOMPARE(next.tryListen(), SingleInstance::Primary);
        QVERIFY(next.claimLibrary(db, &owner));
        next.release();
        QVERIFY(QFile::remove(db));
    }

    void cannotCreateLibrary() {
        QTemporaryDir dir;
        const auto socket = dir.filePath("one.sock");
        QString owner;
        SingleInstance first(socket);
        QCOMPARE(first.tryListen(), SingleInstance::Primary);
        QVERIFY(!first.claimLibrary(dir.filePath("missing/reader.db"), &owner));
        QVERIFY(owner.isEmpty());
        QVERIFY(!first.errorString().isEmpty());
        QVERIFY(!first.ownsLock());
        SingleInstance next(socket);
        QCOMPARE(next.tryListen(), SingleInstance::Primary);
        QVERIFY(next.claimLibrary(dir.filePath("reader.db"), &owner));
    }
};

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() == 4 && args[1] == "--contend") return contend(args[2], args[3]);
    tst_singleinstance test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_singleinstance_windows.moc"
