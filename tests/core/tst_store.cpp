#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include "store/Store.h"

using namespace rill;

class tst_store : public QObject {
    Q_OBJECT
private slots:
    void opensAndMigrates() {
        Store s; QString err;
        QVERIFY2(s.open(":memory:", &err), qPrintable(err));
        QCOMPARE(s.schemaVersion(), 1);
    }
    void openFailsOnUnwritablePath() {
        Store s; QString err;
        QVERIFY(!s.open("/proc/rill-not-writable/rill.db", &err));
        QVERIFY(!err.isEmpty());
    }
    void persistsToFileAcrossReopen() {
        // Regression: migrate()'s db.commit() used to fail silently for file-backed databases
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
        const QFile::Permissions perms = QFile(path).permissions();
        QCOMPARE(perms & (QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup |
                           QFile::ReadOther | QFile::WriteOther | QFile::ExeOther), QFile::Permissions());
        QVERIFY(perms & QFile::ReadOwner);
        QVERIFY(perms & QFile::WriteOwner);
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
        got.etag = "W/\"abc\""; got.failCount = 3; got.lastError = "boom"; got.nextRefreshAt = 99; got.alwaysReaderView = true;
        s.updateFeed(got);
        got = *s.feed(id);
        QCOMPARE(got.etag, "W/\"abc\"");
        QCOMPARE(got.failCount, 3);
        QCOMPARE(got.lastError, "boom");
        QCOMPARE(got.nextRefreshAt, 99);
        QVERIFY(got.alwaysReaderView);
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
        QCOMPARE(s.articles({ViewKind::Unread}).size(), 3);
        QCOMPARE(s.articles({ViewKind::All}).size(), 4);
        QCOMPARE(s.articles({ViewKind::Starred}).size(), 1);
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
        ArticleRecord rl; rl.feedId = f.readLaterFeed; rl.guid = "s"; rl.title = "Saved"; rl.publishedAt = 5; rl.fetchedAt = 5;
        s.insertRemoteArticle(rl);
        const auto a = s.articles({ViewKind::Feed, f.feedA})[0];
        s.setRead(a.id, true);
        s.setStarred(a.id, true);
        const auto c = s.unreadCounts();
        QCOMPARE(c.perFeed.value(f.feedA), 1);
        QCOMPARE(c.perFeed.value(f.feedB), 1);
        QCOMPARE(c.perFolder.value(f.folder), 1);
        QCOMPARE(c.total, 3);
        QCOMPARE(c.starred, 1);
        QCOMPARE(c.readLater, 1);
    }
    void markAllReadRespectsCutoff() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "A1", 1), item("a2", "A2", 2), item("a3", "A3", 3)}, 1000);
        const qint64 cutoff = QDateTime({2025, 9, 2}, {12, 0}, QTimeZone::UTC).toSecsSinceEpoch();
        QCOMPARE(s.markAllRead({ViewKind::Feed, f.feedA}, cutoff), 2);
        QCOMPARE(s.articles({ViewKind::Unread}).size(), 1);
        QCOMPARE(s.markAllRead({ViewKind::All}, cutoff + 86400 * 5), 1);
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
    void setReaderHtmlEmitsAndPersists() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        s.upsertArticles(f.feedA, {item("a1", "A1", 1)}, 1000);
        const auto art = s.articles({ViewKind::All})[0];
        QSignalSpy spy(&s, &Store::articlesChanged);
        s.setReaderHtml(art.id, "<p>reader</p>");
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
        AccountRecord b; b.kind = "freshrss"; b.name = "FR"; const qint64 accB = s.addAccount(b);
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
        ViewSelector scoped; scoped.kind = ViewKind::Unread; scoped.accountId = accB;
        QCOMPARE(s.unreadCount(scoped), 1);
        ViewSelector scopedLocal; scopedLocal.kind = ViewKind::All; scopedLocal.accountId = f.acc;
        QCOMPARE(s.unreadCount(scopedLocal), 2);
    }
    void unreadAccountIdsForView() {
        Store s; QVERIFY(s.open(":memory:"));
        auto f = makeFixture(&s);
        AccountRecord b; b.kind = "freshrss"; b.name = "FR"; const qint64 accB = s.addAccount(b);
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
        AccountRecord b; b.kind = "freshrss"; b.name = "FR"; const qint64 accB = s.addAccount(b);
        FeedRecord fb; fb.accountId = accB; fb.url = "https://fr/feed"; fb.title = "FR feed"; const qint64 feedFr = s.upsertFeed(fb);
        s.upsertArticles(f.feedA, {item("a1", "A1", 1), item("a2", "A2", 2)}, 1000);
        s.upsertArticles(feedFr, {item("r1", "R1", 3)}, 1000);
        const auto c = s.unreadCounts();
        QCOMPARE(c.perAccount.value(f.acc), 2);
        QCOMPARE(c.perAccount.value(accB), 1);
        ViewSelector scoped; scoped.kind = ViewKind::Unread; scoped.accountId = accB;
        QCOMPARE(s.articles(scoped).size(), 1);
        QCOMPARE(s.articles(scoped)[0].title, "R1");
        ViewSelector all; all.kind = ViewKind::All; all.accountId = f.acc;
        QCOMPARE(s.articles(all).size(), 2);
        QCOMPARE(s.markAllRead(scoped, QDateTime({2025, 9, 9}, {0, 0}, QTimeZone::UTC).toSecsSinceEpoch()), 1);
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
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.username = "me"; const qint64 id = s.addAccount(a);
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
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = s.addAccount(a);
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
    void applyRemoteStateSkipsPendingArticles() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = s.addAccount(a);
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
        AccountRecord a2acc; a2acc.kind = "freshrss"; a2acc.name = "FR2"; const qint64 acc2 = s.addAccount(a2acc);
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
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = s.addAccount(a);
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

private:
    struct Fixture { Store* s; qint64 acc, folder, feedA, feedB, readLaterAcc, readLaterFeed; };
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
