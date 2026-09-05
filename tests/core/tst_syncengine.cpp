#include <QtTest>
#include <QFile>
#include <QNetworkAccessManager>
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "sources/LocalSource.h"
#include "FakeHttpServer.h"
#include "FakeSource.h"

using namespace rill;

static QByteArray fixture(const char* name) {
    QFile f(QStringLiteral(RILL_FIXTURES_DIR "/feeds/") + name);
    f.open(QIODevice::ReadOnly);
    return f.readAll();
}

// Sources with synchronous callbacks finish before the call returns, so the
// spy must exist before the call is made.
#define RUN_AND_WAIT(engine, call) \
    do { QSignalSpy done_(&(engine), &SyncEngine::finished); call; \
         QTRY_VERIFY_WITH_TIMEOUT(done_.count() == 1, 10000); } while (0)

class tst_syncengine : public QObject {
    Q_OBJECT
    QNetworkAccessManager nam;
    static constexpr qint64 kNow = 1'800'000'000;

    void useLocal(SyncEngine& e) {
        e.setSourceFactory([this](const AccountRecord& a, QObject* parent) -> Source* {
            if (a.kind != "local") return nullptr;
            return new LocalSource(&nam, parent);
        });
        e.setClock([] { return kNow; });
        e.setIntervalMinutes(15);
    }
private slots:
    void refreshesDueFeedsAndStoresArticles() {
        FakeHttpServer srv;
        srv.routeStatic("/a.xml", 200, fixture("rss2.xml"), {{"ETag", "\"e1\""}});
        srv.routeStatic("/b.xml", 200, fixture("atom.xml"));
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        AccountRecord rl; rl.kind = "readlater"; rl.name = "RL"; s.addAccount(rl);
        FeedRecord fa; fa.accountId = acc; fa.url = srv.baseUrl() + "/a.xml"; fa.title = "A"; const qint64 feedA = s.upsertFeed(fa);
        FeedRecord fb; fb.accountId = acc; fb.url = srv.baseUrl() + "/b.xml"; fb.title = "B"; s.upsertFeed(fb);
        SyncEngine e(s); useLocal(e);
        QSignalSpy syncing(&e, &SyncEngine::syncingChanged);
        QSignalSpy finishedAcc(&e, &SyncEngine::accountFinished);
        QSignalSpy progress(&e, &SyncEngine::progress);
        RUN_AND_WAIT(e, e.refreshAll());
        QVERIFY(!e.isSyncing());
        QCOMPARE(syncing.count(), 2);
        QCOMPARE(finishedAcc.count(), 1);
        QCOMPARE(finishedAcc[0][1].toString(), QString());
        QVERIFY(progress.count() >= 2);
        QCOMPARE(s.articles({ViewKind::All}).size(), 5);
        const auto feed = *s.feed(feedA);
        QCOMPARE(feed.etag, "\"e1\"");
        QCOMPARE(feed.failCount, 0);
        QCOMPARE(feed.nextRefreshAt, kNow);           // due at the next tick, not one interval later
        QCOMPARE(feed.siteUrl, "https://example.com/");
        QCOMPARE(s.account(acc)->lastSyncAt, kNow);
    }
    void skipsFeedsNotDueUnlessForced() {
        FakeHttpServer srv;
        srv.routeStatic("/a.xml", 200, fixture("rss2.xml"));
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord fa; fa.accountId = acc; fa.url = srv.baseUrl() + "/a.xml"; fa.title = "A";
        const qint64 id = s.upsertFeed(fa);
        auto rec = *s.feed(id); rec.nextRefreshAt = kNow + 1000; s.updateFeed(rec);
        SyncEngine e(s); useLocal(e);
        RUN_AND_WAIT(e, e.refreshAll());
        QCOMPARE(srv.requests.size(), 0);
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(srv.requests.size(), 1);
    }
    void backsOffOnFailureAndRecovers() {
        FakeHttpServer srv;
        int status = 500;
        srv.route("/f.xml", [&](const FakeHttpServer::Request&) {
            FakeHttpServer::Response r; r.status = status; if (status == 200) r.body = fixture("rss2.xml"); return r;
        });
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = srv.baseUrl() + "/f.xml"; f.title = "F"; const qint64 id = s.upsertFeed(f);
        SyncEngine e(s); useLocal(e);
        RUN_AND_WAIT(e, e.refreshAll(true));
        auto rec = *s.feed(id);
        QCOMPARE(rec.failCount, 1);
        QVERIFY(!rec.lastError.isEmpty());
        QCOMPARE(rec.nextRefreshAt, kNow + 15 * 60 * 2);
        RUN_AND_WAIT(e, e.refreshAll(true));
        rec = *s.feed(id);
        QCOMPARE(rec.failCount, 2);
        QCOMPARE(rec.nextRefreshAt, kNow + 15 * 60 * 4);
        status = 200;
        RUN_AND_WAIT(e, e.refreshAll(true));
        rec = *s.feed(id);
        QCOMPARE(rec.failCount, 0);
        QVERIFY(rec.lastError.isEmpty());
        QCOMPARE(rec.nextRefreshAt, kNow);           // due at the next tick, not one interval later
    }
    void backoffIsCappedAtOneDay() {
        Store s; QVERIFY(s.open(":memory:"));
        SyncEngine e(s); e.setIntervalMinutes(15);
        QCOMPARE(e.backoffSeconds(0), 15 * 60);
        QCOMPARE(e.backoffSeconds(3), 15 * 60 * 8);
        QCOMPARE(e.backoffSeconds(20), 86400);
        e.setIntervalMinutes(0);
        QCOMPARE(e.backoffSeconds(1), 15 * 60 * 2);   // manual mode uses 15 min as the base
    }
    void notModifiedKeepsArticlesAndResetsFailures() {
        FakeHttpServer srv;
        srv.routeStatic("/f.xml", 304, "");
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = srv.baseUrl() + "/f.xml"; f.title = "F"; const qint64 id = s.upsertFeed(f);
        auto rec = *s.feed(id); rec.failCount = 2; rec.lastError = "old"; rec.etag = "\"x\""; s.updateFeed(rec);
        SyncEngine e(s); useLocal(e);
        RUN_AND_WAIT(e, e.refreshAll(true));
        rec = *s.feed(id);
        QCOMPARE(rec.failCount, 0);
        QVERIFY(rec.lastError.isEmpty());
        QCOMPARE(rec.etag, "\"x\"");
        QCOMPARE(rec.nextRefreshAt, kNow);           // 304 is a success path too: due at the next tick
    }
    void successfulFeedIsDueAtNextTick() {
        FakeHttpServer srv;
        srv.routeStatic("/a.xml", 200, fixture("rss2.xml"));
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord fa; fa.accountId = acc; fa.url = srv.baseUrl() + "/a.xml"; fa.title = "A"; s.upsertFeed(fa);
        qint64 clock = kNow;
        SyncEngine e(s);
        e.setSourceFactory([this](const AccountRecord& a, QObject* parent) -> Source* {
            if (a.kind != "local") return nullptr;
            return new LocalSource(&nam, parent);
        });
        e.setClock([&clock] { return clock; });
        e.setIntervalMinutes(15);
        RUN_AND_WAIT(e, e.refreshAll(false));
        QCOMPARE(srv.requests.size(), 1);
        clock += 15 * 60;                             // the timer's next tick
        RUN_AND_WAIT(e, e.refreshAll(false));
        QCOMPARE(srv.requests.size(), 2);              // the feed is due again, not skipped
    }
    void emptyTitledFeedAdoptsParsedTitle() {
        FakeHttpServer srv;
        srv.routeStatic("/a.xml", 200, fixture("rss2.xml"));
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord fa; fa.accountId = acc; fa.url = srv.baseUrl() + "/a.xml";   // no title given
        const qint64 feedA = s.upsertFeed(fa);
        SyncEngine e(s); useLocal(e);
        RUN_AND_WAIT(e, e.refreshAll());
        QCOMPARE(s.feed(feedA)->title, "Example Blog");
    }
    void prunesOncePerDayAfterSync() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = "https://x/feed"; f.title = "F"; const qint64 feedId = s.upsertFeed(f);
        qint64 clock = kNow;
        SyncEngine e(s);
        e.setClock([&clock] { return clock; });         // no source factory: refreshAll just runs and finishes
        e.setRetentionDays(30);
        const auto seedOldRead = [&](const QString& guid) {
            ParsedItem it; it.guid = guid; it.title = guid;
            it.publishedAt = QDateTime::fromSecsSinceEpoch(kNow - 60 * 86400);
            s.upsertArticles(feedId, {it}, kNow - 60 * 86400);
            for (const auto& row : s.articles({ViewKind::All}))
                if (row.guid == guid) { s.setRead(row.id, true); return; }
        };
        seedOldRead("old1");
        RUN_AND_WAIT(e, e.refreshAll());
        QVERIFY(s.articles({ViewKind::All}).isEmpty());          // pruned on the first sync

