#include "../AccountFixture.h"
#include "Url.h"
#include <QJsonObject>
#include <QtTest>
#include <thread>
#include <limits>
#include <ctime>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSignalSpy>
#include <QRegularExpression>
#include "store/Schema.h"
#include "store/Store.h"
#include "parse/FeedParser.h"
#include "parse/HtmlText.h"
#include "../OwnerOnlyFile.h"

using namespace rill;

namespace {
// Takes a library back to version 11: rules do not notify.
bool dropRuleNotices(QSqlQuery& q) {
    return q.exec("ALTER TABLE filter_rules DROP COLUMN notify") && q.exec("UPDATE schema_version SET version=11");
}
// Takes a library back to version 10: rules do not save to Read Later.
bool dropRuleSaves(QSqlQuery& q) {
    return dropRuleNotices(q) && q.exec("ALTER TABLE filter_rules DROP COLUMN save_later") && q.exec("ALTER TABLE saved_items DROP COLUMN text_wanted")
        && q.exec("UPDATE schema_version SET version=10");
}
// Takes a library back to version 9: rules only hide, everywhere, by title and summary.
bool dropRuleActions(QSqlQuery& q) {
    if (!dropRuleSaves(q)) return false;
    for (const auto* sql : {"DROP TRIGGER refilter_moved_feed", "DROP TRIGGER refilter_moved_folder", "DROP TABLE refilter_feeds",
                            "DROP TABLE rule_matches", "ALTER TABLE feeds DROP COLUMN backlog_revision",
                            "DROP INDEX pruned_articles_seen", "ALTER TABLE pruned_articles DROP COLUMN gone",
                            "DROP INDEX pruned_articles_published", "ALTER TABLE pruned_articles DROP COLUMN published_at",
                            "ALTER TABLE pruned_articles DROP COLUMN url",
                            "CREATE TABLE old_rules (id INTEGER PRIMARY KEY AUTOINCREMENT, pattern TEXT NOT NULL, "
                            "is_regex INTEGER NOT NULL DEFAULT 0, match_title INTEGER NOT NULL DEFAULT 1, "
                            "match_summary INTEGER NOT NULL DEFAULT 1, enabled INTEGER NOT NULL DEFAULT 1)",
                            "INSERT INTO old_rules SELECT id, pattern, is_regex, match_title, match_summary, enabled FROM filter_rules",
                            "DROP TABLE filter_rules", "ALTER TABLE old_rules RENAME TO filter_rules",
                            "UPDATE schema_version SET version=9"})
        if (!q.exec(sql)) return false;
    return true;
}
// Takes a library back before version 8: no Read Later sync tables or triggers.
bool dropReadLaterSync(QSqlQuery& q) {
    if (!q.exec("SELECT type, name FROM sqlite_master WHERE name LIKE 'readlater_sync_%' AND type IN ('trigger', 'table') "
                "ORDER BY type = 'table'"))
        return false;
    QStringList drops;
    while (q.next()) drops << QStringLiteral("DROP %1 %2").arg(q.value(0).toString().toUpper(), q.value(1).toString());
    q.finish();
    for (const auto& drop : drops)
        if (!q.exec(drop)) return false;
    return drops.size() == 19;
}
// Takes a library back to version 8: the tables RILL-57 made, with their rows.
bool dropReadLaterLocation(QSqlQuery& q) {
    for (const auto* column : {"installation", "snapshot", "pending_snapshot", "head_dirty", "head_written", "head_etag", "snapshot_due"})
        if (!q.exec(QStringLiteral("ALTER TABLE readlater_sync_device DROP COLUMN %1").arg(column))) return false;
    return q.exec("DROP TABLE readlater_sync_heads") && q.exec("DROP TABLE readlater_sync_location")
        && q.exec("UPDATE schema_version SET version=8");
}
}

class tst_store : public QObject {
    Q_OBJECT
private slots:
    void accountIdentitySurvivesRestart() {
        QTemporaryDir dir;
        const auto path = dir.filePath("accounts.db");
        AccountRecord a; a.kind = "freshrss"; a.name = "Work"; a.username = "7";
        a.endpoint = "https://Example.test:443/rss/api/greader.php/";
        a.authToken = "old";
        {
            Store s; QVERIFY(s.open(path));
            QVERIFY(s.addAccount(a));
            a.name = "Home"; a.authToken = "new"; a.endpoint = "example.test/rss/";
            QCOMPARE(s.addAccount(a), 0);
        }
        Store s; QVERIFY(s.open(path));
        QCOMPARE(s.addAccount(a), 0);
        QCOMPARE(s.accounts().first().authToken, "old");
        a.endpoint = "https://example.test/rss";
        a.kind = "miniflux";
        QVERIFY(s.addAccount(a));
        a.endpoint = "https://EXAMPLE.test:443/rss/";
        QCOMPARE(s.addAccount(a), 0);
        for (const auto kind : {"miniflux", "freshrss"}) {
            a.kind = kind; a.username = "8"; a.endpoint = "https://example.test/rss";
            QVERIFY(s.addAccount(a));
            a.endpoint += "/other";
            QVERIFY(s.addAccount(a));
        }
        for (const auto kind : {"local", "readlater"}) {
            a.kind = kind;
            QVERIFY(s.addAccount(a));
            QCOMPARE(s.addAccount(a), 0);
        }
        a.kind = "future";
        QCOMPARE(s.addAccount(a), 0);
    }

    void accountInsertWaitsForOtherLibraryWriter() {
        QTemporaryDir dir;
        const auto path = dir.filePath("race.db");
        Store store; QVERIFY(store.open(path));
        AccountRecord a; a.kind = "miniflux"; a.name = "Work"; a.username = "7";
        a.endpoint = "https://example.test/reader";
        QSemaphore ready;
        qint64 winner = 0;
        std::thread writer([&] {
            Store other;
            if (other.open(path) && other.beginBulk(true)) {
                winner = other.addAccount(a);
                ready.release();
                QThread::msleep(100);
                if (!other.endBulk()) winner = 0;
            } else ready.release();
        });
        ready.acquire();
        auto retry = a;
        retry.endpoint += "/";
        retry.authToken = "new";
        qint64 duplicate = 0;
        const auto id = store.addAccount(retry, &duplicate);
        writer.join();
        QVERIFY(winner > 0);
        QCOMPARE(id, 0);
        QCOMPARE(duplicate, winner);
        QCOMPARE(store.accounts().size(), 1);
    }

    void legacyDuplicatesRemainIndependent() {
        QTemporaryDir dir;
        const auto path = dir.filePath("legacy.db");
        AccountRecord a; a.kind = "freshrss"; a.name = "Work"; a.username = "user";
        a.endpoint = "https://example.test/rss"; a.authToken = "first";
        {
            Store s; QVERIFY(s.open(path));
            QVERIFY(s.addAccount(a));
            a.authToken = "second";
            QVERIFY(AccountFixture::insert(s, a));
        }
        Store s; QVERIFY(s.open(path));
        QCOMPARE(s.addAccount(a), 0);
        const auto rows = s.accounts();
        QCOMPARE(rows.size(), 2);
        QVERIFY(s.replaceCredential(rows.last(), "new"));
        QCOMPARE(s.account(rows.first().id)->authToken, "first");
        QCOMPARE(s.account(rows.last().id)->authToken, "new");
    }
    void opposingMovesCannotHideBothRoots() {
        QTemporaryDir dir;
        const auto path = dir.filePath("moves.db");
        Store store; QVERIFY(store.open(path));
        AccountRecord a; a.kind = "local"; a.name = "Local";
        FolderRecord folder; folder.accountId = store.addAccount(a);
        folder.title = "A"; const auto first = store.upsertFolder(folder);
        folder.title = "B"; const auto second = store.upsertFolder(folder);
        // WAL readers can still see the two roots until the other writer commits.
        QSemaphore ready;
        bool moved = false;
        std::thread writer([&] {
            Store other;
            if (other.open(path)) {
                other.beginBulk();
                moved = other.moveFolder(first, second);
                ready.release();
                QThread::msleep(150);
                other.endBulk();
            } else ready.release();
        });
        ready.acquire();
        const bool opposite = store.moveFolder(second, first);
        writer.join();
        QVERIFY(moved);
        QVERIFY(!opposite);
        QCOMPARE(store.folder(first)->parentId.value_or(0), second);
        QVERIFY(!store.folder(second)->parentId);
        QVERIFY(store.moveFolder(first, std::nullopt));
    }
    void createsSharedPreReleaseSchema() {
        QTemporaryDir dir;
        const auto path = dir.filePath("subscriptions.db");
        {
            Store s; QVERIFY(s.open(path));
            QCOMPARE(s.schemaVersion(), schema::kVersion);
            const auto f = makeFixture(&s);
            auto feed = *s.feed(f.feedA);
            feed.url = "https://new.example/feed";
            feed.resolvedUrlHash = "digest";
            QVERIFY(s.saveValidatedFeed(feed, {item("42", "Original", 1)}, 2));
            const auto article = s.articles({ViewKind::Feed, feed.id}).first();
            s.setStarred(article.id, true);
            s.setRead(article.id, false);
        }
        Store reopened; QVERIFY(reopened.open(path));
        QCOMPARE(reopened.schemaVersion(), schema::kVersion);
        const auto article = reopened.articles({ViewKind::All}).first();
        QVERIFY(article.isStarred);
        QCOMPARE(reopened.feed(article.feedId)->addressRevision, 1);
        QCOMPARE(reopened.feed(article.feedId)->resolvedUrlHash, QByteArray("digest"));
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("revision"); });
        auto db = QSqlDatabase::addDatabase("QSQLITE", "revision");
        db.setDatabaseName(path);
        QVERIFY(db.open());
        QSqlQuery q(db);
        QVERIFY(q.exec("SELECT unread_revision FROM articles"));
        QVERIFY(q.next()); QCOMPARE(q.value(0).toInt(), 1);
    }
    void incompatibleDevelopmentSchemaIsPreserved() {
        QTemporaryDir dir;
        for (int version : {1, 2, 3, 4, 5, 6}) {
            const auto path = dir.filePath(QString::number(version));
            const auto cleanup = qScopeGuard([version] { QSqlDatabase::removeDatabase("legacy" + QString::number(version)); });
            auto db = QSqlDatabase::addDatabase("QSQLITE", "legacy" + QString::number(version));
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("CREATE TABLE schema_version(version INTEGER NOT NULL)"));
            QVERIFY(q.exec(QString("INSERT INTO schema_version VALUES(%1)").arg(version)));
            QVERIFY(q.exec("CREATE TABLE articles(id INTEGER PRIMARY KEY, title TEXT)"));
            QVERIFY(q.exec("INSERT INTO articles VALUES(9, 'Saved')"));
            Store failed; QString error;
            QVERIFY(!failed.open(path, &error));
            QVERIFY(!error.isEmpty());
            QVERIFY(!failed.isOpen());
            QVERIFY(q.exec("SELECT title FROM articles WHERE id=9"));
            QVERIFY(q.next()); QCOMPARE(q.value(0).toString(), "Saved");
        }
    }
    void failedCreationRollsBack() {
        QTemporaryDir dir;
        const auto path = dir.filePath("partial.db");
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("partial"); });
        auto db = QSqlDatabase::addDatabase("QSQLITE", "partial");
        db.setDatabaseName(path);
        QVERIFY(db.open());
        QSqlQuery q(db);
        QVERIFY(q.exec("CREATE TABLE pending_actions(dummy INTEGER)"));
        Store failed; QString error;
        QVERIFY(!failed.open(path, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(q.exec("SELECT name FROM sqlite_master WHERE name IN ('accounts','schema_version')"));
        QVERIFY(!q.next());
        QVERIFY(q.exec("DROP TABLE pending_actions"));
        Store retry; QVERIFY(retry.open(path));
        QCOMPARE(retry.schemaVersion(), schema::kVersion);
    }
    void readOnlySnapshotSummaries() {
        QTemporaryDir dir;
        const auto path = dir.filePath("snapshot.db");
        for (int attempt = 0; attempt < 2; ++attempt) {
            Store missing; QString error;
            QVERIFY(!missing.openSnapshot(path, &error));
            QVERIFY2(error.startsWith("Cannot open"), qPrintable(error));
            Store::removeIdleWal(path);
            QVERIFY(!QFile::exists(path));
        }
        { Store initial; QVERIFY(initial.open(path)); }
        const auto sql = [&](const QStringList& statements) {
            {
                auto db = QSqlDatabase::addDatabase("QSQLITE", "snapshot");
                db.setDatabaseName(path);
                QVERIFY(db.open());
                QSqlQuery q(db);
                for (const auto& statement : statements) QVERIFY2(q.exec(statement), qPrintable(q.lastError().text()));
            }
            QSqlDatabase::removeDatabase("snapshot");
        };
        // Legacy rows may point at another account's folder. Treat both as roots.
        sql({"INSERT INTO accounts(id,kind,name,auth_token) VALUES(1,'local','Local',NULL),(2,'freshrss','Other','SECRET')",
             "INSERT INTO folders(id,account_id,title) VALUES(5,1,'Tech')",
             "INSERT INTO folders(id,account_id,parent_id,title) VALUES(7,1,5,'Deep')",
             "INSERT INTO folders(id,account_id,title) VALUES(6,2,'Remote')",
             "UPDATE folders SET parent_id=5 WHERE id=6",
             "INSERT INTO feeds(id,account_id,folder_id,url,title) VALUES(8,1,5,'https://host.example/rss','')",
             "INSERT INTO feeds(id,account_id,folder_id,url,title) VALUES(10,2,5,'https://b.example/rss','B')",
             "INSERT INTO articles(id,feed_id,guid,title,published_at,fetched_at,is_read) "
             "VALUES(9,8,'a','A',1,1,0),(11,10,'b','B',1,1,0),(12,10,'c','C',1,1,1)"});
        // Apple SQLite may retain both sidecars even after the last writable
        // connection closes (PERSIST_WAL). Observe this library's own policy.
        const bool persistentWal = QFile::exists(path + "-wal") && QFile::exists(path + "-shm");
        QFile library(path);
        QVERIFY(library.open(QIODevice::ReadOnly));
        const auto before = library.readAll();
        library.close();
        const auto verifyReadOnly = [](const QString& name) {
            const auto snapshots = QSqlDatabase::connectionNames().filter("rill_");
            QCOMPARE(snapshots.size(), 1);
            const auto db = QSqlDatabase::database(snapshots.first());
            QCOMPARE(db.databaseName(), name);
            QSqlQuery write(db);
            QVERIFY(!write.exec("UPDATE articles SET is_read=1 WHERE id=9"));
            QCOMPARE(write.lastError().nativeErrorCode(), QStringLiteral("8")); // SQLITE_READONLY
        };
        {
            Store s; QString error;
            QVERIFY2(s.openSnapshot(path, &error), qPrintable(error));
            verifyReadOnly(path);
            QCOMPARE(s.unreadTotal(0), std::optional<qint64>(2));
            QCOMPARE(s.unreadTotal(2), std::optional<qint64>(1));
            const auto feeds = s.feedSummaries(0);
            QVERIFY(feeds && feeds->size() == 2);
            QCOMPARE(feeds->at(0).folderId, std::optional<qint64>(5));
            QVERIFY(!feeds->at(1).folderId);
            const auto folders = s.folderSummaries(0);
            QVERIFY(folders && folders->size() == 3);
            for (const auto& folder : *folders)
                QCOMPARE(folder.parentId, folder.id == 7 ? std::optional<qint64>(5) : std::nullopt);
            QCOMPARE(s.folderSummaries(2)->size(), 1);
            const auto accounts = s.accountSummaries(0);
            QVERIFY(accounts && accounts->size() == 2);
            QCOMPARE(accounts->at(1).kind, QStringLiteral("freshrss"));
            QVERIFY(accounts->at(1).authToken.isEmpty());
            QVERIFY(s.accountSummaries(99)->isEmpty());
        }
        // Cleanup must leave the log alone while another connection holds it.
        QVERIFY(QFile::exists(path + "-wal"));
        auto holder = QSqlDatabase::addDatabase("QSQLITE", "holder");
        holder.setDatabaseName(path);
        QVERIFY(holder.open());
        QVERIFY(holder.transaction());
        QVERIFY(QSqlQuery(holder).exec("UPDATE articles SET is_read=1 WHERE id=9"));
        {
            Store concurrent; QVERIFY(concurrent.openSnapshot(path));
            QCOMPARE(concurrent.unreadTotal(0), std::optional<qint64>(2));
        }
        Store::removeIdleWal(path);
        QVERIFY(QFile::exists(path + "-wal"));
        QVERIFY(holder.rollback());
        holder.close();
        holder = QSqlDatabase();
        QSqlDatabase::removeDatabase("holder");
        QVERIFY(!QFile::exists(path + "-wal") || QFileInfo(path + "-wal").size() == 0);
        { Store s; QVERIFY(s.openSnapshot(path)); }
        Store::removeIdleWal(path);
        QCOMPARE(QFile::exists(path + "-wal"), persistentWal);
        QCOMPARE(QFile::exists(path + "-shm"), persistentWal);
        if (persistentWal) QCOMPARE(QFileInfo(path + "-wal").size(), 0);
        QVERIFY(library.open(QIODevice::ReadOnly));
        QCOMPARE(library.readAll(), before);
        library.close();

        // A clean backup can contain only the checkpointed database. Exercise
        // the same open, read and close sequence as two successive status calls.
        const auto copy = dir.filePath("closed copy #1.db");
        QVERIFY(QFile::copy(path, copy));
        QVERIFY(!QFile::exists(copy + "-wal") && !QFile::exists(copy + "-shm"));
        for (int attempt = 0; attempt < 2; ++attempt) {
            {
                Store snapshot; QString why;
                QVERIFY2(snapshot.openSnapshot(copy, &why), qPrintable(why));
                verifyReadOnly(copy);
                QCOMPARE(snapshot.unreadTotal(0), std::optional<qint64>(2));
            }
            Store::removeIdleWal(copy);
            QFile closed(copy);
            QVERIFY(closed.open(QIODevice::ReadOnly));
            QCOMPARE(closed.readAll(), before);
        }

#ifdef Q_OS_UNIX
        const auto locked = dir.filePath("read-only");
        QVERIFY(QDir().mkdir(locked));
        const auto inaccessible = locked + "/closed.db";
        QVERIFY(QFile::copy(path, inaccessible));
        const auto restore = qScopeGuard([&] { QFile::setPermissions(locked, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner); });
        QVERIFY(QFile::setPermissions(locked, QFile::ReadOwner | QFile::ExeOwner));
        if (!QFileInfo(locked).isWritable()) {
            Store snapshot; QString why;
            QVERIFY(!snapshot.openSnapshot(inaccessible, &why));
            QVERIFY2(why.startsWith("Cannot read the library:"), qPrintable(why));
            QVERIFY(!QFile::exists(inaccessible + "-wal") && !QFile::exists(inaccessible + "-shm"));
        }
#endif

        sql({"UPDATE schema_version SET version=1"});
        Store old; QString error;
        QVERIFY(!old.openSnapshot(path, &error));
        QVERIFY2(error.contains("Open it once"), qPrintable(error));
        sql({"UPDATE schema_version SET version=99"});
        Store newer;
        QVERIFY(!newer.openSnapshot(path, &error));
        QVERIFY2(error.contains("newer"), qPrintable(error));
    }
    void prefixSearchScansMatchesFirst() {
        QTemporaryDir dir;
        const auto path = dir.filePath("plan.db");
        { Store s; QVERIFY(s.open(path)); }
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "plan");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            // With a filter and a page cursor SQLite would otherwise walk an article
            // index and rebuild the prefix doclist for every candidate row.
            const QString match = "(\"plan\"*)";
            QSqlQuery q(db);
            QVERIFY(q.prepare("EXPLAIN QUERY PLAN SELECT a.id FROM " + searchSource(match)
                              + " WHERE articles_fts MATCH ? AND a.is_read = 0 AND (a.published_at, a.id) < (?, ?)"
                                " ORDER BY a.published_at DESC, a.id DESC LIMIT 10"));
            q.addBindValue(match); q.addBindValue(10); q.addBindValue(5);
            QVERIFY2(q.exec() && q.next(), qPrintable(q.lastError().text()));
            QVERIFY2(q.value(3).toString().startsWith("SCAN f VIRTUAL TABLE"), qPrintable(q.value(3).toString()));
        }
        QSqlDatabase::removeDatabase("plan");
    }
    void literalRootAndLegacyForeignFolder() {
        QTemporaryDir dir;
        const auto path = dir.filePath("flat.db");
        { Store initial; QVERIFY(initial.open(path)); }
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "flat");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("INSERT INTO accounts(id,kind,name) VALUES(1,'local','Local')"));
            QVERIFY(q.exec("INSERT INTO folders(id,account_id,title) VALUES(5,1,'Tech / Deep')"));
            QVERIFY(q.exec("INSERT INTO feeds(id,account_id,folder_id,url,title) VALUES(8,1,5,'https://a/feed','A')"));
            QVERIFY(q.exec("INSERT INTO articles(id,feed_id,guid,title,published_at,fetched_at) VALUES(9,8,'g','Zebra',1,1)"));
            // A legacy feed may reference a folder outside its own account. It must not leak into that view.
            QVERIFY(q.exec("INSERT INTO accounts(id,kind,name) VALUES(2,'freshrss','Other')"));
            QVERIFY(q.exec("INSERT INTO feeds(id,account_id,folder_id,url,title) VALUES(10,2,5,'https://a/feed','B')"));
            QVERIFY(q.exec("INSERT INTO articles(id,feed_id,guid,title,published_at,fetched_at) VALUES(11,10,'g','Zebra',1,1)"));
        }
        QSqlDatabase::removeDatabase("flat");
        Store s; QString error;
        QVERIFY2(s.open(path, &error), qPrintable(error));
        QCOMPARE(s.folders(1).size(), 1);
        const auto folder = s.folders(1).first();
        QCOMPARE(folder.id, 5);
        QCOMPARE(folder.title, "Tech / Deep");
        QVERIFY(!folder.parentId);
        QCOMPARE(s.upsertFolder(folder), 5);
        QCOMPARE(s.feed(8)->folderId.value_or(0), 5);
        const auto hits = s.search({ViewKind::Folder, 5}, "zebra");
        QCOMPARE(hits.size(), 1);
        QCOMPARE(hits.first().id, 9);
        QCOMPARE(s.unreadCounts().perFolder.value(5), 1);
        QCOMPARE(s.markAllRead({ViewKind::Folder, 5}, 10).changed, 1);
        QVERIFY(!s.article(11)->isRead);
    }
    void folderScopeIncludesEachDescendantOnce() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        FolderRecord folder; folder.accountId = f.acc; folder.title = "Branch"; folder.parentId = f.folder;
        const auto branch = s.upsertFolder(folder);
        folder.title = "Leaf"; folder.parentId = branch;
        const auto leaf = s.upsertFolder(folder);
        QVERIFY(leaf > 0);
        QCOMPARE(s.upsertFolder(folder), leaf);
        folder.parentId = f.folder;
        QVERIFY(s.upsertFolder(folder) != leaf);
        FeedRecord feed; feed.accountId = f.acc; feed.folderId = leaf; feed.url = "https://leaf/feed";
        const auto nested = s.upsertFeed(feed);
        for (auto id : {f.feedA, nested, f.feedB, f.readLaterFeed})
            QCOMPARE(s.upsertArticles(id, {item("x", "Zebra", 1)}, 10).inserted, 1);
        s.setStarred(s.articles({ViewKind::Feed, nested}).first().id, true);
        const ViewSelector root{ViewKind::Folder, f.folder};
        const auto counts = s.unreadCounts();
        QCOMPARE(counts.perFolder.value(f.folder), 2);
        QCOMPARE(counts.perFolder.value(branch), 1);
        QCOMPARE(counts.starredPerFolder.value(f.folder), 1);
        QCOMPARE(counts.perAccount.value(f.acc), 3);
        QCOMPARE(s.folderFeedIds(f.folder), (QSet<qint64>{f.feedA, nested}));
        QCOMPARE(s.articles(root).size(), 2);
        QCOMPARE(s.search(root, "zebra").size(), 2);
        QCOMPARE(s.unreadCount(root), 2);
        QCOMPARE(s.unreadAccountIds(root), QList<qint64>{f.acc});
        QCOMPARE(s.search({ViewKind::Folder, f.folder, f.readLaterAcc}, "zebra").size(), 0);
        QCOMPARE(s.markAllRead(root, 9).changed, 0);
        const auto marked = s.markAllRead(root, 10);
        QCOMPARE(marked.changed, 2);
        QCOMPARE(marked.idsByAccount.value(f.acc).size(), 2);
        QCOMPARE(s.unreadCount(root), 0);
        QCOMPARE(s.unreadCounts().total, 2);
    }
    void nestingIsLocalOnly() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "Server";
        FolderRecord folder; folder.accountId = rill::AccountFixture::insert(s, a); folder.title = "Root";
        const auto root = s.upsertFolder(folder);
        QVERIFY(root > 0);
        folder.title = "Child"; folder.parentId = root;
        QCOMPARE(s.upsertFolder(folder), 0);
        QVERIFY(!s.moveFolder(root, std::nullopt));
    }
    void opposingMovesOnSeparateConnectionsCannotCreateCycle() {
        QTemporaryDir dir;
        const auto path = dir.filePath("moves.db");
        Store first; QVERIFY(first.open(path));
        const auto f = makeFixture(&first);
        FolderRecord folder; folder.accountId = f.acc; folder.title = "B";
        const auto b = first.upsertFolder(folder);
        QSemaphore ready, start;
        bool opened = false, moved = false;
        std::unique_ptr<QThread> worker(QThread::create([&] {
            Store second;
            opened = second.open(path);
            ready.release();
            start.acquire();
            if (opened) moved = second.moveFolder(b, f.folder);
        }));
        worker->start();
        ready.acquire();
        first.beginBulk();
        const bool firstMoved = first.moveFolder(f.folder, b);
        start.release();
        // Give the second connection time to read the old roots while the first holds the write lock.
        QTest::qWait(100);
        first.endBulk();
        worker->wait();
        QVERIFY(opened);
        QVERIFY(firstMoved);
        QVERIFY(!moved);
        QCOMPARE(first.subscriptions(f.acc).folders.value(0).size(), 1);
    }
    void concurrentCreateCannotOutgrowMovedParent() {
        QTemporaryDir dir;
        const auto path = dir.filePath("create.db");
        Store first; QVERIFY(first.open(path));
        const auto f = makeFixture(&first);
        FolderRecord folder; folder.accountId = f.acc;
        for (int i = 1; i < kMaxFolderDepth; ++i) {
            folder.title = QString::number(i);
            const auto id = first.upsertFolder(folder);
            QVERIFY(id);
            folder.parentId = id;
        }
        const auto destination = folder.parentId;
        folder.parentId = f.folder; folder.title = "Child";
        QSemaphore ready, start;
        bool opened = false;
        qint64 created = 0;
        std::unique_ptr<QThread> worker(QThread::create([&] {
            Store second;
            opened = second.open(path);
            ready.release();
            start.acquire();
            if (opened) created = second.upsertFolder(folder);
        }));
        worker->start();
        ready.acquire();
        const bool begun = first.beginBulk();
        const bool moved = begun && first.moveFolder(f.folder, destination);
        start.release();
        QTest::qWait(100);   // The old parent depth is still visible to the second connection.
        const bool committed = begun && first.endBulk();
        worker->wait();
        QVERIFY(opened && moved && committed);
        QCOMPARE(created, 0);
        QCOMPARE(first.folders(f.acc).size(), kMaxFolderDepth);
        QVERIFY(first.moveFolder(f.folder, std::nullopt));
        QVERIFY(first.upsertFolder(folder));
    }
    void rejectsForeignFeedFolderOnInsertAndUpdate() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        AccountRecord a; a.kind = "local"; a.name = "Other";
        FolderRecord folder; folder.accountId = rill::AccountFixture::insert(s, a); folder.title = "Other";
        const auto foreign = s.upsertFolder(folder);
        auto feed = *s.feed(f.feedA);
        feed.folderId = foreign;
        QSignalSpy changed(&s, &Store::feedsChanged);
        s.updateFeed(feed);
        QCOMPARE(s.feed(f.feedA)->folderId.value_or(0), f.folder);
        QCOMPARE(s.upsertFeed(feed), 0);
        feed.url = "https://new.example/feed";
        QCOMPARE(s.upsertFeed(feed), 0);
        QVERIFY(!s.saveValidatedFeed(feed, {}, 123));
        auto added = feed;
        added.id = 0;
        QVERIFY(!s.saveValidatedFeed(added, {}, 123));
        feed.accountId = folder.accountId;
        s.updateFeed(feed);  // the supplied account must also own the existing feed
        QCOMPARE(s.feed(f.feedA)->folderId.value_or(0), f.folder);
        QCOMPARE(s.feeds(f.acc).size(), 2);
        QCOMPARE(changed.count(), 0);
    }
    void movesValidateTheWholeLocalSubtree() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        AccountRecord a; a.kind = "local"; a.name = "Other";
        FolderRecord folder; folder.accountId = rill::AccountFixture::insert(s, a); folder.title = "Other";
        const auto other = s.upsertFolder(folder);
        folder.accountId = f.acc; folder.parentId = other;
        QCOMPARE(s.upsertFolder(folder), 0);
        folder.parentId = f.folder; folder.title = "Child";
        const auto child = s.upsertFolder(folder);
        QVERIFY(child > 0);
        QSignalSpy changed(&s, &Store::feedsChanged);
        QVERIFY(!s.moveFolder(f.folder, child));
        QVERIFY(!s.moveFolder(child, child));
        QVERIFY(!s.moveFolder(child, other));
        QVERIFY(!s.moveFolder(other, f.folder));
        QVERIFY(!s.moveFolder(child, 99999));
        QVERIFY(!s.moveFolder(99999, std::nullopt));
        QCOMPARE(changed.count(), 0);
        folder.parentId.reset();
        folder.title = "Deep";
        for (int i = 1; i <= 64; ++i) {
            const auto next = s.upsertFolder(folder);
            QVERIFY(next > 0);
            if (i == 63) QVERIFY(!s.moveFolder(f.folder, next));  // child would land at 65
            folder.parentId = next;
        }
        QCOMPARE(s.upsertFolder(folder), 0);
        QVERIFY(!s.moveFolder(child, folder.parentId));
        QVERIFY(s.moveFolder(child, std::nullopt));
        QVERIFY(!s.folders(f.acc)[1].parentId);
        QVERIFY(s.moveFolder(f.folder, child));
        QCOMPARE(s.folders(f.acc).first().parentId.value_or(0), child);
        QVERIFY(!s.moveFolder(child, f.folder));
    }
    void readingModeUpgradeRollsBackAndRetries() {
        QTemporaryDir dir;
        const auto path = dir.filePath("v2.db");
        qint64 a, b, c;
        {
            Store s; QVERIFY(s.open(path));
            const auto f = makeFixture(&s);
            a = f.feedA; b = f.feedB;
            FeedRecord fc; fc.accountId = f.acc; fc.url = "https://c/feed"; fc.title = "C"; c = s.upsertFeed(fc);
        }
        {
            const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("v2"); });
            auto db = QSqlDatabase::addDatabase("QSQLITE", "v2");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("ALTER TABLE feeds RENAME COLUMN reading_mode TO always_reader_view"));
            QVERIFY(dropRuleActions(q));                                 // version 10
            QVERIFY(q.exec("DROP TABLE filter_rules"));
            QVERIFY(q.exec("ALTER TABLE articles DROP COLUMN filtered"));
            QVERIFY(q.exec(QString("UPDATE feeds SET always_reader_view=1 WHERE id=%1").arg(b)));
            // SQLite accepts any integer here; only canonical values may keep their meaning.
            QVERIFY(q.exec(QString("UPDATE feeds SET always_reader_view=2 WHERE id=%1").arg(c)));
            QVERIFY(dropReadLaterSync(q));                               // version 8
            QVERIFY(q.exec("DROP TABLE highlights"));
            QVERIFY(q.exec("DROP TABLE saved_item_tags"));
            QVERIFY(q.exec("DROP TABLE tags"));
            QVERIFY(q.exec("DROP TABLE saved_items"));
            QVERIFY(q.exec("UPDATE schema_version SET version=2"));
            QVERIFY(q.exec("CREATE TRIGGER reject_v3 BEFORE UPDATE ON schema_version BEGIN SELECT RAISE(ABORT,'stop'); END"));
            Store failed;
            QVERIFY(!failed.open(path));
            QVERIFY(q.exec("SELECT version, always_reader_view FROM schema_version, feeds WHERE title='B'"));
            QVERIFY(q.next());
            QCOMPARE(q.value(0).toInt(), 2);
            QCOMPARE(q.value(1).toInt(), 1);
            q.finish();
            QVERIFY(q.exec("DROP TRIGGER reject_v3"));
        }
        {
            Store s; QVERIFY(s.open(path));
            QCOMPARE(s.feed(a)->readingMode, ReadingMode::Feed);
            QCOMPARE(s.feed(b)->readingMode, ReadingMode::Reader);
            QCOMPARE(s.feed(c)->readingMode, ReadingMode::Reader);      // a legacy true, never Website
            QVERIFY(s.setFeedReadingMode(b, ReadingMode::Website));
        }
        Store reopened; QVERIFY(reopened.open(path));
        QCOMPARE(reopened.feed(b)->readingMode, ReadingMode::Website);
    }

    void populatedLibraryReopensWithIndexesAndCascades() {
        QTemporaryDir dir;
        const QString path = dir.filePath("v1.db");
        { Store initial; QVERIFY(initial.open(path)); }
        {
            QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", "v1");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("PRAGMA foreign_keys = ON"));
            QVERIFY(q.exec("ALTER TABLE feeds RENAME COLUMN reading_mode TO always_reader_view"));
            // The v1 queue had no delivery information, even for requests on the wire.
            QVERIFY(q.exec("ALTER TABLE pending_actions DROP COLUMN delivery_started"));
            QVERIFY(dropRuleActions(q));                                 // version 10
            QVERIFY(q.exec("DROP TABLE filter_rules"));
            QVERIFY(q.exec("ALTER TABLE articles DROP COLUMN filtered"));
            QVERIFY(q.exec("DROP INDEX articles_published"));
            QVERIFY(dropReadLaterSync(q));                               // version 8
            QVERIFY(q.exec("DROP TABLE highlights"));
            QVERIFY(q.exec("DROP TABLE saved_item_tags"));
            QVERIFY(q.exec("DROP TABLE tags"));
            QVERIFY(q.exec("DROP TABLE saved_items"));
            QVERIFY(q.exec("UPDATE schema_version SET version=1"));
            const QStringList seed = {
                "INSERT INTO accounts(id, kind, name, auth_token, last_sync_at) VALUES (1, 'local', 'Local', NULL, 0), (2, 'freshrss', 'FR', 'tok', 1234)",
                "INSERT INTO folders(id, account_id, remote_id, title) VALUES (5, 2, 'user/-/label/News', 'News')",
                "INSERT INTO feeds(id, account_id, folder_id, remote_id, url, title, etag) VALUES "
                "(3, 1, NULL, NULL, 'https://l/feed', 'L', '\"e\"'), (8, 2, 5, 'feed/1', 'https://r/feed', 'R', NULL)",
                "INSERT INTO articles(id, feed_id, remote_id, guid, title, published_at, body_text, reader_html, is_read, is_starred, fetched_at) VALUES "
                "(10, 3, NULL, 'g1', 'Local zebra', 1, 'striped', NULL, 0, 0, 1), (11, 8, 'tag:1', 'tag:1', 'Remote giraffe', 2, 'tall', '<p>r</p>', 1, 1, 2), "
                "(12, 8, 'tag:2', 'tag:2', 'Remote okapi', 3, 'shy', NULL, 0, 0, 3)",
                "INSERT INTO pending_actions(id, account_id, article_id, action, scope, created_at, attempts) VALUES "
                "(20, 2, 11, 'star', NULL, 5, 2), (21, 2, NULL, 'mark_all_read', 'feed:8|9', 6, 0)",
                "UPDATE feeds SET always_reader_view=1 WHERE id=8",
                "DELETE FROM articles WHERE id = 12",
            };
            for (const QString& stmt : seed) QVERIFY2(q.exec(stmt), qPrintable(q.lastError().text() + " in " + stmt));
        }
        QSqlDatabase::removeDatabase("v1");
        {
            const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("migration"); });
            auto db = QSqlDatabase::addDatabase("QSQLITE", "migration");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("CREATE TRIGGER stop_upgrade BEFORE UPDATE ON schema_version BEGIN SELECT RAISE(ABORT,'stop'); END"));
            Store failed; QString error;
            QVERIFY(!failed.open(path, &error));
            QVERIFY(!error.isEmpty());
            QVERIFY(q.exec("SELECT version FROM schema_version"));
            QVERIFY(q.next()); QCOMPARE(q.value(0).toInt(), 1);
            QVERIFY(!q.exec("SELECT delivery_started FROM pending_actions"));
            QVERIFY(q.exec("DROP TRIGGER stop_upgrade"));
        }

        {
            Store s; QString err;
            QVERIFY2(s.open(path, &err), qPrintable(err));
            QCOMPARE(s.schemaVersion(), schema::kVersion);
            QCOMPARE(s.accounts().size(), 2);
            QCOMPARE(s.account(2)->authToken, "tok");
            QCOMPARE(s.account(2)->lastSyncAt, 1234);
            QCOMPARE(s.folders(2).size(), 1);
            QCOMPARE(*s.feed(8)->folderId, 5);
            QCOMPARE(s.feed(3)->readingMode, ReadingMode::Feed);
            QCOMPARE(s.feed(8)->readingMode, ReadingMode::Reader);
            QCOMPARE(s.feed(3)->etag, "\"e\"");
            const auto giraffe = *s.article(11);
            QVERIFY(giraffe.isRead); QVERIFY(giraffe.isStarred);
            QCOMPARE(giraffe.remoteId, "tag:1"); QCOMPARE(giraffe.readerHtml, "<p>r</p>");
            QCOMPARE(s.pendingAction(20)->attempts, 2);
            QCOMPARE(s.pendingAction(21)->scope, "feed:8|9");
            QVERIFY(s.pendingAction(20)->deliveryStarted);
            QVERIFY(s.pendingAction(21)->deliveryStarted);
            QCOMPARE(s.pendingActions(2).size(), 2);

            QCOMPARE(s.search({ViewKind::All}, "zebra").size(), 1);           // FTS index still keyed by article id
            QCOMPARE(s.search({ViewKind::All}, "tall").size(), 1);
            QCOMPARE(s.search({ViewKind::All}, "okapi").size(), 0);
            ParsedItem it; it.guid = "g2"; it.title = "Fresh antelope";
            s.upsertArticles(3, {it}, 50);                                     // insert trigger is back
            const auto antelope = s.search({ViewKind::All}, "antelope");
            QCOMPARE(antelope.size(), 1);
            QVERIFY(antelope[0].id > 11);
            s.removeFeed(3);                                                   // delete trigger and FK cascade are back
            QCOMPARE(s.search({ViewKind::All}, "antelope").size(), 0);
            QVERIFY(!s.article(10).has_value());
            ParsedItem it2; it2.guid = "g3"; it2.title = "Later";
            FeedRecord again; again.accountId = 1; again.url = "https://l2/feed"; again.title = "L2";
            const qint64 feed = s.upsertFeed(again);
            QVERIFY(feed > 8);
            s.upsertArticles(feed, {it2}, 60);
            QVERIFY(s.articles({ViewKind::Feed, feed})[0].id > antelope[0].id);   // the freed id is not reused

            s.removeFeed(8);                                                   // cascades through articles to their actions
            QVERIFY(!s.article(11).has_value());
            QCOMPARE(s.pendingActionCount(), 0);
            s.removeAccount(2);
            QVERIFY(s.folders(2).isEmpty());
            AccountRecord a; a.kind = "freshrss"; a.name = "FR again";
            QVERIFY(rill::AccountFixture::insert(s, a) > 2);
        }

        QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", "reopened");
        db.setDatabaseName(path);
        QVERIFY(db.open());
        {
            QSqlQuery q(db);
            QVERIFY(q.exec("SELECT name, sql FROM sqlite_master WHERE type = 'table' AND name IN "
                           "('accounts', 'folders', 'feeds', 'articles', 'pending_actions')"));
            int tables = 0;
            while (q.next()) { ++tables; QVERIFY2(q.value(1).toString().contains("AUTOINCREMENT"), qPrintable(q.value(0).toString())); }
            QCOMPARE(tables, 5);
            QVERIFY(q.exec("SELECT COUNT(*) FROM sqlite_master WHERE (type = 'trigger' AND tbl_name = 'articles') OR "
                           "(type = 'index' AND name IN ('articles_feed_pub', 'articles_unread', 'articles_starred', 'articles_remote', "
                           "'articles_published'))"));
            QVERIFY(q.next());
            QCOMPARE(q.value(0).toInt(), 11);      // with Read Later sync's two (version 8)
            QVERIFY(q.exec("SELECT COUNT(*) FROM sqlite_master WHERE name LIKE '%_new'"));
            QVERIFY(q.next());
            QCOMPARE(q.value(0).toInt(), 0);
            QVERIFY(q.exec("PRAGMA foreign_key_check"));
            QVERIFY(!q.next());
            QVERIFY(!q.exec("INSERT INTO feeds(account_id, url, title) VALUES (1, 'https://l2/feed', 'dup')"));   // UNIQUE(account_id, url) survived
        }
        db.close();
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase("reopened");
    }
    void idsAreNeverReused() {
        // In-flight async work keyed by a removed row's id (a sync, a feed fetch, a Reader View
        // extraction) must find nothing, not write into whichever new row took that id.
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR";
        const qint64 acc = rill::AccountFixture::insert(s, a);
        s.removeAccount(acc);
        const qint64 acc2 = rill::AccountFixture::insert(s, a);
        QVERIFY(acc2 > acc);
        FolderRecord fo; fo.accountId = acc2; fo.title = "T";
        const qint64 folder = s.upsertFolder(fo);
        s.removeFolder(folder);
        QVERIFY(s.upsertFolder(fo) > folder);
        FeedRecord f; f.accountId = acc2; f.url = "https://x/feed"; f.title = "X";
        const qint64 feed = s.upsertFeed(f);
        s.upsertArticles(feed, {item("g", "G", 1)}, 1);
        const qint64 article = s.articles({ViewKind::All})[0].id;
        PendingAction p; p.accountId = acc2; p.articleId = article; p.action = "read"; p.createdAt = 1;
        const qint64 action = s.enqueueAction(p);
        s.removeFeed(feed);
        const qint64 feed2 = s.upsertFeed(f);
        QVERIFY(feed2 > feed);
        s.upsertArticles(feed2, {item("g", "G", 1)}, 1);
        QVERIFY(s.articles({ViewKind::All})[0].id > article);
        p.articleId = s.articles({ViewKind::All})[0].id;
        QVERIFY(s.enqueueAction(p) > action);
    }
    void openFailsOnUnwritablePath() {
        Store s; QString err;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QFile(dir.filePath("file")).open(QIODevice::WriteOnly));
        QVERIFY(!s.open(dir.filePath("file/rill.db"), &err));
        QVERIFY(!err.isEmpty());
    }
    void refusedLibraryStaysUntouched_data() {
        QTest::addColumn<QString>("change");
        QTest::addColumn<int>("kind");
        QTest::newRow("development build") << "ALTER TABLE feeds DROP COLUMN address_revision" << int(Store::OpenError::Incompatible);
        QTest::newRow("later table missing") << "DROP TABLE highlights" << int(Store::OpenError::Incompatible);
        QTest::newRow("newer Rill") << "UPDATE schema_version SET version = 999" << int(Store::OpenError::Newer);
        QTest::newRow("not a database") << QString() << int(Store::OpenError::Unreadable);
    }
    void refusedLibraryStaysUntouched() {
        QFETCH(QString, change);
        QFETCH(int, kind);
        QTemporaryDir dir;
        const auto path = dir.filePath("refused.db");
        const auto bytes = [&] {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        if (change.isEmpty()) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QByteArray(8192, 'x'));
        } else {
            { Store s; QVERIFY(s.open(path)); QCOMPARE(s.openError(), Store::OpenError::None); }
            const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("refused"); });
            auto db = QSqlDatabase::addDatabase("QSQLITE", "refused");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            // A copy that left WAL mode must not be switched back before the check.
            QVERIFY(QSqlQuery(db).exec("PRAGMA journal_mode = DELETE"));
            QVERIFY(QSqlQuery(db).exec(change));
            db.close();
        }
        QVERIFY(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup));
        const auto permissions = QFile::permissions(path);
        const auto before = bytes();
        QVERIFY(!before.isEmpty());
        for (int attempt = 0; attempt < 2; ++attempt) {
            Store s; QString error;
            QVERIFY(!s.open(path, &error));
            QVERIFY(!error.isEmpty());
            QCOMPARE(int(s.openError()), kind);
            QVERIFY(!s.isOpen());
        }
        QVERIFY(bytes() == before);
        QCOMPARE(QFile::permissions(path), permissions);
    }
