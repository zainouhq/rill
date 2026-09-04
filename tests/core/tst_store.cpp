#include <QtTest>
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
};
QTEST_GUILESS_MAIN(tst_store)
#include "tst_store.moc"