        clock += 3600;
        seedOldRead("old2");
        RUN_AND_WAIT(e, e.refreshAll());
        QCOMPARE(s.articles({ViewKind::All}).size(), 1);         // <24h since last prune: skipped

        clock += 25 * 3600;
        RUN_AND_WAIT(e, e.refreshAll());
        QVERIFY(s.articles({ViewKind::All}).isEmpty());          // >=24h since last prune: pruned again
    }
    void refreshFeedFetchesOnlyThatFeed() {
        FakeHttpServer srv;
        srv.routeStatic("/a.xml", 200, fixture("rss2.xml"));
        srv.routeStatic("/b.xml", 200, fixture("atom.xml"));
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord fa; fa.accountId = acc; fa.url = srv.baseUrl() + "/a.xml"; fa.title = "A"; s.upsertFeed(fa);
        FeedRecord fb; fb.accountId = acc; fb.url = srv.baseUrl() + "/b.xml"; fb.title = "B"; const qint64 feedB = s.upsertFeed(fb);
        SyncEngine e(s); useLocal(e);
        RUN_AND_WAIT(e, e.refreshFeed(feedB));
        QCOMPARE(srv.requests.size(), 1);
        QCOMPARE(srv.requests[0].path, "/b.xml");
        QCOMPARE(s.articles({ViewKind::All}).size(), 2);
    }
    void reconcilesAuthoritativeSubscriptionsAndInsertsRemoteArticles() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = s.addAccount(a);
        FeedRecord stale; stale.accountId = acc; stale.url = "https://stale/feed"; stale.title = "Stale"; s.upsertFeed(stale);
        SyncEngine e(s);
        e.setClock([] { return kNow; });
        QList<PendingAction> pushed;
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* {
            auto* src = new FakeSource(parent);
            src->subs.authoritative = true;
            FolderRecord news; news.remoteId = "user/-/label/News"; news.title = "News";
            src->subs.folders << news;
            FeedRecord x; x.remoteId = "feed/https://x/feed"; x.url = "https://x/feed"; x.title = "X";
            FeedRecord y; y.remoteId = "feed/https://y/feed"; y.url = "https://y/feed"; y.title = "Y";
            src->subs.feeds << x << y;
            src->subs.feedFolderRemoteIds = {{"feed/https://x/feed", "user/-/label/News"}};
            ArticleRecord art; art.remoteId = "tag:google.com,2005:reader/item/1"; art.guid = art.remoteId;
            art.title = "Remote"; art.publishedAt = 10; art.fetchedAt = 10; art.feedRemoteId = "feed/https://x/feed";
            src->batch.remoteArticles << art;
            src->pushedSink = &pushed;
            return src;
        });
        ActionQueue q(s);
        FeedRecord tmp; tmp.accountId = acc; tmp.url = "https://tmp/feed"; tmp.title = "T"; const qint64 tmpFeed = s.upsertFeed(tmp);
        ParsedItem it; it.guid = "g"; it.title = "g"; s.upsertArticles(tmpFeed, {it}, 1);
        q.record(acc, s.articles({ViewKind::All})[0].id, "read", 1);
        RUN_AND_WAIT(e, e.refreshAll(true));
        const auto feeds = s.feeds(acc);
        QCOMPARE(feeds.size(), 2);
        QVERIFY(std::none_of(feeds.begin(), feeds.end(), [](const FeedRecord& f) { return f.url == "https://stale/feed"; }));
        const auto folders = s.folders(acc);
        QCOMPARE(folders.size(), 1);
        const auto x = std::find_if(feeds.begin(), feeds.end(), [](const FeedRecord& f) { return f.url == "https://x/feed"; });
        QVERIFY(x != feeds.end());
        QCOMPARE(*x->folderId, folders[0].id);
        const auto arts = s.articles({ViewKind::All});
        QCOMPARE(arts.size(), 1);
        QCOMPARE(arts[0].title, "Remote");
        QCOMPARE(arts[0].feedId, x->id);
        QCOMPARE(pushed.size(), 1);                       // queue drained before fetching
        QCOMPARE(s.pendingActionCount(), 0);
    }
    void factoryReturningNullSkipsAccount() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord rl; rl.kind = "readlater"; rl.name = "RL"; s.addAccount(rl);
        SyncEngine e(s);
        e.setSourceFactory([](const AccountRecord&, QObject*) -> Source* { return nullptr; });
        QSignalSpy accs(&e, &SyncEngine::accountFinished);
        RUN_AND_WAIT(e, e.refreshAll());
        QCOMPARE(accs.count(), 0);
    }
    void stateOnlyFeedWritesDoNotEmitStructuralSignal() {
        FakeHttpServer srv;
        srv.routeStatic("/a.xml", 200, fixture("rss2.xml"), {{"ETag", "\"e1\""}});
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord fa; fa.accountId = acc; fa.url = srv.baseUrl() + "/a.xml"; fa.title = "A"; fa.siteUrl = "https://example.com/";
        s.upsertFeed(fa);
        SyncEngine e(s); useLocal(e);
        RUN_AND_WAIT(e, e.refreshAll(true));                     // first fetch: articles + etag; title/siteUrl already set
        QSignalSpy structural(&s, &Store::feedsChanged);
        QSignalSpy state(&s, &Store::feedStateChanged);
        QSignalSpy articles(&s, &Store::articlesChanged);
        RUN_AND_WAIT(e, e.refreshAll(true));                     // second fetch: identical content
        QCOMPARE(structural.count(), 0);
        QCOMPARE(state.count(), 1);
        QCOMPARE(articles.count(), 0);                           // unchanged items → no articlesChanged
    }
    void applyBatchEmitsOnce() {
        FakeHttpServer srv;
        srv.routeStatic("/a.xml", 200, fixture("rss2.xml"), {{"ETag", "\"e1\""}});
        srv.routeStatic("/b.xml", 200, fixture("atom.xml"));
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord fa; fa.accountId = acc; fa.url = srv.baseUrl() + "/a.xml"; fa.title = "A"; s.upsertFeed(fa);
        FeedRecord fb; fb.accountId = acc; fb.url = srv.baseUrl() + "/b.xml"; fb.title = "B"; s.upsertFeed(fb);
        SyncEngine e(s); useLocal(e);
        QSignalSpy articles(&s, &Store::articlesChanged);
        RUN_AND_WAIT(e, e.refreshAll(true));                     // two feeds, both with brand-new items
        QCOMPARE(articles.count(), 1);                           // one applyBatch -> one emission, not one per feed
        QCOMPARE(s.articles({ViewKind::All}).size(), 5);
    }
    void appliesRemoteStateAfterItems() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = "https://x/feed"; f.title = "X"; f.remoteId = "feed/https://x/feed"; const qint64 feed = s.upsertFeed(f);
        ArticleRecord old; old.feedId = feed; old.remoteId = "tag:old"; old.guid = "tag:old"; old.title = "old"; old.publishedAt = 1; old.fetchedAt = 1;
        const qint64 oldId = s.insertRemoteArticle(old);
        SyncEngine e(s); e.setClock([] { return kNow; });
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* {
            auto* src = new FakeSource(parent);
            ArticleRecord fresh; fresh.remoteId = "tag:new"; fresh.guid = "tag:new"; fresh.title = "new"; fresh.publishedAt = 2; fresh.fetchedAt = 2; fresh.feedRemoteId = "feed/https://x/feed";
            src->batch.remoteArticles << fresh;
            src->state.available = true;
            src->state.unreadRemoteIds = {"tag:new"};                    // server says old is read, new unread
            src->state.starredRemoteIds = {"tag:old"};
            return src;
        });
        RUN_AND_WAIT(e, e.refreshAll(true));
        QVERIFY(s.article(oldId)->isRead);
        QVERIFY(s.article(oldId)->isStarred);
        const auto arts = s.articles({ViewKind::Unread});
        QCOMPARE(arts.size(), 1);
        QCOMPARE(arts[0].title, "new");
        QCOMPARE(s.account(acc)->lastSyncAt, kNow);
    }
    void finishAccountDoesNotClobberConcurrentWrites() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.authToken = "old"; const qint64 acc = s.addAccount(a);
        SyncEngine e(s); e.setClock([] { return kNow; });
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* {
            auto* src = new FakeSource(parent);
            src->onFetchItems = [&] { s.setAccountAuthToken(acc, "refreshed"); };   // token refreshed mid-sync
            return src;
        });
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(s.account(acc)->authToken, "refreshed");
        QCOMPARE(s.account(acc)->lastSyncAt, kNow);
    }
    void authFailureInDrainFinishesAccountWithoutFetching() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = "https://x/feed"; f.title = "X"; const qint64 feed = s.upsertFeed(f);
        ParsedItem it; it.guid = "g"; it.title = "g"; s.upsertArticles(feed, {it}, 1);
        ActionQueue q(s);
        q.record(acc, s.articles({ViewKind::All})[0].id, "read", 1);
        SyncEngine e(s); e.setClock([] { return kNow; });
        FakeSource* captured = nullptr;
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* {
            auto* src = new FakeSource(parent);
            src->failActions.insert("read");
            src->failureMessage = "auth: token expired";
            captured = src;
            return src;
        });
        QSignalSpy finishedAcc(&e, &SyncEngine::accountFinished);
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(finishedAcc.count(), 1);
        QVERIFY(finishedAcc[0][1].toString().startsWith("auth:"));
        QVERIFY(captured);
        QCOMPARE(captured->subsCalls, 0);                                 // never got to fetchSubscriptions
        const auto pending = s.pendingActions(acc);
        QCOMPARE(pending.size(), 1);
        QCOMPARE(pending[0].attempts, 0);                                 // auth failures never count as attempts
    }
    void refreshAllSkipsSignedOutAccountsUnlessForced() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.lastError = "auth: token expired";
        const qint64 acc = s.addAccount(a);
        SyncEngine e(s); e.setClock([] { return kNow; });
        int constructedFor = 0;
        e.setSourceFactory([&](const AccountRecord& acct, QObject* parent) -> Source* {
            constructedFor = acct.id;
            return new FakeSource(parent);
        });
        QSignalSpy finishedAcc(&e, &SyncEngine::accountFinished);
        RUN_AND_WAIT(e, e.refreshAll(false));
        QCOMPARE(constructedFor, 0);
        QCOMPARE(finishedAcc.count(), 0);
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(constructedFor, acc);
        QCOMPARE(finishedAcc.count(), 1);
    }
    void removingAccountMidSyncFinishesQuietly() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = "https://x/feed"; f.title = "X"; f.remoteId = "feed/https://x/feed"; s.upsertFeed(f);
        SyncEngine e(s); e.setClock([] { return kNow; });
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* {
            auto* src = new FakeSource(parent);
            src->onFetchItems = [&] { s.removeAccount(acc); };   // account removed mid-sync, before applyBatch runs
            ArticleRecord art; art.remoteId = "tag:new"; art.guid = "tag:new"; art.title = "new";
            art.publishedAt = 1; art.fetchedAt = 1; art.feedRemoteId = "feed/https://x/feed";
            src->batch.remoteArticles << art;
            src->state.available = true;
            return src;
        });
        QSignalSpy finishedAcc(&e, &SyncEngine::accountFinished);
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(finishedAcc.count(), 1);
        QCOMPARE(finishedAcc[0][1].toString(), QString());
        QVERIFY(!s.account(acc).has_value());
        QCOMPARE(s.feeds(acc).size(), 0);
        QCOMPARE(s.articles({ViewKind::All}).size(), 0);
    }
};
QTEST_GUILESS_MAIN(tst_syncengine)
#include "tst_syncengine.moc"
