#include "SingleInstance.h"
#include "LibraryPath.h"
#include "parse/Opml.h"
#include "store/Store.h"
#include "../OwnerOnlyFile.h"
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>
#include <qt_windows.h>
#include <cstdio>

namespace {
bool appendAccount(rill::Store& store, const QString& name) {
    rill::AccountRecord account;
    account.kind = "freshrss"; account.endpoint = "https://example.test"; account.username = name;
    account.name = name;
    return store.addAccount(account) > 0;
}

int writeAccount(SingleInstance& instance, const QString& database, const QString& name, bool hold = false) {
    QString owner;
    if (instance.tryListen() != SingleInstance::Primary || !instance.claimLibrary(database, &owner)) return 1;
    const LibraryPath library(database, &instance);
    rill::Store store;
    if (library.path().isEmpty() || !store.open(library.path()) || !appendAccount(store, name)) return 2;
    if (!hold) return 0;
    std::puts("committed");
    std::fflush(stdout);
    QTimer::singleShot(30000, qApp, &QCoreApplication::quit);
    return QCoreApplication::exec();
}

int writeAccount(const QString& database, const QString& name, bool hold = false) {
    SingleInstance instance(database + ".fixture");
    return writeAccount(instance, database, name, hold);
}

QStringList readAccounts(const QString& database) {
    const LibraryPath library(database);
    if (library.path().isEmpty()) return {};
    QStringList names;
    {
        rill::Store store;
        if (!store.openSnapshot(library.path())) return {};
        for (const auto& account : store.accounts()) names.append(account.name);
    }
    rill::Store::removeIdleWal(library.path());
    return names;
}

// Both contenders wait for the parent at the same barrier. Keep the writer serving
// until it is killed, so the test observes delivery and can simulate a crash.
int contend(const QString& database, const QString& socket, bool detached = false) {
    if (!detached) {
        std::puts("ready");
        std::fflush(stdout);
        if (std::getchar() != 'g') return 2;
    }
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
        if (request->body()["command"] == "quit") QCoreApplication::quit();
        request->finish({{"raises", raises}, {"library", SingleInstance::libraryIdentity(database)}});
    });
    if (!detached) {
        std::puts("primary");
        std::fflush(stdout);
    }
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
    void redirectedFirstCreation_data() {
        QTest::addColumn<QString>("socket");
        QTest::newRow("default socket") << QString();
        QTest::newRow("same custom socket") << QStringLiteral("same");
    }

    void redirectedFirstCreation() {
        QFETCH(QString, socket);
        QTemporaryDir root;
        LibraryPath::setRootForTesting(root.path());
        QVERIFY(QDir().mkdir(root.filePath("a")));
        QVERIFY(QDir().mkdir(root.filePath("b")));
        const auto junction = QDir::toNativeSeparators(root.filePath("current"));
        const auto linkTo = [&](const QString& name) {
            QProcess shell;
            shell.setWorkingDirectory(root.path());
            shell.start("cmd.exe", {"/d", "/c", "mklink", "/J", "current", name});
            return shell.waitForFinished(10000) && shell.exitStatus() == QProcess::NormalExit && shell.exitCode() == 0;
        };
        QVERIFY(linkTo("a"));
        const auto cleanup = qScopeGuard([&] { RemoveDirectoryW(qUtf16Printable(junction)); });
        const auto path = root.filePath("current/notes.db"), first = root.filePath("a/notes.db");
        SingleInstance a(SingleInstance::targetForDatabase(path, path, socket));
        QString owner;
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QVERIFY(a.claimLibrary(path, &owner));
        {
            const LibraryPath library(path, &a);
            rill::Store store;
            QVERIFY(store.open(library.path()));
            QVERIFY(appendAccount(store, "first"));
            QVERIFY(RemoveDirectoryW(qUtf16Printable(junction)));
            QVERIFY(linkTo("b"));
            QVERIFY(!QFileInfo::exists(path));
            QCOMPARE(readAccounts(first), QStringList{"first"});
            SingleInstance b(SingleInstance::targetForDatabase(path, path, socket));
            QCOMPARE(writeAccount(b, path, "second"), 0);
            // The original window still has a live WAL. Both libraries
            // must remain readable without switching the junction back.
            QCOMPARE(readAccounts(first), QStringList{"first"});
            QCOMPARE(readAccounts(path), QStringList{"second"});
        }
        a.release();
        QCOMPARE(writeAccount(first, "next"), 0);
        QCOMPARE(readAccounts(first), QStringList({"first", "next"}));
        QCOMPARE(readAccounts(path), QStringList{"second"});
    }

    void detachedWindowKeepsSelectedLibrary() {
        QTemporaryDir root;
        LibraryPath::setRootForTesting(root.path());
        const auto first = root.filePath("first.db"), second = root.filePath("second.db");
        const auto alias = root.filePath("alias.db"), missing = root.filePath("missing.db");
        QCOMPARE(writeAccount(first, "one"), 0);
        QCOMPARE(writeAccount(second, "two"), 0);
        QVERIFY(CreateHardLinkW(qUtf16Printable(alias), qUtf16Printable(first), nullptr));
        const auto selected = SingleInstance::targetForDatabase(first, {});
        QVERIFY(LibraryPath(second, nullptr, selected.identity).path().isEmpty());
        const auto launch = [&](const QString& path) {
            QProcess window;
            selected.prepareWindow(window);
            window.start(QCoreApplication::applicationFilePath(), {"--window", path});
            if (!window.waitForFinished(10000) || window.exitStatus() != QProcess::NormalExit) return -1;
            return window.exitCode();
        };
        // A changed target must be rejected before creating a file or
        // forwarding a raise to an existing owner.
        SingleInstance other(SingleInstance::targetForDatabase(second, {}));
        QString owner;
        QCOMPARE(other.tryListen(), SingleInstance::Primary);
        QVERIFY(other.claimLibrary(second, &owner));
        QCOMPARE(launch(second), 1);
        QCOMPARE(launch(missing), 1);
        QVERIFY(!QFileInfo::exists(missing));
        QCOMPARE(launch(alias), 0);
        QCOMPARE(launch(first), 0);
    }

    void detachedWindowHandoff_data() {
        QTest::addColumn<QString>("winner");
        QTest::addColumn<DWORD>("channel");
        QTest::newRow("default window") << QString() << STD_OUTPUT_HANDLE;
        QTest::newRow("another socket wins") << QStringLiteral("alternate") << STD_ERROR_HANDLE;
    }

    void detachedWindowHandoff() {
        QFETCH(QString, winner);
        QFETCH(DWORD, channel);
        QTemporaryDir root;
        const auto db = root.filePath("first.db"), alias = root.filePath("alias.db");
        QVERIFY(QFile(db).open(QIODevice::WriteOnly));
        QVERIFY(CreateHardLinkW(qUtf16Printable(alias), qUtf16Printable(db), nullptr));
        const auto selected = SingleInstance::targetForDatabase(db, {});
        const auto actual = SingleInstance::targetForDatabase(alias, {}, winner);
        // A caller capturing the CLI output holds the read end. Even with
        // redirection to NUL, an inherited writer prevents it from seeing EOF.
        SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        HANDLE reader, writer;
        QVERIFY(CreatePipe(&reader, &writer, &attributes, 0));
        const auto closeReader = qScopeGuard([&] { CloseHandle(reader); });
        QProcess window;
        window.setProgram(QCoreApplication::applicationFilePath());
        window.setArguments({"--serve-window", alias, actual.socket});
        selected.prepareWindow(window);
        qint64 pid;
        {
            const auto closeWriter = qScopeGuard([&] { CloseHandle(writer); });
            const auto original = GetStdHandle(channel);
            QVERIFY(SetStdHandle(channel, writer));
            const bool started = window.startDetached(&pid);
            QVERIFY(SetStdHandle(channel, original));
            QVERIFY2(started, qPrintable(window.errorString()));
        }
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, DWORD(pid));
        QVERIFY(process);
        const auto closeProcess = qScopeGuard([&] { CloseHandle(process); });
        const auto ready = SingleInstance::request(actual.socket, {}, 10000, 5000, 5000);
        DWORD available;
        const DWORD pipeStatus = PeekNamedPipe(reader, nullptr, 0, nullptr, &available, nullptr)
                                     ? ERROR_SUCCESS : GetLastError();
        const auto next = SingleInstance::request(selected.windowSocket(), {{"command", "open"}}, 5000);
        SingleInstance::request(actual.socket, {{"command", "quit"}}, 5000);
        QCOMPARE(WaitForSingleObject(process, 5000), DWORD(WAIT_OBJECT_0));
        QCOMPARE(ready.status, SingleInstance::Response::Done);
        QCOMPARE(next.status, SingleInstance::Response::Done);
        QCOMPARE(next.body["library"].toString(), selected.identity);
        QCOMPARE(pipeStatus, DWORD(ERROR_BROKEN_PIPE));
    }

    void busyRetryKeepsOriginalLibrary_data() {
        QTest::addColumn<bool>("occupied");
        QTest::newRow("changed to a free library") << false;
        QTest::newRow("changed to another writer") << true;
    }

    void busyRetryKeepsOriginalLibrary() {
        QFETCH(bool, occupied);
        QTemporaryDir root;
        LibraryPath::setRootForTesting(root.path());
        QVERIFY(QDir().mkdir(root.filePath("other")));
        const auto first = root.filePath("notes.db"), second = root.filePath("other/notes.db");
        QCOMPARE(writeAccount(first, "one"), 0);
        QCOMPARE(writeAccount(second, "two"), 0);
        const auto previous = QDir::currentPath();
        const auto restore = qScopeGuard([&] { QDir::setCurrent(previous); });
        QVERIFY(QDir::setCurrent(root.path()));
        const QString path = "notes.db";
        const auto fallback = root.filePath("default.db");
        const auto selected = SingleInstance::targetForDatabase(path, fallback);
        const auto& socket = selected.socket;
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {"--contend", first, socket});
        QVERIFY(child.waitForStarted(10000));
        QCOMPARE(nextLine(child), "ready");
        child.write("g\n");
        QCOMPARE(nextLine(child), "primary");
        QCOMPARE(SingleInstance::request(socket, {{"command", "busy"}}, 5000).status, SingleInstance::Response::Done);
        SingleInstance launcher(selected);
        QCOMPARE(launcher.tryListen(), SingleInstance::Forward);
        QCOMPARE(SingleInstance::forward(socket, "import next.opml", 5000), SingleInstance::Delivery::Busy);
        // Change the destination while the GUI waits for the CLI owner to quit.
        QVERIFY(QDir::setCurrent(root.filePath("other")));
        child.kill();
        QVERIFY(child.waitForFinished(10000));
        SingleInstance other(root.filePath("other.sock"));
        QString owner;
        if (occupied) {
            QCOMPARE(other.tryListen(), SingleInstance::Primary);
            QVERIFY(other.claimLibrary(second, &owner));
        }
        QCOMPARE(launcher.tryListen(), SingleInstance::Primary);
        QVERIFY(!launcher.claimLibrary(path, &owner));
        QVERIFY(owner.isEmpty());   // no unversioned import can go to the other writer
        QVERIFY(!launcher.errorString().isEmpty());
        QVERIFY(!launcher.ownsLock());
        other.release();
        {
            const auto alias = root.filePath("alias.db");
            QVERIFY(CreateHardLinkW(qUtf16Printable(alias), qUtf16Printable(first), nullptr));
            SingleInstance next(SingleInstance::targetForDatabase(first, fallback));
            QCOMPARE(next.tryListen(), SingleInstance::Primary);
            QVERIFY(next.claimLibrary(alias, &owner));
            const LibraryPath library(alias, &next);
            rill::Store store;
            QVERIFY(store.open(library.path()));
            rill::OpmlDocument doc;
            doc.rootFeeds.append(rill::OpmlFeed{"Next", "https://example.test/next", {}});
            rill::AccountRecord local;
            local.kind = "local"; local.name = "Local";
            const auto imported = store.importOpml(store.addAccount(local), doc);
            QVERIFY(imported);
            QCOMPARE(imported->imported, 1);
        }
        rill::Store a, b;
        QVERIFY(a.openSnapshot(first));
        QVERIFY(b.openSnapshot(second));
        QCOMPARE(a.feeds().size(), 1);
        QVERIFY(b.feeds().isEmpty());
    }

    void missingSelectedLibraryIsNotRecreated() {
        QTemporaryDir root;
        const auto first = root.filePath("first.db"), second = root.filePath("second.db");
        QVERIFY(QFile(first).open(QIODevice::WriteOnly));
        QVERIFY(QFile(second).open(QIODevice::WriteOnly));
        const auto selected = SingleInstance::targetForDatabase(first, first);
        QVERIFY(selected.socket != SingleInstance::targetForDatabase(second, second).socket);
        QVERIFY(QFile::remove(first));
        SingleInstance launcher(selected);
        QCOMPARE(launcher.tryListen(), SingleInstance::Primary);
        QString owner;
        QVERIFY(!launcher.claimLibrary(first, &owner));
        QVERIFY(owner.isEmpty());
        QVERIFY(!launcher.errorString().isEmpty());
        QVERIFY(!QFileInfo::exists(first));
    }

    void changedPathCannotWriteAnotherLibrary() {
        QTemporaryDir root;
        LibraryPath::setRootForTesting(root.path());
        QVERIFY(QDir().mkdir(root.filePath("first")));
        QVERIFY(QDir().mkdir(root.filePath("second")));
        const auto first = root.filePath("first/notes.db"), second = root.filePath("second/notes.db");
        QCOMPARE(writeAccount(first, "one"), 0);
        QCOMPARE(writeAccount(second, "two"), 0);
        const auto previous = QDir::currentPath();
        const auto restore = qScopeGuard([&] { QDir::setCurrent(previous); });
        QVERIFY(QDir::setCurrent(root.filePath("first")));
        const QString path = "notes.db";
        const auto requested = SingleInstance::libraryIdentity(path);
        SingleInstance a(root.filePath("first.sock")), b(root.filePath("second.sock"));
        QString owner;
        QCOMPARE(a.tryListen(), SingleInstance::Primary);
        QVERIFY(a.claimLibrary(path, &owner));
        QCOMPARE(b.tryListen(), SingleInstance::Primary);
        QVERIFY(b.claimLibrary(second, &owner));
        // Change what the same path resolves to after claiming the first file.
        // The second database already has a writer.
        QVERIFY(QDir::setCurrent(root.filePath("second")));
        const LibraryPath redirected(path, &a);
        QVERIFY(redirected.path().isEmpty());
        QVERIFY(!redirected.errorString().isEmpty());
        const LibraryPath changedBeforeClaim(path, &b, requested);
        QVERIFY(changedBeforeClaim.path().isEmpty());
        QVERIFY(!changedBeforeClaim.errorString().isEmpty());
        const auto link = root.filePath("alias.db");
        QVERIFY(CreateHardLinkW(qUtf16Printable(link), qUtf16Printable(first), nullptr));
        const LibraryPath sameFile(link, &a, requested);
        QVERIFY(!sameFile.path().isEmpty());
        QCOMPARE(readAccounts(first), QStringList{"one"});
        QCOMPARE(readAccounts(second), QStringList{"two"});
    }

    void hardLinkSharesCommittedJournal_data() {
        QTest::addColumn<bool>("readBeforeRecovery");
        QTest::newRow("query through the alias while writing and after a crash") << true;
        QTest::newRow("write through the alias immediately after a crash") << false;
    }

    void hardLinkSharesCommittedJournal() {
        QFETCH(bool, readBeforeRecovery);
        QTemporaryDir dir;
        LibraryPath::setRootForTesting(dir.path());
        const auto a = dir.filePath("first.db"), b = dir.filePath("second.db");
        QCOMPARE(writeAccount(a, "one"), 0);
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {"--commit", a, dir.path()});
        QVERIFY(child.waitForStarted(10000));
        QCOMPARE(nextLine(child), "committed");
        QVERIFY(QFileInfo(a + "-wal").size() > 0);
        QVERIFY(CreateHardLinkW(qUtf16Printable(b), qUtf16Printable(a), nullptr));
        const QStringList firstTwo{"one", "two"};
        const auto live = readBeforeRecovery ? readAccounts(b) : QStringList();
        child.kill();
        QVERIFY(child.waitForFinished(10000));
        if (readBeforeRecovery) {
            QCOMPARE(live, firstTwo);
            QCOMPARE(readAccounts(b), firstTwo);
            QCOMPARE(readAccounts(a), firstTwo);
        }
        QCOMPARE(writeAccount(b, "three"), 0);
        QCOMPARE(writeAccount(a, "four"), 0);
        const QStringList expected{"one", "two", "three", "four"};
        QCOMPARE(readAccounts(a), expected);
        QCOMPARE(readAccounts(b), expected);
        QVERIFY(QDir(dir.filePath("library-paths")).entryList(QDir::Files).isEmpty());
    }

    void firstReaderKeepsTheJournalNameThroughHandoff() {
        QTemporaryDir dir;
        LibraryPath::setRootForTesting(dir.path());
        const auto a = dir.filePath("first.db"), b = dir.filePath("second.db");
        {
            rill::Store seed;
            QVERIFY(seed.open(a));
            QVERIFY(appendAccount(seed, "one"));
        }
        QVERIFY(CreateHardLinkW(qUtf16Printable(b), qUtf16Printable(a), nullptr));
        QCOMPARE(readAccounts(b), QStringList{"one"});
        const QDir records(dir.filePath("library-paths"));
        QVERIFY(records.entryList(QDir::Files).isEmpty());
        {
            auto first = std::make_unique<LibraryPath>(b);
            const LibraryPath next(a);
            QCOMPARE(next.path(), QFileInfo(b).canonicalFilePath());
            first.reset();   // no WAL yet, but another connection still has the name
            QCOMPARE(LibraryPath(a).path(), next.path());
            rill::Store snapshot;
            QVERIFY(snapshot.openSnapshot(next.path()));
            QCOMPARE(writeAccount(a, "two"), 0);
            QCOMPARE(snapshot.accounts().size(), 1);
            QCOMPARE(readAccounts(a), QStringList({"one", "two"}));
            QVERIFY(!QFileInfo::exists(a + "-wal"));
        }
        QCOMPARE(writeAccount(a, "three"), 0);
        QCOMPARE(readAccounts(b), QStringList({"one", "two", "three"}));
        QVERIFY(records.entryList(QDir::Files).isEmpty());
    }

    void journalRecordsRemainPrivate() {
        QTemporaryDir dir;
        LibraryPath::setRootForTesting(dir.path());
        const auto db = dir.filePath("first.db");
        QCOMPARE(writeAccount(db, "one"), 0);
        const auto record = dir.filePath("library-paths/" + SingleInstance::libraryIdentity(db));
        {
            const LibraryPath library(db);
            QVERIFY(!library.path().isEmpty());
            verifyOwnerOnlyFile(record);
        }
        QVERIFY(!QFileInfo::exists(record));
        // A pre-existing record with inherited grants must be protected too.
        QFile old(record);
        QVERIFY(old.open(QIODevice::WriteOnly));
        const auto path = QFileInfo(db).canonicalFilePath().toUtf8();
        QCOMPARE(old.write(path), path.size());
        old.close();
        const LibraryPath library(db);
        QVERIFY(!library.path().isEmpty());
        verifyOwnerOnlyFile(record);
    }

    void staleOrInterruptedRecordCannotRedirectTheLibrary() {
        QTemporaryDir dir;
        LibraryPath::setRootForTesting(dir.path());
        const auto a = dir.filePath("first.db"), b = dir.filePath("second.db");
        QCOMPARE(writeAccount(a, "original"), 0);
        QVERIFY(CreateHardLinkW(qUtf16Printable(b), qUtf16Printable(a), nullptr));
        const auto record = dir.filePath("library-paths/" + SingleInstance::libraryIdentity(a));
        const auto path = QFileInfo(a).canonicalFilePath().toUtf8();
        // An unsuccessful publication must not let SQLite start writing.
        QVERIFY(QDir().mkdir(record));
        QVERIFY(writeAccount(b, "unpublished") != 0);
        QVERIFY(QDir().rmdir(record));
        QCOMPARE(readAccounts(a), QStringList{"original"});
        QFile stale(record);
        QVERIFY(stale.open(QIODevice::WriteOnly));
        QCOMPARE(stale.write(path), path.size());
        stale.close();
        QVERIFY(QFile::remove(a));
        QCOMPARE(writeAccount(a, "replacement"), 0);
        QVERIFY(LibraryPath(b).path().isEmpty());
        QVERIFY(writeAccount(b, "wrong file") != 0);
        QCOMPARE(readAccounts(a), QStringList{"replacement"});
        QVERIFY(stale.remove());
        QCOMPARE(readAccounts(b), QStringList{"original"});
        QCOMPARE(writeAccount(b, "retry"), 0);
        QCOMPARE(readAccounts(b), QStringList({"original", "retry"}));
    }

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
    if (args.size() == 4 && args[1] == "--serve-window") return contend(args[2], args[3], true);
    if (args.size() == 3 && args[1] == "--window") {
        const auto selected = SingleInstance::targetForDatabase(args[2], {});
        if (!selected.matchesWindowRequest()) return 1;
        SingleInstance window(selected);
        QString owner;
        return window.tryListen() == SingleInstance::Primary && window.claimLibrary(args[2], &owner) ? 0 : 2;
    }
    if (args.size() == 4 && args[1] == "--commit") {
        LibraryPath::setRootForTesting(args[3]);
        return writeAccount(args[2], "two", true);
    }
    if (args.size() == 4 && args[1] == "--contend") return contend(args[2], args[3]);
    tst_singleinstance test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_singleinstance_windows.moc"