#ifdef Q_OS_UNIX
    // The database can hold account tokens, and so can its log, wherever a link to it lives.
    void openedLibraryIsPrivateBehindALink() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir("real"));
        const auto real = dir.filePath("real/library.db"), link = dir.filePath("link.db");
        {
            Store s; QVERIFY(s.open(real));
            // The log exists as soon as a new library is open, so nothing creates it after its permissions are set.
            for (const auto* suffix : {"-wal", "-shm"}) QVERIFY2(QFile::exists(real + suffix), suffix);
        }
        constexpr auto shared = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther;
        QVERIFY(QFile::setPermissions(real, shared));
        QVERIFY(QFile::link(real, link));
        Store s;
        QVERIFY(s.open(link));
        AccountRecord a; a.kind = "local"; a.name = "L";
        QVERIFY(s.addAccount(a) > 0);
        for (const auto* suffix : {"", "-wal", "-shm"}) {
            QVERIFY2(QFile::exists(real + suffix), suffix);
            QVERIFY2(!(QFile::permissions(real + suffix) & (QFile::ReadGroup | QFile::ReadOther)), suffix);
        }
    }
#endif
    // A writer that crashed leaves its last commits in the log. Refusing the library must not write them back.
    void refusedLibraryKeepsACrashedWritersLog() {
        QTemporaryDir dir;
        const auto live = dir.filePath("live.db"), path = dir.filePath("refused.db");
        const auto bytes = [&](const QString& suffix) {
            QFile file(path + suffix);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        {
            Store s; QVERIFY(s.open(live));
            const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("crashed"); });
            auto db = QSqlDatabase::addDatabase("QSQLITE", "crashed");
            db.setDatabaseName(live);
            QVERIFY(db.open());
            QVERIFY(QSqlQuery(db).exec("UPDATE schema_version SET version = 999"));
            QVERIFY(QFile::copy(live, path) && QFile::copy(live + "-wal", path + "-wal"));
            db.close();
        }
        const auto library = bytes(""), log = bytes("-wal");
        QVERIFY(!log.isEmpty());
        for (int attempt = 0; attempt < 2; ++attempt) {
            Store s;
            QVERIFY(!s.open(path));
            QCOMPARE(int(s.openError()), int(Store::OpenError::Newer));   // read from the log
        }
        QVERIFY(bytes("") == library);
        QVERIFY(bytes("-wal") == log);
    }
    void persistsToFileAcrossReopen() {
        // Regression: schema creation's db.commit() used to fail silently for file-backed databases
        // because the PRAGMA journal_mode=WAL query's unfetched result kept a statement "in
        // progress" on the connection, so writes were visible to the same open Store but never
        // actually reached disk. :memory: databases never run that pragma, so this went unnoticed.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("rill.db");
        {
            Store s; QString err;
            QVERIFY2(s.open(path, &err), qPrintable(err));
            AccountRecord a; a.kind = "local"; a.name = "Local";
            QVERIFY(s.addAccount(a) > 0);
        }
        Store reopened;
        QVERIFY(reopened.open(path));
        QCOMPARE(reopened.accounts().size(), 1);
        QCOMPARE(reopened.accountByKind("local")->name, "Local");
    }
    void openCreatesOwnerOnlyFiles() {
        // accounts.auth_token lives in this file; it must not be group/world readable
        // regardless of the process umask.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("rill.db");
        Store s; QString err;
        QVERIFY2(s.open(path, &err), qPrintable(err));
        AccountRecord a; a.kind = "local"; a.name = "Local";
        QVERIFY(s.addAccount(a) > 0);
        for (const auto& file : {path, path + "-wal", path + "-shm"}) verifyOwnerOnlyFile(file);
    }
    void accountsCrud() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "Local";
        const qint64 id = s.addAccount(a);
        QVERIFY(id > 0);
        QCOMPARE(s.accounts().size(), 1);
        auto got = s.account(id);
        QVERIFY(got.has_value());
        QCOMPARE(got->name, "Local");
        got->name = "Renamed"; got->markReadOnScroll = true; got->lastSyncAt = 42;
        s.updateAccount(*got);
        QCOMPARE(s.account(id)->name, "Renamed");
        QVERIFY(s.account(id)->markReadOnScroll);
        QCOMPARE(s.account(id)->lastSyncAt, 42);
        QVERIFY(s.accountByKind("local").has_value());
        QVERIFY(!s.accountByKind("freshrss").has_value());
        s.removeAccount(id);
        QVERIFY(s.accounts().isEmpty());
    }
    void foldersUpsertByTitleOrRemoteId() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L";
        const qint64 acc = s.addAccount(a);
        FolderRecord f; f.accountId = acc; f.title = "Tech";
        const qint64 f1 = s.upsertFolder(f);
        QCOMPARE(s.upsertFolder(f), f1);                      // same title → same row
        FolderRecord g; g.accountId = acc; g.remoteId = "user/-/label/News"; g.title = "News";
        const qint64 g1 = s.upsertFolder(g);
        g.title = "News renamed";
        QCOMPARE(s.upsertFolder(g), g1);                      // matched by remote id
        QCOMPARE(s.folders(acc).size(), 2);
        QCOMPARE(s.folders(acc)[1].title, "News renamed");
        s.removeFolder(f1);
        QCOMPARE(s.folders(acc).size(), 1);
    }
    void feedsUpsertByUrl() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L";
        const qint64 acc = s.addAccount(a);
        QSignalSpy spy(&s, &Store::feedsChanged);
        FeedRecord f; f.accountId = acc; f.url = "https://e/feed"; f.title = "E";
        const qint64 id = s.upsertFeed(f);
        QVERIFY(id > 0);
        f.title = "E2";
        QCOMPARE(s.upsertFeed(f), id);
        QCOMPARE(s.feeds().size(), 1);
        QCOMPARE(s.feeds(acc)[0].title, "E2");
        QCOMPARE(spy.count(), 2);
        auto got = *s.feed(id);
        got.etag = "W/\"abc\""; got.failCount = 3; got.lastError = "boom"; got.nextRefreshAt = 99; got.readingMode = ReadingMode::Reader;
        s.updateFeed(got);
        got = *s.feed(id);
        QCOMPARE(got.etag, "W/\"abc\"");
        QCOMPARE(got.failCount, 3);
        QCOMPARE(got.lastError, "boom");
        QCOMPARE(got.nextRefreshAt, 99);
        QCOMPARE(got.readingMode, ReadingMode::Reader);
        QVERIFY(!got.folderId.has_value());
        FolderRecord folder; folder.accountId = acc; folder.title = "T";
        got.folderId = s.upsertFolder(folder);
        s.updateFeed(got);
        QCOMPARE(*s.feed(id)->folderId, *got.folderId);
        s.removeFeed(id);
        QVERIFY(s.feeds().isEmpty());
    }
    void removingAccountCascades() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L";
        const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = "https://e/feed"; f.title = "E";
        s.upsertFeed(f);
        s.removeAccount(acc);
        QVERIFY(s.feeds().isEmpty());
    }

    void upsertArticlesInsertsAndUpdates() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        QSignalSpy spy(&s, &Store::articlesChanged);
        QCOMPARE(s.upsertArticles(f.feedA, {item("g1", "One", 1), item("g2", "Two", 2)}, 1000).inserted, 2);
        QCOMPARE(spy.count(), 1);
        auto rows = s.articles({ViewKind::Feed, f.feedA});
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows[0].title, "Two");                        // newest first
        s.setRead(rows[0].id, true);
        s.setStarred(rows[0].id, true);
        QCOMPARE(s.upsertArticles(f.feedA, {item("g2", "Two edited", 2)}, 2000).inserted, 0);
        auto again = *s.article(rows[0].id);
        QCOMPARE(again.title, "Two edited");
        QVERIFY(again.isRead);
        QVERIFY(again.isStarred);
        QCOMPARE(again.bodyText, "body");
    }
    void contentThatArrivesLaterKeepsTheFlags() {
        // A video stored before Rill read its description gets one at the next fetch.
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        QCOMPARE(s.upsertArticles(f.feedA, {item("v1", "Video", 1, "")}, 1000).inserted, 1);
        const auto id = s.articles({ViewKind::Feed, f.feedA})[0].id;
        s.setRead(id, true);
        s.setStarred(id, true);
        auto described = item("v1", "Video", 1, "<p>Couchette</p>");
        described.summary = "Couchette";
        const auto result = s.upsertArticles(f.feedA, {described}, 2000);
        QCOMPARE(result.inserted, 0);
        QCOMPARE(result.updated, 1);
        const auto again = *s.article(id);
        QCOMPARE(again.contentHtml, "<p>Couchette</p>");
        QCOMPARE(again.summary, "Couchette");
        QCOMPARE(again.bodyText, "Couchette");
        QVERIFY(again.isRead);
        QVERIFY(again.isStarred);
        QCOMPARE(s.upsertArticles(f.feedA, {described}, 3000).updated, 0);
    }
    void missingDateUsesFetchedAt() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        ParsedItem it = item("nodate", "No date", 1);
        it.publishedAt = QDateTime();
        s.upsertArticles(f.feedA, {it}, 777);
        QCOMPARE(s.articles({ViewKind::Feed, f.feedA})[0].publishedAt, 777);
    }
    void viewsFilterCorrectly() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "A1", 1), item("a2", "A2", 2)}, 1000);
        s.upsertArticles(f.feedB, {item("b1", "B1", 3)}, 1000);
        ArticleRecord rl; rl.feedId = f.readLaterFeed; rl.guid = "https://saved"; rl.url = rl.guid; rl.title = "Saved";
        rl.publishedAt = 5; rl.fetchedAt = 5; rl.readerHtml = "<p>saved</p>";
        QVERIFY(s.insertRemoteArticle(rl) > 0);
        const auto a1 = s.articles({ViewKind::Feed, f.feedA})[1];
        s.setRead(a1.id, true);
        s.setStarred(a1.id, true);
        QCOMPARE(s.articles({ViewKind::All, 0, 0, ViewFilter::Unread}).size(), 3);
        QCOMPARE(s.articles({ViewKind::All}).size(), 4);
        QCOMPARE(s.articles({ViewKind::All, 0, 0, ViewFilter::Starred}).size(), 1);
        QCOMPARE(s.articles({ViewKind::Folder, f.folder}).size(), 2);
        QCOMPARE(s.articles({ViewKind::Feed, f.feedB}).size(), 1);
        QCOMPARE(s.articles({ViewKind::ReadLater}).size(), 1);
        QCOMPARE(s.articles({ViewKind::ReadLater})[0].readerHtml, "<p>saved</p>");
        QCOMPARE(s.articles({ViewKind::All}, 2, 0).size(), 2);
        QCOMPARE(s.articles({ViewKind::All}, 2, 3).size(), 1);
    }
    void unreadCounts() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "A1", 1), item("a2", "A2", 2)}, 1000);
        s.upsertArticles(f.feedB, {item("b1", "B1", 3)}, 1000);
        ArticleRecord rl; rl.feedId = f.readLaterFeed; rl.guid = "s"; rl.title = "Saved"; rl.publishedAt = 5; rl.fetchedAt = 5; rl.isStarred = true;
        s.insertRemoteArticle(rl);
        const auto a = s.articles({ViewKind::Feed, f.feedA})[0];
        s.setRead(a.id, true);
        s.setStarred(a.id, true);                                         // starred but read: no badge
        s.setStarred(s.articles({ViewKind::Feed, f.feedB})[0].id, true);
        const auto c = s.unreadCounts();
        QCOMPARE(c.perFeed.value(f.feedA), 1);
        QCOMPARE(c.perFeed.value(f.feedB), 1);
        QCOMPARE(c.perFolder.value(f.folder), 1);
        QCOMPARE(c.total, 3);
        QCOMPARE(c.readLater, 1);
        // Starred counts are read or not: the Starred mode lists (and badges) every starred article.
        QCOMPARE(c.starred, 3);
        QCOMPARE(c.starredPerFeed.value(f.feedA), 1);
        QCOMPARE(c.starredPerFeed.value(f.feedB), 1);
        QCOMPARE(c.starredPerFolder.value(f.folder), 1);
        QCOMPARE(c.starredPerAccount.value(f.acc), 2);
        QCOMPARE(c.starredPerAccount.value(f.readLaterAcc), 1);
        QCOMPARE(c.readLaterStarred, 1);
        s.setRead(s.articles({ViewKind::Feed, f.feedB})[0].id, true);
        QCOMPARE(s.unreadCounts().starredPerAccount.value(f.acc), 2);
        s.setStarred(s.articles({ViewKind::Feed, f.feedB})[0].id, false);
        QCOMPARE(s.unreadCounts().starredPerAccount.value(f.acc), 1);
    }
    void viewFiltersApplyToEveryScopeAndQuery() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        // feed A: a1 unread, a2 read + starred, a3 unread + starred; feed B: b1 unread
        s.upsertArticles(f.feedA, {item("a1", "Rust one", 1), item("a2", "Rust two", 2), item("a3", "Rust three", 3)}, 1000);
        s.upsertArticles(f.feedB, {item("b1", "Rust four", 4)}, 1000);
        const auto byGuid = [&](const QString& g) { for (const auto& a : s.articles({ViewKind::All})) if (a.guid == g) return a.id; return qint64(0); };
        s.setRead(byGuid("a2"), true); s.setStarred(byGuid("a2"), true); s.setStarred(byGuid("a3"), true);
        const auto sel = [](ViewKind k, qint64 id, ViewFilter fl) { ViewSelector v; v.kind = k; v.id = id; v.filter = fl; return v; };
        struct Case { ViewKind kind; qint64 id; ViewFilter filter; int listed, unread; };
        const QList<Case> cases = {
            {ViewKind::All, 0, ViewFilter::All, 4, 3}, {ViewKind::All, 0, ViewFilter::Unread, 3, 3}, {ViewKind::All, 0, ViewFilter::Starred, 2, 1},
            {ViewKind::Folder, f.folder, ViewFilter::All, 3, 2}, {ViewKind::Folder, f.folder, ViewFilter::Unread, 2, 2}, {ViewKind::Folder, f.folder, ViewFilter::Starred, 2, 1},
            {ViewKind::Feed, f.feedB, ViewFilter::All, 1, 1}, {ViewKind::Feed, f.feedB, ViewFilter::Unread, 1, 1}, {ViewKind::Feed, f.feedB, ViewFilter::Starred, 0, 0},
            {ViewKind::ReadLater, 0, ViewFilter::Starred, 0, 0},
        };
        for (const auto& c : cases) {
            const auto v = sel(c.kind, c.id, c.filter);
            const QByteArray what = QByteArray::number(int(c.kind)) + "/" + QByteArray::number(int(c.filter));
            QVERIFY2(s.articles(v).size() == c.listed, what.constData());
            QVERIFY2(s.search(v, "rust").size() == c.listed, what.constData());
            QVERIFY2(s.unreadCount(v) == c.unread, what.constData());
        }
        // Mark all read in a Starred view touches the starred unread article only.
        QCOMPARE(s.markAllRead(sel(ViewKind::Feed, f.feedA, ViewFilter::Starred), 2000).changed, 1);
        QVERIFY(s.article(byGuid("a3"))->isRead);
        QVERIFY(!s.article(byGuid("a1"))->isRead);
        QCOMPARE(s.unreadAccountIds(sel(ViewKind::All, 0, ViewFilter::Starred)).size(), 0);
        QCOMPARE(s.unreadAccountIds(sel(ViewKind::All, 0, ViewFilter::Unread)).size(), 1);
    }
    void localDaySpansTheCalendarDay_data() {
        QTest::addColumn<QDate>("date");
        QTest::addColumn<int>("hours");
        QTest::newRow("spring forward") << QDate(2026, 3, 29) << 23;
        QTest::newRow("ordinary") << QDate(2026, 6, 15) << 24;
        QTest::newRow("fall back") << QDate(2026, 10, 25) << 25;
    }
    void localDaySpansTheCalendarDay() {
        QFETCH(QDate, date);
        QFETCH(int, hours);
        const QTimeZone zone("Europe/Bratislava");
        QVERIFY(zone.isValid());
        for (const QTime time : {QTime(0, 0), QTime(2, 30), QTime(12, 0), QTime(23, 59, 59)}) {
            const auto day = localDay(QDateTime(date, time, zone));
            QCOMPARE(QDateTime::fromSecsSinceEpoch(day.start, zone), QDateTime(date, {0, 0}, zone));
            QCOMPARE(QDateTime::fromSecsSinceEpoch(day.end, zone), QDateTime(date.addDays(1), {0, 0}, zone));
            QCOMPARE(day.end - day.start, qint64(hours) * 3600);
            QCOMPARE(localDay(QDateTime::fromSecsSinceEpoch(day.end - 1, zone)), day);
            QCOMPARE(localDay(QDateTime::fromSecsSinceEpoch(day.end, zone)).start, day.end);
        }
    }
    void localDayStartsAtTheFirstMomentOfTheDay() {
        // Where a clock change skips midnight, the day starts at the first local time that exists.
        for (const auto* name : {"America/Santiago", "America/Havana", "Asia/Beirut", "Pacific/Kiritimati", "UTC"}) {
            const QTimeZone zone(name);
            if (!zone.isValid()) continue;
            for (QDate date(2026, 1, 1); date.year() == 2026; date = date.addDays(1)) {
                const auto day = localDay(QDateTime(date, {12, 0}, zone));
                QCOMPARE(QDateTime::fromSecsSinceEpoch(day.start, zone).date(), date);
                QCOMPARE(QDateTime::fromSecsSinceEpoch(day.start - 1, zone).date(), date.addDays(-1));
                QCOMPARE(QDateTime::fromSecsSinceEpoch(day.end - 1, zone).date(), date);
                QCOMPARE(QDateTime::fromSecsSinceEpoch(day.end, zone).date(), date.addDays(1));
            }
        }
    }
    void localDayEndsAtTheNextDayThatExists() {
        // Samoa skipped 30 December 2011 when it crossed the date line.
        const QTimeZone zone("Pacific/Apia");
        if (!zone.isValid()) QSKIP("no Pacific/Apia time zone data");
#ifdef Q_OS_WIN
        // Some Windows time zone tables map Apia without the historical date-line change.
        if (zone.offsetFromUtc(QDateTime({2011, 12, 29}, {12, 0}, QTimeZone::UTC))
            == zone.offsetFromUtc(QDateTime({2011, 12, 31}, {12, 0}, QTimeZone::UTC)))
            QSKIP("Windows time zone data omits Apia's 2011 date-line change");
#endif
        const auto day = localDay(QDateTime({2011, 12, 29}, {12, 0}, zone));
        QCOMPARE(QDateTime::fromSecsSinceEpoch(day.start, zone), QDateTime({2011, 12, 29}, {0, 0}, zone));
        QCOMPARE(QDateTime::fromSecsSinceEpoch(day.end, zone), QDateTime({2011, 12, 31}, {0, 0}, zone));
        QCOMPARE(day.end - day.start, qint64(24 * 3600));
    }
    void localDayFollowsTheSystemTimeZone() {
        // The window's clock reads local time, so a new system zone moves the day.
#ifdef Q_OS_WIN
        // The Windows CRT does not accept IANA zones in TZ. Check the actual
        // system clock, then exercise the two named zones without changing it.
        const QDateTime local({2026, 3, 29}, {12, 0});
        QCOMPARE(local.timeSpec(), Qt::LocalTime);
        QCOMPARE(localDay(local), localDay(local.toTimeZone(QTimeZone::systemTimeZone())));
        const QDateTime noon({2026, 3, 29}, {12, 0}, QTimeZone("Europe/Bratislava"));
#else
        const QByteArray saved = qgetenv("TZ");
        const bool had = qEnvironmentVariableIsSet("TZ");
        const auto restore = qScopeGuard([&] {
            if (had) qputenv("TZ", saved); else qunsetenv("TZ");
            tzset();
        });
        qputenv("TZ", "Europe/Bratislava");
        tzset();
        const QDateTime noon({2026, 3, 29}, {12, 0});
        QCOMPARE(noon.timeSpec(), Qt::LocalTime);
#endif
        const auto spring = localDay(noon);
        QCOMPARE(spring.end - spring.start, qint64(23 * 3600));
        QCOMPARE(QDateTime::fromSecsSinceEpoch(spring.start, QTimeZone::UTC), QDateTime({2026, 3, 28}, {23, 0}, QTimeZone::UTC));
        const auto instant = QDateTime({2026, 6, 15}, {23, 30}, QTimeZone("Europe/Bratislava"));
#ifdef Q_OS_WIN
        const auto here = localDay(instant);
        const auto there = localDay(instant.toTimeZone(QTimeZone("America/Los_Angeles")));
#else
        const auto here = localDay(QDateTime::fromSecsSinceEpoch(instant.toSecsSinceEpoch()));
        qputenv("TZ", "America/Los_Angeles");
        tzset();
        const auto there = localDay(QDateTime::fromSecsSinceEpoch(instant.toSecsSinceEpoch()));
#endif
        QVERIFY(here != there);
        QCOMPARE(QDateTime::fromSecsSinceEpoch(there.start, QTimeZone::UTC), QDateTime({2026, 6, 15}, {7, 0}, QTimeZone::UTC));
    }
    void todayViewCoversOneLocalDay_data() { localDaySpansTheCalendarDay_data(); }
    void todayViewCoversOneLocalDay() {
        QFETCH(QDate, date);
        const QTimeZone zone("Europe/Bratislava");
        const auto day = localDay(QDateTime(date, {12, 0}, zone));   // the fixed clock
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        AccountRecord other; other.kind = "freshrss"; other.name = "FR"; const qint64 accB = rill::AccountFixture::insert(s, other);
        FeedRecord fb; fb.accountId = accB; fb.url = "https://fr/feed"; fb.title = "FR"; const qint64 feedFr = s.upsertFeed(fb);
        const auto at = [](const QString& guid, qint64 secs) {
            auto it = item(guid, "Story " + guid, 1);
            it.publishedAt = QDateTime::fromSecsSinceEpoch(secs, QTimeZone::UTC);
            return it;
        };
        // The hour the clocks change falls between midnight and three in the morning.
        s.upsertArticles(f.feedA, {at("yesterday", day.start - 1), at("midnight", day.start), at("night", day.start + 9000),
                                   at("late", day.end - 1), at("tomorrow", day.end), at("future", day.end + 3 * 86400)}, 1000);
        s.upsertArticles(feedFr, {at("remote", day.start + 43200)}, 1000);
        const auto guids = [](const QList<ArticleRecord>& rows) {
            QStringList out;
            for (const auto& a : rows) out << a.title.section(' ', 1);   // list pages leave out the guid
            return out;
        };
        const auto id = [&](const QString& guid) { for (const auto& a : s.articles({ViewKind::All})) if (a.guid == guid) return a.id; return qint64(0); };
        const auto today = [&](ViewFilter filter = ViewFilter::All, qint64 account = 0) {
            ViewSelector v; v.kind = ViewKind::Today; v.accountId = account; v.filter = filter; v.day = day;
            return v;
        };
        QCOMPARE(guids(s.articles(today())), QStringList({"late", "remote", "night", "midnight"}));
        QCOMPARE(guids(s.articlePage(today()).rows), QStringList({"late", "remote", "night", "midnight"}));
        QCOMPARE(guids(s.search(today(), "story")), QStringList({"late", "remote", "night", "midnight"}));
        QCOMPARE(guids(s.search(today(), "yesterday")), QStringList());
        QCOMPARE(s.unreadCount(today()), 4);
        QCOMPARE(guids(s.articles(today(ViewFilter::All, accB))), QStringList({"remote"}));
        QVERIFY(s.articles(ViewSelector{ViewKind::Today}).isEmpty());   // no day, no articles

        s.setRead(id("night"), true);
        s.setStarred(id("late"), true);
        s.setStarred(id("tomorrow"), true);
        QCOMPARE(guids(s.articles(today(ViewFilter::Unread))), QStringList({"late", "remote", "midnight"}));
        QCOMPARE(guids(s.articles(today(ViewFilter::Starred))), QStringList({"late"}));
        QCOMPARE(guids(s.articles(today(ViewFilter::Unread, f.acc))), QStringList({"late", "midnight"}));

        const auto c = s.unreadCounts(false, day);
        QCOMPARE(c.today, 3);
        QCOMPARE(c.todayPerAccount.value(f.acc), 2);
        QCOMPARE(c.todayPerAccount.value(accB), 1);
        QCOMPARE(c.todayStarred, 1);
        QCOMPARE(c.todayStarredPerAccount.value(f.acc), 1);
        QCOMPARE(c.total, 6);
        QCOMPARE(s.unreadCounts().today, 0);   // without a day there is no Today count

        const auto marked = s.markAllRead(today(ViewFilter::Unread, f.acc), 2000);
        QCOMPARE(marked.changed, 2);
        QCOMPARE(marked.idsByAccount.value(f.acc).size(), 2);
        for (const auto* guid : {"yesterday", "tomorrow", "future", "remote"}) QVERIFY2(!s.article(id(guid))->isRead, guid);
        QCOMPARE(s.markAllRead(today(), 2000).changed, 1);
        for (const auto* guid : {"yesterday", "tomorrow", "future"}) QVERIFY2(!s.article(id(guid))->isRead, guid);
        QCOMPARE(s.unreadCounts(false, day).today, 0);
    }
    void markAllReadRespectsCutoff() {
        // The cut is arrival time (fetched_at), not published_at: it matches FreshRSS's crawl-time ts.
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        AccountRecord b; b.kind = "freshrss"; b.name = "FR"; const qint64 accB = rill::AccountFixture::insert(s, b);
        FeedRecord fb; fb.accountId = accB; fb.url = "https://fr/feed"; fb.title = "FR"; const qint64 feedFr = s.upsertFeed(fb);
        s.upsertArticles(f.feedA, {item("a1", "A1", 3)}, 1000);                // newest by date, but arrived first
        s.upsertArticles(f.feedA, {item("a2", "A2", 1)}, 2000);
        s.upsertArticles(f.feedA, {item("a3", "A3", 2)}, 3000);                // arrived after the cut
        s.upsertArticles(feedFr, {item("r1", "R1", 1)}, 1500);
        const auto r = s.markAllRead({ViewKind::All, 0, 0, ViewFilter::Unread}, 2000);
        QCOMPARE(r.changed, 3);
        QCOMPARE(r.idsByAccount.size(), 2);
        QCOMPARE(r.idsByAccount.value(f.acc).size(), 2);
        QCOMPARE(r.idsByAccount.value(accB).size(), 1);
        QCOMPARE(r.idsByAccount.value(accB)[0], s.articles({ViewKind::Feed, feedFr})[0].id);
        const auto left = s.articles({ViewKind::All, 0, 0, ViewFilter::Unread});
        QCOMPARE(left.size(), 1);
        QCOMPARE(left[0].guid, "a3");
        QCOMPARE(s.markAllRead({ViewKind::Feed, f.feedA}, 3000).changed, 1);
        const auto none = s.markAllRead({ViewKind::All}, 3000);
        QCOMPARE(none.changed, 0);
        QVERIFY(none.idsByAccount.isEmpty());
    }
    void markAllReadClearsFutureDatedItems() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        ParsedItem future = item("f1", "From the future", 1);
        future.publishedAt = QDateTime({2099, 1, 1}, {0, 0}, QTimeZone::UTC);
        s.upsertArticles(f.feedA, {future}, 1000);
        QCOMPARE(s.markAllRead({ViewKind::All, 0, 0, ViewFilter::Unread}, 1000).changed, 1);           // dated after the cut, arrived before it
        QCOMPARE(s.unreadCount({ViewKind::All}), 0);
    }
    void articlesByIdsSkipsMissingIds() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "One", 1), item("a2", "Two", 2)}, 1000);
        s.upsertArticles(f.feedB, {item("b1", "Three", 3)}, 1000);
        const auto all = s.articles({ViewKind::All});
        QCOMPARE(all.size(), 3);
        const qint64 three = all[0].id, two = all[1].id, never = all[2].id + 1000;
        QVERIFY(s.articlesByIds({}).isEmpty());
        auto got = s.articlesByIds({three, two});
        QCOMPARE(got.size(), 2);
        QSet<QString> titles;
        for (const auto& a : got) titles.insert(a.title);
        QCOMPARE(titles, (QSet<QString>{"Two", "Three"}));
        s.removeFeed(f.feedB);                                             // deletes "Three"
        got = s.articlesByIds({three, two, never});
        QCOMPARE(got.size(), 1);
        QCOMPARE(got[0].id, two);
        QCOMPARE(got[0].guid, "a2");
    }
    void articlesByIdsSpansChunks() {
        // More ids than one IN list holds (500 per query) must still all come back.
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        QList<ParsedItem> items;
        for (int i = 0; i < 600; ++i) {
            ParsedItem it = item(QStringLiteral("g%1").arg(i), QStringLiteral("T%1").arg(i), 1);
            it.publishedAt = it.publishedAt.addSecs(i * 60);
            items << it;
        }
        s.upsertArticles(f.feedA, items, 1000);
        QList<qint64> ids;
        for (const auto& a : s.articles({ViewKind::All}, 1000)) ids << a.id;
        QCOMPARE(ids.size(), 600);
        QSet<qint64> got;
        for (const auto& a : s.articlesByIds(ids)) got.insert(a.id);
        QCOMPARE(got, QSet<qint64>(ids.cbegin(), ids.cend()));
    }
    void searchExpandsMissingWords() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        s.upsertArticles(f.feedA, {item("1", "Agentic story", 1)}, 100);
        QCOMPARE(s.search(view, "agentc").size(), 1);
        QCOMPARE(s.search(view, "stories").size(), 1);
        QCOMPARE(s.search(view, "agenticc").size(), 1);
        QCOMPARE(s.search(view, "agantic").size(), 1);
        QVERIFY(s.search(view, "agantcc").isEmpty());
        QVERIFY(s.search(view, "is").isEmpty());
        s.upsertArticles(f.feedA, {item("3", "Internationalization", 3)}, 101);
        QCOMPARE(s.search(view, "internationalizatin").size(), 1);
        s.upsertArticles(f.feedA, {item("2", "Daily brief about local agentic", 2)}, 101);
        QCOMPARE(s.search(view, "daily brief about local agentc").size(), 1);
    }

    void searchCorrectsAccentedWords() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        s.upsertArticles(f.feedA, {item("1", "résumé", 1)}, 100);
        for (const QString& text : {QString("resumx"), QString("résumx"), QStringLiteral("re\u0301sumx")}) {
            QCOMPARE(s.search(view, text).size(), 1);
            QVERIFY(s.search(view, {text, SearchMode::Exact}).isEmpty());
        }
        // The accented exact token suppresses correction just like its folded spelling.
        s.upsertArticles(f.feedA, {item("2", "résumx", 2)}, 101);
        QCOMPARE(s.search(view, "résumx").size(), 1);
        QCOMPARE(s.search(view, "résumx").first().title, "résumx");
        // unicode61 preserves some letters carrying multiple diacritics.
        s.upsertArticles(f.feedA, {item("3", "ắgentc", 3), item("4", "agentic", 4)}, 102);
        QCOMPARE(s.search(view, "ắgentc").size(), 1);
        QCOMPARE(s.search(view, "ắgentc").first().title, "ắgentc");
    }

    void searchExpandsWordsBesideNumbers() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        s.upsertArticles(f.feedA, {item("1", "2026-Agentic 3-days report", 1),
                                   item("2", "20260-Agentic 30-days report", 2)}, 100);
        for (const QString text : {"2026-agen", "2026-agentc", "3-day", "3-day report"}) {
            const auto hits = s.search(view, text);
            QCOMPARE(hits.size(), 1);
            QCOMPARE(hits.first().title, "2026-Agentic 3-days report");
            QCOMPARE(s.articlePage(view, text).rows.size(), 1);
            QCOMPARE(s.unreadSnapshot(view, 100, text).keys(), QList<qint64>{hits.first().id});
            const SearchQuery exact{text, SearchMode::Exact};
            QVERIFY(s.search(view, exact).isEmpty());
            QVERIFY(s.articlePage(view, exact).rows.isEmpty());
            QVERIFY(s.unreadSnapshot(view, 100, exact).isEmpty());
        }
    }

    void searchKeepsQuotedNumericComponentsSeparate() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        s.upsertArticles(f.feedA, {item("1", "12\"34", 1), item("2", "1234", 2),
                                   item("3", "12 then 34", 3), item("4", "34 12", 4)}, 100);
        for (const auto mode : {SearchMode::Expanded, SearchMode::Exact}) {
            const SearchQuery query{"12\"34", mode};
            const auto hits = s.search(view, query);
            QCOMPARE(hits.size(), 1);
            QCOMPARE(hits.first().title, "12\"34");
            const auto page = s.articlePage(view, query);
            QCOMPARE(page.rows.size(), 1);
            QCOMPARE(page.rows.first().id, hits.first().id);
            QCOMPARE(s.unreadSnapshot(view, 100, query).keys(), QList<qint64>{hits.first().id});
        }
    }

    void searchKeepsNumericPhrases() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        const QString title = "3.14 and 1.1 and 1e+3 and ٣٫١٤";
        s.upsertArticles(f.feedA, {item("1", title, 1), item("2", "14 changes in 3 releases", 2),
                                   item("3", "3 then 14", 3), item("4", "1 and 3.141", 4),
                                   item("5", "3.14beta", 5), item("6", "3 changes in 1e edition", 6),
                                   item("7", "١٤ then ٣", 7), item("8", "٣ then ١٤", 8)}, 100);
        for (const auto mode : {SearchMode::Expanded, SearchMode::Exact}) {
            QCOMPARE(s.search(view, {"3.14beta", mode}).size(), 1);
            for (const QString text : {"3.14", "1.1", "1e+3", "٣٫١٤"}) {
                const SearchQuery query{text, mode};
                const auto hits = s.search(view, query);
                QCOMPARE(hits.size(), 1);
                QCOMPARE(hits.first().title, title);
                QCOMPARE(s.articlePage(view, query).rows.size(), 1);
                QCOMPARE(s.unreadCount(view, query), 1);
                QCOMPARE(s.unreadSnapshot(view, 100, query).keys(), QList<qint64>{hits.first().id});
            }
        }
    }

    void regularPluralsBeforeFinalToken() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        s.upsertArticles(f.feedA, {item("1", "quiz potato café fez epoch singular", 1),
                                   item("2", "quizzes potatoes cafés fezzes epochs plural", 2)}, 100);
        for (const QString text : {"quizzes singular", "potatoes singular", "cafés singular",
                                   "quiz plural", "potato plural", "café plural", "fez plural", "fezzes singular",
                                   "epoch plural", "epochs singular"}) {
            QCOMPARE(s.search(view, text).size(), 1);
            QVERIFY(s.search(view, {text, SearchMode::Exact}).isEmpty());
        }
    }

    void searchModesAndTokenBoundaries() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        s.upsertArticles(f.feedA, {item("1", "Agentic story café 2026 東京 OR boxes", 1),
                                   item("2", "Agenda stories caféine 20260 京都 box", 2),
                                   item("3", "Agents storytellers cafe 20", 3)}, 100);
        QCOMPARE(s.search(view, "agentc sto").size(), 2);
        QCOMPARE(s.search(view, "age story").size(), 0);
        QCOMPARE(s.search(view, "story cafe").size(), 2);
        QCOMPARE(s.search(view, "boxes").size(), 2);
        QCOMPARE(s.search(view, "box story").size(), 2);
        QCOMPARE(s.search(view, "agen").size(), 3);
        QCOMPARE(s.search(view, "agnt").size(), 0);
        QCOMPARE(s.search(view, "20").size(), 1);
        QCOMPARE(s.search(view, "2026").size(), 1);
        QCOMPARE(s.search(view, "2027").size(), 0);
        QCOMPARE(s.search(view, "東京 \"OR\"").size(), 1);
        QVERIFY(s.search(view, "京都 OR 東京").isEmpty());
        QVERIFY(s.search(view, "!!\"*").isEmpty());
        QCOMPARE(s.search(view, {"cafe", SearchMode::Exact}).size(), 2);
        for (const QString term : {"agentc", "agen", "stories", "story"}) {
            const SearchQuery exact{term, SearchMode::Exact};
            const int count = term.startsWith("stor") ? 1 : 0;
            QCOMPARE(s.search(view, exact).size(), count);
            QCOMPARE(s.articlePage(view, exact).rows.size(), count);
            QCOMPARE(s.unreadCount(view, exact), count);
            QCOMPARE(s.unreadSnapshot(view, 2000000000, exact).size(), count);
        }
    }

    void searchVocabularyUsesSelectedView() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector feed{ViewKind::Feed, f.feedA};
        const ViewSelector folder{ViewKind::Folder, f.folder};
        const ViewSelector account{ViewKind::All, 0, f.acc};
        s.upsertArticles(f.feedA, {item("1", "Agentic", 1)}, 100);
        const auto local = s.articles(feed).first().id;
        s.upsertArticles(f.readLaterFeed, {item("2", "Elsewhere", 2, "<p>agentc</p>")}, 100);
        QCOMPARE(s.unreadSnapshot(account, 100, "agentc").keys(), QList<qint64>{local});
        // Four more popular neighbours outside the folder must not displace its candidate.
        for (int i = 0; i < 2; ++i)
            s.upsertArticles(f.feedB, {item(QString::number(i), "Agent Agents Agentb Agenta Agentd", 3)}, 100);
        QCOMPARE(s.articlePage(folder, "agentc").rows.size(), 1);
        s.upsertArticles(f.feedB, {item("x", "Agentc", 4)}, 100);
        QCOMPARE(s.search(feed, "agentc").size(), 1);
        QCOMPARE(s.unreadCount(folder, "agentc"), 1);
        // A resolved expression belongs only to its original selector.
        const auto all = s.resolveSearch({}, "agentc");
        QCOMPARE(s.unreadCount(folder, all), 1);
        QCOMPARE(s.unreadCount({}, s.resolveSearch(feed, "agentc")), 2);
        QCOMPARE(s.unreadAccountIds(folder, "agentc"), QList<qint64>{f.acc});
        QCOMPARE(s.searchAmong({local}, "agentc").size(), 1);
        s.upsertArticles(f.feedA, {item("3", "Agentc", 3)}, 100);
        const auto exact = s.search(feed, "agentc").first().id;
        QVERIFY(exact != local);
        s.setRead(exact, true);
        s.setStarred(local, true);
        for (auto filter : {ViewFilter::Unread, ViewFilter::Starred}) {
            const ViewSelector limited{ViewKind::Feed, f.feedA, f.acc, filter};
            QCOMPARE(s.unreadSnapshot(limited, 100, "agentc").keys(), QList<qint64>{local});
            QCOMPARE(s.search(limited, "agentc").first().id, local);
        }
    }

    void repeatedTermsRankByDocument() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        for (int i = 0; i < 2; ++i)
            s.upsertArticles(f.feedA, {item(QString::number(i), "Agenta Agentb Agentd Agente", 1)}, 100);
        s.upsertArticles(f.feedA, {item("repeat", "Agentic", 2, QString("Agentic ").repeated(40))}, 100);
        QCOMPARE(s.search(view, "agentc").size(), 2);
        QCOMPARE(s.unreadSnapshot(view, 100, "agentc").size(), 2);
    }

    void punctuationPreservesSearchPhrases() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        s.upsertArticles(f.feedA, {item("1", "gpt-4 wi-fi node.js 2026-agentic 3-days", 1),
                                   item("2", "4 before gpt fi wi js node agentic 2026 days 3", 2),
                                   item("3", "gpt version 4 wi or fi node and js 2026 is agentic 3 long days", 3)}, 100);
        const auto expected = s.articles(view).last().id;
        for (const auto mode : {SearchMode::Expanded, SearchMode::Exact}) {
            for (const QString text : {"gpt-4", "wi-fi", "node.js"}) {
                const SearchQuery query{text, mode};
                QCOMPARE(s.search(view, query).size(), 1);
                QCOMPARE(s.articlePage(view, query).rows.size(), 1);
                QCOMPARE(s.unreadSnapshot(view, 100, query).keys(), QList<qint64>{expected});
            }
        }
        for (const QString text : {"2026-agen", "2026-agentc", "3-day"})
            QCOMPARE(s.unreadSnapshot(view, 100, text).keys(), QList<qint64>{expected});
    }

    void partialWordPrefersPrefixInView() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector feed{ViewKind::Feed, f.feedA};
        s.upsertArticles(f.feedA, {item("1", "Agent", 1), item("2", "Agents", 2)}, 100);
        s.upsertArticles(f.feedB, {item("3", "Agentic", 3)}, 100);
        QCOMPARE(s.search(feed, "agenti").size(), 2);
        QCOMPARE(s.search({}, "agenti").size(), 1);
        QCOMPARE(s.search({}, "agenti").first().title, "Agentic");
        QCOMPARE(s.unreadSnapshot({}, 100, "agenti").size(), 1);
    }

    void avoidSpuriousInflections() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("1", "uses news it do doe bu sample", 1),
                                   item("2", "new second", 2), item("3", "buses boxes days cats valid", 3)}, 100);
        for (const QString query : {"us sample", "new sample", "news second", "its sample", "does sample", "bus sample"})
            QVERIFY2(s.search({}, query).isEmpty(), qPrintable(query));
        QCOMPARE(s.search({}, "bus box day cat valid").size(), 1);
    }

    void boundedSearchProbes() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        QStringList terms;
        for (int i = 0; i < 65; ++i)
            terms << QString("term") + QChar('a' + i / 26) + QChar('a' + i % 26);
        s.upsertArticles(f.feedA, {item("1", terms.join(' ') + " agentic train books penny brass world", 1)}, 100);
        for (int n : {63, 64, 65}) {
            const auto before = terms.mid(0, n).join(' ');
            QCOMPARE(s.search({}, before + " agentc").size(), n == 63 ? 1 : 0);
            QCOMPARE(s.search({}, before + " agentic").size(), 1);
        }
        QCOMPARE(s.search({}, "traix bookx pennx brasx").size(), 1);
        QCOMPARE(s.search({}, "traix bookx pennx brasx worlx").size(), 0);
        QCOMPARE(s.search({}, "traix bookx pennx brasx world").size(), 1);
    }

    void searchReportsVocabularyFailures() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        s.upsertArticles(f.feedA, {item("1", "Agentic", 1)}, 100);
        const auto id = s.articles(view).first().id;
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().filter("rill_").first()));
        QVERIFY(q.exec("CREATE TEMP TABLE search_terms(unavailable)"));
        bool ok = true;
        QVERIFY(s.search(view, "agentc", 200, Store::Fields::Full, 0, {}, &ok).isEmpty());
        QVERIFY(!ok);
        ok = true;
        QVERIFY(s.searchAmong({id}, "agentc", Store::Fields::Full, &ok).isEmpty());
        QVERIFY(!ok);
        ok = true;
        QCOMPARE(s.unreadCount(view, "agentc", {}, &ok), 0);
        QVERIFY(!ok);
        ok = true;
        QVERIFY(s.unreadSnapshot(view, 100, "agentc", {}, {}, &ok).isEmpty());
        QVERIFY(!ok);
        ok = true;
        QVERIFY(s.unreadAccountIds(view, "agentc", &ok).isEmpty());
        QVERIFY(!ok);
        QVERIFY(!s.articlePage(view, "agentc").ok);
        QVERIFY(s.search(view, {"agentc", SearchMode::Exact}, 200, Store::Fields::Full, 0, {}, &ok).isEmpty());
        QVERIFY(ok);
        QVERIFY(q.exec("DROP TABLE temp.search_terms"));
        QCOMPARE(s.searchAmong({id}, "agentc", Store::Fields::Full, &ok).size(), 1);
        QVERIFY(ok);
        QCOMPARE(s.unreadSnapshot(view, 100, "agentc", {}, {}, &ok).keys(), QList<qint64>{id});
        QVERIFY(ok);
    }

    void searchRefreshesAcrossConnections() {
        QTemporaryDir dir;
        const auto path = dir.filePath("search.db");
        Store s; QVERIFY(s.open(path));
        const auto f = makeFixture(&s);
        Store other; QVERIFY(other.open(path));
        const ViewSelector view{ViewKind::All};
        QVERIFY(s.search(view, "agentc").isEmpty());
        QCOMPARE(other.upsertArticles(f.feedA, {item("1", "Agentic", 1)}, 100).inserted, 1);
        const auto hits = s.search(view, "agentc");
        QCOMPARE(hits.size(), 1);
        QCOMPARE(s.searchAmong({hits.front().id}, "agentc").size(), 1);
        QCOMPARE(other.upsertArticles(f.feedB, {item("2", "Agentc", 2)}, 101).inserted, 1);
        QCOMPARE(s.search(view, "agentc").size(), 1);
        QCOMPARE(s.searchAmong({hits.front().id}, "agentc").size(), 1);
        other.removeFeed(f.feedB);
        QCOMPARE(s.search(view, "agentc").first().id, hits.front().id);
    }

    void searchRetriesConcurrentVocabularyChange() {
        QTemporaryDir dir;
        const auto path = dir.filePath("interleaved.db");
        Store s; QVERIFY(s.open(path));
        const auto f = makeFixture(&s);
        Store other; QVERIFY(other.open(path));
        QCOMPARE(s.upsertArticles(f.feedA, {item("1", "Agentic", 1)}, 100).inserted, 1);
        for (bool insert : {true, false}) {
            SearchQuery query;
            ArticlePage page;
            int attempts = 0;
            const auto version = s.readConsistently([&](qint64) {
                query = s.resolveSearch({}, "agentc");
                if (++attempts == 1) {
                    if (insert) other.upsertArticles(f.feedB, {item("2", "Agentc", 2)}, 100);
                    else other.removeFeed(f.feedB);
                }
                page = s.articlePage({}, query);
                return page.ok;
            });
            QVERIFY(version);
            QCOMPARE(attempts, 2);
            QCOMPARE(page.rows.size(), 1);
            QCOMPARE(page.rows.first().title, insert ? "Agentc" : "Agentic");
            QCOMPARE(s.unreadSnapshot({}, 100, query).keys(), QList<qint64>{page.rows.first().id});
        }
        int attempts = 0;
        QVERIFY(!s.readConsistently([&](qint64) {
            return other.upsertArticles(f.feedA, {item(QString::number(++attempts + 1), "Agentc", 3)}, 100).ok;
        }));
        QCOMPARE(attempts, 3);
    }

    void clearedSearchPagesInBothDirections() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        QList<ParsedItem> items;
        for (int i = 0; i < 2400; ++i)
            items << item(QString::number(i), i == 2399 ? "Agentc" : "Agentic", 1);
        QCOMPARE(s.upsertArticles(f.feedA, items, 100).inserted, 2400);
        const auto rows = s.articles(view, -1, 0, Store::Fields::List);
        QSet<qint64> hidden;
        QList<qint64> visible;
        for (int i = 0; i < rows.size(); ++i) {
            if (i % 2 == 0) hidden.insert(rows[i].id);
            else visible << rows[i].id;
        }
        const auto query = s.resolveSearch(view, "agentc", hidden);
        std::optional<ArticleCursor> cursor;
        for (int first = 0; first < 1200; first += 200) {
            const auto page = s.articlePage(view, query, cursor, hidden);
            QVERIFY(page.ok);
            QCOMPARE(page.rows.size(), 200);
            for (int i = 0; i < 200; ++i) {
                QCOMPARE(page.rows[i].id, visible[first + i]);
                QVERIFY(!page.rows[i].markedTitle.isEmpty());
            }
            QCOMPARE(page.next.has_value(), first < 1000);
            cursor = page.next;
            if (first == 0) continue;
            const auto& row = page.rows.first();
            const auto previous = s.newerArticles(view, query, {row.publishedAt, row.id}, hidden, {});
            QVERIFY(previous.ok);
            QCOMPARE(previous.rows.size(), 200);
            QCOMPARE(previous.next.has_value(), first > 200);
            for (int i = 0; i < 200; ++i) QCOMPARE(previous.rows[i].id, visible[first - 200 + i]);
        }
        for (auto fields : {Store::Fields::List, Store::Fields::Full}) {
            const auto slice = s.search(view, query, 10, fields, 397, hidden);
            QCOMPARE(slice.size(), 10);
            for (int i = 0; i < 10; ++i) QCOMPARE(slice[i].id, visible[397 + i]);
        }
    }

    void searchTimings_data() {
        QTest::addColumn<int>("rows");
        QTest::newRow("10k") << 10000;
        QTest::newRow("100k") << 100000;
    }

    void searchTimings() {
        QFETCH(int, rows);
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        constexpr int batch = 10000;
        for (int start = 0; start < rows; start += batch) {
            QList<ParsedItem> items;
            for (int i = start; i < start + batch; ++i) {
                const QString id = QString::number(i);
                items << item(id, (i % 10 ? "Daily news " : "Agentic story ") + id, 1 + i % 28);
            }
            QCOMPARE(s.upsertArticles(f.feedA, items, 100).inserted, batch);
        }
        QElapsedTimer pasted;
        const QString longQuery = QString("agentic ").repeated(500) + "stoty";
        pasted.start();
        const auto matches = s.articlePage({ViewKind::All}, longQuery);
        qInfo() << "501 pasted terms us" << pasted.nsecsElapsed() / 1000;
        QVERIFY(matches.ok);
        QCOMPARE(matches.rows.size(), ArticlePage::size);
        QSet<qint64> hidden;
        for (const auto& row : s.search({}, "agentic", -1, Store::Fields::List)) hidden.insert(row.id);
        QCOMPARE(hidden.size(), rows / 10);
        for (const QString term : {"agentic", "agentc", "stories", "dai", "dai after clear"}) {
            const bool cleared = term == "dai after clear";
            QElapsedTimer timer;
            QList<qint64> times;
            ArticlePage page;
            for (int i = 0; i < 22; ++i) {
                timer.start();
                page = cleared ? s.articlePage({}, "dai", {}, hidden) : s.articlePage({}, term);
                times << timer.nsecsElapsed() / 1000;
                QVERIFY(page.ok);
            }
            QCOMPARE(page.rows.size(), ArticlePage::size);
            const auto first = times.takeFirst();
            std::sort(times.begin(), times.end());
            qInfo() << term << page.rows.size() << "rows, first / median us" << first << times[10];
        }
    }

    void filterTimings_data() {
        QTest::addColumn<int>("rows");
        QTest::newRow("10k") << 10000;
        QTest::newRow("100k") << 100000;
    }
    // Rule changes re-read the library on the UI thread. Record what that costs.
    void filterTimings() {
        QFETCH(int, rows);
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        constexpr int batch = 10000;
        for (int start = 0; start < rows; start += batch) {
            QList<ParsedItem> items;
            for (int i = start; i < start + batch; ++i) {
                const QString id = QString::number(i);
                auto it = item(id, (i % 10 ? "Daily news " : "Sponsored story ") + id, 1 + i % 28);
                it.summary = HtmlText::summary(QString("<p>%1</p>").arg(QString("words and more words ").repeated(20)));
                items << it;
            }
            QCOMPARE(s.upsertArticles(f.feedA, items, 100).inserted, batch);
        }
        const auto time = [](const char* what, const auto& run) {
            QElapsedTimer timer; timer.start();
            run();
            qInfo() << what << "ms" << timer.elapsed();
        };
        FilterRule plain; plain.pattern = "sponsored";
        FilterRule regex; regex.pattern = "^(daily|weekly) news \\d*5$"; regex.regex = true;
        time("preview plain", [&] { QCOMPARE(s.previewFilterRule(plain).count, rows / 10); });
        time("save plain", [&] { QVERIFY(s.saveFilterRule(plain).error.isEmpty()); });
        time("save regex", [&] { QVERIFY(s.saveFilterRule(regex).error.isEmpty()); });
        time("counts", [&] { QCOMPARE(s.unreadCounts().total, rows - rows / 5); });
        time("first page", [&] { QCOMPARE(s.articlePage({}).rows.size(), ArticlePage::size); });
        // The sidebar's counts with a Today badge, and the Today list, for one day of 28.
        ViewSelector today; today.kind = ViewKind::Today; today.day = localDay(QDateTime({2025, 9, 14}, {0, 0}, QTimeZone::UTC));
        int published = 0;
        for (int i = 0; i < rows; ++i) published += i % 28 == 13 && i % 10 != 0 && i % 10 != 5;
        time("counts with today", [&] { QCOMPARE(s.unreadCounts(false, today.day).today, published); });
        time("today first page", [&] { QCOMPARE(s.articlePage(today).rows.size(), ArticlePage::size); });
        today.filter = ViewFilter::Unread;
        time("today unread first page", [&] { QCOMPARE(s.articlePage(today).rows.size(), ArticlePage::size); });
        // Without the visibility predicate, as before rules existed.
        time("counts with hidden", [&] { QCOMPARE(s.unreadCounts(true).total, rows); });
        ViewSelector all; all.includeHidden = true;
        time("first page with hidden", [&] { QCOMPARE(s.articlePage(all).rows.size(), ArticlePage::size); });
        time("new articles", [&] {
            QList<ParsedItem> items;
            for (int i = 0; i < 200; ++i) items << item("new" + QString::number(i), "Sponsored update", 1);
            QCOMPARE(s.upsertArticles(f.feedB, items, 200).inserted, 200);
        });
        QCOMPARE(s.articles({ViewKind::Feed, f.feedB}).size(), 0);
    }

    // What a rule on the text adds: 10,000 articles whose text is longer than the part that counts.
    void textRuleTimings() {
        QTemporaryDir dir;
        Store s; QVERIFY(s.open(dir.filePath("text.db")));
        const auto f = makeFixture(&s);
        constexpr int rows = 10000, batch = 1000;
        const QString prose = QString("<p>The quick brown fox, however, was not what the publisher expected; market "
                                      "analysts said on Tuesday that growth would slow in 2026.</p>").repeated(100);
        for (int start = 0; start < rows; start += batch) {
            QList<ParsedItem> items;
            for (int i = start; i < start + batch; ++i)
                items << item(QString::number(i), "News " + QString::number(i), 1 + i % 28, (i % 10 ? "" : "<p>Sponsored</p>") + prose);
            QCOMPARE(s.upsertArticles(f.feedA, items, 100).inserted, batch);
        }
        const auto time = [](const char* what, const auto& run) {
            QElapsedTimer timer; timer.start();
            run();
            qInfo() << what << "ms" << timer.elapsed();
        };
        const auto pattern = [](const QString& text, bool regex) { FilterRule r; r.pattern = text; r.regex = regex; return r; };
        for (auto rule : {pattern("sponsored", false), pattern("\\b(bitcoin|ethereum|nft)s?\\b|sponsored", true)}) {
            qint64 id = 0;
            time("save, title and summary", [&] { id = s.saveFilterRule(rule).id; });
            QVERIFY(s.removeFilterRule(id));
            rule.text = true;
            time("preview with text", [&] { QCOMPARE(s.previewFilterRule(rule).count, rows / 10); });
            time("save with text", [&] { const auto r = s.saveFilterRule(rule); QVERIFY2(r.error.isEmpty(), qPrintable(r.error)); id = r.id; });
            QCOMPARE(s.hiddenCount(), std::optional<qint64>(rows / 10));
            time("remove", [&] { QVERIFY(s.removeFilterRule(id)); });
        }
    }

    // Accounts and folders page through exactly their articles in list order, whatever share of the
    // library they hold: in both directions, across equal dates, with every filter and with hidden rows.
    void scopedPagesFollowTheListOrder_data() {
        QTest::addColumn<int>("window");
        QTest::newRow("narrow window") << 8;
        QTest::newRow("default window") << 0;
    }
    void scopedPagesFollowTheListOrder() {
        QFETCH(int, window);
        const auto previous = window ? Store::setOrderedWindow(window) : 0;
        const auto restore = qScopeGuard([&] { if (window) Store::setOrderedWindow(previous); });
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "A"; const qint64 accA = s.addAccount(a);
        AccountRecord b; b.kind = "freshrss"; b.name = "B"; const qint64 accB = rill::AccountFixture::insert(s, b);
        FolderRecord top; top.accountId = accA; top.title = "Top"; const qint64 topId = s.upsertFolder(top);
        FolderRecord sub; sub.accountId = accA; sub.title = "Sub"; sub.parentId = topId; const qint64 subId = s.upsertFolder(sub);
        // Account C stopped syncing: all of its articles are older than everyone else's.
        AccountRecord c; c.kind = "freshrss"; c.name = "C"; const qint64 accC = rill::AccountFixture::insert(s, c);
        FolderRecord archive; archive.accountId = accC; archive.title = "Archive"; const qint64 archiveId = s.upsertFolder(archive);
        QList<qint64> feeds;
        for (int i = 0; i < 8; ++i) {
            FeedRecord f; f.accountId = i < 5 ? accA : i == 5 ? accB : accC; f.url = QString("https://f/%1").arg(i); f.title = f.url;
            if (i < 2) f.folderId = topId; else if (i < 4) f.folderId = subId; else if (i == 6) f.folderId = archiveId;
            feeds << s.upsertFeed(f);
        }
        quint32 seed = 7;
        const auto next = [&seed] { seed = seed * 1103515245u + 12345u; return (seed >> 16) & 0x7fff; };
        QHash<qint64, QList<ParsedItem>> byFeed;
        for (int i = 0; i < 400; ++i) {
            // Feed 4 is rare (2%), so its account is sparse in any window. Dates repeat often.
            const int f = i % 50 == 0 ? 4 : int(next() % 6 == 4 ? 5 : next() % 6);
            auto it = item(QString::number(i), (next() % 5 == 0 ? "Sponsored " : "Story ") + QString::number(i), 1);
            it.publishedAt = QDateTime::fromSecsSinceEpoch(1700000000 + qint64(next() % 120) * 60, QTimeZone::UTC);
            byFeed[feeds[f]] << it;
        }
        for (int i = 0; i < 160; ++i) {
            auto it = item("stale" + QString::number(i), (next() % 5 == 0 ? "Sponsored " : "Old ") + QString::number(i), 1);
            it.publishedAt = QDateTime::fromSecsSinceEpoch(1600000000 + qint64(next() % 60) * 60, QTimeZone::UTC);
            byFeed[feeds[6 + i % 2]] << it;
        }
        for (auto it = byFeed.cbegin(); it != byFeed.cend(); ++it) QVERIFY(s.upsertArticles(it.key(), *it, 100).ok);
        for (const auto& row : s.articles({ViewKind::All}, 1000)) {
            if (next() % 3 == 0) s.setRead(row.id, true);
            if (next() % 3 != 0) s.setStarred(row.id, true);   // enough that Starred also merges
        }
        FilterRule rule; rule.pattern = "sponsored";
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        struct Scope { const char* name; ViewKind kind; qint64 id, account; QList<int> feeds; };
        const QList<Scope> scopes = {{"account A", ViewKind::All, 0, accA, {0, 1, 2, 3, 4}}, {"account B", ViewKind::All, 0, accB, {5}},
                                     {"top folder", ViewKind::Folder, topId, 0, {0, 1, 2, 3}}, {"sub folder", ViewKind::Folder, subId, 0, {2, 3}},
                                     {"sub folder in A", ViewKind::Folder, subId, accA, {2, 3}},
                                     {"stale account C", ViewKind::All, 0, accC, {6, 7}}, {"archive folder", ViewKind::Folder, archiveId, 0, {6}},
                                     {"archive folder in C", ViewKind::Folder, archiveId, accC, {6}}};
        // Rows a reader cleared (hidden), keeps on screen (sticky) and has marked unread meanwhile.
        QSet<qint64> skipped, held;
        QList<qint64> alsoUnread;
        for (const auto& row : s.articles({ViewKind::All, 0, 0, ViewFilter::All, true}, 2000)) {
            if (row.id % 11 == 0) skipped.insert(row.id);
            else if (row.id % 7 == 0) held.insert(row.id);
            else if (row.id % 9 == 0) alsoUnread << row.id;
        }
        int checked = 0;
        for (const auto& scope : scopes) {
            for (const auto filter : {ViewFilter::All, ViewFilter::Unread, ViewFilter::Starred}) {
                for (const bool hidden : {false, true}) {
                  for (const bool sets : {false, true}) {
                    const auto hide = sets ? skipped : QSet<qint64>();
                    const auto sticky = sets ? held : QSet<qint64>();
                    const auto revived = sets ? alsoUnread : QList<qint64>();
                    ViewSelector view; view.kind = scope.kind; view.id = scope.id; view.accountId = scope.account;
                    view.filter = filter; view.includeHidden = hidden;
                    // The expected list, from single-feed pages.
                    QList<ArticleRecord> expected;
                    for (const int f : scope.feeds) {
                        ViewSelector one = view; one.kind = ViewKind::Feed; one.id = feeds[f]; one.accountId = 0;
                        const auto page = s.articlePage(one, {}, {}, hide, sticky, 1000);
                        QVERIFY(page.ok && !page.next);
                        expected << page.rows;
                    }
                    std::sort(expected.begin(), expected.end(), [](const auto& x, const auto& y) {
                        return std::tie(x.publishedAt, x.id) > std::tie(y.publishedAt, y.id);
                    });
                    QList<qint64> want, wantUnread;
                    for (const auto& row : expected) {
                        want << row.id;
                        if (!row.isRead || revived.contains(row.id)) wantUnread << row.id;
                    }
                    const QByteArray what = QByteArray(scope.name) + " filter " + QByteArray::number(int(filter))
                        + (hidden ? " with hidden" : "") + (sets ? " with id sets" : "");
                    QList<qint64> older;
                    std::optional<ArticleCursor> cursor;
                    do {
                        const auto page = s.articlePage(view, {}, cursor, hide, sticky, 7);
                        QVERIFY2(page.ok, what.constData());
                        for (const auto& row : page.rows) older << row.id;
                        cursor = page.next;
                    } while (cursor);
                    QVERIFY2(older == want, what.constData());
                    // Back up from below the last row with newerArticles.
                    QList<qint64> newer;
                    std::optional<ArticleCursor> before = ArticleCursor{0, 0};
                    while (before) {
                        const auto page = s.newerArticles(view, {}, *before, hide, sticky, 7);
                        QVERIFY2(page.ok, what.constData());
                        for (auto row = page.rows.crbegin(); row != page.rows.crend(); ++row) newer << row->id;
                        before = page.rows.isEmpty() || !page.next ? std::nullopt
                                                                   : std::optional(ArticleCursor{page.rows.first().publishedAt, page.rows.first().id});
                    }
                    std::reverse(newer.begin(), newer.end());
                    QVERIFY2(newer == want, what.constData());
                    // N from the top: each next unread article, including those marked unread meanwhile.
                    QList<qint64> unread;
                    ArticleCursor from{std::numeric_limits<qint64>::max(), std::numeric_limits<qint64>::max()};
                    while (const auto hit = s.nextUnreadAfter(view, {}, from, hide, sticky, revived)) {
                        unread << hit->id;
                        from = {hit->publishedAt, hit->id};
                    }
                    QVERIFY2(unread == wantUnread, what.constData());
                    checked += want.size();
                  }
                }
            }
        }
        QVERIFY(checked > 2000);
    }
    // A feed with a few unread articles in a library with a large unread backlog elsewhere: its
    // pages, Starred and Next unread must list exactly its rows, and stay quick.
    void feedPagesIgnoreTheLibraryBacklog() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "A"; const qint64 acc = s.addAccount(a);
        FeedRecord quiet; quiet.accountId = acc; quiet.url = "https://quiet/feed"; quiet.title = "Quiet";
        const qint64 quietFeed = s.upsertFeed(quiet);
        FeedRecord busy; busy.accountId = acc; busy.url = "https://busy/feed"; busy.title = "Busy";
        const qint64 busyFeed = s.upsertFeed(busy);
        QList<ParsedItem> quietItems, busyItems;
        for (int i = 0; i < 3000; ++i) {
            auto it = item("q" + QString::number(i), "Quiet " + QString::number(i), 1);
            it.publishedAt = QDateTime::fromSecsSinceEpoch(1700000000 + qint64(i / 3) * 60, QTimeZone::UTC);   // equal dates
            quietItems << it;
        }
        for (int i = 0; i < 60000; ++i) {
            auto it = item("b" + QString::number(i), "Busy " + QString::number(i), 1);
            it.publishedAt = QDateTime::fromSecsSinceEpoch(1700000000 + qint64(i) * 30, QTimeZone::UTC);
            busyItems << it;
        }
        QVERIFY(s.upsertArticles(quietFeed, quietItems, 100).ok);
        QVERIFY(s.upsertArticles(busyFeed, busyItems, 100).ok);
        // The quiet feed is read except every 400th article, and a few of its read ones are starred.
        ViewSelector quietAll; quietAll.kind = ViewKind::Feed; quietAll.id = quietFeed;
        const auto rows = s.articles(quietAll, 5000, 0, Store::Fields::List);
        QCOMPARE(rows.size(), 3000);
        QSet<qint64> held;
        QList<qint64> revived;
        // Listed rows come in threes that share a date, so ties reach every page.
        for (int i = 0; i < rows.size(); ++i) {
            if (i % 400 < 6 || i % 400 > 8) s.setRead(rows[i].id, true);
            if (i % 500 >= 9 && i % 500 <= 11) s.setStarred(rows[i].id, true);
            if (i % 700 == 13) held.insert(rows[i].id);
            if (i % 900 == 17) revived << rows[i].id;
        }
        // A starred backlog elsewhere too, so Starred walks the quiet feed's own index as well.
        ViewSelector busyList; busyList.kind = ViewKind::Feed; busyList.id = busyFeed;
        const auto busyRows = s.articles(busyList, 70000, 0, Store::Fields::List);
        QVERIFY(s.beginBulk());
        for (int i = 0; i < busyRows.size(); i += 5) s.setStarred(busyRows[i].id, true);
        QVERIFY(s.endBulk());
        const auto all = s.articles(quietAll, 5000, 0, Store::Fields::List);   // the All filter, after the edits
        for (const auto filter : {ViewFilter::Unread, ViewFilter::Starred}) {
            for (const bool sets : {false, true}) {
                ViewSelector view = quietAll; view.filter = filter;
                const auto sticky = sets ? held : QSet<qint64>();
                QList<qint64> want, wantUnread;
                for (const auto& row : all) {
                    if ((filter == ViewFilter::Unread ? !row.isRead : row.isStarred) || sticky.contains(row.id)) want << row.id;
                    if ((filter == ViewFilter::Unread ? !row.isRead : row.isStarred) || sticky.contains(row.id)) {
                        if (!row.isRead || (sets && revived.contains(row.id))) wantUnread << row.id;
                    }
                }
                QElapsedTimer timer; timer.start();
                QList<qint64> got;
                std::optional<ArticleCursor> cursor;
                do {
                    const auto page = s.articlePage(view, {}, cursor, {}, sticky, 3);
                    QVERIFY(page.ok);
                    for (const auto& row : page.rows) got << row.id;
                    cursor = page.next;
                } while (cursor);
                const auto pages = timer.elapsed();
                QCOMPARE(got, want);
                timer.restart();
                QList<qint64> unread;
                ArticleCursor from{std::numeric_limits<qint64>::max(), std::numeric_limits<qint64>::max()};
                while (const auto hit = s.nextUnreadAfter(view, {}, from, {}, sticky, sets ? revived : QList<qint64>())) {
                    unread << hit->id;
                    from = {hit->publishedAt, hit->id};
                }
                QCOMPARE(unread, wantUnread);
                qInfo() << (filter == ViewFilter::Unread ? "unread" : "starred") << (sets ? "with id sets" : "")
                        << "pages ms" << pages << "next unread walk ms" << timer.elapsed();
            }
        }
        // Next unread from the All filter of the quiet feed.
        QElapsedTimer timer; timer.start();
        const auto hit = s.nextUnreadAfter(quietAll, {}, {std::numeric_limits<qint64>::max(), 0}, {}, {});
        QVERIFY(hit && !hit->isRead);
        qInfo() << "all filter next unread ms" << timer.elapsed();
        // The choice behind those pages: the quiet feed walks its own index behind the busy feed's
        // backlogs, for Unread, Next unread and Starred. The busy feed and its account do not.
        ViewSelector quietUnread = quietAll; quietUnread.filter = ViewFilter::Unread;
        ViewSelector busyUnread = quietUnread; busyUnread.id = busyFeed;
        ViewSelector account; account.accountId = acc; account.filter = ViewFilter::Unread;
        ViewSelector quietStarred = quietAll; quietStarred.filter = ViewFilter::Starred;
        QCOMPARE(s.walksOwnFeeds(quietUnread), std::optional<bool>(true));
        QCOMPARE(s.walksOwnFeeds(quietAll), std::optional<bool>(true));      // Next unread from All
        QCOMPARE(s.walksOwnFeeds(busyUnread), std::optional<bool>(false));
        QCOMPARE(s.walksOwnFeeds(account), std::optional<bool>(false));
        QCOMPARE(s.walksOwnFeeds(quietStarred), std::optional<bool>(true));
        // Reading the backlog changes the answer at once, though it is kept between pages.
        ViewSelector busyAll = quietAll; busyAll.id = busyFeed;
        QVERIFY(s.markAllRead(busyAll, 1000).changed == 60000);
        QCOMPARE(s.walksOwnFeeds(quietUnread), std::optional<bool>(false));
        const auto unreadQuiet = std::count_if(all.cbegin(), all.cend(), [](const auto& row) { return !row.isRead; });
        QCOMPARE(s.articlePage(quietUnread).rows.size(), unreadQuiet);
    }
    // The choice of index follows the library: a feed moved into a folder, another connection's
    // commit, and a costly answer kept only as long as allowed.
    void backlogDecisionFollowsChanges() {
        QTemporaryDir dir;
        const auto path = dir.filePath("decision.db");
        Store s; QVERIFY(s.open(path));
        AccountRecord a; a.kind = "local"; a.name = "A"; const qint64 acc = s.addAccount(a);
        FolderRecord fo; fo.accountId = acc; fo.title = "Inbox"; const qint64 inbox = s.upsertFolder(fo);
        const auto addFeed = [&](const QString& name, int count, int day) {
            FeedRecord f; f.accountId = acc; f.url = "https://" + name + "/feed"; f.title = name;
            const qint64 id = s.upsertFeed(f);
            QList<ParsedItem> items;
            for (int i = 0; i < count; ++i) {
                auto it = item(name + QString::number(i), name, day);
                it.publishedAt = it.publishedAt.addSecs(i);
                items << it;
            }
            if (count) [&] { QVERIFY(s.upsertArticles(id, items, 100).ok); }();
            return id;
        };
        const qint64 quiet = addFeed("quiet", 300, 1);
        const qint64 busy = addFeed("busy", 20000, 2);
        ViewSelector quietAll; quietAll.kind = ViewKind::Feed; quietAll.id = quiet;
        QVERIFY(s.markAllRead(quietAll, 1000).changed == 300);
        ViewSelector quietUnread = quietAll; quietUnread.filter = ViewFilter::Unread;
        ViewSelector folder; folder.kind = ViewKind::Folder; folder.id = inbox; folder.filter = ViewFilter::Unread;
        QCOMPARE(s.walksOwnFeeds(quietUnread), std::optional<bool>(true));
        QCOMPARE(s.walksOwnFeeds(folder), std::optional<bool>(true));       // an empty folder
        // Moving the busy feed into the folder puts the backlog inside it.
        auto moved = *s.feed(busy); moved.folderId = inbox;
        QVERIFY(s.updateFeed(moved));
        QCOMPARE(s.walksOwnFeeds(folder), std::optional<bool>(false));
        QCOMPARE(s.walksOwnFeeds(quietUnread), std::optional<bool>(true));   // answered again after the move
        // Another connection reads the backlog: only its commit tells this Store.
        {
            Store other; QVERIFY(other.open(path));
            ViewSelector busyAll; busyAll.kind = ViewKind::Feed; busyAll.id = busy;
            QVERIFY(other.markAllRead(busyAll, 1000).changed == 20000);
        }
        QCOMPARE(s.walksOwnFeeds(quietUnread), std::optional<bool>(false));
        // A batch that rolls back takes the answers given inside it along.
        QVERIFY(s.beginBulk());
        FeedRecord temp; temp.accountId = acc; temp.url = "https://temp/feed"; temp.title = "temp";
        const qint64 tempFeed = s.upsertFeed(temp);
        QList<ParsedItem> tempItems;
        for (int i = 0; i < 2000; ++i) tempItems << item("temp" + QString::number(i), "temp", 4);
        QVERIFY(s.upsertArticles(tempFeed, tempItems, 100).ok);
        QCOMPARE(s.walksOwnFeeds(quietUnread), std::optional<bool>(true));
        QVERIFY(!s.endBulk(false));
        QCOMPARE(s.walksOwnFeeds(quietUnread), std::optional<bool>(false));
        // A new backlog elsewhere. Every answer counts as costly here: kept, then let go.
        const auto previous = Store::setDecisionReuse({0, 60000});
        const auto restore = qScopeGuard([&] { Store::setDecisionReuse(previous); });
        QCOMPARE(s.walksOwnFeeds(quietUnread), std::optional<bool>(false));
        {
            Store other; QVERIFY(other.open(path));
            FeedRecord f; f.accountId = acc; f.url = "https://new/feed"; f.title = "new";
            const qint64 fresh = other.upsertFeed(f);
            QList<ParsedItem> items;
            for (int i = 0; i < 2000; ++i) items << item("new" + QString::number(i), "new", 3);
            QVERIFY(other.upsertArticles(fresh, items, 100).ok);
        }
        QCOMPARE(s.walksOwnFeeds(quietUnread), std::optional<bool>(false));   // kept within the allowed age
        Store::setDecisionReuse({0, 0});
        QCOMPARE(s.walksOwnFeeds(quietUnread), std::optional<bool>(true));
        QCOMPARE(s.articlePage(quietUnread).rows.size(), 0);
        // Past the cap, the scope's own index is taken without counting: the folder holds more
        // than twice the backlog, which otherwise keeps the flag's index.
        QCOMPARE(s.walksOwnFeeds(folder), std::optional<bool>(false));
        Store::setDecisionReuse({0, 0, 512});   // below the first bound; applies to the next decision
        s.setStarred(s.articles(quietAll, 1).first().id, true);
        QCOMPARE(s.walksOwnFeeds(folder), std::optional<bool>(true));
    }
    // The first page of an account or folder: one that holds most of the library, and one that holds
    // a small part of it.
    void scopedPageTimings() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord big; big.kind = "local"; big.name = "Big"; const qint64 bigAcc = s.addAccount(big);
        AccountRecord small; small.kind = "freshrss"; small.name = "Small"; const qint64 smallAcc = rill::AccountFixture::insert(s, small);
        FolderRecord fo; fo.accountId = bigAcc; fo.title = "Most"; const qint64 most = s.upsertFolder(fo);
        fo.title = "Few"; const qint64 few = s.upsertFolder(fo);
        QList<qint64> feeds;
        for (int i = 0; i < 10; ++i) {
            FeedRecord f; f.accountId = bigAcc; f.url = QString("https://big/%1").arg(i); f.title = f.url;
            f.folderId = i < 5 ? most : (i == 9 ? few : std::optional<qint64>());
            feeds << s.upsertFeed(f);
        }
        FeedRecord sf; sf.accountId = smallAcc; sf.url = "https://small/0"; sf.title = sf.url; const qint64 smallFeed = s.upsertFeed(sf);
        // 100k articles over three years. The small account has 2%, the Few folder 1%.
        constexpr int rows = 100000;
        QHash<qint64, QList<ParsedItem>> byFeed;
        for (int i = 0; i < rows; ++i) {
            const qint64 feed = i % 50 == 0 ? smallFeed : i % 100 == 1 ? feeds[9] : feeds[i % 9];
            auto it = item(QString::number(i), "Story " + QString::number(i), 1);
            it.publishedAt = QDateTime::fromSecsSinceEpoch(1700000000 + qint64(i) * 900, QTimeZone::UTC);
            byFeed[feed] << it;
        }
        for (auto it = byFeed.cbegin(); it != byFeed.cend(); ++it) QVERIFY(s.upsertArticles(it.key(), *it, 100).ok);
        const auto time = [&](const char* what, ViewSelector view) {
            QElapsedTimer timer; timer.start();
            const auto page = s.articlePage(view);
            const auto ms = timer.elapsed();
            QCOMPARE(page.rows.size(), ArticlePage::size);
            const auto next = s.articlePage(view, {}, page.next);
            QCOMPARE(next.rows.size(), ArticlePage::size);
            qInfo() << what << "first page ms" << ms;
        };
        ViewSelector all; all.accountId = bigAcc;
        time("big account", all);
        all.accountId = smallAcc;
        time("small account", all);
        ViewSelector folder; folder.kind = ViewKind::Folder; folder.id = most;
        time("big folder", folder);
        folder.id = few;
        time("small folder", folder);
        folder.id = most; folder.filter = ViewFilter::Unread;
        time("big folder unread", folder);
        // An account that stopped syncing, and its archive folder: 20 feeds, 30k articles, all older
        // than everything above.
        AccountRecord stale; stale.kind = "freshrss"; stale.name = "Stale"; const qint64 staleAcc = rill::AccountFixture::insert(s, stale);
        fo.accountId = staleAcc; fo.title = "Archive"; const qint64 archiveId = s.upsertFolder(fo);
        QHash<qint64, QList<ParsedItem>> old;
        QList<qint64> staleFeeds;
        for (int i = 0; i < 20; ++i) {
            FeedRecord f; f.accountId = staleAcc; f.url = QString("https://stale/%1").arg(i); f.title = f.url;
            if (i < 10) f.folderId = archiveId;
            staleFeeds << s.upsertFeed(f);
        }
        for (int i = 0; i < 30000; ++i) {
            auto it = item("old" + QString::number(i), "Old " + QString::number(i), 1);
            it.publishedAt = QDateTime::fromSecsSinceEpoch(1600000000 + qint64(i) * 900, QTimeZone::UTC);
            old[staleFeeds[i % 20]] << it;
        }
        for (auto it = old.cbegin(); it != old.cend(); ++it) QVERIFY(s.upsertArticles(it.key(), *it, 100).ok);
        all.accountId = staleAcc; all.filter = ViewFilter::All;
        time("stale account", all);
        ViewSelector archived; archived.kind = ViewKind::Folder; archived.id = archiveId;
        time("archive folder", archived);
        // A stale account with one huge feed and many small ones.
        AccountRecord lopsided; lopsided.kind = "freshrss"; lopsided.name = "Lopsided"; const qint64 lopsidedAcc = rill::AccountFixture::insert(s, lopsided);
        QHash<qint64, QList<ParsedItem>> skewed;
        for (int i = 0; i < 300; ++i) {
            FeedRecord f; f.accountId = lopsidedAcc; f.url = QString("https://lopsided/%1").arg(i); f.title = f.url;
            const qint64 feed = s.upsertFeed(f);
            for (int j = 0; j < (i == 0 ? 30000 : 5); ++j) {
                auto it = item(QString("l%1-%2").arg(i).arg(j), "Lopsided", 1);
                it.publishedAt = QDateTime::fromSecsSinceEpoch(1500000000 + qint64(j) * 600 + i, QTimeZone::UTC);
                skewed[feed] << it;
            }
        }
        for (auto it = skewed.cbegin(); it != skewed.cend(); ++it) QVERIFY(s.upsertArticles(it.key(), *it, 100).ok);
        all.accountId = lopsidedAcc;
        time("one huge feed among small ones", all);
        // A refresh deep in the big account: the list holds 3000 rows.
        all.accountId = bigAcc;
        {
            QElapsedTimer timer; timer.start();
            const auto deep = s.articlePage(all, {}, {}, {}, {}, 3000);
            QCOMPARE(deep.rows.size(), 3000);
            qInfo() << "big account 3000-row refresh ms" << timer.elapsed();
        }
        // A reader who keeps up: about one article in 500 is unread, spread over the years, and the
        // list holds the rows read during this visit (Unread keeps them until left).
        QVERIFY(s.markAllRead({ViewKind::All}, 1000).changed == rows + 30000 + 30000 + 299 * 5);
        const auto everything = s.articles({ViewKind::All}, rows, 0, Store::Fields::List);
        QSet<qint64> kept;
        for (int i = 0; i < everything.size(); ++i) {
            if (i % 499 == 3) s.setRead(everything[i].id, false);
            else if (i < 40 && i % 2) kept.insert(everything[i].id);
        }
        const auto timeAny = [&](const char* what, ViewSelector view) {
            for (const bool keeping : {false, true}) {
            const auto held = keeping ? kept : QSet<qint64>();
            QElapsedTimer timer; timer.start();
            auto page = s.articlePage(view, {}, {}, {}, held);
            QVERIFY(page.ok);
            const auto first = timer.elapsed();
            timer.restart();
            if (page.next) QVERIFY(s.articlePage(view, {}, page.next, {}, held).ok);
            const auto second = timer.elapsed();
            timer.restart();
            const auto unread = s.nextUnreadAfter(view, {}, {everything[rows / 2].publishedAt, everything[rows / 2].id}, {}, held);
            QVERIFY(unread || view.accountId == smallAcc || view.filter == ViewFilter::Starred);
            qInfo() << what << (keeping ? "holding rows," : "") << "few unread: first page" << page.rows.size() << "rows ms" << first
                    << "second page ms" << second << "next unread ms" << timer.elapsed();
            }
        };
        all.accountId = bigAcc; all.filter = ViewFilter::Unread;
        timeAny("big account", all);
        // A backlog elsewhere: the lopsided account's 31k articles stay unread.
        {
            ViewSelector backlog; backlog.accountId = lopsidedAcc;
            for (const auto& row : s.articles(backlog, 40000, 0, Store::Fields::List)) s.setRead(row.id, false);
            ViewSelector few; few.kind = ViewKind::Folder; few.id = archiveId; few.filter = ViewFilter::Unread;
            QElapsedTimer timer; timer.start();
            const auto page = s.articlePage(few);
            QVERIFY(page.ok);
            const auto first = timer.elapsed();
            timer.restart();
            const auto next = s.nextUnreadAfter(few, {}, {std::numeric_limits<qint64>::max(), 0}, {}, {});
            qInfo() << "archive folder unread, backlog elsewhere: first page" << page.rows.size() << "rows ms" << first
                    << "next unread ms" << timer.elapsed() << bool(next);
        }
        all.accountId = smallAcc;
        timeAny("small account", all);
        folder.id = most;
        timeAny("big folder", folder);
        folder.filter = ViewFilter::Starred;
        timeAny("big folder starred", folder);
    }
    void searchUsesPrefixMatching() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "Rust compiler news", 1, "<p>Nothing else</p>"),
                                   item("a2", "Gardening", 2, "<p>Compost and rusty tools</p>")}, 1000);
        s.upsertArticles(f.feedB, {item("b1", "Rustacean weekly", 3)}, 1000);
        QCOMPARE(s.search({ViewKind::All}, "rust").size(), 3);
        QCOMPARE(s.search({ViewKind::Feed, f.feedA}, "rust").size(), 2);
        QCOMPARE(s.search({ViewKind::All}, "rust compiler").size(), 1);
        QCOMPARE(s.search({ViewKind::All}, "\"unbalanced").size(), 0);   // must not throw or return garbage
        QVERIFY(s.search({ViewKind::All}, "   ").isEmpty());
        const auto a = s.articles({ViewKind::Feed, f.feedA})[1];
        s.upsertArticles(f.feedA, {item("a1", "Zig compiler news", 1)}, 2000);
        QCOMPARE(s.search({ViewKind::All}, "zig").size(), 1);           // FTS follows updates
        QCOMPARE(s.search({ViewKind::All}, "rust").size(), 2);
        s.removeFeed(f.feedB);
        QCOMPARE(s.search({ViewKind::All}, "rust").size(), 1);           // FTS follows deletes
        Q_UNUSED(a);
    }
    void searchSplitsOnUnicodeSpaces() {
        // Words joined by an ideographic or no-break space used to become one quoted phrase.
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "Rust compiler news", 1)}, 1000);
        QCOMPARE(s.search({ViewKind::All}, QStringLiteral("news\u3000rust")).size(), 1);
        QCOMPARE(s.search({ViewKind::All}, QStringLiteral("news\u00A0rust")).size(), 1);
        QCOMPARE(s.search({ViewKind::All}, QStringLiteral("\u2003rust\u2003")).size(), 1);
        QVERIFY(s.search({ViewKind::All}, QStringLiteral("\u3000\u00A0")).isEmpty());
    }
    void pruneKeepsStarredUnreadAndReadLater() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        const qint64 now = QDateTime({2025, 12, 1}, {0, 0}, QTimeZone::UTC).toSecsSinceEpoch();
        s.upsertArticles(f.feedA, {item("old-read", "1", 1), item("old-starred", "2", 2), item("old-unread", "3", 3)}, 1000);
        auto rows = s.articles({ViewKind::Feed, f.feedA});          // 3,2,1 order
        s.setRead(rows[2].id, true);                                 // old-read
        s.setRead(rows[1].id, true); s.setStarred(rows[1].id, true); // old-starred
        ArticleRecord rl; rl.feedId = f.readLaterFeed; rl.guid = "s"; rl.title = "Saved"; rl.publishedAt = 1; rl.fetchedAt = 1; rl.isRead = true;
        s.insertRemoteArticle(rl);
        QCOMPARE(s.prune(30, now), 1);
        QCOMPARE(s.articles({ViewKind::All}).size(), 3);
    }
    void pruneKeepsArticlesWithPendingActions() {
        // Deleting a row the queue still has to push would cascade the action away: the server
        // would never hear about it, and the pending count would drop without a signal.
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        const qint64 now = QDateTime({2025, 12, 1}, {0, 0}, QTimeZone::UTC).toSecsSinceEpoch();
        s.upsertArticles(f.feedA, {item("queued", "Q", 1), item("plain", "P", 2)}, 1000);
        const auto rows = s.articles({ViewKind::Feed, f.feedA});          // plain, queued
        for (const auto& r : rows) s.setRead(r.id, true);
        PendingAction p; p.accountId = f.acc; p.articleId = rows[1].id; p.action = "read"; p.createdAt = 1;
        s.enqueueAction(p);
        QSignalSpy pending(&s, &Store::pendingActionsChanged);
        QCOMPARE(s.prune(30, now), 1);
        QVERIFY(s.article(rows[1].id).has_value());
        QVERIFY(!s.article(rows[0].id).has_value());
        QCOMPARE(s.pendingActionCount(), 1);
        QCOMPARE(pending.count(), 0);
        s.removeAction(s.pendingActions(f.acc)[0].id);
        QCOMPARE(s.prune(30, now), 1);                                    // pushed: now it can go
    }
    void prunedGuidDoesNotHideAnotherPublishersArticle() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const qint64 now = QDateTime({2025, 12, 1}, {0, 0}, QTimeZone::UTC).toSecsSinceEpoch();
        auto story = item("42", "Old", 1);
        QVERIFY(s.upsertArticles(f.feedA, {story}, 1).ok);
        s.setRead(s.articles({ViewKind::Feed, f.feedA}).first().id, true);
        QCOMPARE(s.prune(30, now), 1);
        auto feed = *s.feed(f.feedA);
        feed.url = "https://other.example/feed";
        story.url = "https://other.example/post";
        story.title = "New";
        QVERIFY(s.saveValidatedFeed(feed, {story}, now + 1));
        QCOMPARE(s.feedCounts(f.feedA)->articles, 1);
        const auto replacement = s.articles({ViewKind::Feed, f.feedA}).first();
        QCOMPARE(replacement.title, "New");
        s.setRead(replacement.id, true);
        QCOMPARE(s.prune(30, now + 2), 1);
        QCOMPARE(s.upsertArticles(f.feedA, {story}, now + 3).inserted, 0);
        QCOMPARE(s.feedCounts(f.feedA)->articles, 0);
    }
    void prunedArticlesStayGoneWhileTheFeedStillCarriesThem() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        const qint64 now = QDateTime({2025, 12, 1}, {0, 0}, QTimeZone::UTC).toSecsSinceEpoch();
        const ParsedItem old = item("old", "Old", 1), fresh = item("fresh", "Fresh", 2);
        s.upsertArticles(f.feedA, {old}, 1000);
        s.setRead(s.articles({ViewKind::Feed, f.feedA})[0].id, true);
        QCOMPARE(s.prune(30, now), 1);
        QCOMPARE(s.upsertArticles(f.feedA, {old, fresh}, now + 3600).inserted, 1);     // the next non-304 fetch
        QCOMPARE(s.upsertArticles(f.feedA, {old, fresh}, now + 7200).inserted, 0);     // and the one after
        const auto rows = s.articles({ViewKind::Feed, f.feedA});
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows[0].guid, "fresh");
        QCOMPARE(s.upsertArticles(f.feedB, {old}, now + 3600).inserted, 1);              // tombstones are per feed
        s.upsertArticles(f.feedA, {fresh}, now + 10800);                                 // the feed drops the item: tombstone expires
        QCOMPARE(s.upsertArticles(f.feedA, {old, fresh}, now + 14400).inserted, 1);     // so a re-published item is new again
        s.setRead(s.articles({ViewKind::Feed, f.feedA})[1].id, true);
        QCOMPARE(s.prune(30, now), 1);
        s.removeFeed(f.feedA);                                                           // tombstones cascade with their feed
        QVERIFY(!s.feed(f.feedA).has_value());
    }
    void pendingActions() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "A1", 1)}, 1000);
        const auto art = s.articles({ViewKind::All})[0];
        PendingAction p; p.accountId = f.acc; p.articleId = art.id; p.action = "read"; p.createdAt = 10;
        const qint64 id = s.enqueueAction(p);
        QVERIFY(id > 0);
        QCOMPARE(s.pendingActions(f.acc).size(), 1);
        QCOMPARE(s.pendingActionsFor(f.acc, art.id)[0].action, "read");
        QCOMPARE(s.pendingActionCount(), 1);
        s.bumpActionAttempts(id);
        QCOMPARE(s.pendingActions(f.acc)[0].attempts, 1);
        s.removeAction(id);
        QCOMPARE(s.pendingActionCount(), 0);
    }
    void pendingActionLookupAndPoisonDrop() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        PendingAction p; p.accountId = f.acc; p.action = "mark_all_read"; p.scope = "all|1"; p.createdAt = 1;
        const qint64 live = s.enqueueAction(p);
        p.attempts = 10;
        s.enqueueAction(p);
        s.enqueueAction(p);
        AccountRecord other; other.kind = "freshrss"; other.name = "FR"; p.accountId = rill::AccountFixture::insert(s, other);
        s.enqueueAction(p);
        QCOMPARE(s.pendingAction(live)->scope, "all|1");
        QVERIFY(!s.pendingAction(live + 100).has_value());
        QSignalSpy spy(&s, &Store::pendingActionsChanged);
        QCOMPARE(s.dropPoisonedActions(f.acc, 10), 2);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(s.pendingActions(f.acc).size(), 1);
        QCOMPARE(s.pendingActionCount(), 2);                              // the other account's are its own business
        QCOMPARE(s.dropPoisonedActions(f.acc, 10), 0);
        QCOMPARE(spy.count(), 1);
    }
    void removalFailureKeepsSubscriptionAndQueue_data() {
        QTest::addColumn<bool>("folder");
        QTest::newRow("feed-delete") << false;
        QTest::newRow("folder-action-cleanup") << true;
    }
    void removalFailureKeepsSubscriptionAndQueue() {
        QFETCH(bool, folder);
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        PendingAction action; action.accountId = f.acc; action.action = "mark_all_read";
        action.scope = folder ? QStringLiteral("folder:%1|100").arg(f.folder)
                              : QStringLiteral("feed:%1|100").arg(f.feedA);
        const auto queued = s.enqueueAction(action);
        QVERIFY(queued);
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().first()));
        const auto table = folder ? QStringLiteral("pending_actions") : QStringLiteral("feeds");
        QVERIFY(q.exec(QStringLiteral("CREATE TRIGGER reject_delete BEFORE DELETE ON %1 "
                                      "BEGIN SELECT RAISE(ABORT,'stop'); END").arg(table)));
        QSignalSpy feeds(&s, &Store::feedsChanged), actions(&s, &Store::pendingActionsChanged);
        const auto remove = [&] { return folder ? s.removeFolder(f.folder) : s.removeFeed(f.feedA); };
        QVERIFY(!remove());
        QVERIFY(s.pendingAction(queued));
        QVERIFY(s.folder(f.folder));
        QVERIFY(s.feed(f.feedA));
        QCOMPARE(s.feed(f.feedA)->folderId.value_or(0), f.folder);
        QCOMPARE(feeds.count(), 0);
        QCOMPARE(actions.count(), 0);
        QVERIFY(q.exec("DROP TRIGGER reject_delete"));
        QVERIFY(remove());
        QVERIFY(!s.pendingAction(queued));
        QCOMPARE(feeds.count(), 1);
        QCOMPARE(actions.count(), 1);
    }
    void removingFeedOrFolderDropsItsMarkAllRead() {
        // A mark_all_read scoped to a deleted feed or folder can never be pushed, and while queued
        // it holds back applyRemoteState's read pass.
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        const auto queue = [&](const QString& scope) {
            PendingAction p; p.accountId = f.acc; p.action = "mark_all_read"; p.scope = scope; p.createdAt = 1;
            return s.enqueueAction(p);
        };
        queue(QStringLiteral("feed:%1|100").arg(f.feedA));
        const qint64 longerId = queue(QStringLiteral("feed:%1|100").arg(f.feedA * 10));   // feedA's id with a digit appended
        const qint64 feedB = queue(QStringLiteral("feed:%1|100").arg(f.feedB));
        queue(QStringLiteral("folder:%1|100").arg(f.folder));
        const qint64 all = queue("all|100");
        QSignalSpy spy(&s, &Store::pendingActionsChanged);
        s.removeFeed(f.feedA);
        QCOMPARE(spy.count(), 1);
        s.removeFolder(f.folder);
        QCOMPARE(spy.count(), 2);
        QList<qint64> left;
        for (const auto& p : s.pendingActions(f.acc)) left << p.id;
        QCOMPARE(left, (QList<qint64>{longerId, feedB, all}));
        s.removeFolder(f.folder);                                        // already gone: nothing to signal
        QCOMPARE(spy.count(), 2);
    }
    void unchangedUpsertsDoNotSignal() {
        // reconcile upserts every folder and feed on every sync; each feedsChanged resets the
        // sidebar, accounts and article list models.
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        QSignalSpy spy(&s, &Store::feedsChanged);
        FolderRecord fo; fo.accountId = f.acc; fo.title = "Tech";
        QCOMPARE(s.upsertFolder(fo), f.folder);
        FeedRecord fa = *s.feed(f.feedA);
        QCOMPARE(s.upsertFeed(fa), f.feedA);
        QCOMPARE(spy.count(), 0);
        fa.title = "A renamed";
        s.upsertFeed(fa);
        fo.sortOrder = 3;
        s.upsertFolder(fo);
        QCOMPARE(spy.count(), 2);
        s.removeFeed(f.feedA + 1000);
        s.removeFolder(f.folder + 1000);
        QCOMPARE(spy.count(), 2);
    }
    void upsertFeedFollowsRemoteIdAcrossUrlChange() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
        FeedRecord f; f.accountId = acc; f.remoteId = "feed/7"; f.url = "http://x/feed"; f.title = "X";
        const qint64 id = s.upsertFeed(f);
        f.url = "https://x/feed";                                         // moved on the server; same remote id
        QCOMPARE(s.upsertFeed(f), id);
        QCOMPARE(s.feeds(acc).size(), 1);
        QCOMPARE(s.feed(id)->url, "https://x/feed");
        FeedRecord other; other.accountId = acc; other.remoteId = "feed/8"; other.url = "https://y/feed"; other.title = "Y";
        QVERIFY(s.upsertFeed(other) != id);
    }
    void readLaterSaveIsStoreFirstAndResaveRevives() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        const QString url = "https://example.com/post?a=1&b=2";
        const qint64 id = s.saveReadLater(f.readLaterFeed, url, 100);
        QVERIFY(id > 0);
        auto a = *s.article(id);
        QVERIFY(!a.isRead);
        QCOMPARE(a.title, url); QCOMPARE(a.url, url); QCOMPARE(a.guid, url);
        QCOMPARE(a.publishedAt, 100); QCOMPARE(a.fetchedAt, 100);
        QVERIFY(a.readerHtml.isEmpty());
        QVERIFY(a.contentHtml.contains(url.toHtmlEscaped()));             // link-only until an extraction lands
        s.setReadLaterContent(id, "A post", "Ann", "<p>Full text body</p>");
        a = *s.article(id);
        QCOMPARE(a.title, "A post"); QCOMPARE(a.author, "Ann");
        QCOMPARE(a.readerHtml, "<p>Full text body</p>"); QCOMPARE(a.contentHtml, "<p>Full text body</p>");
        QCOMPARE(s.search({ViewKind::ReadLater}, "full text").size(), 1);
        s.setRead(id, true);

        // Saving the URL again revives the row as unread and dated now; this save's extraction
        // fails (setReadLaterContent is never called), and the earlier content survives.
        QCOMPARE(s.saveReadLater(f.readLaterFeed, url, 500), id);
        a = *s.article(id);
        QVERIFY(!a.isRead);
        QCOMPARE(a.publishedAt, 500); QCOMPARE(a.fetchedAt, 500);
        QCOMPARE(a.title, "A post"); QCOMPARE(a.readerHtml, "<p>Full text body</p>");
        QCOMPARE(s.articles({ViewKind::ReadLater}).size(), 1);
        QCOMPARE(s.articles({ViewKind::ReadLater})[0].id, id);              // dated now: top of the list

        s.setReadLaterContent(id, QString(), QString(), QString());           // an empty extraction downgrades nothing either
        a = *s.article(id);
        QCOMPARE(a.title, "A post"); QCOMPARE(a.author, "Ann");
        QCOMPARE(a.readerHtml, "<p>Full text body</p>"); QCOMPARE(a.contentHtml, "<p>Full text body</p>");
        QCOMPARE(s.search({ViewKind::ReadLater}, "full text").size(), 1);
        QVERIFY(s.saveReadLater(f.readLaterFeed, "https://example.com/other", 600) != id);
    }
    void setReaderHtmlEmitsAndPersists() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "A1", 1)}, 1000);
        const auto art = s.articles({ViewKind::All})[0];
        QSignalSpy spy(&s, &Store::articlesChanged);
        QVERIFY(s.setReaderHtml(art.id, art.url, "<p>reader</p>"));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(s.article(art.id)->readerHtml, "<p>reader</p>");
    }
    void upsertSkipsUnchangedRows() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("g1", "One", 1), item("g2", "Two", 2)}, 1000);
        QSignalSpy spy(&s, &Store::articlesChanged);
        const auto same = s.upsertArticles(f.feedA, {item("g1", "One", 1), item("g2", "Two", 2)}, 2000);
        QCOMPARE(same.inserted, 0);
        QCOMPARE(same.updated, 0);
        QCOMPARE(spy.count(), 0);                                 // nothing changed → no signal
        const auto changed = s.upsertArticles(f.feedA, {item("g1", "One edited", 1)}, 3000);
        QCOMPARE(changed.updated, 1);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(s.articles({ViewKind::Feed, f.feedA})[1].title, "One edited");
    }
    void updateFeedStateEmitsStateSignalOnly() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        QSignalSpy structural(&s, &Store::feedsChanged);
        QSignalSpy state(&s, &Store::feedStateChanged);
        auto feed = *s.feed(f.feedA);
        feed.etag = "\"e\""; feed.failCount = 2; feed.lastError = "x"; feed.nextRefreshAt = 5; feed.iconPath = "/tmp/i.png";
        s.updateFeedState(feed);
        QCOMPARE(structural.count(), 0);
        QCOMPARE(state.count(), 1);
        QCOMPARE(state[0][0].toLongLong(), f.feedA);
        const auto again = *s.feed(f.feedA);
        QCOMPARE(again.etag, "\"e\""); QCOMPARE(again.failCount, 2); QCOMPARE(again.lastError, "x");
        QCOMPARE(again.nextRefreshAt, 5); QCOMPARE(again.iconPath, "/tmp/i.png");
    }
    void accountsChangedSignal() {
        Store s; QVERIFY(s.open(":memory:"));
        QSignalSpy spy(&s, &Store::accountsChanged);
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 id = s.addAccount(a);
        auto rec = *s.account(id); rec.name = "Renamed"; s.updateAccount(rec);
        s.removeAccount(id);
        QCOMPARE(spy.count(), 3);
    }
    void unreadCountForViews() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        AccountRecord b; b.kind = "freshrss"; b.name = "FR"; const qint64 accB = rill::AccountFixture::insert(s, b);
        FeedRecord fb; fb.accountId = accB; fb.url = "https://fr/feed"; fb.title = "FR feed"; const qint64 feedFr = s.upsertFeed(fb);
        s.upsertArticles(f.feedA, {item("a1", "A1", 1), item("a2", "A2", 2)}, 1000);
        s.upsertArticles(f.feedB, {item("b1", "B1", 3)}, 1000);
        s.upsertArticles(feedFr, {item("r1", "R1", 4)}, 1000);
        const auto a1 = s.articles({ViewKind::Feed, f.feedA})[1];        // oldest of feedA
        s.setRead(a1.id, true);
        QCOMPARE(s.unreadCount({ViewKind::Feed, f.feedA}), 1);
        QCOMPARE(s.unreadCount({ViewKind::Feed, f.feedB}), 1);
        QCOMPARE(s.unreadCount({ViewKind::Folder, f.folder}), 1);
        QCOMPARE(s.unreadCount({ViewKind::All}), 3);
        ViewSelector scoped; scoped.kind = ViewKind::All; scoped.filter = ViewFilter::Unread; scoped.accountId = accB;
        QCOMPARE(s.unreadCount(scoped), 1);
        ViewSelector scopedLocal; scopedLocal.kind = ViewKind::All; scopedLocal.accountId = f.acc;
        QCOMPARE(s.unreadCount(scopedLocal), 2);
    }
    void unreadAccountIdsForView() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        AccountRecord b; b.kind = "freshrss"; b.name = "FR"; const qint64 accB = rill::AccountFixture::insert(s, b);
        FeedRecord fb; fb.accountId = accB; fb.url = "https://fr/feed"; fb.title = "FR feed"; const qint64 feedFr = s.upsertFeed(fb);
        s.upsertArticles(f.feedA, {item("a1", "A1", 1)}, 1000);
        s.upsertArticles(feedFr, {item("r1", "R1", 2)}, 1000);
        const auto ids = s.unreadAccountIds({ViewKind::All});
        QCOMPARE(ids.size(), 2);
        QVERIFY(ids.contains(f.acc));
        QVERIFY(ids.contains(accB));
        const auto only = s.unreadAccountIds({ViewKind::Feed, f.feedA});
        QCOMPARE(only.size(), 1);
        QCOMPARE(only[0], f.acc);
        const auto a1 = s.articles({ViewKind::Feed, f.feedA})[0];
        s.setRead(a1.id, true);
        QVERIFY(s.unreadAccountIds({ViewKind::Feed, f.feedA}).isEmpty());
    }
    void perAccountCountsAndAccountScopedViews() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        AccountRecord b; b.kind = "freshrss"; b.name = "FR"; const qint64 accB = rill::AccountFixture::insert(s, b);
        FeedRecord fb; fb.accountId = accB; fb.url = "https://fr/feed"; fb.title = "FR feed"; const qint64 feedFr = s.upsertFeed(fb);
        s.upsertArticles(f.feedA, {item("a1", "A1", 1), item("a2", "A2", 2)}, 1000);
        s.upsertArticles(feedFr, {item("r1", "R1", 3)}, 1000);
        const auto c = s.unreadCounts();
        QCOMPARE(c.perAccount.value(f.acc), 2);
        QCOMPARE(c.perAccount.value(accB), 1);
        ViewSelector scoped; scoped.kind = ViewKind::All; scoped.filter = ViewFilter::Unread; scoped.accountId = accB;
        QCOMPARE(s.articles(scoped).size(), 1);
        QCOMPARE(s.articles(scoped)[0].title, "R1");
        ViewSelector all; all.kind = ViewKind::All; all.accountId = f.acc;
        QCOMPARE(s.articles(all).size(), 2);
        QCOMPARE(s.markAllRead(scoped, QDateTime({2025, 9, 9}, {0, 0}, QTimeZone::UTC).toSecsSinceEpoch()).changed, 1);
        QCOMPARE(s.search(all, "A").size(), 2);
    }

    void bulkCoalescesSignals() {
        Store s; QVERIFY(s.open(":memory:"));
        Fixture f = makeFixture(&s);
        QSignalSpy spy(&s, &Store::articlesChanged);
        s.beginBulk();
        s.upsertArticles(f.feedA, {item("g1", "One", 1)}, 1000);
        s.upsertArticles(f.feedB, {item("g2", "Two", 2)}, 1000);
        QCOMPARE(spy.count(), 0);       // nothing emitted while the bulk is still open
        s.endBulk();
        QCOMPARE(spy.count(), 1);       // exactly one emission once the bulk closes
        QCOMPARE(s.articles({ViewKind::Feed, f.feedA}).size(), 1);
        QCOMPARE(s.articles({ViewKind::Feed, f.feedB}).size(), 1);
    }

    void accountColumnSetters() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.username = "me"; const qint64 id = rill::AccountFixture::insert(s, a);
        QSignalSpy spy(&s, &Store::accountsChanged);
        s.setAccountSyncResult(id, 1234, "oops");
        s.setAccountAuthToken(id, "tok");
        s.setAccountMarkReadOnScroll(id, true);
        const auto got = *s.account(id);
        QCOMPARE(got.lastSyncAt, 1234); QCOMPARE(got.lastError, "oops"); QCOMPARE(got.authToken, "tok");
        QVERIFY(got.markReadOnScroll); QCOMPARE(got.username, "me");     // untouched columns survive
        QCOMPARE(spy.count(), 3);
    }
    void applyRemoteStateFlipsFlags() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR"; f.remoteId = "feed/https://fr/feed"; const qint64 feed = s.upsertFeed(f);
        auto remote = [&](const QString& rid, bool read, bool star) {
            ArticleRecord r; r.feedId = feed; r.remoteId = rid; r.guid = rid; r.title = rid; r.publishedAt = 1; r.fetchedAt = 1; r.isRead = read; r.isStarred = star;
            return s.insertRemoteArticle(r);
        };
        const qint64 a1 = remote("tag:1", false, false), a2 = remote("tag:2", true, true), a3 = remote("tag:3", false, false);
        QCOMPARE(s.remoteIdsForAccount(acc), (QSet<QString>{"tag:1", "tag:2", "tag:3"}));
        QSignalSpy spy(&s, &Store::articlesChanged);
        const auto r = s.applyRemoteState(acc, {"tag:2"}, {"tag:1", "tag:3"});
        QCOMPARE(r.readChanged, 3);                                       // a1 → read, a2 → unread, a3 → read
        QCOMPARE(r.starChanged, 3);
        QCOMPARE(spy.count(), 1);
        QVERIFY(s.article(a1)->isRead); QVERIFY(s.article(a1)->isStarred);
        QVERIFY(!s.article(a2)->isRead); QVERIFY(!s.article(a2)->isStarred);
        QVERIFY(s.article(a3)->isRead); QVERIFY(s.article(a3)->isStarred);
        const auto again = s.applyRemoteState(acc, {"tag:2"}, {"tag:1", "tag:3"});
        QCOMPARE(again.readChanged + again.starChanged, 0);
        QCOMPARE(spy.count(), 1);                                         // nothing changed → no signal
    }
    void reusedRemoteIdNeedsTheOwningFeed() {
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord a; a.kind = "fake"; a.name = "Server"; a.id = rill::AccountFixture::insert(store, a);
        FeedRecord f; f.accountId = a.id;
        ArticleRecord article; article.guid = article.remoteId = article.title = "42";
        for (const auto& stream : {"one", "two"}) {
            f.url = QStringLiteral("https://example.test/") + stream;
            f.remoteId = stream;
            article.feedId = store.upsertFeed(f);
            const auto id = store.insertRemoteArticle(article);
            QVERIFY(id);
            QCOMPARE(store.articleByRemoteId(a.id, article.remoteId, article.feedId)->id, id);
        }
        QVERIFY(!store.articleByRemoteId(a.id, article.remoteId));
    }
    void pendingEditsOnlyHoldBackTheirOwnFlag() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR";
        FeedRecord f; f.accountId = rill::AccountFixture::insert(s, a); f.url = "https://example.test";
        ArticleRecord article; article.feedId = s.upsertFeed(f); article.title = "Article";
        article.guid = article.remoteId = "tag:1";
        PendingAction p; p.accountId = f.accountId; p.action = "unread";
        p.articleId = s.insertRemoteArticle(article);
        s.enqueueAction(p);
        article.guid = article.remoteId = "tag:2";
        p.action = "unstar"; p.articleId = s.insertRemoteArticle(article);
        s.enqueueAction(p);
        const auto changes = s.applyRemoteState(f.accountId, {}, {"tag:1", "tag:2"});
        QCOMPARE(changes.readChanged, 1);
        QCOMPARE(changes.starChanged, 1);
        const auto one = s.articleByRemoteId(f.accountId, "tag:1"), two = s.articleByRemoteId(f.accountId, "tag:2");
        QVERIFY(!one->isRead && one->isStarred);
        QVERIFY(two->isRead && !two->isStarred);
    }
    void applyRemoteStateSkipsPendingArticles() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR"; f.remoteId = "feed/https://fr/feed"; const qint64 feed = s.upsertFeed(f);
        auto remote = [&](const QString& rid, bool read, bool star) {
            ArticleRecord r; r.feedId = feed; r.remoteId = rid; r.guid = rid; r.title = rid; r.publishedAt = 1; r.fetchedAt = 1; r.isRead = read; r.isStarred = star;
            return s.insertRemoteArticle(r);
        };
        // a1 has a pending "read" action: server still thinks it's unread/unstarred, but the
        // local flag must survive until the queue drains.
        const qint64 a1 = remote("tag:1", true, false);
        const qint64 a2 = remote("tag:2", false, false);
        const qint64 a3 = remote("tag:3", false, false);
        PendingAction p; p.accountId = acc; p.articleId = a1; p.action = "read"; p.createdAt = 1;
        s.enqueueAction(p);

        // A second account's articles must be untouched by an applyRemoteState call for the first.
        AccountRecord a2acc; a2acc.kind = "freshrss"; a2acc.name = "FR2"; const qint64 acc2 = rill::AccountFixture::insert(s, a2acc);
        FeedRecord f2; f2.accountId = acc2; f2.url = "https://fr2/feed"; f2.title = "FR2"; f2.remoteId = "feed/https://fr2/feed"; const qint64 feed2 = s.upsertFeed(f2);
        ArticleRecord other; other.feedId = feed2; other.remoteId = "tag:other"; other.guid = "tag:other"; other.title = "other";
        other.publishedAt = 1; other.fetchedAt = 1; other.isRead = false; other.isStarred = true;
        const qint64 otherId = s.insertRemoteArticle(other);

        // Empty id sets should mark everything read/unstarred, except rows with a pending action.
        const auto r = s.applyRemoteState(acc, {}, {});
        QVERIFY(s.article(a1)->isRead); QVERIFY(!s.article(a1)->isStarred);   // pending: local flag preserved, no change counted for it
        QVERIFY(s.article(a2)->isRead); QVERIFY(!s.article(a2)->isStarred);
        QVERIFY(s.article(a3)->isRead); QVERIFY(!s.article(a3)->isStarred);
        QCOMPARE(r.readChanged, 2);                                          // only a2, a3 (a1 excluded: pending action)
        QCOMPARE(r.starChanged, 0);

        QVERIFY(!s.article(otherId)->isRead); QVERIFY(s.article(otherId)->isStarred);   // untouched: different account
    }
    void applyRemoteStateSkipsReadPassWithPendingMarkAllRead() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR"; f.remoteId = "feed/https://fr/feed"; const qint64 feed = s.upsertFeed(f);
        ArticleRecord r1; r1.feedId = feed; r1.remoteId = "tag:1"; r1.guid = "tag:1"; r1.title = "t1"; r1.publishedAt = 1; r1.fetchedAt = 1; r1.isRead = false; r1.isStarred = false;
        const qint64 a1 = s.insertRemoteArticle(r1);
        PendingAction p; p.accountId = acc; p.action = "mark_all_read"; p.scope = "all|1"; p.createdAt = 1;
        s.enqueueAction(p);
        const auto res = s.applyRemoteState(acc, {}, {"tag:1"});   // server says unread=none, starred={tag:1}
        QVERIFY(!s.article(a1)->isRead);                            // read pass entirely skipped while mark_all_read is pending
        QVERIFY(s.article(a1)->isStarred);                          // star pass still runs
        QCOMPARE(res.readChanged, 0);
        QCOMPARE(res.starChanged, 1);
    }
    void applyRemoteStateGatesOnlyTheMarkAllReadScope() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
        FolderRecord fo; fo.accountId = acc; fo.remoteId = "user/-/label/News"; fo.title = "News"; const qint64 folder = s.upsertFolder(fo);
        const auto feed = [&](const QString& name, std::optional<qint64> folderId) {
            FeedRecord f; f.accountId = acc; f.url = "https://" + name + "/feed"; f.title = name; f.remoteId = "feed/" + name; f.folderId = folderId;
            return s.upsertFeed(f);
        };
        const qint64 inFolder = feed("a", folder), scoped = feed("b", std::nullopt), free = feed("c", std::nullopt);
        const auto read = [&](qint64 feedId, const QString& rid) {
            ArticleRecord r; r.feedId = feedId; r.remoteId = rid; r.guid = rid; r.title = rid; r.publishedAt = 1; r.fetchedAt = 1; r.isRead = true;
            return s.insertRemoteArticle(r);
        };
        const qint64 a1 = read(inFolder, "tag:1"), a2 = read(scoped, "tag:2"), a3 = read(free, "tag:3");
        PendingAction p; p.accountId = acc; p.action = "mark_all_read"; p.createdAt = 1;
        p.scope = QStringLiteral("folder:%1|1").arg(folder); s.enqueueAction(p);
        p.scope = QStringLiteral("feed:%1|1").arg(scoped); s.enqueueAction(p);
        const auto res = s.applyRemoteState(acc, {"tag:1", "tag:2", "tag:3"}, {});   // the server hasn't seen either yet
        QVERIFY(s.article(a1)->isRead);
        QVERIFY(s.article(a2)->isRead);
        QVERIFY(!s.article(a3)->isRead);                                   // outside both scopes: the server wins
        QCOMPARE(res.readChanged, 1);
    }

    // ---- rules that hide articles (RILL-38) ----------------------------------

    void hiddenArticleUpgradeRollsBackAndRetries() {
        QTemporaryDir dir;
        const auto path = dir.filePath("v3.db");
        qint64 article = 0;
        {
            Store s; QVERIFY(s.open(path));
            const auto f = makeFixture(&s);
            s.upsertArticles(f.feedA, {item("g1", "Crypto news", 1)}, 10);
            article = s.articles({ViewKind::All}).first().id;
        }
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("v3"); });
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "v3");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            // The v3 library as RILL-50 left it.
            QVERIFY(dropRuleActions(q));                                 // version 10
            QVERIFY(q.exec("DROP TABLE filter_rules"));
            QVERIFY(q.exec("ALTER TABLE articles DROP COLUMN filtered"));
            QVERIFY(dropReadLaterSync(q));                               // version 8
            QVERIFY(q.exec("DROP TABLE highlights"));
            QVERIFY(q.exec("DROP TABLE saved_item_tags"));
            QVERIFY(q.exec("DROP TABLE tags"));
            QVERIFY(q.exec("DROP TABLE saved_items"));
            QVERIFY(q.exec("UPDATE schema_version SET version=3"));
            QVERIFY(q.exec("CREATE TRIGGER reject_v4 BEFORE UPDATE ON schema_version BEGIN SELECT RAISE(ABORT,'stop'); END"));
            {
                Store failed; QString error;
                QVERIFY(!failed.open(path, &error));
                QVERIFY(!error.isEmpty());
            }
            QVERIFY(q.exec("SELECT version FROM schema_version"));
            QVERIFY(q.next()); QCOMPARE(q.value(0).toInt(), 3);
            q.finish();
            QVERIFY(!q.exec("SELECT filtered FROM articles"));          // nothing half-applied
            QVERIFY(!q.exec("SELECT id FROM filter_rules"));
            {
                Store snapshot; QString error;
                QVERIFY(!snapshot.openSnapshot(path, &error));
                QVERIFY2(error.contains("Open it once"), qPrintable(error));
            }
            QVERIFY(q.exec("DROP TRIGGER reject_v4"));
            db.close();
        }
        {
            Store s; QVERIFY(s.open(path));
            QCOMPARE(s.schemaVersion(), schema::kVersion);
            QCOMPARE(s.article(article)->title, "Crypto news");
            QVERIFY(s.filterRules().isEmpty());
            QCOMPARE(s.articles({ViewKind::All}).size(), 1);
            FilterRule rule; rule.pattern = "crypto";
            QVERIFY(s.saveFilterRule(rule).error.isEmpty());
            QVERIFY(s.articles({ViewKind::All}).isEmpty());
        }
        Store snapshot; QString error;
        QVERIFY2(snapshot.openSnapshot(path, &error), qPrintable(error));
        QVERIFY(snapshot.articles({ViewKind::All}).isEmpty());
        QCOMPARE(snapshot.unreadTotal(0), std::optional<qint64>(0));
        ViewSelector all; all.includeHidden = true;
        QCOMPARE(snapshot.articles(all).size(), 1);
        QVERIFY(snapshot.articles(all).first().filtered);
        QCOMPARE(snapshot.unreadTotal(0, true), std::optional<qint64>(1));
    }
    void publishedIndexUpgradeRollsBackAndRetries() {
        QTemporaryDir dir;
        const auto path = dir.filePath("v4.db");
        qint64 starred = 0;
        {
            Store s; QVERIFY(s.open(path));
            const auto f = makeFixture(&s);
            s.upsertArticles(f.feedA, {item("g1", "Old news", 1), item("g2", "Starred news", 2)}, 10);
            starred = s.articles({ViewKind::All}).first().id;
            s.setStarred(starred, true);
            s.setRead(starred, true);
            QVERIFY(s.enqueueAction({0, f.acc, starred, "star", {}, 5}) > 0);
        }
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("v4"); });
        const auto indexed = [](QSqlQuery& q) {
            return q.exec("SELECT 1 FROM sqlite_master WHERE type = 'index' AND name = 'articles_published'") && q.next();
        };
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "v4");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            // The v4 library as RILL-38 left it.
            QVERIFY(q.exec("DROP INDEX articles_published"));
            QVERIFY(dropRuleActions(q));                                 // version 10
            QVERIFY(dropReadLaterSync(q));                               // version 8
            QVERIFY(q.exec("DROP TABLE highlights"));
            QVERIFY(q.exec("DROP TABLE saved_item_tags"));
            QVERIFY(q.exec("DROP TABLE tags"));
            QVERIFY(q.exec("DROP TABLE saved_items"));
            QVERIFY(q.exec("UPDATE schema_version SET version=4"));
            QVERIFY(q.exec("CREATE TRIGGER reject_v5 BEFORE UPDATE ON schema_version BEGIN SELECT RAISE(ABORT,'stop'); END"));
            {
                Store failed; QString error;
                QVERIFY(!failed.open(path, &error));
                QVERIFY(!error.isEmpty());
            }
            QVERIFY(q.exec("SELECT version FROM schema_version"));
            QVERIFY(q.next()); QCOMPARE(q.value(0).toInt(), 4);
            q.finish();
            QVERIFY(!indexed(q));                                        // nothing half-applied
            {
                // Queries still read it: an older window may keep the library at version 4
                // after the package was upgraded, and launching Rill only raises that window.
                Store snapshot; QString error;
                QVERIFY2(snapshot.openSnapshot(path, &error), qPrintable(error));
                QCOMPARE(snapshot.articles({ViewKind::All}).size(), 2);
                ViewSelector account; account.accountId = snapshot.accounts().first().id;
                QCOMPARE(snapshot.articlePage(account).rows.size(), 2);
                QCOMPARE(snapshot.schemaVersion(), 4);
            }
            QVERIFY(q.exec("DROP TRIGGER reject_v5"));
            {
                // An older schema still needs the upgrade, which an older open window keeps from running.
                QVERIFY(q.exec("UPDATE schema_version SET version=3"));
                Store snapshot; QString error;
                QVERIFY(!snapshot.openSnapshot(path, &error));
                QVERIFY2(error.contains("Open it once") && error.contains("Quit any running Rill first"), qPrintable(error));
                QVERIFY(q.exec("UPDATE schema_version SET version=4"));
            }
            db.close();
        }
        {
            Store s; QVERIFY(s.open(path));
            QCOMPARE(s.schemaVersion(), schema::kVersion);
            QCOMPARE(s.articles({ViewKind::All}).size(), 2);
            const auto kept = *s.article(starred);
            QVERIFY(kept.isStarred && kept.isRead);
            QCOMPARE(s.pendingActionsFor(s.feed(kept.feedId)->accountId, starred).size(), 1);
        }
        auto db = QSqlDatabase::database("v4");
        QVERIFY(db.open());
        QSqlQuery q(db);
        QVERIFY(indexed(q));
        // The newest-first page walks the index instead of sorting the library.
        QVERIFY(q.exec("EXPLAIN QUERY PLAN SELECT a.id FROM articles a WHERE (a.filtered = 0 OR a.is_starred = 1) "
                       "ORDER BY a.published_at DESC, a.id DESC LIMIT 201"));
        const auto plan = [&q] {
            QStringList steps;
            while (q.next()) steps << q.value(3).toString();
            return steps.join('\n');
        };
        QString steps = plan();
        QVERIFY2(steps.contains("articles_published") && !steps.contains("TEMP B-TREE"), qPrintable(steps));
        // Today searches the same index by range.
        QVERIFY(q.exec("EXPLAIN QUERY PLAN SELECT a.id FROM articles a WHERE a.published_at >= 1 AND a.published_at < 2 "
                       "AND (a.filtered = 0 OR a.is_starred = 1) ORDER BY a.published_at DESC, a.id DESC LIMIT 201"));
        steps = plan();
        QVERIFY2(steps.contains("articles_published") && !steps.contains("TEMP B-TREE"), qPrintable(steps));
        // A feed and the Unread switch keep their narrower indexes.
        QVERIFY(q.exec("EXPLAIN QUERY PLAN SELECT a.id FROM articles a WHERE a.feed_id = 1 AND (a.filtered = 0 OR a.is_starred = 1) "
                       "ORDER BY a.published_at DESC, a.id DESC LIMIT 201"));
        steps = plan();
        QVERIFY2(steps.contains("articles_feed_pub"), qPrintable(steps));
        QVERIFY(q.exec("EXPLAIN QUERY PLAN SELECT a.id FROM articles a WHERE a.is_read = 0 AND (a.filtered = 0 OR a.is_starred = 1) "
                       "ORDER BY a.published_at DESC, a.id DESC LIMIT 201"));
        steps = plan();
        QVERIFY2(steps.contains("articles_unread"), qPrintable(steps));
        q.finish();
        db.close();
        Store snapshot; QString error;
        QVERIFY2(snapshot.openSnapshot(path, &error), qPrintable(error));
        QCOMPARE(snapshot.articles({ViewKind::All}).size(), 2);
    }
    // RILL-61: every page of All Articles, in both directions, walks the publication-time index
    // instead of sorting the library, and the pages meet exactly despite repeated timestamps and
    // articles arriving between them.
    void allArticlesPagesWalkThePublishedIndex() {
        QTemporaryDir dir;
        const auto path = dir.filePath("pages.db");
        Store s; QVERIFY(s.open(path));
        const auto f = makeFixture(&s);
        QList<qint64> feeds{f.feedA, f.feedB};
        for (int i = 0; i < 4; ++i) {
            FeedRecord extra; extra.accountId = f.acc; extra.url = QString("https://extra/%1").arg(i); extra.title = extra.url;
            feeds << s.upsertFeed(extra);
        }
        FilterRule sponsored; sponsored.pattern = "Sponsored";
        QVERIFY(s.saveFilterRule(sponsored).error.isEmpty());
        // 555 stories in groups of 37 sharing a timestamp: 200-row pages end inside a group.
        constexpr qint64 base = 1700000000;
        const auto story = [](const QString& guid, const QString& title, qint64 at) {
            auto it = item(guid, title, 1, "<p>full text</p>");
            it.publishedAt = QDateTime::fromSecsSinceEpoch(at, QTimeZone::UTC);
            return it;
        };
        QHash<qint64, QList<ParsedItem>> byFeed;
        for (int i = 0; i < 555; ++i)
            byFeed[feeds[i % feeds.size()]] << story(QString::number(i), (i % 41 == 5 ? "Sponsored " : "Story ")
                                                     + QString::number(i), base - (i / 37) * 60);
        for (auto it = byFeed.cbegin(); it != byFeed.cend(); ++it) QVERIFY(s.upsertArticles(it.key(), *it, 100).ok);
        for (const auto& row : s.articles({ViewKind::All, 0, 0, ViewFilter::All, true}, 1000)) {
            if (row.id % 3 == 0) s.setRead(row.id, true);
            if (row.id % 7 == 0) s.setStarred(row.id, true);   // a starred sponsored story stays listed
        }

        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("pages"); });
        auto db = QSqlDatabase::addDatabase("QSQLITE", "pages");
        db.setDatabaseName(path);
        QVERIFY(db.open());
        // The list as a reader sees it, sorted here rather than by SQLite.
        const auto expected = [&db] {
            QSqlQuery q(db);
            QList<ArticleCursor> keys;
            if (!q.exec("SELECT published_at, id FROM articles WHERE filtered = 0 OR is_starred = 1")) return keys;
            while (q.next()) keys << ArticleCursor{q.value(0).toLongLong(), q.value(1).toLongLong()};
            std::sort(keys.begin(), keys.end(), std::greater<>());
            return keys;
        };
        QString sql;
        QVariantList binds;
        const auto previous = Store::setPageQueryObserver([&](const QString& text, const QVariantList& values) {
            sql = text; binds = values;
        });
        const auto restore = qScopeGuard([&] { Store::setPageQueryObserver(previous); });
        // The plan of the statement observed since the last call; each statement is explained once.
        const auto plan = [&db, &sql, &binds] {
            if (sql.isEmpty()) return QStringLiteral("no statement observed");
            const auto text = std::exchange(sql, {});
            const auto values = std::exchange(binds, {});
            QSqlQuery q(db);
            if (!q.prepare("EXPLAIN QUERY PLAN " + text)) return q.lastError().text();
            for (const auto& b : values) q.addBindValue(b);
            if (!q.exec()) return q.lastError().text();
            QStringList steps;
            while (q.next()) steps << q.value(3).toString();
            return steps.join('\n');
        };
        // One step reading the index, so nothing else is scanned and nothing sorted. Only the step's
        // start is pinned: SQLite may word the range it seeks differently.
        constexpr auto kScan = "SCAN a USING INDEX articles_published";
        constexpr auto kSeek = "SEARCH a USING INDEX articles_published (";
        const auto walksIndex = [](const QString& steps, const QString& step) {
            return steps.startsWith(step) && !steps.contains("TEMP B-TREE") && steps.count('\n') == 0;
        };
        const auto keysOf = [](const QList<ArticleRecord>& rows) {
            QList<ArticleCursor> keys;
            for (const auto& row : rows) keys << ArticleCursor{row.publishedAt, row.id};
            return keys;
        };

        // The first page reads the index from its start: no full scan, no sort.
        const ViewSelector all;
        auto page = s.articlePage(all);
        QVERIFY(page.ok);
        QString steps = plan();
        QVERIFY2(walksIndex(steps, kScan), qPrintable(steps));
        const auto before = expected();
        QCOMPARE(keysOf(page.rows), before.mid(0, ArticlePage::size));
        QVERIFY(page.next);
        QCOMPARE(*page.next, before[ArticlePage::size - 1]);
        QCOMPARE(page.next->publishedAt, before[ArticlePage::size].publishedAt);   // the boundary splits a group
        for (const auto& row : page.rows) QVERIFY(row.contentHtml.isEmpty() && row.bodyText.isEmpty());   // metadata only

        // Articles arrive between pages: newer ones, one sharing the boundary's timestamp (a higher
        // id, so above the boundary) and one older than everything.
        QVERIFY(s.upsertArticles(feeds[1], {story("new-top", "New top", base + 60),
                                            story("new-tie", "New tie", page.next->publishedAt),
                                            story("new-bottom", "New bottom", base - 3600 * 24)}, 200).ok);
        const auto after = expected();
        QCOMPARE(after.size(), before.size() + 3);
        QList<ArticleCursor> walked = keysOf(page.rows);
        auto cursor = page.next;
        int deep = 0;
        while (cursor) {
            page = s.articlePage(all, {}, cursor);
            QVERIFY(page.ok);
            steps = plan();
            QVERIFY2(walksIndex(steps, kSeek), qPrintable(steps));
            QVERIFY(!page.rows.isEmpty());
            QVERIFY(page.rows.first().publishedAt <= cursor->publishedAt);
            walked += keysOf(page.rows);
            cursor = page.next;
            ++deep;
        }
        QVERIFY(deep >= 2);
        // Each pre-existing article exactly once in order, the new bottom one at the end; nothing above a page read later.
        QList<ArticleCursor> wanted = before.mid(0, ArticlePage::size);
        for (const auto& key : after) if (key < before[ArticlePage::size - 1]) wanted << key;
        QCOMPARE(walked, wanted);
        QCOMPARE(walked.last().id, after.last().id);

        // Back up from the oldest article, ascending through the same index, to the newest.
        QList<ArticleCursor> upward;
        std::optional<ArticleCursor> top = after.last();
        int up = 0;
        while (top) {
            page = s.newerArticles(all, {}, *top, {}, {});
            QVERIFY(page.ok);
            steps = plan();
            QVERIFY2(walksIndex(steps, kSeek), qPrintable(steps));
            if (page.rows.isEmpty()) break;
            const auto keys = keysOf(page.rows);
            upward = keys + upward;
            if (page.next) QCOMPARE(page.rows.size(), ArticlePage::size);
            top = page.rows.size() == ArticlePage::size ? std::optional(keys.first()) : std::nullopt;
            ++up;
            if (up == 1) {
                // One more arrives at the top while paging up; the walk reaches it.
                QVERIFY(s.upsertArticles(feeds[2], {story("newest", "Newest", base + 120)}, 300).ok);
            }
        }
        const auto latest = expected();
        QCOMPARE(upward, latest.mid(0, latest.size() - 1));
        QCOMPARE(upward.first().publishedAt, base + 120);

        // Rows hidden by the list (read during a clear-read session) keep the same walk.
        QSet<qint64> hidden;
        for (int i = 0; i < 40; i += 3) hidden.insert(latest[i].id);
        page = s.articlePage(all, {}, {}, hidden);
        steps = plan();
        QVERIFY2(walksIndex(steps, kScan), qPrintable(steps));
        for (const auto& row : page.rows) QVERIFY(!hidden.contains(row.id));
        QCOMPARE(page.rows.size(), ArticlePage::size);

        // Today seeks the same index within its day, down and back up, across a split group.
        ViewSelector today; today.kind = ViewKind::Today;
        today.day = {base - 9 * 60, base - 3 * 60};   // six groups, more than a page
        QList<ArticleCursor> day;
        for (const auto& key : latest) if (key.publishedAt >= today.day.start && key.publishedAt < today.day.end) day << key;
        QVERIFY(day.size() > ArticlePage::size);
        page = s.articlePage(today);
        QVERIFY(page.ok && page.next);
        steps = plan();
        QVERIFY2(walksIndex(steps, kSeek), qPrintable(steps));
        walked = keysOf(page.rows);
        page = s.articlePage(today, {}, page.next);
        QVERIFY(page.ok && !page.next);
        steps = plan();
        QVERIFY2(walksIndex(steps, kSeek), qPrintable(steps));
        walked += keysOf(page.rows);
        QCOMPARE(walked, day);
        page = s.newerArticles(today, {}, day.last(), {}, {});
        QVERIFY(page.ok);
        steps = plan();
        QVERIFY2(walksIndex(steps, kSeek), qPrintable(steps));
        QCOMPARE(keysOf(page.rows), day.mid(day.size() - 1 - ArticlePage::size, ArticlePage::size));

        // Narrower views keep their own indexes.
        page = s.articlePage({ViewKind::All, 0, 0, ViewFilter::Unread}, {}, latest[300]);
        QVERIFY(page.ok && !page.rows.isEmpty());
        steps = plan();
        QVERIFY2(steps.contains("articles_unread"), qPrintable(steps));
        page = s.articlePage({ViewKind::All, 0, 0, ViewFilter::Starred});
        QVERIFY(page.ok && !page.rows.isEmpty());
        steps = plan();
        QVERIFY2(steps.contains("articles_starred"), qPrintable(steps));
        page = s.articlePage({ViewKind::Feed, f.feedA}, {}, latest[300]);
        QVERIFY(page.ok && !page.rows.isEmpty());
        steps = plan();
        QVERIFY2(steps.contains("articles_feed_pub"), qPrintable(steps));
        // A broad search starts from its matches.
        page = s.articlePage(all, "story");
        QVERIFY(page.ok && !page.rows.isEmpty());
        steps = plan();
        QVERIFY2(steps.contains("VIRTUAL TABLE"), qPrintable(steps));
    }
    void snapshotRequiresHiddenArticleColumns() {
        QTemporaryDir dir;
        const auto path = dir.filePath("partial.db");
        { Store s; QVERIFY(s.open(path)); }
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("partial4"); });
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "partial4");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QVERIFY(QSqlQuery(db).exec("ALTER TABLE articles DROP COLUMN filtered"));
            db.close();
        }
        Store snapshot; QString error;
        QVERIFY(!snapshot.openSnapshot(path, &error));
        QVERIFY2(error.contains("Incompatible"), qPrintable(error));
        Store writable;
        QVERIFY(!writable.open(path, &error));
    }
    void rulesHideMatchesFromEveryQuery() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "Crypto winter", 1), item("a2", "Garden tips", 2), item("a3", "Crypto deal", 3)}, 1000);
        s.upsertArticles(f.feedB, {item("b1", "Weekly roundup", 4, "<p>crypto inside</p>")}, 1000);
        const auto saved = s.saveReadLater(f.readLaterFeed, "https://saved.example/", 100);
        s.setReadLaterContent(saved, "Crypto saved for later", {}, "<p>Saved crypto text</p>");
        const auto id = [&](const QString& guid) {
            ViewSelector all; all.includeHidden = true;
            for (const auto& a : s.articles(all)) if (a.guid == guid) return a.id;
            return qint64(0);
        };
        s.setRead(id("a3"), true);
        QCOMPARE(s.unreadCounts().total, 4);

        QSignalSpy changed(&s, &Store::articlesChanged);
        QSignalSpy rules(&s, &Store::filterRulesChanged);
        FilterRule rule; rule.pattern = "crypto"; rule.summary = false;
        const auto result = s.saveFilterRule(rule);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(result.id > 0);
        QCOMPARE(changed.count(), 1);
        QVERIFY(changed.first().at(1).value<QSet<qint64>>().isEmpty());   // a structural change: lists reload
        QCOMPARE(rules.count(), 1);
        QCOMPARE(s.filterRules().size(), 1);
        QVERIFY(s.hasActiveFilters());

        const ViewSelector all;
        auto shown = s.articles(all);
        QCOMPARE(shown.size(), 3);                                        // garden, roundup (summary not matched), saved
        for (const auto& a : shown) QVERIFY(a.guid != "a1" && a.guid != "a3");
        QCOMPARE(s.articles({ViewKind::Feed, f.feedA}).size(), 1);
        QCOMPARE(s.articles({ViewKind::Folder, f.folder}).size(), 1);
        QCOMPARE(s.articles({ViewKind::ReadLater}).size(), 1);               // Read Later is never hidden
        QCOMPARE(s.unreadCount(all), 3);
        QCOMPARE(s.unreadCount({ViewKind::Feed, f.feedA}), 1);
        QCOMPARE(s.unreadTotal(0), std::optional<qint64>(3));
        const auto counts = s.unreadCounts();
        QCOMPARE(counts.total, 3);
        QCOMPARE(counts.perFeed.value(f.feedA), 1);
        QCOMPARE(counts.perFolder.value(f.folder), 1);
        QCOMPARE(counts.perAccount.value(f.acc), 2);
        QCOMPARE(counts.readLater, 1);
        QCOMPARE(s.unreadCounts(true).total, 4);
        QCOMPARE(s.search(all, "crypto").size(), 2);                         // the roundup's body and the saved article
        QCOMPARE(s.search(all, "winter").size(), 0);
        QCOMPARE(s.unreadAccountIds(all).size(), 2);
        const auto next = s.nextUnreadAfter({ViewKind::Feed, f.feedA}, {}, {std::numeric_limits<qint64>::max(), 0}, {}, {});
        QVERIFY(next && next->title == "Garden tips");
        // The vocabulary comes only from visible rows.
        QCOMPARE(s.search(all, "wintr").size(), 0);

        ViewSelector revealed; revealed.includeHidden = true;
        QCOMPARE(s.articles(revealed).size(), 5);
        QCOMPARE(s.unreadCount(revealed), 4);
        QCOMPARE(s.search(revealed, "winter").size(), 1);
        QCOMPARE(s.search(revealed, "wintr").size(), 1);
        for (const auto& a : s.articles(revealed))
            QCOMPARE(a.filtered, a.guid == "a1" || a.guid == "a3");
    }
    void starringDisablingAndEditingRestoreVisibility() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "Crypto winter", 1), item("a2", "Garden", 2)}, 1000);
        FilterRule rule; rule.pattern = "crypto";
        const auto ruleId = s.saveFilterRule(rule).id;
        const auto visible = [&] { QStringList out; for (const auto& a : s.articles({ViewKind::All})) out << a.guid; return out; };
        QCOMPARE(visible(), QStringList{"a2"});
        ViewSelector revealed; revealed.includeHidden = true;
        const auto hidden = s.articles(revealed).last().id;

        s.setStarred(hidden, true);
        QCOMPARE(visible(), (QStringList{"a2", "a1"}));
        QCOMPARE(s.unreadCounts().total, 2);
        QCOMPARE(s.articles({ViewKind::All, 0, 0, ViewFilter::Starred}).size(), 1);
        s.setStarred(hidden, false);
        QCOMPARE(visible(), QStringList{"a2"});

        QVERIFY(s.setFilterRuleEnabled(ruleId, false).isEmpty());
        QCOMPARE(visible(), (QStringList{"a2", "a1"}));
        QVERIFY(!s.hasActiveFilters());
        QVERIFY(s.setFilterRuleEnabled(ruleId, true).isEmpty());
        QCOMPARE(visible(), QStringList{"a2"});

        // A publisher edits the title: the next refresh decides again.
        QCOMPARE(s.upsertArticles(f.feedA, {item("a1", "Snow winter", 1)}, 2000).updated, 1);
        QCOMPARE(visible(), (QStringList{"a2", "a1"}));
        QCOMPARE(s.upsertArticles(f.feedA, {item("a2", "Garden crypto", 2)}, 3000).updated, 1);
        QCOMPARE(visible(), QStringList{"a1"});

        // Editing the rule itself re-evaluates every article.
        rule.id = ruleId; rule.pattern = "snow";
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        QCOMPARE(visible(), QStringList{"a2"});
        QVERIFY(s.removeFilterRule(ruleId));
        QCOMPARE(visible(), (QStringList{"a2", "a1"}));
        QVERIFY(s.filterRules().isEmpty());
    }
    void remoteArticlesAreFilteredOnInsertAndUpdate() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "R";
        const auto acc = rill::AccountFixture::insert(s, a);
        FeedRecord feed; feed.accountId = acc; feed.url = "https://r/feed"; feed.title = "R"; feed.remoteId = "feed/r";
        const auto feedId = s.upsertFeed(feed);
        FilterRule rule; rule.pattern = "sponsored"; rule.title = false;
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        ArticleRecord r; r.feedId = feedId; r.remoteId = "tag:1"; r.guid = "tag:1"; r.title = "Deal"; r.summary = "Sponsored post";
        r.publishedAt = 1; r.fetchedAt = 1;
        const auto id = s.insertRemoteArticle(r, acc);
        QVERIFY(id > 0);
        QVERIFY(s.article(id)->filtered);
        QVERIFY(s.articles({ViewKind::All}).isEmpty());
        r.summary = "Editorial";
        QCOMPARE(s.insertRemoteArticle(r, acc), id);
        QVERIFY(!s.article(id)->filtered);
        QCOMPARE(s.articles({ViewKind::All}).size(), 1);
    }
    void markAllReadLeavesHiddenArticlesUnread() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "Crypto winter", 1), item("a2", "Garden", 2)}, 1000);
        FilterRule rule; rule.pattern = "crypto";
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        ViewSelector revealed; revealed.includeHidden = true;
        const auto rows = s.articles(revealed);
        const auto hidden = rows.last().id, shown = rows.first().id;
        const auto snapshot = s.unreadSnapshot({ViewKind::All}, 2000);
        QCOMPARE(snapshot.keys(), QList<qint64>{shown});
        const auto result = s.markAllRead({ViewKind::All}, 2000);
        QCOMPARE(result.changed, 1);
        QCOMPARE(result.idsByAccount.value(f.acc), QList<qint64>{shown});
        QVERIFY(!s.article(hidden)->isRead);
        // An ID captured before a rule changed is checked again in the write.
        QCOMPARE(s.markReadByIds({hidden}).changed, 0);
        QVERIFY(!s.article(hidden)->isRead);
        QCOMPARE(s.markReadByIds({hidden}, {}, {}, true).changed, 1);
        QVERIFY(s.article(hidden)->isRead);
    }
    void hiddenFirstPageStillReachesVisibleArticles() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        QList<ParsedItem> items;
        for (int i = 0; i < 3; ++i) {
            ParsedItem it; it.guid = QString("keep%1").arg(i); it.title = QString("Keep %1").arg(i);
            it.publishedAt = QDateTime::fromSecsSinceEpoch(1000 + i); items << it;
        }
        for (int i = 0; i < ArticlePage::size + 50; ++i) {
            ParsedItem it; it.guid = QString("ad%1").arg(i); it.title = QString("Advert %1").arg(i);
            it.publishedAt = QDateTime::fromSecsSinceEpoch(5000 + i); items << it;
        }
        QVERIFY(s.upsertArticles(f.feedA, items, 9000).ok);
        FilterRule rule; rule.pattern = "advert";
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        const auto page = s.articlePage({ViewKind::Feed, f.feedA}, {}, {}, {}, {}, 2);
        QCOMPARE(page.rows.size(), 2);
        QCOMPARE(page.rows.first().title, "Keep 2");
        QVERIFY(page.next);
        const auto rest = s.articlePage({ViewKind::Feed, f.feedA}, {}, page.next, {}, {}, 2);
        QCOMPARE(rest.rows.size(), 1);
        QCOMPARE(rest.rows.first().title, "Keep 0");
        QVERIFY(!rest.next);
        QCOMPARE(s.articlePage({ViewKind::Feed, f.feedA}, SearchQuery("advert")).rows.size(), 0);
    }
    void invalidOrSlowRulesChangeNothing() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "aaaa", 1), item("a2", "aaaa again", 2), item("a3", "aaaa once more", 3)}, 1000);
        QSignalSpy changed(&s, &Store::articlesChanged);
        FilterRule bad; bad.pattern = "(unclosed"; bad.regex = true;
        QVERIFY(s.saveFilterRule(bad).error.contains("Invalid regular expression"));
        bad.pattern = "(a|aa)+$";
        QVERIFY(s.saveFilterRule(bad).error.contains("too slow"));
        QVERIFY(s.filterRules().isEmpty());
        QCOMPARE(changed.count(), 0);

        // Even a rule that passes the probes stops when articles make it slow.
        FilterRule ok; ok.pattern = "aaaa";
        const auto kept = s.saveFilterRule(ok);
        QVERIFY(kept.error.isEmpty());
        QVERIFY(s.articles({ViewKind::All}).isEmpty());
        changed.clear();
        Store::FilterBudget strict; strict.maxAverageNanos = 0; strict.minSamples = 1;
        const auto previous = Store::setFilterBudget(strict);
        const auto restore = qScopeGuard([&] { Store::setFilterBudget(previous); });
        FilterRule other; other.pattern = "zzz";
        const auto slow = s.saveFilterRule(other);
        QVERIFY2(slow.error.contains("too slow"), qPrintable(slow.error));
        QCOMPARE(s.filterRules().size(), 1);
        QVERIFY(s.articles({ViewKind::All}).isEmpty());                    // flags unchanged
        QCOMPARE(changed.count(), 0);
        // Disabling only removes work, so it never needs the budget. Enabling does.
        QVERIFY(s.setFilterRuleEnabled(kept.id, false).isEmpty());
        QCOMPARE(changed.count(), 1);
        QCOMPARE(s.articles({ViewKind::All}).size(), 3);
        QVERIFY(s.setFilterRuleEnabled(kept.id, true).contains("too slow"));
        QVERIFY(!s.filterRules().first().enabled);
        QCOMPARE(s.articles({ViewKind::All}).size(), 3);
    }
    void secondConnectionUsesStoredRules() {
        QTemporaryDir dir;
        const auto path = dir.filePath("rules.db");
        Store gui; QVERIFY(gui.open(path));
        const auto f = makeFixture(&gui);
        Store worker; QVERIFY(worker.open(path));
        QVERIFY(worker.beginBulk());
        QVERIFY(worker.upsertArticles(f.feedA, {item("w0", "Crypto before", 1)}, 10).ok);
        QVERIFY(worker.endBulk());
        FilterRule rule; rule.pattern = "crypto";
        const auto id = gui.saveFilterRule(rule).id;
        QVERIFY(gui.articles({ViewKind::All}).isEmpty());
        QVERIFY(worker.upsertArticles(f.feedA, {item("w1", "Crypto again", 2)}, 20).ok);
        QVERIFY(gui.articles({ViewKind::All}).isEmpty());
        rule.id = id; rule.pattern = "again";
        QVERIFY(gui.saveFilterRule(rule).error.isEmpty());
        QVERIFY(worker.upsertArticles(f.feedA, {item("w2", "Crypto later", 3), item("w3", "Once again", 4)}, 30).ok);
        QStringList titles;
        for (const auto& a : gui.articles({ViewKind::All})) titles << a.title;
        QCOMPARE(titles, (QStringList{"Crypto later", "Crypto before"}));
    }
    void previewCountsWithoutSaving() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "Crypto one", 1), item("a2", "Crypto two", 2), item("a3", "Garden", 3)}, 1000);
        ViewSelector revealed; revealed.includeHidden = true;
        s.setRead(s.articles(revealed).last().id, true);           // a1
        const auto saved = s.saveReadLater(f.readLaterFeed, "https://saved.example/", 100);
        s.setReadLaterContent(saved, "Crypto saved", {}, "<p>x</p>");
        s.setStarred(s.articles(revealed).at(1).id, true);          // a2
        FilterRule rule; rule.pattern = "crypto";
        const auto preview = s.previewFilterRule(rule);
        QVERIFY2(preview.error.isEmpty(), qPrintable(preview.error));
        QCOMPARE(preview.count, 1);                                  // a2 is starred, the saved one is Read Later
        QCOMPARE(preview.unread, 0);
        QCOMPARE(preview.titles, QStringList{"Crypto one"});
        QVERIFY(s.filterRules().isEmpty());
        QCOMPARE(s.articles({ViewKind::All}).size(), 4);
        rule.pattern = "(bad"; rule.regex = true;
        QVERIFY(!s.previewFilterRule(rule).error.isEmpty());
    }

    void ruleActionsUpgradeRollsBackAndRetries() {
        QTemporaryDir dir;
        const auto path = dir.filePath("v9.db");
        qint64 fetched = 0, waiting = 0, remote = 0, empty = 0, saved = 0;
        QList<FilterRule> rules;
        const auto hidden = [](const Store& s) {
            ViewSelector all; all.includeHidden = true;
            QStringList out;
            for (const auto& a : s.articles(all)) if (a.filtered) out << a.guid;
            return out;
        };
        QStringList before;
        {
            Store s; QVERIFY(s.open(path));
            const auto f = makeFixture(&s);
            fetched = f.feedA; saved = f.readLaterFeed;
            QVERIFY(s.upsertArticles(f.feedA, {item("a1", "Crypto one", 1), item("a2", "Garden", 2), item("a3", "Weekly 7", 3)}, 10).ok);
            FeedRecord feed; feed.accountId = f.acc; feed.url = "https://new/feed"; feed.title = "New"; waiting = s.upsertFeed(feed);
            AccountRecord a; a.kind = "freshrss"; a.name = "R"; feed.accountId = rill::AccountFixture::insert(s, a);
            feed.remoteId = "feed/1"; remote = s.upsertFeed(feed);
            ArticleRecord r; r.feedId = remote; r.remoteId = r.guid = "tag:1"; r.title = "Old"; r.publishedAt = r.fetchedAt = 1;
            QVERIFY(s.insertRemoteArticle(r));
            feed.url = "https://new/2"; feed.remoteId = "feed/2"; empty = s.upsertFeed(feed);
            QVERIFY(s.setAccountSyncResult(feed.accountId, 1000, {}));
            FilterRule rule; rule.pattern = "crypto";
            QVERIFY(s.saveFilterRule(rule).error.isEmpty());
            rule = {}; rule.pattern = "weekly \\d"; rule.regex = true; rule.summary = false;
            QVERIFY(s.saveFilterRule(rule).error.isEmpty());
            rule = {}; rule.pattern = "garden"; rule.title = false; rule.enabled = false;
            QVERIFY(s.saveFilterRule(rule).error.isEmpty());
            rules = s.filterRules();
            before = hidden(s);
            QCOMPARE(before.size(), 2);
        }
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("v9"); });
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "v9");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(dropRuleActions(q));
            QVERIFY(q.exec("CREATE TRIGGER reject_v10 BEFORE UPDATE ON schema_version BEGIN SELECT RAISE(ABORT,'stop'); END"));
            {
                Store failed; QString error;
                QVERIFY(!failed.open(path, &error));
                QVERIFY(!error.isEmpty());
            }
            QVERIFY(q.exec("SELECT version FROM schema_version"));
            QVERIFY(q.next()); QCOMPARE(q.value(0).toInt(), 9);
            q.finish();
            QVERIFY(!q.exec("SELECT acts FROM filter_rules"));            // nothing half-applied
            QVERIFY(!q.exec("SELECT article_id FROM rule_matches"));
            QVERIFY(!q.exec("SELECT backlog_revision FROM feeds"));
            {
                // The read-only commands still read a version 9 library.
                Store snapshot; QString error;
                QVERIFY2(snapshot.openSnapshot(path, &error), qPrintable(error));
                QCOMPARE(snapshot.articles({ViewKind::All}).size(), 2);
            }
            QVERIFY(q.exec("DROP TRIGGER reject_v10"));
            db.close();
        }
        Store s; QVERIFY(s.open(path));
        QCOMPARE(s.schemaVersion(), schema::kVersion);
        QCOMPARE(s.filterRules(), rules);                                // still hiding, everywhere, by title and summary
        QCOMPARE(hidden(s), before);
        // Feeds that were already fetched bring new articles; the others still bring a backlog.
        FilterRule star; star.pattern = "fresh"; star.kind = FilterRule::Kind::Act; star.star = true;
        QVERIFY(s.saveFilterRule(star).error.isEmpty());
        for (auto feed : {fetched, waiting}) QVERIFY(s.upsertArticles(feed, {item("n" + QString::number(feed), "Fresh", 4)}, 20).ok);
        ArticleRecord r; r.feedId = remote; r.remoteId = r.guid = "tag:9"; r.title = "Fresh"; r.publishedAt = r.fetchedAt = 20;
        QVERIFY(s.insertRemoteArticle(r));
        r.feedId = empty; r.remoteId = r.guid = "tag:10";                  // never brought an article yet
        QVERIFY(s.insertRemoteArticle(r));
        r.feedId = saved; r.remoteId.clear(); r.guid = "https://later";
        QVERIFY(s.insertRemoteArticle(r));
        QVERIFY(s.hasArrivedArticles(s.feed(remote)->accountId));
        QCOMPARE(s.runArrivalRules(s.feed(remote)->accountId)->starred.size(), 1);
        QVERIFY(!s.hasArrivedArticles(s.feed(saved)->accountId));
        const auto done = s.runArrivalRules(s.feed(fetched)->accountId);
        QVERIFY(done);
        QCOMPARE(done->starred.size(), 1);
        QCOMPARE(s.article(done->starred.first())->feedId, fetched);
    }
    void rulesFollowPublisherEditsOfEveryField() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const auto entry = [](const QString& author, const QString& body, const QString& url) {
            auto it = item("a1", "Title", 1, "<p>" + body + "</p>");
            it.author = author; it.url = url;
            return it;
        };
        QVERIFY(s.upsertArticles(f.feedA, {entry("Ada", "plain", "https://x/plain")}, 10).ok);
        const auto id = s.articles({ViewKind::Feed, f.feedA}).first().id;
        FilterRule rule; rule.pattern = "ads"; rule.title = rule.summary = false; rule.author = rule.text = rule.link = true;
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        QVERIFY(!s.article(id)->filtered);
        qint64 at = 20;
        for (const auto& changed : {entry("Ads desk", "plain", "https://x/plain"), entry("Ada", "some <b>ads</b>", "https://x/plain"),
                                    entry("Ada", "plain", "https://x/ads/1")}) {
            QCOMPARE(s.upsertArticles(f.feedA, {changed}, at++).updated, 1);
            QVERIFY(s.article(id)->filtered);
            QCOMPARE(s.upsertArticles(f.feedA, {entry("Ada", "plain", "https://x/plain")}, at++).updated, 1);
            QVERIFY(!s.article(id)->filtered);
        }
        // Markup is not text, and a page fetched for Reader View never counts.
        QVERIFY(s.upsertArticles(f.feedA, {entry("Ada", "<i class=\"ads\">plain</i>", "https://x/plain")}, at++).ok);
        QVERIFY(!s.article(id)->filtered);
        QVERIFY(s.setReaderHtml(id, "https://x/plain", "<p>ads</p>"));
        const auto rules = s.filterRules();
        QVERIFY(s.setFilterRuleEnabled(rules.first().id, false).isEmpty());
        QVERIFY(s.setFilterRuleEnabled(rules.first().id, true).isEmpty());
        QVERIFY(!s.article(id)->filtered);
        QCOMPARE(s.previewFilterRule(rule).count, 0);
        // A changed rule reads the stored text of an article the same way.
        rule.pattern = "plain";
        QCOMPARE(s.previewFilterRule(rule).count, 1);
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        QVERIFY(s.article(id)->filtered);

        // Reading the stored text back must not end it at a NUL or cut it in another place.
        for (const auto& start : {QString("first") + QChar(0), QString(ContentFilter::kMaxTextLength - 7, QChar(0x20ac))}) {
            rule.pattern = "needle"; rule.enabled = true;
            QVERIFY(s.saveFilterRule(rule).error.isEmpty());
            QVERIFY(s.upsertArticles(f.feedA, {entry("Ada", start + " needle tail", "https://x/calm")}, at++).ok);
            QVERIFY(s.article(id)->filtered);
            QCOMPARE(s.previewFilterRule(rule).count, 1);
            QVERIFY(s.setFilterRuleEnabled(s.filterRules().last().id, false).isEmpty());
            QVERIFY(!s.article(id)->filtered);
            QVERIFY(s.setFilterRuleEnabled(s.filterRules().last().id, true).isEmpty());
            QVERIFY(s.article(id)->filtered);
            QVERIFY(s.removeFilterRule(s.filterRules().last().id));
        }

        AccountRecord a; a.kind = "freshrss"; a.name = "R";
        FeedRecord feed; feed.accountId = rill::AccountFixture::insert(s, a); feed.url = "https://r/feed"; feed.title = "R"; feed.remoteId = "feed/r";
        ArticleRecord r; r.feedId = s.upsertFeed(feed); r.remoteId = r.guid = "tag:1"; r.title = "T"; r.author = "Ada";
        r.contentHtml = "<p>calm</p>"; r.url = "https://x/calm"; r.publishedAt = r.fetchedAt = 1;
        const auto remote = s.insertRemoteArticle(r);
        QVERIFY(!s.article(remote)->filtered);
        const auto calm = r;
        for (const auto& field : {&ArticleRecord::author, &ArticleRecord::contentHtml, &ArticleRecord::url}) {
            r = calm; r.*field = "https://x/ads";
            QCOMPARE(s.insertRemoteArticle(r), remote);
            QVERIFY(s.article(remote)->filtered);
            QCOMPARE(s.insertRemoteArticle(calm), remote);
            QVERIFY(!s.article(remote)->filtered);
        }
    }
    void limitedRulesLeaveOtherArticlesAlone() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "Local"; const auto acc = rill::AccountFixture::insert(s, a);
        a.kind = "freshrss"; a.name = "R"; const auto other = rill::AccountFixture::insert(s, a);
        FolderRecord folder; folder.accountId = acc; folder.title = "Outer"; const auto outer = s.upsertFolder(folder);
        folder.title = "Inner"; folder.parentId = outer; const auto inner = s.upsertFolder(folder);
        const auto addFeed = [&](qint64 account, qint64 parent, const QString& name) {
            FeedRecord f; f.accountId = account; if (parent) f.folderId = parent;
            f.url = "https://" + name; f.title = name;
            const auto id = s.upsertFeed(f);
            s.upsertArticles(id, {item(name, "Advert", 1)}, 10);
            return id;
        };
        const auto top = addFeed(acc, 0, "top"), inOuter = addFeed(acc, outer, "outer"), inInner = addFeed(acc, inner, "inner"),
                   remote = addFeed(other, 0, "remote");
        const auto hidden = [&] {
            ViewSelector all; all.includeHidden = true;
            QSet<qint64> out;
            for (const auto& row : s.articles(all)) if (row.filtered) out << row.feedId;
            return out;
        };
        QCOMPARE(hidden(), QSet<qint64>{});
        const auto save = [&](qint64 account, qint64 parent, qint64 feed) {
            FilterRule rule; rule.pattern = "advert"; rule.accountId = account; rule.folderId = parent; rule.feedId = feed;
            const auto before = s.hiddenCount().value_or(-1);
            const auto preview = s.previewFilterRule(rule);
            const auto saved = s.saveFilterRule(rule);
            return s.hiddenCount() == before + preview.count ? saved.id : -1;     // the preview and the rule agree
        };
        auto id = save(0, 0, top);
        QCOMPARE(hidden(), QSet<qint64>{top});
        QVERIFY(s.removeFilterRule(id));
        id = save(acc, 0, 0);
        QCOMPARE(hidden(), (QSet<qint64>{top, inOuter, inInner}));
        QVERIFY(s.removeFilterRule(id));
        id = save(0, outer, 0);
        QVERIFY(id > 0);
        QCOMPARE(hidden(), (QSet<qint64>{inOuter, inInner}));
        // New articles follow the same limit.
        for (auto feed : {top, inInner}) s.upsertArticles(feed, {item("later", "Advert", 2)}, 20);
        for (const auto& row : s.articles({ViewKind::Feed, top})) QVERIFY(!row.filtered);
        QCOMPARE(s.articles({ViewKind::Feed, inInner}).size(), 0);

        // Moving a feed or a folder changes what the rule covers, in every way a move can happen.
        QSignalSpy articles(&s, &Store::articlesChanged);
        auto moved = *s.feed(top); moved.folderId = inner;
        QVERIFY(s.editFeedDetails(moved, true));
        QCOMPARE(hidden(), (QSet<qint64>{top, inOuter, inInner}));
        QCOMPARE(articles.count(), 1);
        moved = *s.feed(top); moved.folderId.reset();
        QVERIFY(s.updateFeed(moved));
        QCOMPARE(hidden(), (QSet<qint64>{inOuter, inInner}));
        QVERIFY(s.moveFolder(inner, std::nullopt));
        QCOMPARE(hidden(), QSet<qint64>{inOuter});
        QVERIFY(s.reorderSubscription({acc, {ViewKind::Folder, inner}, outer, {}}));
        QCOMPARE(hidden(), (QSet<qint64>{inOuter, inInner}));
        QVERIFY(s.reorderSubscription({acc, {ViewKind::Feed, inOuter}, 0, {}}));
        QCOMPARE(hidden(), QSet<qint64>{inInner});
        auto listed = *s.feed(inOuter); listed.folderId = outer;
        QCOMPARE(s.upsertFeed(listed), inOuter);
        QCOMPARE(hidden(), (QSet<qint64>{inOuter, inInner}));
        // Renaming moves nothing, so no article list has to reload.
        articles.clear();
        moved = *s.feed(top); moved.title = "Renamed";
        QVERIFY(s.updateFeed(moved));
        QCOMPARE(articles.count(), 0);

        // Removing what a rule is limited to removes the rule, and its articles that stay come back.
        QSignalSpy rules(&s, &Store::filterRulesChanged);
        QVERIFY(s.removeFolder(outer));
        QCOMPARE(hidden(), QSet<qint64>{});
        QVERIFY(s.filterRules().isEmpty());
        QCOMPARE(rules.count(), 1);
        QVERIFY(save(0, 0, inInner) > 0);
        QVERIFY(save(other, 0, 0) > 0);
        FilterRule both; both.pattern = "advert"; both.feedId = remote;
        QVERIFY(s.saveFilterRule(both).error.isEmpty());
        rules.clear();
        QVERIFY(s.removeFeed(inInner));
        QCOMPARE(rules.count(), 1);
        QCOMPARE(s.filterRules().size(), 2);
        QVERIFY(s.removeFeed(top));
        QCOMPARE(rules.count(), 1);                                        // no rule went with it
        QVERIFY(s.removeAccount(other));
        QCOMPARE(rules.count(), 2);
        QVERIFY(s.filterRules().isEmpty());
        FilterRule gone; gone.pattern = "x"; gone.feedId = remote;
        QVERIFY(s.saveFilterRule(gone).error.contains("was removed"));
    }
    void actingRulesRunOnceOnNewArticles() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        FilterRule read; read.pattern = "daily"; read.kind = FilterRule::Kind::Act; read.markRead = true;
        FilterRule star; star.pattern = "rust"; star.kind = FilterRule::Kind::Act; star.star = true;
        QVERIFY(s.saveFilterRule(read).error.isEmpty());
        QVERIFY(s.saveFilterRule(star).error.isEmpty());
        QVERIFY(!s.hasActiveFilters());                                    // neither hides
        const auto row = [&](const QString& guid) {
            ViewSelector all; all.includeHidden = true;
            for (const auto& a : s.articles(all)) if (a.guid == guid) return a;
            return ArticleRecord{};
        };
        const auto run = [&] { const auto done = s.runArrivalRules(f.acc); return done ? done->read.size() + done->starred.size() : -1; };

        // The first fetch of a feed is its backlog.
        QVERIFY(s.upsertArticles(f.feedA, {item("a1", "Daily Rust", 1)}, 10).ok);
        QVERIFY(!s.hasArrivedArticles(f.acc));
        QCOMPARE(run(), 0);
        QVERIFY(!row("a1").isRead && !row("a1").isStarred);
        // An empty first fetch ends the backlog too.
        QVERIFY(s.upsertArticles(f.feedB, {}, 10).ok);
        QVERIFY(s.upsertArticles(f.feedB, {item("b1", "Rust", 1)}, 20).ok);
        QCOMPARE(run(), 1);
        QVERIFY(row("b1").isStarred && !row("b1").isRead);

        // Every matching rule acts, on new articles only.
        QVERIFY(s.upsertArticles(f.feedA, {item("a1", "Daily Rust", 1), item("a2", "Daily Rust", 2), item("a3", "Garden", 3)}, 30).ok);
        QVERIFY(!row("a2").isRead);                                        // noted, not run yet
        QCOMPARE(run(), 2);
        QVERIFY(row("a2").isRead && row("a2").isStarred);
        QVERIFY(!row("a1").isRead && !row("a3").isRead && !row("a3").isStarred);
        QVERIFY(!s.hasArrivedArticles(f.acc));
        // Not again for a repeated refresh, a changed title or an article the user has changed since.
        s.setRead(row("a2").id, false);
        QVERIFY(s.upsertArticles(f.feedA, {item("a2", "Daily Rust again", 2), item("a3", "Daily Garden", 3)}, 40).ok);
        QCOMPARE(run(), 0);
        QVERIFY(!row("a2").isRead && !row("a3").isRead);
        // Nor for one that was deleted as old and is still in the feed.
        s.setRead(row("a3").id, true);
        QCOMPARE(s.prune(1, QDateTime::currentSecsSinceEpoch(), {f.acc}), 1);
        QVERIFY(s.upsertArticles(f.feedA, {item("a3", "Daily Garden", 3), item("a4", "Daily", 4)}, 50).ok);
        QCOMPARE(run(), 1);
        QVERIFY(!row("a3").id && row("a4").isRead);

        // Nor for one that left the feed after that and is published again.
        QVERIFY(s.upsertArticles(f.feedA, {item("a4", "Daily", 4)}, 52).ok);
        QVERIFY(s.upsertArticles(f.feedA, {item("a3", "Daily Garden", 3), item("a4", "Daily", 4)}, 54).ok);
        QCOMPARE(run(), 0);
        QVERIFY(row("a3").id && !row("a3").isRead);

        // A rule leaves alone what arrived before it, and one that is switched off does nothing.
        QVERIFY(s.upsertArticles(f.feedA, {item("a5", "Garden daily", 5)}, 60).ok);
        FilterRule late; late.pattern = "garden"; late.kind = FilterRule::Kind::Act; late.star = true;
        QVERIFY(s.saveFilterRule(late).error.isEmpty());
        QVERIFY(s.setFilterRuleEnabled(s.filterRules().first().id, false).isEmpty());
        QCOMPARE(run(), 0);
        QVERIFY(!row("a5").isRead && !row("a5").isStarred);
        QVERIFY(!s.hasArrivedArticles(f.acc));
    }
    // The address of a private feed may be its key. A link such as "#entry" is that address.
    void aRuleNeverSavesTheFeedsOwnAddress() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        FilterRule rule; rule.pattern = "rust"; rule.kind = FilterRule::Kind::Act; rule.saveLater = true;
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        auto feed = *s.feed(f.feedA);
        feed.url = "https://reader:secret@feed.example/foo?token=secret";
        feed.resolvedUrlHash = subscriptionHash(QUrl("https://cdn.example/foo?token=secret"));
        QVERIFY(s.saveValidatedFeed(feed, {}, 10));
        auto own = item("1", "Rust 1", 1), bare = item("2", "Rust 2", 2), route = item("3", "Rust 3", 3), moved = item("4", "Rust 4", 4),
             page = item("5", "Rust 5", 5);
        own.url = "https://reader:secret@feed.example/foo?token=secret#entry"; bare.url = "https://feed.example/foo?token=secret";
        route.url = "https://feed.example/foo?token=secret#!/entry"; moved.url = "https://cdn.example/foo?token=secret#entry";
        page.url = "https://reader:secret@feed.example/foo?page=5";
        QVERIFY(s.upsertArticles(f.feedA, {own, bare, route, moved, page}, 20).ok);
        const auto done = s.runArrivalRules(f.acc);
        QVERIFY(done);
        QStringList links;
        for (const auto& a : s.articles({ViewKind::Feed, f.readLaterFeed})) links << a.url;
        QVERIFY2(links.contains("https://feed.example/foo?page=5") && links.filter("secret").isEmpty(), qPrintable(links.join(' ')));
        QCOMPARE(done->saved, 1);
        // The rule finds what a person saved with a login, when an earlier version still stored that.
        const auto second = s.saveReadLater(f.readLaterFeed, "https://x/two", 34);
        QSqlQuery login(QSqlDatabase::database(QSqlDatabase::connectionNames().filter("rill_").first()));
        QVERIFY(login.exec("UPDATE articles SET guid = 'https://me:pw@x/two', url = 'https://me:pw@x/two' WHERE url = 'https://x/two'"));
        auto two = item("6", "Rust 6", 6);
        two.url = "https://me:pw@x/two#part";
        const auto count = s.articles({ViewKind::Feed, f.readLaterFeed}).size();
        QVERIFY(second && s.upsertArticles(f.feedA, {two}, 40).ok);
        QCOMPARE(s.runArrivalRules(f.acc)->saved, 0);
        QCOMPARE(s.articles({ViewKind::Feed, f.readLaterFeed}).size(), count);
    }
    // A page saved by hand is stored without the login in its address, which would sync. Saved again in any
    // spelling, it is the same article, also one that an earlier version stored with its login.
    void savesLinksWithoutTheirLogin() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const auto save = [&](const QString& given, qint64 when) {
            return s.saveReadLater(f.readLaterFeed, readLaterUrl(given).toString(), when, normalizeWebUrl(given).toString());
        };
        const auto all = [&] { return s.articles({ViewKind::Feed, f.readLaterFeed}).size(); };
        for (const QString& login : {"me:SECRET@", "me:SEC%2FRET%40%23@", "SECRET@", ":SECRET@"}) {
            const QString host = QString("https://%1x/").arg(login), page = QString::number(all());
            const auto id = save(host + page + "%7Cb?q=a@b#part", 10);
            QVERIFY(id);
            const auto a = *s.article(id);
            QCOMPARE(a.url, "https://x/" + page + "%7Cb?q=a@b");
            QCOMPARE(a.guid, a.url);
            QCOMPARE(a.title, a.url);
            QVERIFY2(!a.contentHtml.contains("SEC"), qPrintable(a.contentHtml));
            const auto count = all();
            QCOMPARE(save(host + page + "%7Cb?q=a@b", 11), id);
            QCOMPARE(save("https://x/" + page + "%7Cb?q=a@b#other", 12), id);
            QCOMPARE(save("https://other:pw@x/" + page + "%7Cb?q=a@b", 13), id);
            QCOMPARE(all(), count);
        }
        // Stored by an earlier version: it keeps its link, by which it may be synced, and all that hangs on it.
        const auto earlier = save("https://x/earlier", 20), section = save("https://x/section", 20);
        const auto restore = [&](qint64 id, const QString& url) {
            QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().filter("rill_").first()));
            q.prepare("UPDATE articles SET guid = ?, url = ? WHERE id = ?");
            for (const QVariant& v : {QVariant(url), QVariant(url), QVariant(id)}) q.addBindValue(v);
            return q.exec();
        };
        const QString stored = "https://me:SECRET@x/earlier", part = "https://me:SECRET@x/section#part";
        QVERIFY(restore(earlier, stored) && restore(section, part));
        s.setReadLaterContent(earlier, "Title", {}, "<p>Text</p>");
        const auto count = all();
        for (const QString& given : {"https://x/earlier", "https://x/earlier#part", "https://me:SECRET@x/earlier", "https://you:pw@x/earlier#part"}) {
            s.setRead(earlier, true);
            QCOMPARE(save(given, 30), earlier);
            const auto a = *s.article(earlier);
            QCOMPARE(a.url, stored);
            QCOMPARE(a.title, "Title");
            QVERIFY(!a.isRead && a.readerHtml.contains("Text"));
        }
        for (const QString& given : {part, QString("https://x/section#part")}) QCOMPARE(save(given, 31), section);
        QCOMPARE(all(), count);
        // One with its section and without a login.
        const auto plain = save("https://x/plain", 32);
        QVERIFY(restore(plain, "https://x/plain#part"));
        QCOMPARE(save("https://me:SECRET@x/plain#part", 33), plain);
        QCOMPARE(all(), count + 1);
        // The text of a page fetched with a login: links to its site lose it, others and the text stay.
        const QString body = "<p>me@x <a href=\"https://me:SEC%40&amp;RET@x/a\">a</a> <img src=\"https://SECRET@x:8080/b.png\" srcset=\"https://me:SECRET@x/c 1x, https://me:SECRET@x/d 2x\">"
                             "<a href=\"https://me:pw@x.example/e\">e</a> <a href=\"https://y/?u=https://x/@f\">f</a></p>";
        s.setReadLaterContent(plain, {}, {}, body);
        const QString clean = "<p>me@x <a href=\"https://x/a\">a</a> <img src=\"https://x:8080/b.png\" srcset=\"https://x/c 1x, https://x/d 2x\">"
                              "<a href=\"https://me:pw@x.example/e\">e</a> <a href=\"https://y/?u=https://x/@f\">f</a></p>";
        QCOMPARE(s.article(plain)->readerHtml, clean);
        QCOMPARE(s.article(plain)->contentHtml, clean);
        s.setReadLaterContent(earlier, {}, {}, body);          // its own address has one, which its images need
        QCOMPARE(s.article(earlier)->readerHtml, body);
        s.setReadLaterContent(earlier, {}, {}, "<p>Text</p>");
        // Another page, and an address with an @ elsewhere, are not that one.
        for (const QString& given : {"https://x/earlier/2", "https://x/@earlier", "http://x/earlier", "https://y/earlier"}) QVERIFY(save(given, 40) != earlier);
        QCOMPARE(all(), count + 5);
    }
    // Nor does an address that stands for a title bring its login along. The page gives the link a title.
    void aRuleSavesNoAddressAsTitle() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        FilterRule rule; rule.kind = FilterRule::Kind::Act; rule.saveLater = true; rule.feedId = f.feedA;
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        QVERIFY(s.upsertArticles(f.feedA, {}, 10).ok);
        const QString address = "https://reader:secret@x/post#part";
        auto bare = item("1", address, 1), about = item("2", "https://x is down", 2), at = item("3", "https://x/ is down", 3);
        auto pipe = item("4", " https://reader:secret@x/a|b ", 4), space = item("5", "https://reader:secret@x/a b", 5);
        bare.url = address; about.url = "https://x/down"; at.url = "https://x/at"; pipe.url = "https://reader:secret@x/a%7Cb"; space.url = "https://reader:secret@x/a%20b#part";
        auto blank = item("6", "  ", 6);
        blank.url = "https://x/blank";
        QVERIFY(s.upsertArticles(f.feedA, {bare, about, at, pipe, space, blank}, 20).ok);
        QCOMPARE(s.runArrivalRules(f.acc)->saved, 6);
        for (const auto& a : s.articles({ViewKind::ReadLater})) QVERIFY2(!a.title.contains("secret"), qPrintable(a.title));
        const auto title = [&](const QString& url) {
            for (const auto& a : s.articles({ViewKind::ReadLater})) if (a.url == url) return qMakePair(a.id, a.title);
            return qMakePair(qint64(0), QString());
        };
        QCOMPARE(title("https://x/post").second, "https://x/post");
        QCOMPARE(title("https://x/down").second, "https://x is down");
        QCOMPARE(title("https://x/at").second, "https://x/ is down");
        QCOMPARE(title("https://x/blank").second, "https://x/blank");
        s.setReadLaterContent(title("https://x/post").first, "The page's title", {}, "<p>Text</p>");
        QCOMPARE(title("https://x/post").second, "The page's title");
    }
    void rulesSaveNewArticlesToReadLater() {
        QTemporaryDir dir;
        const auto path = dir.filePath("rules.db");
        const auto wanted = [](const Store& s, std::optional<qint64> id = {}) {
            std::optional<Store::ArrivedPage> page;
            const bool read = s.readLaterArrivedPage(page, [](const auto&) { return true; }, id);
            return read && page ? page->url : QString();
        };
        const auto saved = [](const Store& s) {
            QHash<QString, ArticleRecord> out;
            for (const auto& a : s.articles({ViewKind::ReadLater})) out.insert(a.url, *s.article(a.id));
            return out;
        };
        qint64 acc = 0;
        {
            Store s; QVERIFY(s.open(path));
            const auto f = makeFixture(&s);
            acc = f.acc;
            // Saved by hand, read since, with a text and all a person can add to it.
            const auto mine = s.saveReadLater(f.readLaterFeed, "https://x/mine", 5);
            s.setReadLaterContent(mine, "My title", {}, "<p>My text</p>");
            QVERIFY(s.tagArticle(mine, "keep").ok());
            HighlightRecord h; h.articleId = mine; h.quote = "text"; h.end = 4; h.note = "note"; h.textHash = "x";
            QVERIFY(s.addHighlight(h, 5));
            s.setRead(mine, true);
            FilterRule rule; rule.pattern = "rust"; rule.kind = FilterRule::Kind::Act; rule.saveLater = true;
            rule.id = s.saveFilterRule(rule).id;
            QCOMPARE(s.filterRules(), QList<FilterRule>{rule});
            FilterRule hide; hide.pattern = "daily";
            QVERIFY(s.saveFilterRule(hide).error.isEmpty());
            QVERIFY(s.upsertArticles(f.feedA, {item("old", "Rust backlog", 1)}, 10).ok);
            QVERIFY(s.upsertArticles(f.feedB, {}, 10).ok);
            auto section = item("b1", "Rust elsewhere", 2), again = item("a5", "Rust again", 2), none = item("a2", "Rust without an address", 3),
                 strange = item("a3", "Rust at a strange address", 3), hidden = item("a4", "Daily Rust", 4), kept = item("mine", "Rust kept", 5);
            section.url = "https://x/page#part"; section.author = "Ada"; again.url = "https://x/page";
            again.url = "https://reader:secret@x/page"; none.url.clear(); strange.url = "javascript:alert(1)"; kept.url = "https://x/mine#top";
            QVERIFY(s.upsertArticles(f.feedA, {none, strange, hidden, kept, item("a6", "Garden", 6)}, 20).ok);
            QVERIFY(s.upsertArticles(f.feedB, {section, again}, 20).ok);
            QSignalSpy changed(&s, &Store::articlesChanged);
            const auto done = s.runArrivalRules(f.acc);
            QVERIFY(done);
            QCOMPARE(done->saved, 2);                                      // one page is one link, and hiding does not stop it
            QVERIFY(done->read.isEmpty() && done->starred.isEmpty());
            QVERIFY(changed.count() > 0);
            QVERIFY(!s.hasArrivedArticles(f.acc));
            const auto links = saved(s);
            QCOMPARE(QSet<QString>(links.keyBegin(), links.keyEnd()), (QSet<QString>{"https://x/mine", "https://x/page", "https://x/a4"}));
            QCOMPARE(links["https://x/page"].title, "Rust elsewhere");
            QCOMPARE(links["https://x/page"].author, "Ada");
            QVERIFY(!links["https://x/page"].isRead && links["https://x/page"].readerHtml.isEmpty());
            const auto same = links["https://x/mine"];
            QVERIFY(same.id == mine && same.isRead && same.publishedAt == 5 && same.title == "My title" && same.readerHtml.contains("My text"));
            QCOMPARE(s.articleTags(mine)->size(), 1);
            QCOMPARE(s.highlights(mine)->value(0).note, "note");
            QCOMPARE(wanted(s, mine), QString());
            QCOMPARE(s.runArrivalRules(f.acc)->saved, 0);                  // once
            // Deleted by the person: no later refresh brings it back.
            QVERIFY(s.removeSavedItem(links["https://x/a4"].id));
            QVERIFY(s.upsertArticles(f.feedA, {hidden, kept}, 30).ok);
            QCOMPARE(s.runArrivalRules(f.acc)->saved, 0);
        }
        // Rill quit before the page was fetched.
        Store s; QVERIFY(s.open(path));
        QCOMPARE(saved(s).size(), 2);
        QCOMPARE(wanted(s), "https://x/page");
        s.setReadLaterContent(saved(s)["https://x/page"].id, "The website's title", {}, "<p>Text</p>");
        QCOMPARE(saved(s)["https://x/page"].title, "Rust elsewhere");
        QCOMPARE(wanted(s), QString());
        // A link that cannot be stored leaves the match for the next refresh, and nothing half done.
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().first()));
        QVERIFY(q.exec("CREATE TRIGGER reject_save BEFORE INSERT ON saved_items BEGIN SELECT RAISE(ABORT,'stop'); END"));
        const auto feed = s.feeds(acc).first().id;
        FilterRule star; star.pattern = "rust"; star.kind = FilterRule::Kind::Act; star.star = true;
        QVERIFY(s.saveFilterRule(star).error.isEmpty());
        QVERIFY(s.upsertArticles(feed, {item("a7", "Rust late", 7)}, 40).ok);
        QVERIFY(!s.runArrivalRules(acc));
        QVERIFY(s.articles({ViewKind::All, 0, 0, ViewFilter::Starred}).isEmpty());
        QCOMPARE(saved(s).size(), 2);
        QVERIFY(q.exec("DROP TRIGGER reject_save"));
        QCOMPARE(s.runArrivalRules(acc)->saved, 1);
        QCOMPARE(s.articles({ViewKind::All, 0, 0, ViewFilter::Starred}).size(), 1);
        QCOMPARE(wanted(s), "https://x/a7");
    }
    void rulesNameTheArticlesToAnnounce() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        FilterRule rule; rule.pattern = "rust"; rule.kind = FilterRule::Kind::Act; rule.notify = true;
        rule.id = s.saveFilterRule(rule).id;
        QCOMPARE(s.filterRules(), QList<FilterRule>{rule});
        FilterRule both = rule; both.id = 0; both.pattern = "news"; both.markRead = true;
        QVERIFY(s.saveFilterRule(both).error.isEmpty());
        QVERIFY(s.upsertArticles(f.feedA, {item("old", "Rust backlog", 1)}, 10).ok);
        QVERIFY(s.upsertArticles(f.feedA, {item("a1", "Rust news", 2), item("a2", "Garden", 3), item("a3", "Rust", 4)}, 20).ok);
        const auto done = s.runArrivalRules(f.acc);
        QVERIFY(done);
        QStringList titles;
        for (const auto& notice : done->notify) titles << s.article(notice.article)->title;
        QCOMPARE(titles, (QStringList{"Rust news", "Rust"}));              // each once, whatever else is done with it
        QCOMPARE(done->read.size(), 1);
        QVERIFY(s.runArrivalRules(f.acc)->notify.isEmpty());
        // A rule that only hides cannot announce.
        rule.kind = FilterRule::Kind::Hide;
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        QVERIFY(!s.filterRules().first().notify);
        // An action switched off before the rules run counts, as with the others.
        QVERIFY(s.upsertArticles(f.feedA, {item("a4", "More news", 5)}, 30).ok);
        both.id = s.filterRules().last().id; both.notify = false;
        QVERIFY(s.saveFilterRule(both).error.isEmpty());
        const auto later = s.runArrivalRules(f.acc);
        QVERIFY(later && later->notify.isEmpty());
        QCOMPARE(later->read.size(), 1);
    }
    void versionElevenLibrariesGetRulesThatNotify() {
        QTemporaryDir dir;
        const auto path = dir.filePath("v11.db");
        FilterRule save; save.pattern = "rust"; save.kind = FilterRule::Kind::Act; save.saveLater = true;
        {
            Store s; QVERIFY(s.open(path));
            makeFixture(&s);
            save.id = s.saveFilterRule(save).id;
        }
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("v11"); });
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "v11");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(dropRuleNotices(q));
            Store snapshot; QString error;                                 // what the query commands do
            QVERIFY2(snapshot.openSnapshot(path, &error), qPrintable(error));
        }
        Store s; QVERIFY(s.open(path));
        QCOMPARE(s.schemaVersion(), schema::kVersion);
        QCOMPARE(s.filterRules(), QList<FilterRule>{save});
    }
    void versionTenLibrariesGetRulesThatSave() {
        QTemporaryDir dir;
        const auto path = dir.filePath("v10.db");
        FilterRule star; star.pattern = "rust"; star.kind = FilterRule::Kind::Act; star.star = true;
        {
            Store s; QVERIFY(s.open(path));
            const auto f = makeFixture(&s);
            QVERIFY(s.saveReadLater(f.readLaterFeed, "https://x/mine", 5));
            star.id = s.saveFilterRule(star).id;
        }
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("v10"); });
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "v10");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(dropRuleSaves(q));
            Store snapshot; QString error;                                 // what the query commands do
            QVERIFY2(snapshot.openSnapshot(path, &error), qPrintable(error));
            QCOMPARE(snapshot.articles({ViewKind::ReadLater}).size(), 1);
        }
        Store s; QVERIFY(s.open(path));
        QCOMPARE(s.schemaVersion(), schema::kVersion);
        QCOMPARE(s.filterRules(), QList<FilterRule>{star});
        std::optional<Store::ArrivedPage> page;                            // what was saved by hand stays as it was
        QVERIFY(s.readLaterArrivedPage(page, [](const auto&) { return true; }) && !page);
    }
    void rulesDecideWhenAnArticleArrives() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const auto act = [&](const QString& pattern, qint64 folder) {
            FilterRule r; r.pattern = pattern; r.kind = FilterRule::Kind::Act; r.star = true; r.folderId = folder;
            return s.saveFilterRule(r).id;
        };
        const auto inFolder = act({}, f.folder), word = act("rust", 0), dropped = act("garden", 0), edited = act("tips", 0);
        QVERIFY(inFolder && word && dropped && edited);
        auto feed = *s.feed(f.feedB);
        QVERIFY(!feed.folderId);
        QVERIFY(s.upsertArticles(f.feedB, {}, 10).ok);
        QVERIFY(s.upsertArticles(f.feedB, {item("b1", "Plain", 1), item("b2", "Rust", 2), item("b3", "Garden", 3), item("b4", "Tips", 4)}, 20).ok);
        // Before the rules can act, the feed moves, the publisher edits and the user changes rules.
        feed.folderId = f.folder;
        QVERIFY(s.editFeedDetails(feed, true));
        QVERIFY(s.upsertArticles(f.feedB, {item("b1", "Rust now", 1), item("b2", "Plain now", 2)}, 30).ok);
        QVERIFY(s.removeFilterRule(dropped));
        FilterRule other; other.id = edited; other.pattern = "else"; other.kind = FilterRule::Kind::Act; other.star = true;
        QVERIFY(s.saveFilterRule(other).error.isEmpty());
        QVERIFY(s.runArrivalRules(f.acc));
        const auto starred = s.articles({ViewKind::All, 0, 0, ViewFilter::Starred});
        QCOMPARE(starred.size(), 1);
        QCOMPARE(starred.first().guid, "b2");
        QVERIFY(s.upsertArticles(f.feedB, {item("b5", "Plain", 5)}, 40).ok);   // the next one is in the folder
        QCOMPARE(s.runArrivalRules(f.acc)->starred.size(), 1);
    }
    void aMoveAndItsHiddenArticlesCommitTogether() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        QVERIFY(s.upsertArticles(f.feedB, {item("b1", "Advert", 1)}, 10).ok);
        FilterRule rule; rule.pattern = "advert"; rule.folderId = f.folder;
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().first()));
        QVERIFY(q.exec("CREATE TRIGGER reject_hide BEFORE UPDATE OF filtered ON articles BEGIN SELECT RAISE(ABORT,'stop'); END"));
        FolderRecord outside; outside.accountId = f.acc; outside.title = "Outside";
        const auto other = s.upsertFolder(outside);
        auto feed = *s.feed(f.feedB); feed.folderId = f.folder;
        QSignalSpy feeds(&s, &Store::feedsChanged);
        QVERIFY(!s.editFeedDetails(feed, true));
        QVERIFY(!s.updateFeed(feed));
        QCOMPARE(s.upsertFeed(feed), 0);
        QVERIFY(!s.feed(f.feedB)->folderId);
        auto elsewhere = *s.feed(f.feedB); elsewhere.folderId = other;
        QVERIFY(s.editFeedDetails(elsewhere, true));                       // hides nothing, so nothing fails
        QVERIFY(!s.moveFolder(other, f.folder));
        QVERIFY(!s.folder(other)->parentId);
        QCOMPARE(feeds.count(), 1);
        QVERIFY(q.exec("DROP TRIGGER reject_hide"));
        QVERIFY(s.moveFolder(other, f.folder));
        QVERIFY(s.articles({ViewKind::Feed, f.feedB}).isEmpty());
    }
    void anotherPublisherBringsABacklog() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        FilterRule star; star.kind = FilterRule::Kind::Act; star.star = true; star.feedId = f.feedA;   // everything new in the feed
        QVERIFY(s.saveFilterRule(star).error.isEmpty());
        const auto starred = [&] { return s.articles({ViewKind::All, 0, 0, ViewFilter::Starred}).size(); };
        QVERIFY(s.upsertArticles(f.feedA, {item("a1", "One", 1)}, 10).ok);
        auto feed = *s.feed(f.feedA); feed.url = "https://other/feed";
        QVERIFY(s.updateFeed(feed));
        // Its own repeated entry does not make it the publisher of what was here.
        QVERIFY(s.upsertArticles(f.feedA, {item("x1", "Two", 2), item("x1", "Two", 2), item("x2", "Three", 3)}, 20).ok);
        QVERIFY(s.runArrivalRules(f.acc));
        QCOMPARE(starred(), 0);
        QVERIFY(s.upsertArticles(f.feedA, {item("x3", "Four", 4)}, 30).ok);
        QVERIFY(s.runArrivalRules(f.acc));
        QCOMPARE(starred(), 1);
        // The same publisher at a new address: what is new is new.
        feed = *s.feed(f.feedA); feed.url = "https://moved/feed";
        QVERIFY(s.saveValidatedFeed(feed, {item("x4", "Five", 5), item("x3", "Four", 4)}, 40));
        QCOMPARE(starred(), 2);
        QVERIFY(!s.hasArrivedArticles(f.acc));
        // Also when nothing it serves is known: the verified destination says it is the same.
        feed = *s.feed(f.feedA); feed.resolvedUrlHash = "destination";
        QVERIFY(s.updateFeed(feed));
        QVERIFY(s.upsertArticles(f.feedA, {item("x4", "Five", 5)}, 50).ok);
        feed = *s.feed(f.feedA); feed.url = "https://alias/feed";
        QVERIFY(s.saveValidatedFeed(feed, {item("x5", "Six", 6)}, 60));
        QCOMPARE(starred(), 3);
    }
    void aMovedPublisherDoesNotRepeatActions() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        FilterRule rule; rule.kind = FilterRule::Kind::Act; rule.star = true; rule.feedId = f.feedA;
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        const auto starred = [&] {
            const auto done = s.runArrivalRules(f.acc);
            if (!done) return qsizetype(-1);
            for (auto id : done->starred) s.setStarred(id, false);
            return done->starred.size();
        };
        const auto prune = [&](const QString& guid) {
            for (const auto& a : s.articles({ViewKind::Feed, f.feedA})) if (a.guid == guid) s.setRead(a.id, true);
            return s.prune(1, QDateTime::currentSecsSinceEpoch(), {f.acc});
        };
        QVERIFY(s.upsertArticles(f.feedA, {item("a1", "One", 1)}, 10).ok);
        QVERIFY(s.upsertArticles(f.feedA, {item("a1", "One", 1), item("a2", "Two", 2), item("a3", "Three", 3)}, 20).ok);
        QCOMPARE(starred(), 2);
        QCOMPARE(prune("a2"), 1);
        auto feed = *s.feed(f.feedA); feed.url = "https://moved/feed";
        QVERIFY(s.updateFeed(feed));
        // a1 shows that it is the same publisher, so a2 is not new. Nor is a3, deleted only after the move.
        QVERIFY(s.upsertArticles(f.feedA, {item("a2", "Two", 2), item("a1", "One", 1)}, 30).ok);
        QCOMPARE(starred(), 0);
        QCOMPARE(prune("a3"), 1);
        QVERIFY(s.upsertArticles(f.feedA, {item("a1", "One", 1), item("a3", "Three", 3), item("a4", "Four", 4), item("a5", "Five", 5)}, 40).ok);
        QCOMPARE(starred(), 2);
        // Two moves: each time another article shows that the publisher is still the same.
        QCOMPARE(prune("a5"), 1);
        feed = *s.feed(f.feedA); feed.url = "https://moved/twice";
        QVERIFY(s.updateFeed(feed));
        QVERIFY(s.upsertArticles(f.feedA, {item("a1", "One", 1)}, 50).ok);
        QCOMPARE(starred(), 0);
        feed = *s.feed(f.feedA); feed.url = "https://moved/again";
        QVERIFY(s.updateFeed(feed));
        QVERIFY(s.upsertArticles(f.feedA, {item("a4", "Four", 4), item("a5", "Five", 5), item("a6", "Six", 6)}, 60).ok);
        QCOMPARE(starred(), 1);
        // A deleted article shows it as well as one that is still stored.
        for (const auto& a : s.articles({ViewKind::Feed, f.feedA})) s.setRead(a.id, true);
        QVERIFY(s.prune(1, QDateTime::currentSecsSinceEpoch(), {f.acc}) > 0);
        QVERIFY(s.articles({ViewKind::Feed, f.feedA}).isEmpty());
        feed = *s.feed(f.feedA); feed.url = "https://moved/finally";
        QVERIFY(s.updateFeed(feed));
        QVERIFY(s.upsertArticles(f.feedA, {item("a6", "Six", 6), item("a7", "Seven", 7)}, 70).ok);
        QCOMPARE(starred(), 1);
        QVERIFY(s.upsertArticles(f.feedA, {item("a4", "Four", 4), item("a7", "Seven", 7)}, 80).ok);
        QCOMPARE(starred(), 0);
    }
    void aRepeatedGuidThatBecomesUniqueIsNotNew() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        FilterRule rule; rule.kind = FilterRule::Kind::Act; rule.star = true; rule.feedId = f.feedA;
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        const auto entry = [](const char* title, int day) {
            return QString("<item><guid>same</guid><title>%1</title><link>https://x/%1</link>"
                           "<pubDate>0%2 Jan 2026 10:00:00 GMT</pubDate></item>").arg(title).arg(day);
        };
        const auto fetch = [&](const QString& entries, qint64 at) {
            const auto parsed = FeedParser::parse(("<rss version=\"2.0\"><channel><title>F</title>" + entries + "</channel></rss>").toUtf8(), QUrl("https://x/feed"));
            return parsed.ok ? s.upsertArticles(f.feedA, parsed.feed.items, at).inserted : -1;
        };
        QCOMPARE(fetch(entry("one", 1) + entry("two", 2), 10), 2);
        QCOMPARE(fetch(entry("two", 2), 20), 0);
        QVERIFY(!s.hasArrivedArticles(f.acc));
        // Also when it was deleted as old in between.
        for (const auto& a : s.articles({ViewKind::Feed, f.feedA})) s.setRead(a.id, true);
        QCOMPARE(s.prune(1, QDateTime::currentSecsSinceEpoch(), {f.acc}), 2);
        QCOMPARE(fetch(entry("two", 2), 30), 0);
        QCOMPARE(fetch(entry("three", 3), 40), 1);
    }
    void rulesActOnceWhenAFeedRepeatsGuids() {
        const auto entry = [](const char* title, int day, const char* link) {
            return QString("<item><guid>same</guid><title>%1</title><link>https://x/%3</link>"
                           "<pubDate>0%2 Jan 2026 10:00:00 GMT</pubDate></item>").arg(title).arg(day).arg(link);
        };
        const QString moved = "<!-- another address -->";
        const auto run = [&](const QList<std::pair<QString, int>>& fetches, int pruneAfter, int pause = 10) {
            Store s;
            if (!s.open(":memory:")) return false;
            const auto f = makeFixture(&s);
            const auto now = QDateTime::currentSecsSinceEpoch();
            FilterRule rule; rule.kind = FilterRule::Kind::Act; rule.star = true; rule.feedId = f.feedA;
            if (!s.saveFilterRule(rule).error.isEmpty() || !s.upsertArticles(f.feedA, {}, 1).ok) return false;
            for (int i = 0; i < fetches.size(); ++i) {
                if (fetches[i].first.startsWith(moved)) {
                    auto feed = *s.feed(f.feedA); feed.url += "/moved";
                    if (!s.updateFeed(feed)) return false;
                }
                const auto parsed = FeedParser::parse(("<rss version=\"2.0\"><channel><title>F</title>" + fetches[i].first + "</channel></rss>").toUtf8(), QUrl("https://x/feed"));
                if (!parsed.ok || !s.upsertArticles(f.feedA, parsed.feed.items, now + pause * (i + 1)).ok) return false;
                const auto done = s.runArrivalRules(f.acc);
                if (!done || done->starred.size() != fetches[i].second) {
                    qWarning() << "fetch" << i << "starred" << (done ? done->starred.size() : -1);
                    return false;
                }
                for (auto id : done->starred) { s.setStarred(id, false); if (i == pruneAfter) s.setRead(id, true); }
                if (i == pruneAfter && s.prune(1, now, {f.acc}) != done->starred.size()) return false;
            }
            return true;
        };
        const auto one = entry("One", 1, "1"), two = entry("Two", 2, "2"), three = entry("Three", 3, "3").replace("same", "own");
        // Deleted while repeated, gone from the feed, then back on its own.
        QVERIFY(run({{one + two, 2}, {three, 1}, {two, 0}}, 0));
        // Deleted while unique, then listed with a new one of the same identifier.
        QVERIFY(run({{one, 1}, {one + two, 1}}, 0));
        // A corrected title, next to an entry with the same link and day that is new.
        QVERIFY(run({{one + two, 2}, {one + entry("Two corrected", 2, "2"), 0}}, -1));
        QVERIFY(run({{one + two, 2}, {one + two + entry("Other", 2, "2"), 1}}, -1));
        const auto corrected = entry("Two corrected", 2, "2");
        QVERIFY(run({{one + two, 2}, {corrected, 0}}, -1));
        QVERIFY(run({{one + two, 2}, {one + corrected, 0}}, 0));
        QVERIFY(run({{one + two, 2}, {one + corrected, 0}}, 0, 0));          // all in the second of the deletion
        const auto unlinked = [](QString text) { return text.remove(QRegularExpression("<link>.*?</link>")); };
        QVERIFY(run({{unlinked(one + two), 2}, {unlinked(one + corrected), 0}}, -1));
        // A batch that shares one time: the deleted entry does not stand for the new one.
        QVERIFY(run({{one, 1}, {one + entry("Two", 1, "2"), 1}}, 0));
        // At another address, any of these still shows the same publisher: only what is new acts.
        for (int pruneAfter : {-1, 0}) {
            QVERIFY(run({{one, 1}, {moved + one + two, 1}}, pruneAfter));
            QVERIFY(run({{one + two, 2}, {moved + corrected + three, 1}}, pruneAfter));
            QVERIFY(run({{unlinked(three), 1}, {moved + unlinked(three).replace("Three", "Corrected") + two, 1}}, pruneAfter));
        }
        QVERIFY(run({{one, 1}, {moved + three, 0}}, -1));
    }
    void aNewServerArticleAndItsRulesAreStoredTogether() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "R"; const auto acc = rill::AccountFixture::insert(s, a);
        FeedRecord feed; feed.accountId = acc; feed.url = "https://r/feed"; feed.title = "R"; feed.remoteId = "feed/1";
        ArticleRecord r; r.feedId = s.upsertFeed(feed); r.remoteId = r.guid = "1"; r.title = "New"; r.publishedAt = r.fetchedAt = 1;
        QVERIFY(s.setAccountSyncResult(acc, 1, {}));
        FilterRule rule; rule.kind = FilterRule::Kind::Act; rule.star = true; rule.feedId = r.feedId;
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().first()));
        QVERIFY(q.exec("CREATE TRIGGER reject_match BEFORE INSERT ON rule_matches BEGIN SELECT RAISE(ABORT,'stop'); END"));
        QCOMPARE(s.insertRemoteArticle(r), 0);
        QVERIFY(!s.articleByRemoteId(acc, "1"));
        QVERIFY(q.exec("DROP TRIGGER reject_match"));
        QVERIFY(s.insertRemoteArticle(r));
        QCOMPARE(s.runArrivalRules(acc)->starred.size(), 1);
    }
    void removedAccountsReportTheirRulesOnCommit() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        FilterRule rule; rule.pattern = "x"; rule.accountId = f.acc;
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        QSignalSpy changed(&s, &Store::filterRulesChanged);
        QVERIFY(s.beginBulk());
        QVERIFY(s.removeAccount(f.acc));
        QVERIFY(!s.endBulk(false));
        QCOMPARE(changed.count(), 0);
        QCOMPARE(s.filterRules().size(), 1);
        QVERIFY(s.removeAccount(f.acc));
        QCOMPARE(changed.count(), 1);
        QVERIFY(s.filterRules().isEmpty());
    }
    void starredByARuleStaysVisible() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        FilterRule hide; hide.pattern = "crypto";
        FilterRule star; star.pattern = "rust"; star.kind = FilterRule::Kind::Act; star.star = true;
        QVERIFY(s.saveFilterRule(hide).error.isEmpty());
        QVERIFY(s.saveFilterRule(star).error.isEmpty());
        QVERIFY(s.upsertArticles(f.feedA, {}, 10).ok);
        QVERIFY(s.upsertArticles(f.feedA, {item("a1", "Crypto in Rust", 1), item("a2", "Crypto", 2)}, 20).ok);
        QCOMPARE(s.articles({ViewKind::Feed, f.feedA}).size(), 0);
        QVERIFY(s.runArrivalRules(f.acc));
        const auto shown = s.articles({ViewKind::Feed, f.feedA});
        QCOMPARE(shown.size(), 1);
        QCOMPARE(shown.first().guid, "a1");
    }
    void slowActingAndTextRulesAreRefused() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        QList<ParsedItem> items;
        // In a long unbroken word this ordinary pattern reads the rest of it from every letter, which
        // takes tens of milliseconds. The scan must give up long before the usual hundred articles.
        for (int i = 0; i < 300; ++i) items << item(QString::number(i), "T", 1, "<p>" + QString(12000, 'a') + "</p>");
        QVERIFY(s.upsertArticles(f.feedA, items, 10).ok);
        FilterRule rule; rule.pattern = "(\\w+ )?zebra"; rule.regex = true;
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());                   // titles and summaries are short
        QVERIFY(s.removeFilterRule(s.filterRules().first().id));
        rule.text = true;
        QElapsedTimer timer; timer.start();
        QVERIFY(s.previewFilterRule(rule).error.contains("too slow"));
        QVERIFY(s.saveFilterRule(rule).error.contains("too slow"));
        rule.kind = FilterRule::Kind::Act; rule.markRead = true;
        QVERIFY(s.saveFilterRule(rule).error.contains("too slow"));
        QVERIFY2(timer.elapsed() < 6000, qPrintable(QString::number(timer.elapsed())));
        // Another rule that already hides every article does not excuse a slow one.
        FilterRule all; all.pattern = "t";
        QVERIFY(s.saveFilterRule(all).error.isEmpty());
        rule.kind = FilterRule::Kind::Hide;
        QVERIFY(s.saveFilterRule(rule).error.contains("too slow"));
        QVERIFY(s.removeFilterRule(s.filterRules().first().id));
        rule.kind = FilterRule::Kind::Act;
        rule.enabled = false;
        const auto off = s.saveFilterRule(rule);
        QVERIFY(off.error.isEmpty());
        QVERIFY(s.setFilterRuleEnabled(off.id, true).contains("too slow"));
        QVERIFY(!s.filterRules().first().enabled);
    }

    // ---- Read Later tags ----------------------------------------------------

    void savedItemsUpgradeRollsBackAndRetries() {
        QTemporaryDir dir;
        const auto path = dir.filePath("v5.db");
        qint64 first = 0, second = 0, feedArticle = 0, count = 0;
        {
            Store s; QVERIFY(s.open(path));
            const auto f = makeFixture(&s);
            first = s.saveReadLater(f.readLaterFeed, "https://saved.example/one", 100);
            second = s.saveReadLater(f.readLaterFeed, "https://saved.example/two", 200);
            s.setReadLaterContent(second, "Two", {}, "<p>Second</p>");
            s.setStarred(second, true);
            s.upsertArticles(f.feedA, {item("g1", "Feed news", 1)}, 10);
            for (const auto& a : s.articles({ViewKind::All})) if (a.feedId == f.feedA) feedArticle = a.id;
            count = s.articles({ViewKind::All}).size();
        }
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("v5"); });
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "v5");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            // The v5 library as master left it.
            QVERIFY(dropRuleActions(q));                                 // version 10
            QVERIFY(dropReadLaterSync(q));                               // version 8
            QVERIFY(q.exec("DROP TABLE highlights"));
            QVERIFY(q.exec("DROP TABLE saved_item_tags"));
            QVERIFY(q.exec("DROP TABLE tags"));
            QVERIFY(q.exec("DROP TABLE saved_items"));
            QVERIFY(q.exec("UPDATE schema_version SET version=5"));
            QVERIFY(q.exec("CREATE TRIGGER reject_v6 BEFORE UPDATE ON schema_version BEGIN SELECT RAISE(ABORT,'stop'); END"));
            {
                Store failed; QString error;
                QVERIFY(!failed.open(path, &error));
                QVERIFY(!error.isEmpty());
            }
            QVERIFY(q.exec("SELECT version FROM schema_version"));
            QVERIFY(q.next()); QCOMPARE(q.value(0).toInt(), 5);
            q.finish();
            QVERIFY(!q.exec("SELECT uid FROM saved_items"));              // nothing half-applied
            QVERIFY(!q.exec("SELECT id FROM tags"));
            {
                // The read-only commands still read a version 5 library: tags are not part of them.
                Store snapshot; QString error;
                QVERIFY2(snapshot.openSnapshot(path, &error), qPrintable(error));
                QCOMPARE(snapshot.articles({ViewKind::ReadLater}).size(), 2);
            }
            QVERIFY(q.exec("DROP TRIGGER reject_v6"));
            db.close();
        }
        QString firstUid, secondUid;
        {
            Store s; QVERIFY(s.open(path));
            QCOMPARE(s.schemaVersion(), schema::kVersion);
            QCOMPARE(s.articles({ViewKind::All}).size(), count);         // no article lost or added
            firstUid = s.savedItemUid(first).value_or(QString());
            secondUid = s.savedItemUid(second).value_or(QString());
            static const QRegularExpression hex("^[0-9a-f]{32}$");
            QVERIFY2(hex.match(firstUid).hasMatch(), qPrintable(firstUid));
            QVERIFY(hex.match(secondUid).hasMatch());
            QVERIFY(firstUid != secondUid);
            QCOMPARE(s.savedItemUid(feedArticle), std::optional<QString>(QString()));   // only saves get an item
            QVERIFY(s.article(second)->isStarred);
            QCOMPARE(s.article(second)->title, "Two");
            QVERIFY(s.tagArticle(first, "Later").ok());
            // Re-saving a migrated link keeps its row, its item and its tags.
            const auto rl = s.feeds(s.accountByKind("readlater")->id).first().id;
            QCOMPARE(s.saveReadLater(rl, "https://saved.example/one", 900), first);
            QCOMPARE(s.savedItemUid(first).value_or(QString()), firstUid);
        }
        Store reopened; QVERIFY(reopened.open(path));
        QCOMPARE(reopened.savedItemUid(first).value_or(QString()), firstUid);
        QCOMPARE(reopened.savedItemUid(second).value_or(QString()), secondUid);
        QCOMPARE(reopened.articleTags(first)->size(), 1);
        Store snapshot; QString error;
        QVERIFY2(snapshot.openSnapshot(path, &error), qPrintable(error));
        QCOMPARE(snapshot.articles({ViewKind::ReadLater}).size(), 2);
    }

    // ---- highlights (RILL-55) -------------------------------------------------------

    static HighlightRecord anchorOf(qint64 articleId, const QString& quote, qint64 start) {
        HighlightRecord h;
        h.articleId = articleId; h.quote = quote; h.start = start; h.end = start + quote.size();
        h.prefix = "before "; h.suffix = " after"; h.textHash = "hash";
        return h;
    }
    void highlightsUpgradeRollsBackAndRetries() {
        QTemporaryDir dir;
        const auto path = dir.filePath("v6.db");
        qint64 saved = 0;
        QString uid;
        {
            Store s; QVERIFY(s.open(path));
            const auto f = makeFixture(&s);
            saved = s.saveReadLater(f.readLaterFeed, "https://saved.example/one", 100);
            QVERIFY(s.tagArticle(saved, "Kept").ok());
            uid = s.savedItemUid(saved).value_or(QString());
        }
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("v6"); });
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "v6");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            // The v6 library as master left it.
            QVERIFY(dropRuleActions(q));                                 // version 10
            QVERIFY(dropReadLaterSync(q));                               // version 8
            QVERIFY(q.exec("DROP TABLE highlights"));
            QVERIFY(q.exec("UPDATE schema_version SET version=6"));
            QVERIFY(q.exec("CREATE TRIGGER reject_v7 BEFORE UPDATE ON schema_version BEGIN SELECT RAISE(ABORT,'stop'); END"));
            {
                Store failed; QString error;
                QVERIFY(!failed.open(path, &error));
                QVERIFY(!error.isEmpty());
            }
            QVERIFY(q.exec("SELECT version FROM schema_version"));
            QVERIFY(q.next()); QCOMPARE(q.value(0).toInt(), 6);
            q.finish();
            QVERIFY(!q.exec("SELECT id FROM highlights"));                // nothing half-applied
            {
                // The read-only commands still read a version 6 library: highlights are not part of them.
                Store snapshot; QString error;
                QVERIFY2(snapshot.openSnapshot(path, &error), qPrintable(error));
                QCOMPARE(snapshot.articles({ViewKind::ReadLater}).size(), 1);
            }
            QVERIFY(q.exec("DROP TRIGGER reject_v7"));
            db.close();
        }
        Store s; QVERIFY(s.open(path));
        QCOMPARE(s.schemaVersion(), schema::kVersion);
        QCOMPARE(s.savedItemUid(saved).value_or(QString()), uid);
        QCOMPARE(s.articleTags(saved)->size(), 1);
        QCOMPARE(s.highlights(saved)->size(), 0);
        QVERIFY(s.addHighlight(anchorOf(saved, "Quote", 7), 500) > 0);
        QCOMPARE(s.highlights(saved)->size(), 1);
    }
    // Version 8 kept the journal; version 9 adds what exchanging its files needs, and starts nothing.
    void readLaterLocationUpgradeRollsBackAndRetries() {
        QTemporaryDir dir;
        const auto path = dir.filePath("library.db");
        std::optional<QList<QJsonObject>> unsent;
        readlater::Context context;
        QJsonObject view;
        {
            Store s; QVERIFY(s.open(path));
            const auto f = makeFixture(&s);
            const auto saved = s.saveReadLater(f.readLaterFeed, "https://saved.example/one", 100);
            QVERIFY(s.tagArticle(saved, "Kept").ok());
            QVERIFY(s.enableReadLaterSync("dev-old"));
            const auto out = s.readLaterOutgoing(1);
            QVERIFY(out && out->last == 1);
            QVERIFY(s.markReadLaterPublished(1));
            unsent = s.readLaterOutbox();
            QVERIFY(unsent && !unsent->isEmpty());
            context = s.readLaterSyncState()->context;
            view = readlater::toJson(*s.readLaterSyncView());
        }
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("v8"); });
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "v8");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(dropRuleActions(q));                                 // version 10
            QVERIFY(dropReadLaterLocation(q));
            QVERIFY(q.exec("CREATE TRIGGER reject_v9 BEFORE UPDATE ON schema_version BEGIN SELECT RAISE(ABORT,'stop'); END"));
            {
                Store failed; QString error;
                QVERIFY(!failed.open(path, &error));
                QVERIFY(!error.isEmpty());
            }
            QVERIFY(q.exec("SELECT version FROM schema_version"));
            QVERIFY(q.next()); QCOMPARE(q.value(0).toInt(), 8);
            q.finish();
            QVERIFY(!q.exec("SELECT installation FROM readlater_sync_device"));   // nothing half-applied
            QVERIFY(!q.exec("SELECT etag FROM readlater_sync_heads"));
            {
                // The read-only commands still read a version 8 library.
                Store snapshot; QString error;
                QVERIFY2(snapshot.openSnapshot(path, &error), qPrintable(error));
                QCOMPARE(snapshot.articles({ViewKind::ReadLater}).size(), 1);
            }
            QVERIFY(q.exec("DROP TRIGGER reject_v9"));
            db.close();
        }
        Store s; QVERIFY(s.open(path));
        QCOMPARE(s.schemaVersion(), schema::kVersion);
        const auto state = s.readLaterSyncState();
        QVERIFY(state);
        QCOMPARE(state->device, QStringLiteral("dev-old"));
        QCOMPARE(state->published, 1);
        QCOMPARE(state->context, context);
        QVERIFY(state->installation.isEmpty() && state->snapshot.isEmpty() && state->pendingSnapshot.isEmpty() && state->headEtag.isEmpty());
        QVERIFY(!state->headWritten && !state->snapshotDue && state->heads.isEmpty());
        QCOMPARE(*s.readLaterOutbox(), *unsent);
        QCOMPARE(readlater::toJson(*s.readLaterSyncView()), view);
        QVERIFY(!s.readLaterLocation());                              // not connected until the user connects
        const ReadLaterLocation location{"https://dav.example/rill", "me", "ref", 1000, 0};
        QVERIFY(s.connectReadLater(location, "ignored: there is an id", "here"));
        QCOMPARE(s.readLaterSyncState()->device, QStringLiteral("dev-old"));
        QCOMPARE(*s.readLaterLocation(), location);
    }
    void readLaterSyncUpgradeRollsBackAndRetries() {
        QTemporaryDir dir;
        const auto path = dir.filePath("v7.db");
        qint64 saved = 0, highlight = 0;
        QString uid;
        {
            Store s; QVERIFY(s.open(path));
            const auto f = makeFixture(&s);
            saved = s.saveReadLater(f.readLaterFeed, "https://saved.example/one", 100);
            s.setReadLaterContent(saved, "One", {}, "<p>Body</p>");
            s.setStarred(saved, true);
            QVERIFY(s.tagArticle(saved, "Kept").ok());
            highlight = s.addHighlight(anchorOf(saved, "Quote", 7), 500);
            QVERIFY(s.setHighlightNote(highlight, "A note", 600));
            uid = s.savedItemUid(saved).value_or(QString());
        }
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("v7"); });
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "v7");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            // The v7 library as master left it.
            QVERIFY(dropRuleActions(q));                                 // version 10
            QVERIFY(dropReadLaterSync(q));
            QVERIFY(q.exec("UPDATE schema_version SET version=7"));
            QVERIFY(q.exec("CREATE TRIGGER reject_v8 BEFORE UPDATE ON schema_version BEGIN SELECT RAISE(ABORT,'stop'); END"));
            {
                Store failed; QString error;
                QVERIFY(!failed.open(path, &error));
                QVERIFY(!error.isEmpty());
            }
            QVERIFY(q.exec("SELECT version FROM schema_version"));
            QVERIFY(q.next()); QCOMPARE(q.value(0).toInt(), 7);
            q.finish();
            QVERIFY(!q.exec("SELECT url FROM readlater_sync_dirty"));     // nothing half-applied
            QVERIFY(q.exec("SELECT COUNT(*) FROM sqlite_master WHERE name LIKE 'readlater_sync_%'"));
            QVERIFY(q.next()); QCOMPARE(q.value(0).toInt(), 0);
            q.finish();
            {
                // The read-only commands still read a version 7 library.
                Store snapshot; QString error;
                QVERIFY2(snapshot.openSnapshot(path, &error), qPrintable(error));
                QCOMPARE(snapshot.articles({ViewKind::ReadLater}).size(), 1);
            }
            QVERIFY(q.exec("DROP TRIGGER reject_v8"));
            db.close();
        }
        Store s; QVERIFY(s.open(path));
        QCOMPARE(s.schemaVersion(), schema::kVersion);
        QCOMPARE(s.savedItemUid(saved).value_or(QString()), uid);
        QCOMPARE(s.article(saved)->title, QStringLiteral("One"));
        QVERIFY(s.article(saved)->isStarred);
        QCOMPARE(s.articleTags(saved)->size(), 1);
        QCOMPARE(s.highlight(highlight)->note, QStringLiteral("A note"));
        // Sync stays off, and so does the journal, until it is enabled.
        QVERIFY(!s.readLaterSyncState());
        s.setRead(saved, true);
        QVERIFY(!s.readLaterOutgoing());
        QVERIFY(s.enableReadLaterSync("upgraded"));
        const auto out = s.readLaterOutgoing();
        QVERIFY(out && !out->data.isEmpty());
        const auto view = s.readLaterSyncView();
        QVERIFY(view);
        QCOMPARE(view->items.size(), 1);
        const auto& item = view->items.first();
        QCOMPARE(item.uid, uid);
        QCOMPARE(item.title, QStringLiteral("One"));
        QVERIFY(item.read && item.starred);
        QCOMPARE(item.tags, QStringList{"Kept"});
        QCOMPARE(item.highlights.size(), 1);
        QCOMPARE(item.highlights.first().note.value_or(QString()), QStringLiteral("A note"));
        QCOMPARE(item.savedAt, 100'000);
        // Enrolling changed nothing the app shows.
        QCOMPARE(s.savedItemUid(saved).value_or(QString()), uid);
        QCOMPARE(s.article(saved)->publishedAt, 100);
        QCOMPARE(s.highlight(highlight)->note, QStringLiteral("A note"));
    }
    void highlightsPersistWithStableIds() {
        QTemporaryDir dir;
        const auto path = dir.filePath("highlights.db");
        qint64 saved = 0, first = 0, second = 0, feedArticle = 0;
        QString firstUid;
        {
            Store s; QVERIFY(s.open(path));
            const auto f = makeFixture(&s);
            saved = s.saveReadLater(f.readLaterFeed, "https://saved.example/post", 100);
            s.setReadLaterContent(saved, "Post", {}, "<p>Body</p>");
            s.upsertArticles(f.feedA, {item("g1", "Feed news", 1)}, 10);
            for (const auto& a : s.articles({ViewKind::All})) if (a.feedId == f.feedA) feedArticle = a.id;
            QSignalSpy changed(&s, &Store::highlightsChanged);
            // Feed articles cannot carry highlights; nothing is written for them.
            QCOMPARE(s.addHighlight(anchorOf(feedArticle, "Feed", 0), 200), 0);
            QCOMPARE(s.highlights(feedArticle)->size(), 0);
            // An anchor that does not hold together is refused.
            auto broken = anchorOf(saved, "Quote", 4); broken.end = 5;
            QCOMPARE(s.addHighlight(broken, 200), 0);
            QCOMPARE(changed.count(), 0);
            second = s.addHighlight(anchorOf(saved, "Later words", 40), 300);
            first = s.addHighlight(anchorOf(saved, "Early words", 10), 310);
            QVERIFY(first > 0 && second > 0);
            QCOMPARE(changed.count(), 2);
            QCOMPARE(changed.last().first().toLongLong(), saved);
            const auto list = *s.highlights(saved);
            QCOMPARE(list.size(), 2);
            QCOMPARE(list[0].id, first);                                  // by position in the text
            QCOMPARE(list[1].id, second);
            firstUid = list[0].uid;
            static const QRegularExpression hex("^[0-9a-f]{32}$");
            QVERIFY(hex.match(firstUid).hasMatch());
            QVERIFY(firstUid != list[1].uid);
            QCOMPARE(list[0].createdAt, 310);
            QVERIFY(s.setHighlightNote(first, "Remember this", 400));
            QCOMPARE(changed.count(), 3);
            QVERIFY(!s.setHighlightNote(first, QString(Store::kMaxNoteLength + 1, 'n'), 400));
            QVERIFY(!s.setHighlightNote(9999, "Gone", 400));
            QCOMPARE(s.highlight(first)->note, "Remember this");
            QCOMPARE(s.highlight(first)->updatedAt, 400);
            // Placing again in changed text moves the anchor, only while the quote is the same.
            auto moved = *s.highlight(second);
            moved.start = 80; moved.end = 91; moved.prefix = "new before"; moved.suffix = "new after"; moved.textHash = "other";
            auto stale = *s.highlight(first);
            stale.quote = "Not the quote"; stale.start = 0;
            QVERIFY(s.moveHighlights({moved, stale}));
            QCOMPARE(changed.count(), 3);                                 // nothing shown changed
            QCOMPARE(s.highlight(second)->start, 80);
            QCOMPARE(s.highlight(second)->textHash, "other");
            QCOMPARE(s.highlight(second)->prefix, "new before");
            QCOMPARE(s.highlight(first)->start, 10);
            // Saving the link again and re-extracting keeps the highlights and their notes.
            const auto rl = s.feeds(s.accountByKind("readlater")->id).first().id;
            QCOMPARE(s.saveReadLater(rl, "https://saved.example/post", 900), saved);
            s.setReadLaterContent(saved, "Post", {}, "<p>Changed body</p>");
            QCOMPARE(s.highlights(saved)->size(), 2);
        }
        {
            Store s; QVERIFY(s.open(path));
            QCOMPARE(s.highlight(first)->uid, firstUid);
            QCOMPARE(s.highlight(first)->note, "Remember this");
            QCOMPARE(s.highlight(second)->start, 80);
            QVERIFY(s.removeHighlight(second));
            QVERIFY(!s.removeHighlight(second));
            QCOMPARE(s.highlights(saved)->size(), 1);
        }
        Store s; QVERIFY(s.open(path));
        QCOMPARE(s.highlights(saved)->size(), 1);
        // The saved article going takes its highlights with it.
        QVERIFY(s.removeFeed(s.feeds(s.accountByKind("readlater")->id).first().id));
        QCOMPARE(s.highlights(saved)->size(), 0);
        QVERIFY(!s.highlight(first));
    }
    void tagLabelsNormalize() {
        QCOMPARE(Store::tagLabel("  Rust \t lang\n"), "Rust lang");
        QCOMPARE(Store::tagKey("  Rust \t lang\n"), Store::tagKey("rust LANG"));
        QCOMPARE(Store::tagKey("Straße"), Store::tagKey("STRASSE"));                   // full case folding
        QCOMPARE(Store::tagKey(QString::fromUtf8("Cafe\xcc\x81")), Store::tagKey(QString::fromUtf8("caf\xc3\xa9")));   // composed or not
        QCOMPARE(Store::tagKey(QString::fromUtf8("\xef\xbc\xb2ust")), Store::tagKey("rust"));   // full-width letters
        QVERIFY(Store::tagKey(" \t ").isEmpty());
        // Invisible characters make no second tag that looks like the first, and no blank one.
        QCOMPARE(Store::tagKey(QString::fromUtf8("Rus\xe2\x80\x8bt")), Store::tagKey("Rust"));        // zero-width space
        QCOMPARE(Store::tagKey(QString::fromUtf8("\xef\xbb\xbfRust")), Store::tagKey("Rust"));        // byte order mark
        QCOMPARE(Store::tagLabel(QString::fromUtf8("R\xe2\x80\xaeust")), "Rust");                     // direction override
        QVERIFY(Store::tagKey(QString::fromUtf8("\xe2\x80\x8b")).isEmpty());
        QVERIFY(Store::tagKey(QString::fromUtf8("\xe2\x80\x8d \xe2\x80\x8c")).isEmpty());
        const QString coder = QString::fromUtf8("\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbb");   // woman technologist
        QCOMPARE(Store::tagLabel(coder), coder);                                                      // its joiner stays
        QCOMPARE(Store::tagKey(QString::fromUtf8("Ru\xe2\x80\x8dst\xe2\x80\x8c")), Store::tagKey("Rust"));   // but makes no other tag
        QCOMPARE(Store::tagKey(QString::fromUtf8("a \xe2\x80\x8d b")), Store::tagKey("a b"));
        QCOMPARE(Store::tagKey(QString::fromUtf8("\xe2\x80\x8d rust")), Store::tagKey("Rust"));
        QCOMPARE(Store::tagKey(QString::fromUtf8("e\xe2\x80\x8d\xcc\x81")), Store::tagKey(QString::fromUtf8("\xc3\xa9")));   // joiner inside a letter
        QCOMPARE(Store::tagKey(QString::fromUtf8("STRA\xe1\xba\x9e" "E")), Store::tagKey(QString::fromUtf8("Stra\xc3\x9f" "e")));   // capital sharp s
        // Joined emoji key as their parts: one tag, whichever was named first.
        QCOMPARE(Store::tagKey(coder), Store::tagKey(QString::fromUtf8("\xf0\x9f\x91\xa9\xf0\x9f\x92\xbb")));
        QCOMPARE(Store::tagKey(QString::fromUtf8("Ru\xc2\xadst")), Store::tagKey("Rust"));                  // soft hyphen
        // Beyond the Basic Multilingual Plane too: stray tag characters, but not a flag's.
        const auto tagA = QString::fromUcs4(U"\U000E0041"), black = QString::fromUcs4(U"\U0001F3F4");
        QVERIFY(Store::tagKey(tagA + tagA).isEmpty());
        QCOMPARE(Store::tagKey("news" + tagA), Store::tagKey("news"));
        QCOMPARE(Store::tagKey(QString::fromUcs4(U"\U0001BCA0") + "news"), Store::tagKey("news"));      // shorthand format control
        const auto scotland = black + QString::fromUcs4(U"\U000E0067\U000E0062\U000E0073\U000E0063\U000E0074\U000E007F");
        QCOMPARE(Store::tagLabel(scotland), scotland);
        QCOMPARE(Store::tagLabel(scotland + scotland), scotland + scotland);
        // Unfinished or malformed flag sequences draw as a bare black flag, and key as one.
        const auto cancel = QString::fromUcs4(U"\U000E007F");
        QCOMPARE(Store::tagLabel(black + QString::fromUcs4(U"\U000E0061")), black);
        QCOMPARE(Store::tagLabel(black + cancel), black);
        QCOMPARE(Store::tagLabel(black + tagA + cancel), black);                                        // capital: no region
        QCOMPARE(Store::tagLabel(black + QString::fromUcs4(U"\U000E0061") + "x"), black + "x");
        QCOMPARE(Store::tagLabel(QString::fromUtf8("e\xe2\x80\x8b\xcc\x81")), QString::fromUtf8("\xc3\xa9"));   // composed again
        QVERIFY(Store::tagKey("rust") != Store::tagKey("rusty"));

        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const auto a = s.saveReadLater(f.readLaterFeed, "https://saved.example/a", 100);
        const auto b = s.saveReadLater(f.readLaterFeed, "https://saved.example/b", 200);
        QSignalSpy tagsChanged(&s, &Store::tagsChanged);
        const auto created = s.tagArticle(a, " Rust ");
        QVERIFY2(created.ok(), qPrintable(created.error));
        QCOMPARE(tagsChanged.count(), 1);
        // Whitespace and case variants find the same tag; the first spelling stays.
        QCOMPARE(s.tagArticle(a, "rust").id, created.id);
        QCOMPARE(s.tagArticle(b, "RUST").id, created.id);
        QCOMPARE(s.createTag("rUsT  ").id, created.id);
        const auto tags = *s.tags();
        QCOMPARE(tags.size(), 1);
        QCOMPARE(tags.first().label, "Rust");
        QCOMPARE(tags.first().items, 2);
        QCOMPARE(s.articleTags(a)->size(), 1);                                    // tagged once, not three times
        // A label with nothing in it, or too long, is refused and creates nothing.
        QVERIFY(!s.tagArticle(a, "   ").ok());
        QVERIFY(!s.createTag(QString(65, 'x')).ok());
        QVERIFY(s.createTag(QString(64, 'x')).ok());
        QCOMPARE(s.tags()->size(), 2);
        // The limit counts characters: 64 emoji fit, though each takes two UTF-16 units.
        const QString grin = QString::fromUtf8("\xf0\x9f\x98\x80");
        QVERIFY(s.createTag(grin.repeated(64)).ok());
        QVERIFY(!s.createTag(grin.repeated(65)).ok());
        QCOMPARE(s.tags()->size(), 3);
        // Only saved articles take tags.
        s.upsertArticles(f.feedA, {item("g1", "Feed news", 1)}, 10);
        qint64 feedArticle = 0;
        for (const auto& r : s.articles({ViewKind::All})) if (r.feedId == f.feedA) feedArticle = r.id;
        QVERIFY(!s.tagArticle(feedArticle, "Rust").ok());
        QVERIFY(!s.tagArticle(999999, "Rust").ok());
        QCOMPARE(s.tags()->first().items, 2);
        // Names sort beside their base letter in every locale, ignoring case.
        for (const auto* name : {"Zeta", "\xc3\xa9" "clair", "alpha", "\xc4\x8c""aj", "Ebb"}) QVERIFY(s.createTag(QString::fromUtf8(name)).ok());
        QStringList order;
        const auto named = *s.tags();
        for (const auto& tag : named) if (!tag.label.startsWith('x') && !tag.label.startsWith(grin)) order << tag.label;
        QCOMPARE(order, QStringList({"alpha", QString::fromUtf8("\xc4\x8c""aj"), "Ebb", QString::fromUtf8("\xc3\xa9" "clair"), "Rust", "Zeta"}));
        // An empty tag lists with no items; untagging the last item keeps the tag.
        QVERIFY(s.untagArticle(a, created.id));
        QVERIFY(s.untagArticle(b, created.id));
        QCOMPARE(s.tags()->size(), 8);
        QCOMPARE(s.tagArticle(a, "rust").id, created.id);
        QCOMPARE(s.articles({ViewKind::ReadLater}).size(), 2);
    }
    void renameAndMergeTagsCountEachItemOnce() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const auto one = s.saveReadLater(f.readLaterFeed, "https://saved.example/1", 100);
        const auto two = s.saveReadLater(f.readLaterFeed, "https://saved.example/2", 200);
        const auto three = s.saveReadLater(f.readLaterFeed, "https://saved.example/3", 300);
        s.setRead(three, true);
        s.setStarred(two, true);
        const auto rust = s.tagArticle(one, "Rust").id;
        QCOMPARE(s.tagArticle(two, "Rust").id, rust);
        const auto lang = s.tagArticle(two, "Languages").id;
        QCOMPARE(s.tagArticle(three, "Languages").id, lang);
        // Renaming to another spelling of the same name keeps the tag.
        auto renamed = s.renameTag(rust, "  rust ");
        QVERIFY2(renamed.ok(), qPrintable(renamed.error));
        QCOMPARE(renamed.id, rust);
        QCOMPARE(s.tags()->last().label, "rust");                    // by name: Languages, rust
        // Renaming onto another tag's name does not merge on its own: it names the other tag.
        renamed = s.renameTag(rust, "LANGUAGES");
        QVERIFY(!renamed.ok());
        QCOMPARE(renamed.conflictId, lang);
        QCOMPARE(renamed.conflictLabel, "Languages");
        QCOMPARE(s.tags()->size(), 2);
        QVERIFY(!s.renameTag(rust, " ").ok());
        QVERIFY(!s.renameTag(424242, "Other").ok());

        const auto counts = s.unreadCounts();
        QCOMPARE(counts.perTag.value(rust), 2);
        QCOMPARE(counts.perTag.value(lang), 1);                      // three is read
        QCOMPARE(counts.starredPerTag.value(lang), 1);
        const auto before = s.articles({ViewKind::All}).size();
        QSignalSpy tagsChanged(&s, &Store::tagsChanged);
        QVERIFY(s.mergeTags(rust, lang));
        QCOMPARE(tagsChanged.count(), 1);
        const auto tags = *s.tags();
        QCOMPARE(tags.size(), 1);
        QCOMPARE(tags.first().id, lang);
        QCOMPARE(tags.first().items, 3);                            // two carried both tags: counted once
        QCOMPARE(s.articleTags(two)->size(), 1);
        ViewSelector tag; tag.kind = ViewKind::Tag; tag.id = lang;
        QCOMPARE(s.articles(tag).size(), 3);
        QCOMPARE(s.unreadCount(tag), 2);
        const auto merged = s.unreadCounts();
        QCOMPARE(merged.perTag.value(lang), 2);
        QCOMPARE(merged.starredPerTag.value(lang), 1);
        QVERIFY(!merged.perTag.contains(rust));
        QCOMPARE(s.articles({ViewKind::All}).size(), before);      // no article deleted
        QVERIFY(!s.mergeTags(lang, lang));
        QVERIFY(!s.mergeTags(rust, lang));                          // gone already
        ViewSelector gone; gone.kind = ViewKind::Tag; gone.id = rust;
        QVERIFY(s.articles(gone).isEmpty());
    }
    void removingTagKeepsArticles() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const auto one = s.saveReadLater(f.readLaterFeed, "https://saved.example/1", 100);
        const auto two = s.saveReadLater(f.readLaterFeed, "https://saved.example/2", 200);
        const auto keep = s.tagArticle(one, "Keep").id;
        const auto drop = s.tagArticle(one, "Drop").id;
        QCOMPARE(s.tagArticle(two, "drop").id, drop);
        s.setStarred(two, true);
        QVERIFY(s.removeTag(drop));
        QCOMPARE(s.articles({ViewKind::ReadLater}).size(), 2);
        QVERIFY(s.article(two)->isStarred);
        QCOMPARE(s.tags()->size(), 1);
        QCOMPARE(s.articleTags(one)->size(), 1);
        QCOMPARE(s.articleTags(one)->first().id, keep);
        QVERIFY(s.articleTags(two)->isEmpty());
        QVERIFY(!s.unreadCounts().perTag.contains(drop));
        QVERIFY(!s.removeTag(drop));
        // The name is free again, as a new tag.
        const auto again = s.tagArticle(two, "Drop").id;
        QVERIFY(again > 0 && again != drop);
    }
    void tagsSurviveResavingAndRestarting() {
        QTemporaryDir dir;
        const auto path = dir.filePath("tags.db");
        qint64 id = 0, rust = 0;
        QString uid;
        {
            Store s; QVERIFY(s.open(path));
            const auto f = makeFixture(&s);
            id = s.saveReadLater(f.readLaterFeed, "https://saved.example/post", 100);
            uid = s.savedItemUid(id).value_or(QString());
            QVERIFY(!uid.isEmpty());
            rust = s.tagArticle(id, "Rust").id;
            s.setReadLaterContent(id, "Post", {}, "<p>Body</p>");
            s.setRead(id, true);
            // Saving the same link again revives the row: same article, same item, same tags.
            QCOMPARE(s.saveReadLater(f.readLaterFeed, "https://saved.example/post", 500), id);
            QVERIFY(!s.article(id)->isRead);
            QCOMPARE(s.savedItemUid(id).value_or(QString()), uid);
            QCOMPARE(s.articleTags(id)->first().id, rust);
            QCOMPARE(s.articles({ViewKind::ReadLater}).size(), 1);
        }
        Store s; QVERIFY(s.open(path));
        QCOMPARE(s.savedItemUid(id).value_or(QString()), uid);
        QCOMPARE(s.articleTags(id)->size(), 1);
        QCOMPARE(s.tags()->first().label, "Rust");
        QCOMPARE(s.unreadCounts().perTag.value(rust), 1);
        const auto rl = s.feeds(s.accountByKind("readlater")->id).first().id;
        QCOMPARE(s.saveReadLater(rl, "https://saved.example/post", 900), id);
        QCOMPARE(s.articleTags(id)->size(), 1);
        // Rename, merge and removal commit on the file's WAL library too, and persist.
        const auto other = s.saveReadLater(rl, "https://saved.example/other", 950);
        const auto lang = s.tagArticle(other, "Languages").id;
        QCOMPARE(s.tagArticle(id, "Languages").id, lang);
        QVERIFY(s.renameTag(rust, "Rust lang").ok());
        QVERIFY(s.mergeTags(lang, rust));
        const auto spare = s.createTag("Spare").id;
        QVERIFY(s.removeTag(spare));
        Store reopened; QVERIFY(reopened.open(path));
        QCOMPARE(reopened.tags()->size(), 1);
        QCOMPARE(reopened.tags()->first().label, "Rust lang");
        QCOMPARE(reopened.tags()->first().items, 2);
        QCOMPARE(reopened.articleTags(other)->first().id, rust);
    }
    void tagViewCombinesWithModesAndSearch() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = makeFixture(&s);
        const auto rustRead = s.saveReadLater(f.readLaterFeed, "https://saved.example/1", 100);
        const auto rustStar = s.saveReadLater(f.readLaterFeed, "https://saved.example/2", 200);
        const auto other = s.saveReadLater(f.readLaterFeed, "https://saved.example/3", 300);
        s.setReadLaterContent(rustRead, "Borrow checker", {}, "<p>ownership</p>");
        s.setReadLaterContent(rustStar, "Async traits", {}, "<p>ownership again</p>");
        s.setReadLaterContent(other, "Gardening", {}, "<p>ownership of plants</p>");
        s.setRead(rustRead, true);
        s.setStarred(rustStar, true);
        const auto rust = s.tagArticle(rustRead, "Rust").id;
        s.tagArticle(rustStar, "Rust");
        s.tagArticle(other, "Garden");
        s.upsertArticles(f.feedA, {item("g1", "Ownership news", 1)}, 10);   // a feed article never shows under a tag
        const auto sel = [&](ViewFilter filter) { ViewSelector v; v.kind = ViewKind::Tag; v.id = rust; v.filter = filter; return v; };
        QCOMPARE(s.articles(sel(ViewFilter::All)).size(), 2);
        QCOMPARE(s.articles(sel(ViewFilter::Unread)).size(), 1);
        QCOMPARE(s.articles(sel(ViewFilter::Unread)).first().id, rustStar);
        QCOMPARE(s.articles(sel(ViewFilter::Starred)).size(), 1);
        QCOMPARE(s.search(sel(ViewFilter::All), "ownership").size(), 2);
        QCOMPARE(s.search(sel(ViewFilter::All), "borrow").size(), 1);
        QCOMPARE(s.search(sel(ViewFilter::Unread), "borrow").size(), 0);
        QCOMPARE(s.articlePage(sel(ViewFilter::All), s.resolveSearch(sel(ViewFilter::All), SearchQuery("ownership"))).rows.size(), 2);
        QCOMPARE(s.unreadCount(sel(ViewFilter::All), SearchQuery("ownership")), 1);
        // Pages walk the tag's rows in list order, and a sticky row stays under its flag filter.
        const auto first = s.articlePage(sel(ViewFilter::All), {}, {}, {}, {}, 1);
        QCOMPARE(first.rows.size(), 1);
        QCOMPARE(first.rows.first().id, rustStar);
        QVERIFY(first.next);
        const auto second = s.articlePage(sel(ViewFilter::All), {}, first.next, {}, {}, 1);
        QCOMPARE(second.rows.size(), 1);
        QCOMPARE(second.rows.first().id, rustRead);
        QVERIFY(s.articlePage(sel(ViewFilter::All), {}, ArticleCursor{second.rows.first().publishedAt, rustRead}).rows.isEmpty());
        QCOMPARE(s.articlePage(sel(ViewFilter::Unread), {}, {}, {}, {rustRead}).rows.size(), 2);
        QCOMPARE(s.articlePage(sel(ViewFilter::Unread), {}, {}, {rustStar}).rows.size(), 0);   // hidden by the list
        QCOMPARE(s.newerArticles(sel(ViewFilter::All), {}, ArticleCursor{second.rows.first().publishedAt, rustRead}, {}, {}).rows.size(), 1);
        QCOMPARE(s.nextUnreadAfter(sel(ViewFilter::All), {}, ArticleCursor{first.rows.first().publishedAt + 1, 0}, {}, {})->id, rustStar);
        // An account filter on Read Later keeps the tag's rows; another account's filter leaves none.
        auto scoped = sel(ViewFilter::All);
        scoped.accountId = f.readLaterAcc;
        QCOMPARE(s.articles(scoped).size(), 2);
        scoped.accountId = f.acc;
        QVERIFY(s.articles(scoped).isEmpty());
        // Mark all read in the tag touches only its articles.
        QCOMPARE(s.markAllRead(sel(ViewFilter::All), 5000).changed, 1);
        QVERIFY(s.article(rustStar)->isRead);
        QVERIFY(!s.article(other)->isRead);
    }

