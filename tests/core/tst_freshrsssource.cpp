#include <QtTest>
#include <QNetworkAccessManager>
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "sources/FreshRssSource.h"
#include "FakeGReaderServer.h"
#include "Url.h"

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
        int idPageSize = 0;                                                   // 0: the source's default
        Env(QNetworkAccessManager* nam) {
            AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.endpoint = srv.baseUrl(); a.username = "me@example.com"; a.authToken = "AUTHTOKEN";
            acc = store.addAccount(a);
            engine.setClock([] { return kNow; });
            engine.setSourceFactory([this, nam](const AccountRecord& account, QObject* parent) -> Source* {
                if (account.kind != "freshrss") return nullptr;
                auto* src = new FreshRssSource(nam, account, store.feeds(account.id), store.folders(account.id), parent);
                src->setClock([] { return kNow; });
                if (idPageSize > 0) src->setIdPageSize(idPageSize);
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
    void subscriptionEditsRequireConfirmation() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        using Kind = SubscriptionChange::Kind;
        const auto article = *e.store.articleByRemoteId(e.acc, e.srv.items.first().longId);
        e.engine.queue().record(e.acc, article.id, "star", kNow);
        SubscriptionChange change{Kind::RenameFeed};
        change.accountId = e.acc;
        change.feedId = article.feedId;
        change.title = "R&D/<Lab>, café's news?";
        auto apply = [&](bool success) {
            std::optional<Result<Unit>> reply;
            RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
            QVERIFY(reply);
            QCOMPARE(reply->ok, success);
        };
        // An expired session sends nothing, keeps the queue and asks for sign-in like a refresh.
        e.srv.validToken = "expired";
        QSignalSpy finished(&e.engine, &SyncEngine::accountFinished);
        apply(false);
        QCOMPARE(finished.size(), 1);
        QVERIFY(finished.first().at(1).toString().startsWith("auth:"));
        QVERIFY(e.store.account(e.acc)->lastError.startsWith("auth:"));
        e.srv.validToken = "AUTHTOKEN";
        QVERIFY(e.store.article(article.id));
        QCOMPARE(e.store.pendingActionCount(), 1);
        QVERIFY(e.srv.editCalls.isEmpty());
        QCOMPARE(e.srv.subscriptionWrites, 0);
        // Queued edits are delivered before the subscription changes.
        for (int status : {400, 200}) {
            e.srv.overridePath = "/reader/api/0/subscription/edit";
            e.srv.overrideStatus = status;
            e.srv.overrideBody = "OK";
            apply(false);
            QCOMPARE(e.store.feed(article.feedId)->title, "Site");
        }
        QVERIFY(e.store.article(article.id));
        QCOMPARE(e.store.pendingActionCount(), 0);
        QCOMPARE(e.srv.editCalls.size(), 1);
        // Expiry with nothing queued is reported by the listing itself.
        e.srv.validToken = "expired";
        finished.clear();
        apply(false);
        QCOMPARE(finished.size(), 1);
        QVERIFY(finished.first().at(1).toString().startsWith("auth:"));
        e.srv.validToken = "AUTHTOKEN";
        e.srv.rejectWriteTokenOnce = true;
        apply(true);
        // FreshRSS lists punctuation as full-width look-alikes.
        QCOMPARE(e.store.feed(article.feedId)->title, QStringLiteral("R＆D／＜Lab＞， café’s news？"));
        // A garbled reply can follow an applied write.
        change.title = "Plain";
        e.srv.editReply = "<html>proxy</html>";
        apply(true);
        e.srv.editReply = "OK";
        QCOMPARE(e.store.feed(article.feedId)->title, change.title);
        change = SubscriptionChange{Kind::Subscribe};
        change.accountId = e.acc;
        change.url = "https://new/feed?a=1&b=2";
        change.title = "New";
        e.srv.editStatus = 504; // committed before the gateway timed out
        apply(true);
        e.srv.editStatus = 200;
        apply(true);
        QCOMPARE(e.srv.subscriptionWrites, 3);
        // A rejected edit stays queued, and unsubscribing would delete it.
        e.engine.queue().record(e.acc, article.id, "unstar", kNow);
        e.srv.overridePath = "/reader/api/0/edit-tag";
        e.srv.overrideStatus = 400;
        change = SubscriptionChange{Kind::Unsubscribe};
        change.accountId = e.acc;
        change.feedId = article.feedId;
        apply(false);
        QCOMPARE(e.srv.subscriptionWrites, 3);
        QVERIFY(e.store.article(article.id));
        QCOMPARE(e.store.pendingActionCount(), 1);
        QCOMPARE(e.store.feeds(e.acc).size(), 3);
        change = SubscriptionChange{Kind::MoveFeed};
        change.accountId = e.acc;
        for (const auto& f : e.store.feeds(e.acc)) if (f.url == "https://new/feed?a=1&b=2") change.feedId = f.id;
        QVERIFY(change.feedId);
        change.folderId = e.store.folders(e.acc).first().id;
        apply(true);
        QCOMPARE(e.store.feed(change.feedId)->folderId.value_or(0), change.folderId);
        change.kind = Kind::Unsubscribe;
        change.folderId = 0;
        e.srv.overridePath = "/reader/api/0/subscription/list";
        e.srv.overrideSkip = 1;
        e.srv.overrideBody = R"({"subscriptions":[]})";
        apply(false);
        QVERIFY(e.store.feed(change.feedId));
        apply(true);
        QVERIFY(!e.store.feed(change.feedId));
        QVERIFY(e.store.article(article.id));
        QCOMPARE(e.store.pendingActionCount(), 0);
        QCOMPARE(e.srv.editCalls.size(), 2);
    }
    void unreadCorrectionsGoInOneEdit() {
        QNetworkAccessManager nam;
        Env e(&nam);
        seedServer(e.srv);
        e.srv.items[0].read = e.srv.items[3].read = true;
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        const auto two = e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000001");
        const auto three = e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000004");
        QVERIFY(two && three && two->isRead && three->isRead);
        e.store.setRead(two->id, false);
        e.store.setRead(three->id, false);
        QVERIFY(e.engine.queue().recordReads(e.acc, {two->id, three->id}, kNow, false));
        e.srv.editCalls.clear();
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        QCOMPARE(e.srv.editCalls, QStringList{"remove:user/-/state/com.google/read|" + two->remoteId + "," + three->remoteId});
        QVERIFY(!e.srv.items[0].read && !e.srv.items[3].read);
        QCOMPARE(e.store.pendingActionCount(), 0);
    }
    void folderReadIsDeliveredBeforeMovingItsFeed() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        const auto folder = e.store.folders(e.acc).first();
        const auto site = *e.store.articleByRemoteId(e.acc, e.srv.items.first().longId);
        QVERIFY(e.store.feed(site.feedId)->folderId == folder.id);
        QVERIFY(e.engine.queue().recordMarkAllRead(e.acc, "folder:" + QString::number(folder.id), kNow, kNow));
        SubscriptionChange change{SubscriptionChange::Kind::MoveFeed};
        change.accountId = e.acc;
        change.feedId = site.feedId;
        change.category = "Elsewhere";
        int writesAtMarkAll = -1;
        change.cancelled = [&] { writesAtMarkAll = e.srv.markAllCalls.size(); return false; };
        std::optional<Result<Unit>> reply;
        RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
        QVERIFY(reply && reply->ok);
        QCOMPARE(writesAtMarkAll, 1);
        QVERIFY(e.srv.markAllCalls.first().startsWith("user/-/label/News|"));
        QCOMPARE(e.store.pendingActionCount(), 0);
        QVERIFY(e.store.feed(site.feedId)->folderId != folder.id);
        const auto moved = *e.store.feed(site.feedId)->folderId;
        const auto writes = e.srv.subscriptionWrites;
        QSignalSpy started(&e.engine, &SyncEngine::accountStarted);
        // A folder read the server rejected stays queued, so its articles cannot change yet.
        QVERIFY(e.engine.queue().recordMarkAllRead(e.acc, "folder:" + QString::number(moved), kNow, kNow));
        e.srv.overridePath = "/reader/api/0/mark-all-as-read";
        e.srv.overrideStatus = 400;
        change.category = "News";
        change.cancelled = {};
        reply.reset();
        RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
        QVERIFY(reply && !reply->ok);
        QCOMPARE(started.size(), 1);
        QCOMPARE(e.srv.subscriptionWrites, writes);
        QCOMPARE(e.store.pendingActionCount(), 1);
        // One queued after the drain stops the write.
        change.cancelled = [&] {
            if (e.store.pendingActionCount() == 0)
                e.engine.queue().recordMarkAllRead(e.acc, "folder:" + QString::number(moved), kNow, kNow);
            return false;
        };
        reply.reset();
        RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
        QVERIFY(reply && !reply->ok);
        QCOMPARE(reply->error, "Sync pending folder changes first.");
        QCOMPARE(e.srv.subscriptionWrites, writes);
        QCOMPARE(e.store.pendingActionCount(), 1);
        // One queued while the write is in flight blocks the local commit.
        change.cancelled = {};
        e.srv.onSubscriptionEdit = [&] {
            if (e.store.pendingActionCount() == 0)
                e.engine.queue().recordMarkAllRead(e.acc, "folder:" + QString::number(moved), kNow, kNow);
        };
        reply.reset();
        RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
        QVERIFY(reply && !reply->ok);
        QVERIFY(reply->error.startsWith("FreshRSS saved the change"));
        QCOMPARE(e.srv.subscriptionWrites, writes + 1);
        QCOMPARE(*e.store.feed(site.feedId)->folderId, moved);
        QCOMPARE(e.store.pendingActionCount(), 1);
    }
    void categoryRenameKeepsTheFolder() {
        Env e(&nam); seedServer(e.srv);
        e.srv.subscriptions[1].categories = {{"user/-/label/Other", "Other"}};
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        FolderRecord news;
        for (const auto& f : e.store.folders(e.acc)) if (f.title == "News") news = f;
        const auto site = *e.store.articleByRemoteId(e.acc, e.srv.items.first().longId);
        SubscriptionChange change{SubscriptionChange::Kind::RenameFolder};
        change.accountId = e.acc;
        change.folderId = news.id;
        std::optional<Result<Unit>> reply;
        const auto apply = [&] {
            reply.reset();
            RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
            QVERIFY(reply);
        };
        // Another category already has the name, regardless of case.
        change.title = "other";
        apply();
        QCOMPARE(reply->error, "FreshRSS already has a category named “Other”.");
        QCOMPARE(e.srv.subscriptionWrites, 0);
        // Applied, but answered with an error: the retry confirms without a second write.
        change.title = "Tech & World";
        e.srv.editStatus = 400;
        apply();
        QVERIFY(!reply->ok);
        QCOMPARE(e.store.folder(news.id)->title, "News");
        e.srv.editStatus = 200;
        apply();
        QVERIFY2(reply->ok, qPrintable(reply->error));
        QCOMPARE(e.srv.subscriptionWrites, 1);
        const auto renamed = e.store.folder(news.id);
        QVERIFY(renamed);
        QCOMPARE(renamed->title, "Tech & World");
        QCOMPARE(renamed->remoteId, "user/-/label/Tech & World");
        QCOMPARE(e.store.feed(site.feedId)->folderId.value_or(0), news.id);
        QVERIFY(e.store.article(site.id));
        // FreshRSS answers OK but keeps the name when it cannot rename, e.g. an empty category already has it.
        change.folderRemoteId = renamed->remoteId;
        change.title = "Archive";
        e.srv.onSubscriptionEdit = [&] { e.srv.subscriptions[0].categories = {{renamed->remoteId, renamed->title}}; };
        apply();
        QCOMPARE(reply->error, "FreshRSS kept the name “Tech & World”. Another category or label may already be named “Archive”.");
        QCOMPARE(e.store.folder(news.id)->title, "Tech & World");
    }
    void categoryRenameChecksTheFeedsItHolds() {
        Env e(&nam); seedServer(e.srv);
        e.srv.subscriptions[1].categories = {{"user/-/label/Tech", "Tech"}};
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        FolderRecord news, tech;
        for (const auto& f : e.store.folders(e.acc)) (f.title == "News" ? news : tech) = f;
        QVERIFY(news.id && tech.id);
        SubscriptionChange change{SubscriptionChange::Kind::RenameFolder};
        change.accountId = e.acc;
        change.folderId = news.id;
        change.folderRemoteId = news.remoteId;
        change.title = "Tech";
        std::optional<Result<Unit>> reply;
        const auto apply = [&] {
            reply.reset();
            RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
            QVERIFY(reply);
        };
        // News was deleted elsewhere and its feed went to the default category. Tech holding
        // other feeds is no sign that this rename already happened.
        e.srv.subscriptions[0].categories = {e.srv.defaultCategory};
        apply();
        QCOMPARE(reply->error, "Category no longer available");
        QCOMPARE(e.srv.subscriptionWrites, 0);
        QCOMPARE(e.store.folder(news.id)->remoteId, news.remoteId);
        // Tech was deleted elsewhere instead, but Rill still has its row.
        e.srv.subscriptions[0].categories = {{news.remoteId, "News"}};
        e.srv.subscriptions[1].categories = {e.srv.defaultCategory};
        apply();
        QVERIFY2(reply->ok, qPrintable(reply->error));
        QCOMPARE(e.srv.subscriptionWrites, 1);
        QCOMPARE(e.store.folder(news.id)->remoteId, "user/-/label/Tech");
        QVERIFY(!e.store.folder(tech.id));
        FeedRecord other;
        for (const auto& f : e.store.feeds(e.acc)) if (f.remoteId == "feed/https://other/feed") other = f;
        QVERIFY(other.folderId && *other.folderId != news.id);
        QCOMPARE(e.store.folder(*other.folderId)->title, "Uncategorized");
    }
    void categoryRemovalMovesFeedsToDefault() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        const auto news = e.store.folders(e.acc).first();
        const auto starred = *e.store.articleByRemoteId(e.acc, e.srv.items[1].longId);
        QVERIFY(starred.isStarred);
        SubscriptionChange change{SubscriptionChange::Kind::RemoveFolder};
        change.accountId = e.acc;
        change.folderId = news.id;
        std::optional<Result<Unit>> reply;
        const auto apply = [&] {
            reply.reset();
            RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
            QVERIFY(reply);
        };
        // A folder read still queued would follow the feeds into another category.
        QVERIFY(e.engine.queue().recordMarkAllRead(e.acc, "folder:" + QString::number(news.id), kNow, kNow));
        e.srv.overridePath = "/reader/api/0/mark-all-as-read";
        e.srv.overrideStatus = 400;
        apply();
        QCOMPARE(reply->error, "Sync pending folder changes first.");
        QCOMPARE(e.srv.subscriptionWrites, 0);
        // The queued read goes out first this time. FreshRSS deletes the category but answers
        // with an error; the retry finds it gone and confirms without a second write.
        e.srv.editStatus = 400;
        apply();
        QVERIFY(!reply->ok);
        QCOMPARE(e.srv.subscriptionWrites, 1);
        QVERIFY(e.store.folder(news.id));
        e.srv.editStatus = 200;
        apply();
        QVERIFY2(reply->ok, qPrintable(reply->error));
        QCOMPARE(e.srv.subscriptionWrites, 1);
        QVERIFY(!e.store.folder(news.id));
        const auto feed = e.store.feed(starred.feedId);
        QVERIFY(feed && feed->folderId);
        QCOMPARE(e.store.folder(*feed->folderId)->title, "Uncategorized");
        QVERIFY(e.store.article(starred.id)->isStarred);
        // FreshRSS answers OK for its default category but keeps it.
        change.folderId = *feed->folderId;
        apply();
        QCOMPARE(reply->error, "FreshRSS kept “Uncategorized”, probably because it is the default category.");
        QVERIFY(e.store.folder(change.folderId));
    }
    void categoryRemovalLeavesAnotherCaseAlone() {
        // FreshRSS on SQLite or PostgreSQL keeps "News" and "news" apart.
        Env e(&nam); seedServer(e.srv);
        e.srv.labelCase = Qt::CaseSensitive;
        e.srv.subscriptions[1].categories = {{"user/-/label/news", "news"}};
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        FolderRecord news;
        for (const auto& f : e.store.folders(e.acc)) if (f.title == "News") news = f;
        QVERIFY(news.id);
        SubscriptionChange change{SubscriptionChange::Kind::RemoveFolder};
        change.accountId = e.acc;
        change.folderId = news.id;
        change.folderRemoteId = news.remoteId;
        std::optional<Result<Unit>> reply;
        RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
        QVERIFY2(reply && reply->ok, qPrintable(reply ? reply->error : QString()));
        QVERIFY(!e.store.folder(news.id));
        QStringList titles;
        for (const auto& f : e.store.folders(e.acc)) titles << f.title;
        titles.sort();
        QCOMPARE(titles, QStringList({"Uncategorized", "news"}));
    }
    void feedLeavesItsCategoryForTheDefault() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        const auto news = e.store.folders(e.acc).first();
        const auto site = *e.store.articleByRemoteId(e.acc, e.srv.items.first().longId);
        SubscriptionChange change{SubscriptionChange::Kind::MoveFeed};
        change.accountId = e.acc;
        change.feedId = site.feedId;
        std::optional<Result<Unit>> reply;
        RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
        QVERIFY2(reply && reply->ok, qPrintable(reply ? reply->error : QString()));
        const auto moved = e.store.feed(site.feedId)->folderId;
        QVERIFY(moved && *moved != news.id);
        QCOMPARE(e.store.folder(*moved)->title, "Uncategorized");
        reply.reset();
        RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
        QCOMPARE(reply->error, "FreshRSS kept the feed in “Uncategorized”, probably its default category.");
    }
    void moveConfirmsCategoryFoundWithoutCase() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        const auto news = e.store.folders(e.acc).first();
        FeedRecord other;
        for (const auto& f : e.store.feeds(e.acc)) if (f.remoteId == "feed/https://other/feed") other = f;
        QVERIFY(other.id && !other.folderId);
        SubscriptionChange change{SubscriptionChange::Kind::MoveFeed};
        change.accountId = e.acc;
        change.feedId = other.id;
        change.category = "news";
        std::optional<Result<Unit>> reply;
        RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
        QVERIFY(reply && reply->ok);
        QCOMPARE(e.store.feed(other.id)->folderId.value_or(0), news.id);
        QCOMPARE(e.store.folders(e.acc).size(), 1);
    }
    void subscriptionChangeStopsBeforeWriteWhenCancelled() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        const auto feed = e.store.feeds(e.acc).first();
        SubscriptionChange change{SubscriptionChange::Kind::Unsubscribe};
        change.accountId = e.acc;
        change.feedId = feed.id;
        // Checked when the job starts and again just before the write.
        const auto attempt = [&](std::function<bool(int)> cancelledOnCall, int expectedCalls, bool network) {
            int calls = 0;
            change.cancelled = [&calls, cancelledOnCall] { return cancelledOnCall(++calls); };
            std::optional<Result<Unit>> reply;
            const auto requests = e.srv.requests().size();
            RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
            QVERIFY(reply && !reply->ok);
            QCOMPARE(calls, expectedCalls);
            QCOMPARE(e.srv.requests().size() > requests, network);
            QCOMPARE(e.srv.subscriptionWrites, 0);
        };
        attempt([](int) { return true; }, 1, false);
        // The dialog closed while the listing was in flight.
        attempt([](int call) { return call > 1; }, 2, true);
        // The account was removed while the listing was in flight.
        attempt([&](int call) { if (call > 1) e.store.removeAccount(e.acc); return false; }, 2, true);
        QCOMPARE(e.srv.subscriptions.size(), 2);
    }
    void confirmationKeepsFeedsAddedByAnotherWriter() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        const auto feed = e.store.feeds(e.acc).first();
        SubscriptionChange change{SubscriptionChange::Kind::RenameFeed};
        change.accountId = e.acc;
        change.feedId = feed.id;
        change.title = "Renamed";
        qint64 added = 0;
        // Another connection syncs a new subscription while the edit is in flight.
        change.cancelled = [&] {
            if (!added) {
                FeedRecord f; f.accountId = e.acc; f.remoteId = "feed/https://third/feed"; f.url = "https://third/feed"; f.title = "Third";
                added = e.store.upsertFeed(f);
            }
            return false;
        };
        std::optional<Result<Unit>> reply;
        RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
        QVERIFY(reply && !reply->ok);
        QVERIFY(added && e.store.feed(added));
        QCOMPARE(e.srv.subscriptionWrites, 1);
        QCOMPARE(e.store.feed(feed.id)->title, feed.title);
        // The adjacent case: nothing else changed, so the confirmation is applied.
        change.cancelled = {};
        e.srv.subscriptions << FakeGReaderServer::Subscription{"feed/https://third/feed", "Third", "https://third/feed", {}, {}};
        reply.reset();
        RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
        QVERIFY(reply && reply->ok);
        QCOMPARE(e.store.feed(feed.id)->title, "Renamed");
        QVERIFY(e.store.feed(added));
    }
    void subscribeConfirmsRedirectTarget() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        e.srv.subscribeStoresUrl = "https://moved/feed";
        SubscriptionChange change{SubscriptionChange::Kind::Subscribe};
        change.accountId = e.acc;
        change.url = "https://old/feed";
        change.resolvedUrlHash = subscriptionHash(subscriptionUrl("https://moved/feed"));
        for (int writes : {1, 1}) {
            std::optional<Result<Unit>> reply;
            RUN_AND_WAIT(e.engine, e.engine.applySubscriptionChange(change, [&](auto r) { reply = r; }));
            QVERIFY(reply && reply->ok);
            QCOMPARE(e.srv.subscriptionWrites, writes);
        }
        QCOMPARE(e.store.feeds(e.acc).size(), 3);
    }
    void conflictingArticleStreamRollsBackAndCorrectedRetryAdvances() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        const auto original = e.store.articleByRemoteId(e.acc, e.srv.items[0].longId);
        QVERIFY(original);
        const auto next = item("0000000000000005", "new", kNow + 1);
        e.srv.items << next;
        e.srv.items[0].feedStreamId = "feed/https://other/feed";
        e.engine.setClock([] { return kNow + 60; });
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        QVERIFY(!e.store.account(e.acc)->lastError.isEmpty());
        QCOMPARE(e.store.account(e.acc)->lastSyncAt, kNow);
        QVERIFY(!e.store.articleByRemoteId(e.acc, next.longId));
        const auto kept = e.store.articleByRemoteId(e.acc, e.srv.items[0].longId);
        QVERIFY(kept);
        QCOMPARE(kept->id, original->id);
        e.srv.items[0].feedStreamId = "feed/https://site/feed";
        RUN_AND_WAIT(e.engine, e.engine.refreshAccount(e.acc));
        QCOMPARE(e.store.account(e.acc)->lastError, QString());
        QCOMPARE(e.store.account(e.acc)->lastSyncAt, kNow + 60);
        QVERIFY(e.store.articleByRemoteId(e.acc, next.longId));
    }
    void pendingFeedReadCannotFollowReplacementStream() {
        QTemporaryDir dir; const auto path = dir.filePath("pending.db");
        FakeGReaderServer srv;
        srv.subscriptions << FakeGReaderServer::Subscription{"feed/10", "Site", "https://site/feed", {}, {}};
        AccountRecord a; a.kind = "freshrss"; a.name = "Server"; a.endpoint = srv.baseUrl(); a.authToken = srv.validToken;
        const auto factory = [this](Store& store) {
            return [this, &store](const AccountRecord& account, QObject* parent) {
                return new FreshRssSource(&nam, account, store.feeds(account.id), store.folders(account.id), parent);
            };
        };
        qint64 feedId;
        {
            Store store; QVERIFY(store.open(path));
            a.username = srv.email; a.id = store.addAccount(a);
            SyncEngine engine(store); engine.setSourceFactory(factory(store));
            RUN_AND_WAIT(engine, engine.refreshAccount(a.id));
            QCOMPARE(store.feeds(a.id).size(), 1);
            feedId = store.feeds(a.id).first().id;
            srv.subscriptions.first().id = "feed/11";
            engine.refreshAccount(a.id);
            QVERIFY(engine.isSyncing());
            QVERIFY(engine.queue().recordMarkAllRead(a.id, "feed:" + QString::number(feedId), kNow, kNow));
            QTRY_VERIFY(!engine.isSyncing());
            QCOMPARE(store.pendingActionCount(), 1);
            QVERIFY(store.account(a.id)->lastError.contains("pending", Qt::CaseInsensitive));
        }
        Store store; QVERIFY(store.open(path));
        SyncEngine engine(store); engine.setSourceFactory(factory(store));
        RUN_AND_WAIT(engine, engine.refreshAccount(a.id));
        QCOMPARE(srv.markAllCalls.size(), 1);
        QCOMPARE(srv.markAllCalls.first().section('|', 0, 0), "feed/10");
        QCOMPARE(store.pendingActionCount(), 0);
        QVERIFY(store.account(a.id)->lastError.isEmpty());
        QCOMPARE(store.feed(feedId)->remoteId, "feed/11");
    }
    void partialSubscriptionsPreserveHistoryAndPendingActions() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const auto starred = e.store.articles({ViewKind::All, 0, 0, ViewFilter::Starred}).first();
        e.srv.overridePath = "/reader/api/0/subscription/list";
        e.srv.overrideBody = R"({"subscriptions":[{"id":"feed/https://other/feed"}],"continuation":"page2"})";
        QSignalSpy done(&e.engine, &SyncEngine::finished);
        e.engine.refreshAll(true);
        // Add an action after the queue drained, while the snapshot is in flight.
        e.engine.queue().record(e.acc, starred.id, "unread", kNow);
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(e.store.feeds(e.acc).size(), 2);
        QCOMPARE(e.store.articles({ViewKind::All}).size(), 3);
        QVERIFY(e.store.article(starred.id)->isStarred);
        QCOMPARE(e.store.pendingActionsFor(e.acc, starred.id).size(), 1);
        QVERIFY(e.store.account(e.acc)->lastError.startsWith("bad response:"));
    }
    void partialSubscriptionsLeaveTheLastCompleteSnapshotIntact_data() {
        QTest::addColumn<int>("status");
        QTest::addColumn<bool>("range");
        QTest::newRow("continuation") << 200 << false;
        QTest::newRow("partial-content") << 206 << false;
        QTest::newRow("content-range") << 200 << true;
    }
    void partialSubscriptionsLeaveTheLastCompleteSnapshotIntact() {
        QFETCH(int, status);
        QFETCH(bool, range);
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const auto other = e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000004");
        QVERIFY(other);
        e.srv.overridePath = "/reader/api/0/subscription/list";
        e.srv.overrideStatus = status;
        if (range) e.srv.overrideHeaders["Content-Range"] = "items 0-0/2";
        e.srv.overrideBody = status == 206 || range
            ? R"({"subscriptions":[{"id":"feed/https://site/feed"}]})"
            : R"({"subscriptions":[{"id":"feed/https://site/feed"}],"continuation":"page2"})";
        const auto checkpoint = e.store.account(e.acc)->lastSyncAt;
        e.engine.setClock([] { return kNow + 60; });
        // The drain has finished by the time the subscription response arrives.
        e.engine.refreshAll(true);
        e.engine.queue().record(e.acc, other->id, "star", kNow + 1);
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(e.store.account(e.acc)->lastSyncAt, checkpoint);
        QCOMPARE(e.store.pendingActionsFor(e.acc, other->id).size(), 1);
        QCOMPARE(e.store.feeds(e.acc).size(), 2);
        QCOMPARE(e.store.folders(e.acc).size(), 1);
        QVERIFY(e.store.article(other->id));
        QVERIFY(e.store.account(e.acc)->lastError.startsWith("bad response:"));
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.account(e.acc)->lastSyncAt, kNow + 60);
        QCOMPARE(e.store.pendingActionCount(), 0);
        QVERIFY(e.store.article(other->id));
    }
    void partialInitialContentsKeepCheckpoint_data() {
        QTest::addColumn<int>("status");
        QTest::addColumn<bool>("range");
        QTest::newRow("partial-content") << 206 << false;
        QTest::newRow("content-range") << 200 << true;
        QTest::newRow("continuation") << 200 << false;
    }
    void partialInitialContentsKeepCheckpoint() {
        QFETCH(int, status);
        QFETCH(bool, range);
        Env e(&nam); seedServer(e.srv);
        auto& old = e.srv.items[2];
        old.starred = true; // outside the recent window, only the initial POST retrieves it
        e.srv.overridePath = "/reader/api/0/stream/items/contents";
        e.srv.overrideStatus = status;
        if (range) e.srv.overrideHeaders["Content-Range"] = "items 0-0/4";
        e.srv.overrideBody = status == 200 && !range
            ? R"({"items":[],"continuation":"page2"})"
            : R"({"items":[{"id":"1","origin":{"streamId":"feed/https://site/feed"}}]})";
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.account(e.acc)->lastSyncAt, 0);
        QVERIFY(e.store.account(e.acc)->lastError.startsWith("bad response:"));
        QVERIFY(e.store.articles({ViewKind::All}).isEmpty());
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.account(e.acc)->lastSyncAt, kNow);
        const auto retrieved = e.store.articleByRemoteId(e.acc, old.longId);
        QVERIFY(retrieved && retrieved->isStarred);
        QCOMPARE(e.store.articles({ViewKind::All}).size(), 4);
    }
    void reversalAfterMalformedAcknowledgement_data() {
        QTest::addColumn<bool>("read");
        QTest::newRow("empty-read") << true;
        QTest::newRow("malformed-star") << false;
    }
    void reversalAfterMalformedAcknowledgement() {
        QFETCH(bool, read);
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const auto id = e.store.articleByRemoteId(e.acc, e.srv.items.first().longId)->id;
        const auto edit = [&](bool on) {
            if (read) e.store.setRead(id, on);
            else e.store.setStarred(id, on);
            const auto action = read ? (on ? "read" : "unread") : (on ? "star" : "unstar");
            e.engine.queue().record(e.acc, id, action, kNow);
        };
        edit(true);
        e.srv.editReply = read ? "" : "invalid";
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QVERIFY(read ? e.srv.items.first().read : e.srv.items.first().starred);
        QCOMPARE(e.store.pendingActionCount(), 1);
        edit(false);
        e.srv.editReply = "OK";
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.pendingActionCount(), 0);
        QVERIFY(!(read ? e.srv.items.first().read : e.srv.items.first().starred));
        QVERIFY(!(read ? e.store.article(id)->isRead : e.store.article(id)->isStarred));
    }
    void malformedSubscriptionCannotEraseLocalData() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        e.srv.overridePath = "/reader/api/0/subscription/list";
        e.srv.overrideBody = R"({"subscriptions":[{"id":"feed/https://site/feed"},null]})";
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.feeds(e.acc).size(), 2);
        QCOMPARE(e.store.articles({ViewKind::All}).size(), 3);
        QVERIFY(e.store.account(e.acc)->lastError.startsWith("bad response:"));
    }
    void malformedStateCannotMarkEverythingRead() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        e.srv.overridePath = "/reader/api/0/stream/items/ids";
        e.srv.overrideBody = R"({"itemRefs":[{}]})";
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.unreadCounts().perAccount.value(e.acc), 2);
    }
    void expiredLoginDuringStateSyncRequiresSignIn() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        e.srv.overridePath = "/reader/api/0/stream/items/ids";
        e.srv.overrideStatus = 401;
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QVERIFY(e.store.account(e.acc)->lastError.startsWith("auth:"));
    }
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
        const auto two = *e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000002");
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
        QVERIFY(e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000005").has_value());
        QVERIFY(e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000001")->isRead);
        QVERIFY(!e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000002")->isStarred);
        bool usedOt = false;
        for (int i = before; i < e.srv.requests().size(); ++i) if (e.srv.requests()[i].path.contains("stream/contents") && e.srv.requests()[i].query.contains("ot=")) usedOt = true;
        QVERIFY(usedOt);
    }
    void serverUnsubscribeRemovesFeedAndArticles() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.feeds(e.acc).size(), 2);
        QVERIFY(e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000001").has_value());   // "site" feed
        QVERIFY(e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000004").has_value());   // "other" feed
        // Unsubscribe "site" on the server: the next reconcile should drop the feed and cascade its articles.
        e.srv.subscriptions.removeIf([](const FakeGReaderServer::Subscription& s) { return s.id == "feed/https://site/feed"; });
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const auto feeds = e.store.feeds(e.acc);
        QCOMPARE(feeds.size(), 1);
        QCOMPARE(feeds[0].url, "https://other/feed");
        QVERIFY(!e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000001").has_value());
        QVERIFY(!e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000002").has_value());
        QVERIFY(e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000004").has_value());   // other feed's article remains
    }
    void pushesQueuedActionsBeforeFetching() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const auto one = *e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000001");
        e.store.setRead(one.id, true);
        e.engine.queue().record(e.acc, one.id, "read", kNow);
        e.engine.queue().recordMarkAllRead(e.acc, "feed:" + QString::number(one.feedId), kNow - 50, kNow);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QVERIFY(e.srv.editCalls.contains("add:user/-/state/com.google/read|tag:google.com,2005:reader/item/0000000000000001"));
        QCOMPARE(e.srv.markAllCalls.size(), 1);
        QVERIFY(e.srv.markAllCalls[0].startsWith("feed/https://site/feed|"));
        QCOMPARE(e.store.pendingActionCount(), 0);
        QVERIFY(e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000001")->isRead);   // server agreed
    }
    void authFailureSurfacesAndKeepsQueue() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        e.srv.validToken = "ROTATED";                                        // our stored token is now stale
        const auto one = *e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000001");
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
    void plusInFolderNameSurvivesMarkAllRead() {
        Env e(&nam);
        e.srv.subscriptions << FakeGReaderServer::Subscription{"feed/https://cpp/feed", "Cpp", "https://cpp/feed", "https://cpp/", {{"user/-/label/C++", "C++"}}};
        for (const QString n : {"1", "2"}) {
            auto it = item("000000000000000" + n, "cpp" + n, kNow - 100, false, false, "feed/https://cpp/feed");
            it.labels << "C++";
            e.srv.items << it;
        }
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const qint64 folderId = e.store.folders(e.acc)[0].id;
        QCOMPARE(e.store.unreadCount({ViewKind::Folder, folderId}), 2);
        e.store.markAllRead({ViewKind::Folder, folderId}, kNow);
        e.engine.queue().recordMarkAllRead(e.acc, "folder:" + QString::number(folderId), kNow, kNow);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.srv.markAllCalls.size(), 1);
        QVERIFY2(e.srv.markAllCalls[0].startsWith("user/-/label/C++|"), qPrintable(e.srv.markAllCalls[0]));
        QVERIFY(e.srv.items[0].read && e.srv.items[1].read);
        QCOMPARE(e.store.unreadCount({ViewKind::Folder, folderId}), 0);   // not flipped back by the reconcile
    }
    void stateIdsPageThroughEverything() {
        Env e(&nam); e.idPageSize = 2; seedServer(e.srv);
        for (int i = 5; i <= 9; ++i) e.srv.items << item(QString("%1").arg(i, 16, 16, QChar('0')), QString("u%1").arg(i), kNow - 1000 - i);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.account(e.acc)->lastError, QString());
        QCOMPARE(e.store.unreadCounts().perAccount.value(e.acc), 7);    // one, four, u5..u9: none lost past the first page
        int withContinuation = 0;
        for (const auto& r : e.srv.requests()) if (r.path.endsWith("/stream/items/ids") && r.query.contains("c=")) ++withContinuation;
        QCOMPARE(withContinuation, 3);                                      // unread: 2 + 2 + 2 + 1
    }
    void stateIdsFailureMidPagingAppliesNothing() {
        Env e(&nam); e.idPageSize = 2; seedServer(e.srv);
        for (int i = 5; i <= 9; ++i) e.srv.items << item(QString("%1").arg(i, 16, 16, QChar('0')), QString("u%1").arg(i), kNow - 1000 - i);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.unreadCounts().perAccount.value(e.acc), 7);
        // Page 2 of the unread ids fails: page 1 alone must not be taken for the whole unread set.
        e.srv.overridePath = "/reader/api/0/stream/items/ids"; e.srv.overrideSkip = 1; e.srv.overrideStatus = 503;
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QVERIFY(e.srv.overridePath.isEmpty());                              // the failure did happen
        QCOMPARE(e.store.unreadCounts().perAccount.value(e.acc), 7);
    }
    void stateIdsPastTheBoundAppliesNothing() {
        Env e(&nam); e.idPageSize = 1;
        e.srv.subscriptions << FakeGReaderServer::Subscription{"feed/https://site/feed", "Site", "https://site/feed", "https://site/", {}};
        for (int i = 1; i <= 25; ++i) e.srv.items << item(QString("%1").arg(i, 16, 16, QChar('0')), QString("n%1").arg(i), kNow - i);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.unreadCounts().perAccount.value(e.acc), 25);   // the first 20 pages are not applied as the full set
    }
    void failureMidItemPagingFailsTheSync() {
        Env e(&nam);
        e.srv.subscriptions << FakeGReaderServer::Subscription{"feed/https://site/feed", "Site", "https://site/feed", "https://site/", {}};
        for (int i = 1; i <= 600; ++i) e.srv.items << item(QString("%1").arg(i, 16, 16, QChar('0')), QString("n%1").arg(i), kNow - i, true);
        e.srv.overridePath = "/reader/api/0/stream/contents/user/-/state/com.google/reading-list"; e.srv.overrideSkip = 1; e.srv.overrideStatus = 502;
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QVERIFY(e.srv.overridePath.isEmpty());
        QVERIFY2(e.store.account(e.acc)->lastError.startsWith("network: http 502"), qPrintable(e.store.account(e.acc)->lastError));
        QCOMPARE(e.store.account(e.acc)->lastSyncAt, 0);                    // the window is fetched again next time
        QVERIFY(e.store.articles({ViewKind::All}).isEmpty());               // page 1 is not applied as a partial success
    }
    void incrementalWindowFollowsCrawlTime() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        auto late = item("0000000000000009", "late", kNow - 10 * 86400);    // published long ago, crawled just now
        late.crawled = kNow;
        e.srv.items << late;
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QVERIFY(e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000009").has_value());
    }
    void errorPrefixesPassThrough() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        AccountRecord account = *e.store.account(e.acc);
        FreshRssSource src(&nam, account, e.store.feeds(e.acc), e.store.folders(e.acc));
        const ArticleRecord one = *e.store.articleByRemoteId(e.acc, "tag:google.com,2005:reader/item/0000000000000001");
        PendingAction star; star.accountId = e.acc; star.articleId = one.id; star.action = "star";
        const auto push = [&](int status) {
            e.srv.overridePath = "/reader/api/0/edit-tag"; e.srv.overrideStatus = status;
            std::optional<Result<Unit>> r;
            src.pushAction(star, one, [&](Result<Unit> x) { r = x; });
            if (!QTest::qWaitFor([&] { return r.has_value(); }, 5000)) return QStringLiteral("timed out");
            return r->ok ? QStringLiteral("ok") : r->error;
        };
        QVERIFY(push(503).startsWith("network: http 503"));
        QVERIFY(push(400).startsWith("http 400: "));
        QVERIFY(push(403).startsWith("auth: "));
        QCOMPARE(push(200), "bad response: expected OK, got an empty body");
        std::optional<Result<SubscriptionSnapshot>> subs;
        e.srv.overridePath = "/reader/api/0/subscription/list"; e.srv.overrideStatus = 429;
        src.fetchSubscriptions({}, [&](Result<SubscriptionSnapshot> x) { subs = x; });
        QTRY_VERIFY(subs.has_value());
        QVERIFY2(subs->error.startsWith("network: http 429"), qPrintable(subs->error));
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
