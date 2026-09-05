#include <QtTest>
#include <QNetworkAccessManager>
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "sources/FreshRssSource.h"
#include "FakeGReaderServer.h"

using namespace rill;

#define RUN_AND_WAIT(engine, call) \
    do { QSignalSpy done_(&(engine), &SyncEngine::finished); call; \
         QTRY_VERIFY_WITH_TIMEOUT(done_.count() == 1, 15000); } while (0)

class tst_freshrsssource : public QObject {
    Q_OBJECT
    QNetworkAccessManager nam;
    static constexpr qint64 kNow = 1'800'000'000;

    struct Env {
        FakeGReaderServer srv;
        Store store;
        bool opened = store.open(":memory:");
        SyncEngine engine{store};
        qint64 acc = 0;
        Env(QNetworkAccessManager* nam) {
            AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.endpoint = srv.baseUrl(); a.username = "me@example.com"; a.authToken = "AUTHTOKEN";
            acc = store.addAccount(a);
            engine.setClock([] { return kNow; });
            engine.setSourceFactory([this, nam](const AccountRecord& account, QObject* parent) -> Source* {
                if (account.kind != "freshrss") return nullptr;
                auto* src = new FreshRssSource(nam, account, store.feeds(account.id), store.folders(account.id), parent);
                src->setClock([] { return kNow; });
                return src;
            });
        }
    };
    static FakeGReaderServer::Item item(const QString& hex, const QString& title, qint64 published, bool read = false, bool star = false, const QString& stream = "feed/https://site/feed") {
        FakeGReaderServer::Item it; it.longId = "tag:google.com,2005:reader/item/" + hex; it.title = title; it.url = "https://site/" + title;
        it.author = "A"; it.content = "<p>" + title + "</p>"; it.feedStreamId = stream; it.published = published; it.read = read; it.starred = star; return it;
    }
    static void seedServer(FakeGReaderServer& srv) {
        srv.subscriptions << FakeGReaderServer::Subscription{"feed/https://site/feed", "Site", "https://site/feed", "https://site/", {{"user/-/label/News", "News"}}}
                          << FakeGReaderServer::Subscription{"feed/https://other/feed", "Other", "https://other/feed", "https://other/", {}};
        srv.items << item("0000000000000001", "one", kNow - 100)
                  << item("0000000000000002", "two", kNow - 200, true, true)
                  << item("0000000000000003", "three", kNow - 40 * 86400, true, false)      // old and read: outside first-sync window
                  << item("0000000000000004", "four", kNow - 300, false, false, "feed/https://other/feed");
    }
private slots:
    void firstSyncPopulatesEverything() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.account(e.acc)->lastError, QString());
        const auto folders = e.store.folders(e.acc);
        QCOMPARE(folders.size(), 1); QCOMPARE(folders[0].title, "News"); QCOMPARE(folders[0].remoteId, "user/-/label/News");
        const auto feeds = e.store.feeds(e.acc);
        QCOMPARE(feeds.size(), 2);
        const auto site = *std::find_if(feeds.begin(), feeds.end(), [](const FeedRecord& f) { return f.url == "https://site/feed"; });
        QCOMPARE(site.remoteId, "feed/https://site/feed"); QCOMPARE(site.title, "Site"); QCOMPARE(site.siteUrl, "https://site/"); QCOMPARE(*site.folderId, folders[0].id);
        const auto all = e.store.articles({ViewKind::All});
        QCOMPARE(all.size(), 3);                                          // one, two, four; "three" is old and read
        const auto two = *e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000002");
        QVERIFY(two.isRead); QVERIFY(two.isStarred); QCOMPARE(two.feedId, site.id); QCOMPARE(two.contentHtml, "<p>two</p>"); QCOMPARE(two.publishedAt, kNow - 200);
        QCOMPARE(e.store.unreadCounts().perAccount.value(e.acc), 2);
        QCOMPARE(e.store.account(e.acc)->lastSyncAt, kNow);
    }
    void incrementalSyncPullsNewAndReconcilesFlags() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const int before = e.srv.requests().size();
        e.srv.items << item("0000000000000005", "five", kNow + 10);
        e.srv.items[0].read = true;                                        // "one" read elsewhere
        e.srv.items[1].starred = false;                                     // "two" unstarred elsewhere
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QVERIFY(e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000005").has_value());
        QVERIFY(e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000001")->isRead);
        QVERIFY(!e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000002")->isStarred);
        bool usedOt = false;
        for (int i = before; i < e.srv.requests().size(); ++i) if (e.srv.requests()[i].path.contains("stream/contents") && e.srv.requests()[i].query.contains("ot=")) usedOt = true;
        QVERIFY(usedOt);
    }
    void serverUnsubscribeRemovesFeedAndArticles() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.feeds(e.acc).size(), 2);
        QVERIFY(e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000001").has_value());   // "site" feed
        QVERIFY(e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000004").has_value());   // "other" feed
        // Unsubscribe "site" on the server: the next reconcile should drop the feed and cascade its articles.
        e.srv.subscriptions.removeIf([](const FakeGReaderServer::Subscription& s) { return s.id == "feed/https://site/feed"; });
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const auto feeds = e.store.feeds(e.acc);
        QCOMPARE(feeds.size(), 1);
        QCOMPARE(feeds[0].url, "https://other/feed");
        QVERIFY(!e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000001").has_value());
        QVERIFY(!e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000002").has_value());
        QVERIFY(e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000004").has_value());   // other feed's article remains
    }
    void pushesQueuedActionsBeforeFetching() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const auto one = *e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000001");
        e.store.setRead(one.id, true);
        e.engine.queue().record(e.acc, one.id, "read", kNow);
        const auto site = *std::find_if(e.store.feeds(e.acc).begin(), e.store.feeds(e.acc).end(), [](const FeedRecord& f) { return f.url == "https://site/feed"; });
        e.engine.queue().recordMarkAllRead(e.acc, "feed:" + QString::number(site.id), kNow - 50, kNow);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QVERIFY(e.srv.editCalls.contains("add:user/-/state/com.google/read|tag:google.com,2005:reader/item/0000000000000001"));
        QCOMPARE(e.srv.markAllCalls.size(), 1);
        QVERIFY(e.srv.markAllCalls[0].startsWith("feed/https://site/feed|"));
        QCOMPARE(e.store.pendingActionCount(), 0);
        QVERIFY(e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000001")->isRead);   // server agreed
    }
    void authFailureSurfacesAndKeepsQueue() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        e.srv.validToken = "ROTATED";                                        // our stored token is now stale
        const auto one = *e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000001");
        e.engine.queue().record(e.acc, one.id, "star", kNow);
        QSignalSpy finished(&e.engine, &SyncEngine::accountFinished);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(finished.count(), 1);
        QVERIFY(finished[0][1].toString().startsWith("auth:"));
        QVERIFY(e.store.account(e.acc)->lastError.startsWith("auth:"));
        QCOMPARE(e.store.pendingActionCount(), 1);                         // kept for after re-login
        QCOMPARE(e.store.pendingActions(e.acc)[0].attempts, 0);            // auth failures never count as attempts
    }
    void folderScopeMapsToLabelStream() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const qint64 folderId = e.store.folders(e.acc)[0].id;
        e.engine.queue().recordMarkAllRead(e.acc, "folder:" + QString::number(folderId), kNow, kNow);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.srv.markAllCalls.size(), 1);
        QVERIFY(e.srv.markAllCalls[0].startsWith("user/-/label/News|"));
    }
    void unknownScopeFailsWithoutCallingServer() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        e.engine.queue().recordMarkAllRead(e.acc, "bogus:1", kNow, kNow);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.srv.markAllCalls.size(), 0);
        QCOMPARE(e.store.pendingActionCount(), 1);
        QCOMPARE(e.store.pendingActions(e.acc)[0].attempts, 1);
        QCOMPARE(e.store.account(e.acc)->lastError, QString());     // non-auth failure doesn't stop the drain or the sync
    }
    void allScopeMapsToReadingList() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        e.engine.queue().recordMarkAllRead(e.acc, "all", kNow, kNow);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.srv.markAllCalls.size(), 1);
        QVERIFY(e.srv.markAllCalls[0].startsWith("user/-/state/com.google/reading-list|"));
    }
};
QTEST_GUILESS_MAIN(tst_freshrsssource)
#include "tst_freshrsssource.moc"