private:
    struct Fixture { Store* s = nullptr; qint64 acc = 0, folder = 0, feedA = 0, feedB = 0, readLaterAcc = 0, readLaterFeed = 0; };
    Fixture makeFixture(Store* s) {
        Fixture f{s};
        AccountRecord a; a.kind = "local"; a.name = "L"; f.acc = s->addAccount(a);
        FolderRecord fo; fo.accountId = f.acc; fo.title = "Tech"; f.folder = s->upsertFolder(fo);
        FeedRecord fa; fa.accountId = f.acc; fa.url = "https://a/feed"; fa.title = "A"; fa.folderId = f.folder; f.feedA = s->upsertFeed(fa);
        FeedRecord fb; fb.accountId = f.acc; fb.url = "https://b/feed"; fb.title = "B"; f.feedB = s->upsertFeed(fb);
        AccountRecord rl; rl.kind = "readlater"; rl.name = "Read Later"; f.readLaterAcc = s->addAccount(rl);
        FeedRecord rf; rf.accountId = f.readLaterAcc; rf.url = "rill:readlater"; rf.title = "Read Later"; f.readLaterFeed = s->upsertFeed(rf);
        return f;
    }
    static ParsedItem item(const QString& guid, const QString& title, int day, const QString& html = "<p>body</p>") {
        ParsedItem it; it.guid = guid; it.title = title; it.url = "https://x/" + guid;
        it.contentHtml = html; it.summary = title; it.publishedAt = QDateTime({2025, 9, day}, {12, 0}, QTimeZone::UTC);
        return it;
    }
};
QTEST_GUILESS_MAIN(tst_store)
#include "tst_store.moc"
