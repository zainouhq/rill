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
    QString target = socket;
    const auto role = instance.tryListen();
    if (role == SingleInstance::Error) return 3;
    if (role == SingleInstance::Forward || !instance.claimLibrary(database, &target)) {
        if (SingleInstance::forward(target, "raise", 5000) != SingleInstance::Delivery::Delivered) return 4;
        std::puts("forwarded");
        return 0;
    }
    int raises = 0;
    QObject::connect(&instance, &SingleInstance::messageReceived, [&](const QByteArray& line) {
        if (line == "raise") ++raises;
    });
    QObject::connect(&instance, &SingleInstance::requestReceived, [&](InstanceRequest* request) {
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
    }

    void concurrentWindowsLibraryLaunch() {
        QFETCH(QString, alias);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto db = dir.filePath("Ríll.db");
        const auto other = dir.filePath("other.db");
        const bool distinct = alias == "distinct";
        const bool link = alias == "link";
        const auto second = distinct || link ? other : dir.filePath("./ríll.DB");
        if (link) {
            QVERIFY(QFile(db).open(QIODevice::WriteOnly));
            QVERIFY(CreateHardLinkW(qUtf16Printable(other), qUtf16Printable(db), nullptr));
            QCOMPARE(SingleInstance::libraryIdentity(db), SingleInstance::libraryIdentity(other));
        }
        const QString paths[] = {db, second};
        const QString sockets[] = {dir.filePath("one.sock"), dir.filePath(alias == "same" ? "one.sock" : "two.sock")};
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
            QCOMPARE(primaryCount, 2);
            QCOMPARE(forwardedRequestCount, 0);
        } else {
            QCOMPARE(primaryCount, 1);
            QCOMPARE(forwardedRequestCount, 1);
            QString owner;
            SingleInstance third(dir.filePath("three.sock"));
            QCOMPARE(third.tryListen(), SingleInstance::Primary);
            QVERIFY(!third.claimLibrary(second, &owner));
            QVERIFY(!owner.isEmpty());
            QVERIFY(!third.ownsLock());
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
};

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() == 4 && args[1] == "--contend") return contend(args[2], args[3]);
    tst_singleinstance test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_singleinstance_windows.moc"
