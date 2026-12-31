#include "../AccountFixture.h"
#include <QtTest>
#include <QFile>
#include <QSqlError>
#include <QSqlQuery>
#include <QNetworkAccessManager>
#include <algorithm>
#include <limits>
#include <utility>
#include "store/Store.h"
#include "parse/Opml.h"
#include "Url.h"
#include "sync/SyncEngine.h"
#include "sources/LocalSource.h"
#include "FakeHttpServer.h"
#include "FakeSource.h"

using namespace rill;

static QByteArray fixture(const char* name) {
    QFile f(QStringLiteral(RILL_FIXTURES_DIR "/feeds/") + name);
    if (!f.open(QIODevice::ReadOnly)) qFatal("cannot open fixture %s", qPrintable(f.fileName()));
    return f.readAll();
}

// Sources with synchronous callbacks finish before the call returns, so the
// spy must exist before the call is made.
#define RUN_AND_WAIT(engine, call) \
    do { QSignalSpy done_(&(engine), &SyncEngine::finished); call; \
         QTRY_VERIFY_WITH_TIMEOUT(done_.count() == 1, 10000); } while (0)

static constexpr qint64 kRuleNow = 1'800'000'000;
// A server account with two feeds whose backlog is already here.
struct RuleEnv {
    Store store;
    SyncEngine engine{store};
    qint64 account = 0;
    ItemBatch batch;
    StateSnapshot state;
    QString stateError;
    QList<PendingAction> pushed;
    std::function<void()> onFetchItems;
    bool atomic = false;     // like Miniflux: subscriptions, articles and flags in one transaction of another connection

    explicit RuleEnv(const QString& path = ":memory:") {
        if (!store.open(path)) qFatal("cannot open the library");
        if (store.accounts().isEmpty()) {
            AccountRecord a; a.kind = "freshrss"; a.name = "R";
            FeedRecord f; f.accountId = rill::AccountFixture::insert(store, a); f.title = "F";
            f.url = "https://r/1"; f.remoteId = "feed/1"; store.upsertFeed(f);
            f.url = "https://r/2"; f.remoteId = "feed/2"; store.upsertFeed(f);
            store.setAccountSyncResult(f.accountId, kRuleNow - 60, {});
        }
        account = store.accounts().first().id;
        state.available = true;
        engine.setClock([] { return kRuleNow; });
        engine.setSourceFactory([this](const AccountRecord&, QObject* parent) {
            auto* source = new FakeSource(parent);
            source->batch = batch; source->state = state; source->stateError = stateError; source->pushedSink = &pushed; source->onFetchItems = onFetchItems;
            if (atomic) {
                source->subs.authoritative = source->subs.atomicImport = true;
                source->subs.feeds = store.feeds(account);
            }
            return source;
        });
    }
    // The article arrives unread and unstarred; the server's flags follow in the same refresh.
    void arrive(const QString& id, const QString& title, const QString& feed = "feed/1", qint64 published = kRuleNow) {
        ArticleRecord a; a.remoteId = a.guid = id; a.feedRemoteId = feed; a.title = title; a.publishedAt = published;
        a.url = "https://r/article/" + id;
        batch.remoteArticles << a;
        state.unreadRemoteIds << id;
    }
    void refresh() { QSignalSpy done(&engine, &SyncEngine::finished); engine.refreshAccount(account); QTRY_COMPARE(done.count(), 1); }
    ArticleRecord row(const QString& id) const { return store.articleByRemoteId(account, id).value_or(ArticleRecord{}); }
    QStringList queued() const {
        QStringList out;
        for (const auto& a : store.pendingActions(account)) out << a.action + ' ' + store.article(*a.articleId)->remoteId;
        return out;
    }
    qint64 rule(const QString& pattern, bool read, bool star) {
        FilterRule r; r.pattern = pattern; r.kind = FilterRule::Kind::Act; r.markRead = read; r.star = star;
        return store.saveFilterRule(r).id;
    }
};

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
    void failureReservesWriterBeforeCheckingFreshness() {
        QTemporaryDir dir;
        const auto path = dir.filePath("concurrent.db");
        Store store;
        QVERIFY(store.open(path));
        AccountRecord a; a.kind = "fake"; a.name = "Server"; a.id = rill::AccountFixture::insert(store, a);
        QVERIFY(store.setAccountSyncResult(a.id, kNow, {}));
        {
            auto writer = QSqlDatabase::addDatabase("QSQLITE", path);
            writer.setDatabaseName(path);
            writer.setConnectOptions("QSQLITE_BUSY_TIMEOUT=0");
            QVERIFY(writer.open());
            QSqlQuery success(writer);
            QVERIFY(success.prepare("UPDATE accounts SET last_sync_at=?, last_error='' WHERE id=?"));
            success.addBindValue(kNow + 60);
            success.addBindValue(a.id);
            struct FailingSource : FakeSource {
                using FakeSource::FakeSource;
                std::function<void()> duringCheck;
                bool isCurrent() const override { duringCheck(); return true; }
            };
            SyncEngine engine(store);
            QString errorCode;
            engine.setSourceFactory([&](const AccountRecord&, QObject* parent) {
                auto* source = new FailingSource(parent);
                source->itemsError = "auth: rejected";
                source->duringCheck = [&] {
                    success.exec();
                    errorCode = success.lastError().nativeErrorCode();
                };
                return source;
            });
            RUN_AND_WAIT(engine, engine.refreshAccount(a.id));
            QCOMPARE(errorCode, "5"); // SQLITE_BUSY only while the older failure is being published.
            QCOMPARE(store.account(a.id)->lastSyncAt, kNow);
            QCOMPARE(store.account(a.id)->lastError, "auth: rejected");
            QVERIFY(success.exec());
            QCOMPARE(store.account(a.id)->lastSyncAt, kNow + 60);
            QVERIFY(store.account(a.id)->lastError.isEmpty());
        }
        QSqlDatabase::removeDatabase(path);
    }

    void missingFeedIdentityDefersEditUntilSubscriptionRefresh() {
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord a; a.kind = "fake"; a.name = "Server"; a.id = rill::AccountFixture::insert(store, a);
        FeedRecord f; f.accountId = a.id; f.url = "https://example.test/rss"; f.id = store.upsertFeed(f);
        ArticleRecord item; item.feedId = f.id; item.title = item.guid = item.remoteId = "42"; item.isStarred = true;
        const auto id = store.insertRemoteArticle(item);
        SyncEngine e(store);
        e.queue().record(a.id, id, "star", kNow);
        QList<PendingAction> pushed;
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) {
            auto* src = new FakeSource(parent);
            src->caps.accountWideArticleIds = false;
            src->pushedSink = &pushed;
            src->subs.authoritative = true;
            auto listed = f; listed.remoteId = "10";
            src->subs.feeds << listed;
            return src;
        });
        RUN_AND_WAIT(e, e.refreshAccount(a.id));
        QVERIFY(pushed.isEmpty());
        QCOMPARE(store.feed(f.id)->remoteId, "10");
        QCOMPARE(store.pendingActionCount(), 1);
        QCOMPARE(store.pendingActions(a.id).first().attempts, 0);
        RUN_AND_WAIT(e, e.refreshAccount(a.id));
        QCOMPARE(pushed.size(), 1);
        QCOMPARE(store.pendingActionCount(), 0);
        QVERIFY(store.article(id)->isStarred);
    }
    void rejectedStateDefersPruningUntilReconciliation() {
        QTemporaryDir tmp;
        const auto path = tmp.filePath("retention.db");
        Store store, other; QVERIFY(store.open(path)); QVERIFY(other.open(path));
        AccountRecord a; a.kind = "freshrss"; a.name = "Server"; a.lastSyncAt = kNow - 60;
        a.id = rill::AccountFixture::insert(store, a);
        FeedRecord f; f.accountId = a.id; f.url = "https://example.test/rss"; f.remoteId = "10";
        f.id = store.upsertFeed(f);
        const auto add = [&](const QString& key) {
            ArticleRecord item; item.feedId = f.id; item.title = item.guid = item.remoteId = key;
            item.isRead = true; item.publishedAt = item.fetchedAt = 1;
            return store.insertRemoteArticle(item);
        };
        const auto saved = add("saved"), expired = add("expired");
        struct Delayed : FakeSource {
            using FakeSource::FakeSource;
            Callback<StateSnapshot> reply;
            void fetchStateIds(Callback<StateSnapshot> done) override { reply = std::move(done); }
        };
        SyncEngine e(store); e.setClock([] { return kNow; });
        Delayed* active = nullptr;
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) { return active = new Delayed(parent); });
        StateSnapshot state; state.available = true; state.starredRemoteIds.insert("saved");
        e.refreshAccount(a.id);
        QVERIFY(active && active->reply);
        AccountRecord unrelated; unrelated.kind = "local"; unrelated.name = "Local";
        QVERIFY(other.addAccount(unrelated));
        active->reply(Result<StateSnapshot>::success(state));
        QVERIFY(!store.account(a.id)->lastError.isEmpty());
        QVERIFY(store.article(saved) && store.article(expired));
        e.refreshAccount(a.id);
        QVERIFY(active->reply);
        active->reply(Result<StateSnapshot>::failure("network: offline"));
        QVERIFY(store.article(saved) && store.article(expired));
        e.refreshAccount(a.id);
        QVERIFY(active->reply);
        active->reply(Result<StateSnapshot>::success(state));
        QVERIFY(store.article(saved) && store.article(saved)->isStarred);
        QVERIFY(!store.article(expired));
    }
    void remoteManualRetentionIsPerAccount() {
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "Server";
        auto feed = [&] {
            FeedRecord f; f.accountId = rill::AccountFixture::insert(store, a); f.url = "https://example.test/rss"; f.remoteId = "10";
            return store.upsertFeed(f);
        };
        const auto first = feed(), second = feed();
        auto add = [&](qint64 id, QString key, bool star = false) {
            ArticleRecord item; item.feedId = id; item.remoteId = item.title = item.guid = key;
            item.publishedAt = 1; item.isRead = true; item.isStarred = star;
            return store.insertRemoteArticle(item);
        };
        const auto old = add(first, "old"), saved = add(first, "saved", true), other = add(second, "old");
        qint64 now = kNow;
        SyncEngine e(store); e.setIntervalMinutes(0); e.setClock([&] { return now; });
        e.setSourceFactory([](const AccountRecord&, QObject* parent) { return new FakeSource(parent); });
        RUN_AND_WAIT(e, e.refreshFeed(first));
        QVERIFY(!store.article(old));
        QVERIFY(store.article(other) && store.article(saved));
        const auto next = add(first, "next");
        now += 3600;
        RUN_AND_WAIT(e, e.refreshFeed(second));
        QVERIFY(!store.article(other));
        RUN_AND_WAIT(e, e.refreshFeed(first));
        QVERIFY(store.article(next));
        now += 86400;
        RUN_AND_WAIT(e, e.refreshFeed(first));
        QVERIFY(!store.article(next) && store.article(saved));
    }
    void replacementStreamCannotInheritPendingStar_data() {
        QTest::addColumn<QString>("incomingId");
        QTest::addColumn<QString>("incomingUrl");
        QTest::addColumn<int>("originalIndex"); // -1 when the original stream was omitted
        QTest::newRow("replacement") << "11" << "https://example.test/rss" << -1;
        QTest::newRow("missing ID") << "" << "https://example.test/rss" << -1;
        QTest::newRow("missing URL") << "10" << "" << -1;
        for (int index : {0, 1}) {
            QTest::addRow("duplicate URL original at %d", index) << "11" << "https://example.test/rss" << index;
            QTest::addRow("duplicate ID original at %d", index) << "10" << "https://example.test/other" << index;
        }
    }
    void replacementStreamCannotInheritPendingStar() {
        QFETCH(QString, incomingId);
        QFETCH(QString, incomingUrl);
        QFETCH(int, originalIndex);
        QTemporaryDir dir; const auto path = dir.filePath("stream.db");
        FeedRecord f; f.remoteId = "10"; f.url = "https://example.test/rss";
        qint64 id = 0;
        {
            Store store; QVERIFY(store.open(path));
            AccountRecord a; a.kind = "fake"; a.name = "Server";
            f.accountId = rill::AccountFixture::insert(store, a); f.id = store.upsertFeed(f);
            ArticleRecord item; item.feedId = f.id; item.title = item.guid = item.remoteId = "42";
            id = store.insertRemoteArticle(item);
            SyncEngine e(store);
            struct Listing : FakeSource {
                using FakeSource::FakeSource;
                Callback<SubscriptionSnapshot> reply;
                void fetchSubscriptions(const QList<FeedRecord>&, Callback<SubscriptionSnapshot> done) override {
                    reply = std::move(done);
                }
            };
            auto* src = new Listing(&e);
            src->caps.accountWideArticleIds = false;
            e.setSourceFactory([&](const AccountRecord&, QObject*) { return src; });
            e.refreshAccount(f.accountId);
            QVERIFY(src->reply);
            store.setStarred(id, true);
            e.queue().record(f.accountId, id, "star", kNow);
            auto replacement = f; replacement.remoteId = incomingId; replacement.url = incomingUrl;
            SubscriptionSnapshot snap; snap.authoritative = true; snap.feeds << replacement;
            if (originalIndex >= 0) snap.feeds.insert(originalIndex, f);
            src->reply(Result<SubscriptionSnapshot>::success(snap));
            QVERIFY(!e.isSyncing());
            QVERIFY(!store.account(f.accountId)->lastError.isEmpty());
            QCOMPARE(store.account(f.accountId)->lastSyncAt, 0);
        }
        Store store; QVERIFY(store.open(path));
        QCOMPARE(store.feeds(f.accountId).size(), 1);
        QCOMPARE(store.feed(f.id)->remoteId, "10");
        QCOMPARE(store.feed(f.id)->url, f.url);
        QVERIFY(store.article(id)->isStarred);
        QCOMPARE(store.pendingActionCount(), 1);
        SyncEngine e(store);
        struct Retry : FakeSource {
            using FakeSource::FakeSource;
            void pushAction(const PendingAction&, const std::optional<ArticleRecord>& item, Callback<Unit> done) override {
                QCOMPARE(item->feedRemoteId, "10");
                done(Result<Unit>::success({}));
            }
        };
        const bool replaced = incomingId == "11" && originalIndex < 0;
        auto incoming = f; incoming.remoteId = replaced ? "11" : "10";
        FeedRecord other; other.remoteId = "12"; other.url = "https://example.test/other";
        int fetches = 0;
        e.setClock([] { return kNow; });
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) {
            auto* src = new Retry(parent);
            src->caps.accountWideArticleIds = false;
            src->subs.authoritative = true;
            src->subs.feeds = {incoming, other};
            src->onFetchItems = [&] { ++fetches; };
            ArticleRecord item; item.feedRemoteId = incoming.remoteId;
            item.title = item.guid = item.remoteId = "42";
            src->batch.remoteArticles << item;
            return src;
        });
        for (int pass = 1; pass <= 2; ++pass) {
            RUN_AND_WAIT(e, e.refreshAccount(f.accountId));
            QCOMPARE(store.pendingActionCount(), 0);
            QCOMPARE(fetches, pass);
            QCOMPARE(store.account(f.accountId)->lastSyncAt, kNow);
            QCOMPARE(store.feeds(f.accountId).size(), 2);
            const auto article = store.articleByRemoteId(f.accountId, "42");
            QVERIFY(article);
            QCOMPARE(article->feedId == f.id, !replaced);
            QCOMPARE(article->isStarred, !replaced);
        }
    }
    void emptySnapshotScopeSurvivesReopen_data() {
        QTest::addColumn<QString>("scope");
        QTest::newRow("all feeds omitted") << "none";
        QTest::newRow("complete empty feed") << "feed";
        QTest::newRow("complete empty account") << "account";
    }
    void emptySnapshotScopeSurvivesReopen() {
        QFETCH(QString, scope);
        QTemporaryDir dir; const auto path = dir.filePath("state.db");
        qint64 id;
        {
            Store store; QVERIFY(store.open(path));
            AccountRecord a; a.kind = "fake"; a.name = "Server";
            FeedRecord f; f.accountId = rill::AccountFixture::insert(store, a); f.remoteId = "10"; f.url = "https://example.test/rss";
            ArticleRecord item; item.feedId = store.upsertFeed(f); item.guid = item.remoteId = "42";
            item.title = "Article"; item.isStarred = true; item.publishedAt = kNow;
            id = store.insertRemoteArticle(item);
            SyncEngine engine(store); engine.setClock([] { return kNow; });
            engine.setSourceFactory([&](const AccountRecord&, QObject* parent) {
                auto* src = new FakeSource(parent);
                src->state.available = true;
                if (scope != "account") {
                    QHash<QString, RemoteStateIds> feeds;
                    if (scope == "feed") feeds.insert(f.remoteId, {});
                    src->state.byFeed = feeds;
                }
                return src;
            });
            RUN_AND_WAIT(engine, engine.refreshAccount(f.accountId));
            QCOMPARE(store.account(f.accountId)->lastSyncAt, kNow);
        }
        Store reopened; QVERIFY(reopened.open(path));
        const auto row = reopened.article(id);
        QVERIFY(row);
        QCOMPARE(row->isRead, scope != "none");
        QCOMPARE(row->isStarred, scope == "none");
    }
    void manualLocalRefreshRunsRetention() {
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "Local";
        FeedRecord f; f.accountId = store.addAccount(a); f.url = "https://example.test/rss";
        f.id = store.upsertFeed(f);
        ParsedItem old; old.guid = old.title = "Old"; old.publishedAt = QDateTime::fromSecsSinceEpoch(1);
        store.upsertArticles(f.id, {old}, 1);
        const auto id = store.articles({ViewKind::Feed, f.id}).first().id;
        store.setRead(id, true);
        SyncEngine e(store); e.setIntervalMinutes(0); e.setClock([] { return kNow; });
        e.setSourceFactory([](const AccountRecord&, QObject* parent) { return new FakeSource(parent); });
        RUN_AND_WAIT(e, e.refreshFeed(f.id));
        QVERIFY(!store.article(id));
    }
    void ambiguousStateCannotOverwriteFeedLocalFlags_data() {
        QTest::addColumn<QString>("secondId");
        QTest::newRow("cached collision") << "42";
        QTest::newRow("uncached collision") << "43";
    }
    void ambiguousStateCannotOverwriteFeedLocalFlags() {
        QFETCH(QString, secondId);
        QTemporaryDir dir; const auto path = dir.filePath("local-ids.db");
        qint64 account = 0, first = 0, second = 0;
        {
            Store store; QVERIFY(store.open(path));
            AccountRecord a; a.kind = "fake"; a.name = "Server"; account = rill::AccountFixture::insert(store, a);
            auto add = [&](QString stream, bool starred) {
                FeedRecord f; f.accountId = account; f.remoteId = stream; f.url = "https://example.test/" + stream;
                ArticleRecord item; item.feedId = store.upsertFeed(f); item.guid = item.remoteId = stream == "first" ? QStringLiteral("42") : secondId;
                item.title = stream; item.isStarred = starred; item.isRead = starred;
                return store.insertRemoteArticle(item);
            };
            first = add("first", true); second = add("second", false);
            SyncEngine e(store);
            e.setSourceFactory([&](const AccountRecord&, QObject* parent) {
                auto* src = new FakeSource(parent);
                src->caps.accountWideArticleIds = secondId == "42"; // inconsistent provider or incomplete cache
                src->state.available = true;
                src->state.unreadRemoteIds.insert("42");
                return src;
            });
            if (secondId == "42")
                QTest::ignoreMessage(QtWarningMsg, QRegularExpression("^Ambiguous article state for account [0-9]+ article [0-9]+$"));
            RUN_AND_WAIT(e, e.refreshAccount(account));
            QVERIFY(store.article(first)->isStarred && store.article(first)->isRead);
            QVERIFY(!store.article(second)->isStarred && !store.article(second)->isRead);
            QVERIFY(!store.account(account)->lastError.isEmpty());
            e.queue().record(account, first, "read", kNow);
            e.queue().record(account, second, "read", kNow);
        }
        Store store; QVERIFY(store.open(path));
        QVERIFY(store.article(first)->isStarred);
        SyncEngine e(store);
        QStringList streams;
        struct Server : FakeSource {
            using FakeSource::FakeSource;
            QStringList* streams = nullptr;
            int readBatchSize() const override { return 100; }
            void pushReadBatch(const QStringList&, Callback<Unit> done) override { done(Result<Unit>::success({})); }
            void pushAction(const PendingAction&, const std::optional<ArticleRecord>& item, Callback<Unit> done) override {
                *streams << item->feedRemoteId;
                done(Result<Unit>::success({}));
            }
        };
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) {
            auto* src = new Server(parent);
            src->caps.accountWideArticleIds = false;
            src->streams = &streams;
            src->state.available = true;
            auto& feeds = src->state.byFeed.emplace();
            feeds["first"].unreadRemoteIds.insert("42");
            feeds["second"].starredRemoteIds.insert(secondId);
            return src;
        });
        RUN_AND_WAIT(e, e.refreshAccount(account));
        QCOMPARE(streams, (QStringList{"first", "second"}));
        QVERIFY(!store.article(first)->isRead && !store.article(first)->isStarred);
        QVERIFY(store.article(second)->isRead && store.article(second)->isStarred);
        QVERIFY(store.account(account)->lastError.isEmpty());
        QVERIFY(store.pendingActions(account).isEmpty());
    }
    void waitingEditCannotFollowReassignedFeedOrForeignFolder() {
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord a; a.kind = "fake"; a.name = "Server"; a.id = rill::AccountFixture::insert(store, a);
        FeedRecord f; f.accountId = a.id; f.remoteId = "10"; f.url = "https://example.test/rss";
        f.id = store.upsertFeed(f);
        FolderRecord folder; folder.accountId = rill::AccountFixture::insert(store, a); folder.remoteId = "33"; folder.title = "News";
        SubscriptionChange change{SubscriptionChange::Kind::MoveFeed};
        change.accountId = a.id; change.feedId = f.id; change.folderId = store.upsertFolder(folder);
        SyncEngine e(store);
        int failures = 0, calls = 0;
        auto failed = [&](Result<Unit> result) { QVERIFY(!result.ok); ++failures; };
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) {
            auto* src = new FakeSource(parent);
            src->caps.subscriptionChanges.insert(change.kind);
            src->onChange = [&](const SubscriptionChange&, Callback<Unit> done) {
                ++calls; done(Result<Unit>::success({}));
            };
            src->onFetchItems = [&] {
                e.applySubscriptionChange(change, failed);
                f.remoteId = "11";
                QCOMPARE(store.upsertFeed(f), f.id);
            };
            return src;
        });
        e.applySubscriptionChange(change, failed);
        QCOMPARE(failures, 1);
        change.folderId = 0;
        RUN_AND_WAIT(e, e.refreshFeed(f.id));
        QCOMPARE(failures, 2);
        QCOMPARE(calls, 0);
    }
    void subscriptionChangesShareTheSyncQueue() {
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord a; a.kind = "fake"; a.name = "Server"; a.id = rill::AccountFixture::insert(store, a);
        FeedRecord f; f.accountId = a.id; f.remoteId = "10"; f.url = "https://example.test/rss";
        f.id = store.upsertFeed(f);
        SyncEngine e(store);
        SubscriptionChange change{SubscriptionChange::Kind::RenameFeed};
        change.accountId = a.id; change.feedId = f.id; change.title = "Renamed";
        QStringList events;
        Callback<Unit> reply;
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) {
            auto* src = new FakeSource(parent);
            src->caps.subscriptionChanges.insert(SubscriptionChange::Kind::RenameFeed);
            src->onFetchItems = [&] {
                events << "fetch";
                if (events.size() == 1) {
                    e.applySubscriptionChange(change, [&](Result<Unit> result) {
                        QVERIFY(result.ok);
                        events << "done";
                    });
                    events << "fetched";
                }
            };
            src->onChange = [&](const SubscriptionChange& request, Callback<Unit> done) {
                QCOMPARE(request.feedRemoteId, "10");
                QCOMPARE(request.title, "Renamed");
                events << "rename";
                reply = std::move(done);
            };
            return src;
        });
        e.refreshAll(true);
        QCOMPARE(events, (QStringList{"fetch", "fetched", "rename"}));
        e.refreshAll(true);
        QVERIFY(e.isSyncing());
        QVERIFY(reply);
        reply(Result<Unit>::success({}));
        QCOMPARE(events, (QStringList{"fetch", "fetched", "rename", "done", "fetch"}));
        QVERIFY(!e.isSyncing());
        QVERIFY(store.feed(f.id)->title != change.title); // only an authoritative listing can confirm it
    }
    // RILL-45: an import names categories that may not exist yet. Only the chosen account's source sees them.
    void subscribeCarriesACategoryNameToTheChosenAccountOnly() {
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord a; a.kind = "fake"; a.name = "Server";
        const auto first = rill::AccountFixture::insert(store, a), second = rill::AccountFixture::insert(store, a);
        SyncEngine e(store);
        QList<QPair<qint64, SubscriptionChange>> seen;
        e.setSourceFactory([&](const AccountRecord& account, QObject* parent) {
            auto* src = new FakeSource(parent);
            src->caps.subscriptionChanges.insert(SubscriptionChange::Kind::Subscribe);
            src->onChange = [&, id = account.id](const SubscriptionChange& request, Callback<Unit> done) {
                seen.append({id, request});
                done(Result<Unit>::success({}));
            };
            return src;
        });
        SubscriptionChange change{SubscriptionChange::Kind::Subscribe};
        change.accountId = second; change.url = "https://example.test/rss"; change.category = "Tech › Deep";
        int ok = 0, failures = 0;
        e.applySubscriptionChange(change, [&](Result<Unit> r) { r.ok ? ++ok : ++failures; });
        // A server ID without the local category it belongs to is not a category name.
        change.folderRemoteId = "user/-/label/Elsewhere";
        e.applySubscriptionChange(change, [&](Result<Unit> r) { r.ok ? ++ok : ++failures; });
        QTRY_VERIFY(!e.isSyncing());
        QCOMPARE(ok, 1);
        QCOMPARE(failures, 1);
        QCOMPARE(seen.size(), 1);
        QCOMPARE(seen.first().first, second);
        QCOMPARE(seen.first().second.category, "Tech › Deep");
        QCOMPARE(seen.first().second.folderId, 0);
        QVERIFY(seen.first().second.folderRemoteId.isEmpty());
        QVERIFY(store.feeds(first).isEmpty());
    }
    void subscriptionChangesRejectUnsupportedForeignAndRemovedTargets() {
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord a; a.kind = "fake"; a.name = "Server"; a.id = rill::AccountFixture::insert(store, a);
        const auto other = rill::AccountFixture::insert(store, a);
        FeedRecord f; f.accountId = a.id; f.remoteId = "10"; f.url = "https://example.test/rss";
        f.id = store.upsertFeed(f);
        SyncEngine e(store);
        int calls = 0, failures = 0;
        Callback<Unit> reply;
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) {
            auto* src = new FakeSource(parent);
            src->caps.subscriptionChanges.insert(SubscriptionChange::Kind::Unsubscribe);
            src->onChange = [&](const SubscriptionChange&, Callback<Unit> done) {
                ++calls; reply = std::move(done);
            };
            return src;
        });
        auto failed = [&](Result<Unit> r) { QVERIFY(!r.ok); ++failures; };
        SubscriptionChange change{SubscriptionChange::Kind::RenameFeed};
        change.feedId = f.id; change.title = "Renamed"; change.accountId = a.id;
        e.applySubscriptionChange(change, failed);
        change.kind = SubscriptionChange::Kind::Unsubscribe;
        change.accountId = other;
        e.applySubscriptionChange(change, failed);
        QCOMPARE(failures, 2);
        QCOMPARE(calls, 0);
        change.accountId = a.id;
        e.applySubscriptionChange(change, failed);
        e.applySubscriptionChange(change, failed);
        QCOMPARE(calls, 1);
        store.removeAccount(a.id);
        QVERIFY(reply);
        reply(Result<Unit>::success({}));
        QCOMPARE(calls, 1);
        QCOMPARE(failures, 4);
        QVERIFY(!e.isSyncing());
        QVERIFY(store.account(other));
    }
    void overlappingRemoteIdsStayWithTheirAccount() {
        Store store; QVERIFY(store.open(":memory:"));
        auto add = [&](QString kind, QString name) {
            AccountRecord a; a.kind = kind; a.name = name; a.endpoint = "https://" + name;
            FeedRecord f; f.accountId = rill::AccountFixture::insert(store, a); f.url = "https://example.test/rss";
            if (kind != "local") f.remoteId = "10";
            f.id = store.upsertFeed(f);
            return f;
        };
        const auto local = add("local", "local");
        const auto a = add("fake", "first"), b = add("fake", "second");
        SyncEngine e(store); e.setRetentionDays(0);
        QList<PendingAction> pushed;
        bool reconnect = false, remove = false;
        e.setSourceFactory([&](const AccountRecord& account, QObject* parent) -> Source* {
            if (account.kind != "fake") return nullptr;
            auto* src = new FakeSource(parent);
            src->pushedSink = &pushed;
            ArticleRecord item; item.feedRemoteId = "10"; item.remoteId = item.guid = "42";
            item.title = account.name;
            src->batch.remoteArticles << item;
            if (account.id == a.accountId && reconnect) {
                src->onFetchItems = [&] { store.setAccountAuthToken(a.accountId, "new"); };
                // A stale pre-resolved row must not redirect this account's response.
                item.feedId = b.id;
                src->batch.remoteArticles << item;
                item.feedId = local.id;
                src->batch.remoteArticles << item;
            }
            if (account.id == a.accountId && remove)
                src->onFetchItems = [&] { store.removeAccount(a.accountId); };
            return src;
        });
        RUN_AND_WAIT(e, e.refreshAll(true));
        const auto first = store.articles({ViewKind::Feed, a.id}).first();
        const auto second = store.articles({ViewKind::Feed, b.id}).first();
        QCOMPARE(store.articleByRemoteId(b.accountId, "42", b.id)->id, second.id);
        QVERIFY(!store.articleByRemoteId(a.accountId, "42", b.id));
        store.setRead(first.id, true); store.setStarred(first.id, true);
        e.queue().record(a.accountId, first.id, "read", kNow);
        e.queue().record(a.accountId, first.id, "star", kNow);
        reconnect = true;
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("^Article feed mismatch for account [0-9]+ feed [0-9]+$"));
        RUN_AND_WAIT(e, e.refreshFeed(a.id));
        QCOMPARE(pushed.size(), 2);
        for (const auto& action : pushed) QCOMPARE(action.accountId, a.accountId);
        QCOMPARE(store.account(a.accountId)->authToken, "new");
        QCOMPARE(store.article(second.id)->title, "second");
        QVERIFY(store.articles({ViewKind::Feed, local.id}).isEmpty());
        QVERIFY(!store.account(a.accountId)->lastError.isEmpty());
        reconnect = false;
        RUN_AND_WAIT(e, e.refreshFeed(a.id));
        QVERIFY(store.account(a.accountId)->lastError.isEmpty());
        QVERIFY(store.article(first.id)->isRead && store.article(first.id)->isStarred);
        remove = true;
        RUN_AND_WAIT(e, e.refreshFeed(a.id));
        QVERIFY(!store.account(a.accountId));
        QVERIFY(!store.article(first.id));
        QVERIFY(!store.article(second.id)->isRead);
        QVERIFY(!store.article(second.id)->isStarred);
        QCOMPARE(store.feeds(b.accountId).first().id, b.id);
        QCOMPARE(store.feeds(local.accountId).first().id, local.id);
    }
    void refreshFromOldAddressCannotOverwriteCorrection() {
        FakeHttpServer server;
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord local; local.kind = "local"; local.name = "Local";
        FeedRecord feed; feed.accountId = store.addAccount(local); feed.url = server.baseUrl() + "/old";
        feed.id = store.upsertFeed(feed);
        server.route("/old", [&](const FakeHttpServer::Request&) {
            feed.url = server.baseUrl() + "/corrected";
            feed.etag = "corrected";
            feed.resolvedUrlHash = subscriptionHash(QUrl(feed.url));
            store.saveValidatedFeed(feed, {}, kNow);
            return FakeHttpServer::Response{200, fixture("rss2.xml"), {{"ETag", "obsolete"}}};
        });
        SyncEngine engine(store); useLocal(engine);
        RUN_AND_WAIT(engine, engine.refreshAll(true));
        QCOMPARE(store.feed(feed.id)->addressRevision, 1);
        QCOMPARE(store.feed(feed.id)->etag, "corrected");
        QVERIFY(store.articles({ViewKind::Feed, feed.id}).isEmpty());
    }
    void refreshBeforeRoundTripCorrectionIsStale() {
        FakeHttpServer server;
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord local; local.kind = "local"; local.name = "Local";
        FeedRecord feed; feed.accountId = store.addAccount(local); feed.url = server.baseUrl() + "/a";
        feed.id = store.upsertFeed(feed);
        server.route("/a", [&](const FakeHttpServer::Request&) {
            feed.url = server.baseUrl() + "/b";
            feed.resolvedUrlHash = subscriptionHash(QUrl(feed.url));
            store.saveValidatedFeed(feed, {}, kNow);
            feed = *store.feed(feed.id);
            feed.url = server.baseUrl() + "/a";
            feed.etag = "current";
            feed.resolvedUrlHash = subscriptionHash(QUrl(feed.url));
            store.saveValidatedFeed(feed, {}, kNow);
            return FakeHttpServer::Response{200, fixture("rss2.xml"), {{"ETag", "obsolete"}}};
        });
        SyncEngine engine(store); useLocal(engine);
        RUN_AND_WAIT(engine, engine.refreshAll(true));
        QCOMPARE(store.feed(feed.id)->addressRevision, 2);
        QCOMPARE(store.feed(feed.id)->etag, "current");
        QVERIFY(store.articles({ViewKind::Feed, feed.id}).isEmpty());
    }
    void skippedJsonItemStillReservesItsId() {
        QTemporaryDir dir;
        const auto path = dir.filePath("duplicates.db");
        FakeHttpServer server;
        const QByteArray start = R"({"version":"https://jsonfeed.org/version/1.1","items":[)";
        const QByteArray a = R"({"id":42,"url":"/a","title":"A"})";
        const QByteArray b = R"({"id":"42","url":"/b","title":"B"})";
        qint64 original = 0, second = 0;
        {
            Store store; QVERIFY(store.open(path));
            AccountRecord local; local.kind = "local"; local.name = "Local";
            FeedRecord feed; feed.accountId = store.addAccount(local); feed.url = server.baseUrl() + "/feed";
            feed.id = store.upsertFeed(feed);
            SyncEngine engine(store); useLocal(engine);
            server.routeStatic("/feed", 200, start + a + "]}");
            RUN_AND_WAIT(engine, engine.refreshFeed(feed.id));
            const ViewSelector view{ViewKind::Feed, feed.id};
            QCOMPARE(store.articles(view).size(), 1);
            original = store.articles(view).first().id;
            store.setRead(original, true);
            store.setStarred(original, true);
            QVERIFY(store.setReaderHtml(original, server.baseUrl() + "/a", "cached A"));

            server.routeStatic("/feed", 200, start + b + R"(,{"id":42,"url":"/a","title":"A","summary":false}]})");
            RUN_AND_WAIT(engine, engine.refreshFeed(feed.id));
            QCOMPARE(store.article(original)->title, "A");
            for (const auto& row : store.articles(view))
                if (row.title == "B") second = row.id;
            QVERIFY(second && second != original);
            server.routeStatic("/feed", 200, start + a + "," + b + "]}");
            RUN_AND_WAIT(engine, engine.refreshFeed(feed.id));
        }
        Store reopened; QVERIFY(reopened.open(path));
        const auto first = reopened.article(original);
        QVERIFY(first && first->isStarred && first->isRead);
        QCOMPARE(first->url, server.baseUrl() + "/a");
        QCOMPARE(first->readerHtml, "cached A");
        const auto other = reopened.article(second);
        QVERIFY(other && !other->isStarred && !other->isRead && other->readerHtml.isEmpty());
        QCOMPARE(other->url, server.baseUrl() + "/b");
        QCOMPARE(reopened.feed(first->feedId)->lastError, QString());
        QCOMPARE(reopened.articles({ViewKind::Feed, first->feedId}).size(), 2);
    }
    void incompleteJsonDoesNotExpirePrunedItems() {
        QTemporaryDir dir;
        const auto path = dir.filePath("pruned.db");
        FakeHttpServer server;
        const QByteArray start = R"({"version":"https://jsonfeed.org/version/1.1","items":[)";
        const QByteArray old = R"({"id":"old","title":"Old","date_published":"2020-01-01T00:00:00Z"})";
        const QByteArray fresh = R"({"id":"new","title":"New"})";
        qint64 now = kNow;
        qint64 id = 0;
        {
            Store store; QVERIFY(store.open(path));
            AccountRecord local; local.kind = "local"; local.name = "Local";
            FeedRecord feed; feed.accountId = store.addAccount(local); feed.url = server.baseUrl() + "/feed";
            id = store.upsertFeed(feed);
            SyncEngine engine(store); useLocal(engine);
            engine.setClock([&] { return now; });
            server.routeStatic("/feed", 200, start + old + "]}");
            RUN_AND_WAIT(engine, engine.refreshFeed(id));
            const ViewSelector view{ViewKind::Feed, id};
            QCOMPARE(store.articles(view).size(), 1);
            store.setRead(store.articles(view).first().id, true);
            QCOMPARE(store.prune(30, now), 1);
            now += 60;
            server.routeStatic("/feed", 200, start + fresh + R"(,{"id":"old","title":false}]})");
            RUN_AND_WAIT(engine, engine.refreshFeed(id));
            QCOMPARE(store.articles(view).size(), 1);
            QCOMPARE(store.articles(view).first().guid, "new");
        }
        Store store; QVERIFY(store.open(path));
        SyncEngine engine(store); useLocal(engine);
        engine.setClock([&] { return now; });
        const ViewSelector view{ViewKind::Feed, id};
        now += 60;
        const auto complete = start + fresh + "," + old + "]}";
        server.routeStatic("/feed", 200, complete);
        RUN_AND_WAIT(engine, engine.refreshFeed(id));
        QCOMPARE(store.articles(view).size(), 1);
        QCOMPARE(store.articles(view).first().guid, "new");
        // A complete response can still retire the tombstone.
        now += 60;
        server.routeStatic("/feed", 200, start + fresh + "]}");
        RUN_AND_WAIT(engine, engine.refreshFeed(id));
        now += 60;
        server.routeStatic("/feed", 200, complete);
        RUN_AND_WAIT(engine, engine.refreshFeed(id));
        QCOMPARE(store.articles(view).size(), 2);
    }
    void rootDestinationKeepsLegacyValidatorAndRevision() {
        FakeHttpServer server;
        server.routeStatic("/alias", 302, {}, {{"Location", server.baseUrl() + "/"}});
        server.routeStatic("/", 304, {});
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord local; local.kind = "local"; local.name = "Local";
        FeedRecord feed; feed.accountId = store.addAccount(local); feed.url = server.baseUrl() + "/alias";
        feed.etag = "previous";
        // Earlier versions stored a digest of the root URL without its slash.
        feed.resolvedUrlHash = QCryptographicHash::hash(server.baseUrl().toUtf8(), QCryptographicHash::Sha256);
        feed.id = store.upsertFeed(feed);
        SyncEngine engine(store); useLocal(engine);
        RUN_AND_WAIT(engine, engine.refreshFeed(feed.id));
        QCOMPARE(server.requests.size(), 2);
        QVERIFY(!server.requests.first().headers.contains("if-none-match"));
        QCOMPARE(server.requests.last().headers.value("if-none-match"), "previous");
        const auto saved = store.feed(feed.id);
        QVERIFY(saved && saved->lastError.isEmpty());
        QCOMPARE(saved->addressRevision, 0);
        QCOMPARE(saved->etag, "previous");
        QCOMPARE(saved->resolvedUrlHash, subscriptionHash(QUrl(server.baseUrl() + "/")));
        QVERIFY(store.subscribed(feed.accountId, QUrl(server.baseUrl())));
    }
    void partialResponsesNeverReplaceValidators() {
        FakeHttpServer server;
        server.routeStatic("/partial", 206, fixture("rss2.xml"), {{"ETag", "partial"}});
        server.routeStatic("/range", 200, fixture("rss2.xml"), {{"Content-Range", "bytes 0-100/500"}});
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord local; local.kind = "local"; local.name = "Local";
        FeedRecord feed; feed.accountId = store.addAccount(local);
        for (const auto& path : {"/partial", "/range"}) {
            feed.url = server.baseUrl() + path;
            feed.id = store.upsertFeed(feed);
            feed.etag = "previous"; store.updateFeedState(feed);
        }
        SyncEngine engine(store); useLocal(engine);
        RUN_AND_WAIT(engine, engine.refreshAll(true));
        for (const auto& row : store.feeds(feed.accountId)) {
            QCOMPARE(row.etag, "previous");
            QVERIFY(!row.lastError.isEmpty());
            QVERIFY(store.articles({ViewKind::Feed, row.id}).isEmpty());
        }
    }
    void freshResponseClearsOldValidators() {
        FakeHttpServer srv;
        srv.routeStatic("/feed", 200, fixture("rss2.xml"));
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L";
        FeedRecord f; f.accountId = s.addAccount(a); f.url = srv.baseUrl() + "/feed";
        f.id = s.upsertFeed(f);
        f.etag = "old"; f.lastModified = "yesterday"; s.updateFeedState(f);
        SyncEngine e(s); useLocal(e);
        RUN_AND_WAIT(e, e.refreshAll(true));
        QVERIFY(s.feed(f.id)->etag.isEmpty());
        QVERIFY(s.feed(f.id)->lastModified.isEmpty());
    }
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
    void reapplyingTheSameIntervalKeepsTheTimerRunning() {
        // AppController re-applies every setting on any settings change: restarting the timer each
        // time kept pushing the next tick out, so frequent toggles starved auto-refresh.
        Store s; QVERIFY(s.open(":memory:"));
        SyncEngine e(s);
        e.setIntervalMinutes(1);
        auto* timer = e.findChild<QTimer*>();
        QVERIFY(timer);
        QVERIFY(timer->isActive());
        const int before = timer->remainingTime();
        QTest::qWait(1100);
        e.setIntervalMinutes(1);
        QVERIFY(timer->isActive());
        QVERIFY2(timer->remainingTime() <= before - 1000, qPrintable(QStringLiteral("%1 -> %2").arg(before).arg(timer->remainingTime())));
        e.setIntervalMinutes(0);
        QVERIFY(!timer->isActive());
        e.setIntervalMinutes(40000);                    // 40000 * 60 * 1000 overflows int
        QVERIFY(timer->isActive());
        QCOMPARE(timer->interval(), std::numeric_limits<int>::max());
        QCOMPARE(e.intervalMinutes(), 40000);
        QCOMPARE(e.backoffSeconds(1), 86400);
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
    // RILL-40: requests for some of an account's feeds that wait behind a running job join one job, which fetches
    // each feed once; a feed removed meanwhile is skipped. A request that waits for its answer gets a job of its
    // own, and a request queued after it does not join the earlier job, so nothing runs ahead of its turn.
    void refreshFeedsJoinsQueuedRequests() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "fake"; a.name = "F"; const qint64 acc = rill::AccountFixture::insert(s, a);
        AccountRecord b; b.kind = "fake"; b.name = "G"; const qint64 other = rill::AccountFixture::insert(s, b);
        const auto add = [&](qint64 account, const QString& url) {
            FeedRecord f; f.accountId = account; f.url = url; f.title = url; return s.upsertFeed(f);
        };
        const qint64 f1 = add(acc, "https://1/feed"), f2 = add(acc, "https://2/feed"), f3 = add(acc, "https://3/feed");
        const qint64 gone = add(acc, "https://gone/feed"), g1 = add(other, "https://g/feed");
        struct Recorder : FakeSource {
            using FakeSource::FakeSource;
            std::function<void(const QList<FeedRecord>&)> seen;
            void fetchItems(const QList<FeedRecord>& feeds, const SyncCursor& cursor, Callback<ItemBatch> done) override {
                if (seen) seen(feeds);
                FakeSource::fetchItems(feeds, cursor, std::move(done));
            }
        };
        QList<QPair<qint64, QList<qint64>>> batches;
        QStringList ended;
        bool nest = true;
        SyncEngine e(s);
        e.setClock([] { return kNow; });
        e.setSourceFactory([&](const AccountRecord& account, QObject* parent) {
            auto* source = new Recorder(parent);
            source->seen = [&, id = account.id](const QList<FeedRecord>& feeds) {
                QList<qint64> ids;
                for (const auto& f : feeds) ids << f.id;
                std::sort(ids.begin(), ids.end());
                batches.append({id, ids});
                if (!std::exchange(nest, false)) return;
                const auto report = [&ended](const QString& name) {
                    return [&ended, name](const std::optional<QString>& error) { ended << name + ":" + error.value_or("none"); };
                };
                e.refreshFeeds(acc, {f1, f2});
                e.refreshFeeds(other, {g1});
                e.refreshFeeds(acc, {f2, gone});                    // joins the first
                e.refreshFeed(f1, report("command"));              // its own job
                e.refreshFeeds(acc, {f3});                          // after the command's job, not in the first
                QVERIFY(s.removeFeed(gone));
            };
            return source;
        });
        RUN_AND_WAIT(e, e.refreshAccount(acc));
        using Batch = QPair<qint64, QList<qint64>>;
        QCOMPARE(batches.size(), 5);
        QCOMPARE(batches[0].second.size(), 4);                          // the job that was running
        QCOMPARE(batches[1], (Batch{acc, {f1, f2}}));
        QCOMPARE(batches[2], (Batch{other, {g1}}));
        QCOMPARE(batches[3], (Batch{acc, {f1}}));
        QCOMPARE(batches[4], (Batch{acc, {f3}}));
        QCOMPARE(ended, (QStringList{"command:"}));

        // Once the job has started, a new request waits for a job of its own.
        batches.clear();
        ended.clear();
        RUN_AND_WAIT(e, e.refreshFeeds(acc, {f3}));
        QCOMPARE(batches.size(), 1);
        QCOMPARE(batches[0], (QPair<qint64, QList<qint64>>{acc, {f3}}));
    }
    void failedSyncWriteKeepsCheckpoint_data() {
        QTest::addColumn<QString>("phase");
        QTest::addColumn<QString>("statement");
        QTest::newRow("remote-article") << "remote" << "INSERT ON articles WHEN NEW.guid='second'";
        QTest::newRow("local-article") << "local" << "INSERT ON articles WHEN NEW.guid='second'";
        QTest::newRow("validators") << "local" << "UPDATE OF etag ON feeds";
        QTest::newRow("feed-delete") << "subscriptions" << "DELETE ON feeds";
        QTest::newRow("folder-delete") << "subscriptions" << "DELETE ON folders";
        QTest::newRow("remote-state") << "state" << "UPDATE OF is_starred ON articles";
        QTest::newRow("checkpoint") << "checkpoint" << "UPDATE OF last_sync_at ON accounts";
    }
    void failedSyncWriteKeepsCheckpoint() {
        QFETCH(QString, phase);
        QFETCH(QString, statement);
        QTemporaryDir dir;
        const auto path = dir.filePath("sync.db");
        Store s; QVERIFY(s.open(path));
        AccountRecord a; a.kind = phase == "local" ? "local" : "freshrss"; a.name = "Test";
        const auto account = rill::AccountFixture::insert(s, a);
        s.setAccountSyncResult(account, 123, {});
        FeedRecord f; f.accountId = account; f.url = "https://x/feed"; f.title = "Old"; f.remoteId = "feed/1";
        f.id = s.upsertFeed(f);
        FeedRecord survivor; survivor.accountId = account; survivor.remoteId = "feed/2";
        survivor.url = "https://y/feed"; survivor.title = "New";
        if (phase == "subscriptions") {
            survivor.id = s.upsertFeed(survivor);
            FolderRecord folder; folder.accountId = account; folder.title = "Old"; folder.remoteId = "label/1";
            QVERIFY(s.upsertFolder(folder));
        }
        ArticleRecord art; art.feedId = f.id; art.guid = art.remoteId = art.title = "first";
        if (phase == "state") QVERIFY(s.insertRemoteArticle(art));
        SyncEngine e(s); e.setClock([] { return kNow; });
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) {
            auto* src = new FakeSource(parent);
            if (phase == "subscriptions") {
                src->subs.authoritative = true;
                auto moved = survivor;
                moved.url = f.url; // the outgoing subscription still owns the URL
                src->subs.feeds << moved;
            } else if (phase == "local") {
                FeedFetchResult result; result.feedId = f.id; result.requestedUrl = f.url; result.etag = "new";
                for (const auto name : {"first", "second"}) {
                    ParsedItem item; item.guid = item.title = name;
                    result.feed.items << item;
                }
                src->batch.results << result;
            } else if (phase == "remote") {
                auto second = art; second.guid = second.remoteId = "second";
                src->batch.remoteArticles << art << second;
            } else if (phase == "state") {
                src->state.available = true;
                src->state.starredRemoteIds.insert("first");
            }
            return src;
        });
        QSignalSpy finished(&e, &SyncEngine::accountFinished);
        QSignalSpy articles(&s, &Store::articlesChanged);
        QSignalSpy feeds(&s, &Store::feedsChanged);
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", path);
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("CREATE TRIGGER reject_write BEFORE " + statement + " BEGIN SELECT RAISE(ABORT,'stop'); END"));
            RUN_AND_WAIT(e, e.refreshAll(true));
            QVERIFY(q.exec("DROP TRIGGER reject_write"));
        }
        QSqlDatabase::removeDatabase(path);
        QVERIFY(!finished.first()[1].toString().isEmpty());
        QCOMPARE(s.account(account)->lastSyncAt, 123);
        QCOMPARE(articles.size(), 0);
        QCOMPARE(feeds.size(), 0);
        QVERIFY(s.feed(f.id));
        QVERIFY(s.feed(f.id)->etag.isEmpty());
        QCOMPARE(s.feed(f.id)->url, f.url);
        if (phase == "subscriptions") {
            QVERIFY(s.feed(survivor.id));
            QCOMPARE(s.feed(survivor.id)->url, survivor.url);
        }
        QCOMPARE(s.feeds(account).size(), phase == "subscriptions" ? 2 : 1);
        QCOMPARE(s.articles({ViewKind::All}).size(), phase == "state" ? 1 : 0);
        if (phase == "state") QVERIFY(!s.articles({ViewKind::All}).first().isRead);
        if (phase == "subscriptions") QCOMPARE(s.folders(account).size(), 1);
        RUN_AND_WAIT(e, e.refreshAll(true));
        QVERIFY(finished.last()[1].toString().isEmpty());
        QCOMPARE(s.account(account)->lastSyncAt, kNow);
        if (phase == "subscriptions") {
            QCOMPARE(s.feeds(account).size(), 1);
            QCOMPARE(s.feeds(account).first().id, survivor.id);
            QCOMPARE(s.feeds(account).first().url, f.url);
            QCOMPARE(s.feeds(account).first().title, "New");
            QVERIFY(s.folders(account).isEmpty());
        } else if (phase == "state") {
            const auto row = s.articles({ViewKind::All}).first();
            QVERIFY(row.isRead && row.isStarred);
        } else if (phase != "checkpoint") {
            QCOMPARE(s.articles({ViewKind::All}).size(), 2);
            if (phase == "local") QCOMPARE(s.feed(f.id)->etag, "new");
        }
    }
    void reconcilesAuthoritativeSubscriptionsAndInsertsRemoteArticles() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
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
    void reconcileKeepsTheRowOfAFeedWhoseUrlMoved_data() {
        QTest::addColumn<QString>("change");
        QTest::newRow("move") << "move";
        QTest::newRow("reuse-unsubscribed") << "reuse";
        QTest::newRow("swap") << "swap";
        QTest::newRow("replacement-first") << "replacement";
    }
    void reconcileKeepsTheRowOfAFeedWhoseUrlMoved() {
        QFETCH(QString, change);
        // Matching only by url, the moved feed was re-inserted and the old row deleted, cascading away
        // starred and unread articles that incremental sync never brings back.
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
        FeedRecord f; f.accountId = acc; f.remoteId = "feed/7"; f.url = "http://x/feed"; f.title = "X"; const qint64 feed = s.upsertFeed(f);
        FeedRecord gone; gone.accountId = acc; gone.remoteId = "feed/8"; gone.url = "https://gone/feed"; gone.title = "Gone"; gone.id = s.upsertFeed(gone);
        ArticleRecord starred; starred.feedId = feed; starred.remoteId = "tag:1"; starred.guid = "tag:1"; starred.title = "kept";
        starred.publishedAt = 1; starred.fetchedAt = 1; starred.isRead = true; starred.isStarred = true;
        const qint64 starredId = s.insertRemoteArticle(starred);
        starred.feedId = gone.id; starred.guid = starred.remoteId = "tag:2";
        const auto second = s.insertRemoteArticle(starred);
        const QString target = change == "move" ? "https://x/feed" : gone.url;
        SyncEngine e(s); e.setClock([] { return kNow; });
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* {
            auto* src = new FakeSource(parent);
            src->subs.authoritative = true;
            if (change == "replacement" || change == "swap") {
                FeedRecord incoming = gone;
                if (change == "replacement") incoming.remoteId = "feed/9";
                incoming.url = f.url;
                src->subs.feeds << incoming;
            }
            FeedRecord moved = f; moved.url = target;
            src->subs.feeds << moved;
            return src;
        });
        for (int pass = 0; pass < 2; ++pass) {
            RUN_AND_WAIT(e, e.refreshAll(true));
            QVERIFY(s.account(acc)->lastError.isEmpty());
            QCOMPARE(s.feeds(acc).size(), change == "swap" || change == "replacement" ? 2 : 1);
            QVERIFY(s.feed(feed));
            QCOMPARE(s.feed(feed)->url, target);
            QCOMPARE(s.feed(feed)->remoteId, "feed/7");
            QVERIFY(s.article(starredId) && s.article(starredId)->isStarred);
            QCOMPARE(s.article(starredId)->feedId, feed);
            if (change == "swap") {
                QVERIFY(s.feed(gone.id));
                QCOMPARE(s.feed(gone.id)->url, f.url);
                QVERIFY(s.article(second) && s.article(second)->isStarred);
                QCOMPARE(s.article(second)->feedId, gone.id);
            } else QVERIFY(!s.article(second));
        }
    }
    void reconcileResetsModelsOnceAndNotAtAllWhenUnchanged() {
        // Not bulked and not change-guarded, each sync emitted feedsChanged once per folder and feed:
        // N full sidebar, accounts and article-list resets (about 4 s of blocked GUI for 200 feeds).
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
        SyncEngine e(s); e.setClock([] { return kNow; });
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* {
            auto* src = new FakeSource(parent);
            src->subs.authoritative = true;
            FolderRecord news; news.remoteId = "user/-/label/News"; news.title = "News";
            src->subs.folders << news;
            for (int i = 0; i < 50; ++i) {
                FeedRecord f; f.remoteId = QStringLiteral("feed/%1").arg(i); f.url = QStringLiteral("https://f%1/feed").arg(i); f.title = QStringLiteral("F%1").arg(i);
                src->subs.feeds << f;
                if (i % 2) src->subs.feedFolderRemoteIds[f.remoteId] = news.remoteId;
            }
            return src;
        });
        QSignalSpy feeds(&s, &Store::feedsChanged);
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(s.feeds(acc).size(), 50);
        QCOMPARE(feeds.count(), 1);
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(feeds.count(), 1);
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
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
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
        const auto arts = s.articles({ViewKind::All, 0, 0, ViewFilter::Unread});
        QCOMPARE(arts.size(), 1);
        QCOMPARE(arts[0].title, "new");
        QCOMPARE(s.account(acc)->lastSyncAt, kNow);
    }
    void finishAccountDoesNotClobberConcurrentWrites() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.authToken = "old"; const qint64 acc = rill::AccountFixture::insert(s, a);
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
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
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
    void networkFailureInDrainKeepsTheQueueAndFinishesAccount() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
        FeedRecord f; f.accountId = acc; f.url = "https://x/feed"; f.title = "X"; const qint64 feed = s.upsertFeed(f);
        ParsedItem it; it.guid = "g"; it.title = "g"; s.upsertArticles(feed, {it}, 1);
        SyncEngine e(s); e.setClock([] { return kNow; });
        e.queue().record(acc, s.articles({ViewKind::All})[0].id, "read", 1);
        int fetches = 0;
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* {
            auto* src = new FakeSource(parent);
            src->failActions.insert("read");
            src->failureMessage = "network: Connection refused";
            src->onFetchItems = [&] { ++fetches; };
            return src;
        });
        QSignalSpy finishedAcc(&e, &SyncEngine::accountFinished);
        for (int cycle = 0; cycle < ActionQueue::kMaxAttempts + 1; ++cycle)
            RUN_AND_WAIT(e, e.refreshAll(false));                              // offline: not parked like a signed-out account
        QCOMPARE(finishedAcc.count(), ActionQueue::kMaxAttempts + 1);
        QVERIFY(finishedAcc.last()[1].toString().startsWith("network:"));
        QVERIFY(s.account(acc)->lastError.startsWith("network:"));
        QCOMPARE(fetches, 0);
        const auto pending = s.pendingActions(acc);
        QCOMPARE(pending.size(), 1);
        QCOMPARE(pending[0].attempts, 0);
    }
    void poisonedActionsAreDroppedAndReported() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
        PendingAction p; p.accountId = acc; p.action = "mark_all_read"; p.scope = "all|1"; p.createdAt = 1; p.attempts = ActionQueue::kMaxAttempts;
        s.enqueueAction(p); s.enqueueAction(p);
        SyncEngine e(s); e.setClock([] { return kNow; });
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* { return new FakeSource(parent); });
        QSignalSpy dropped(&e, &SyncEngine::actionsDropped);
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(dropped.count(), 1);
        QCOMPARE(dropped[0][0].toLongLong(), acc);
        QCOMPARE(dropped[0][1].toInt(), 2);
        QCOMPARE(s.pendingActionCount(), 0);
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(dropped.count(), 1);
    }
    void lastSyncAtIsTakenBeforeFetchingItems() {
        // The next incremental window is lastSyncAt - 300: stamping the finish time skipped items
        // crawled while a slow fetch was under way.
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
        qint64 clock = kNow;
        SyncEngine e(s); e.setClock([&clock] { return clock; });
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* {
            auto* src = new FakeSource(parent);
            src->onFetchItems = [&clock] { clock += 600; };                 // a ten-minute fetch
            return src;
        });
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(s.account(acc)->lastSyncAt, kNow);
    }
    void staleAuthErrorAfterReloginIsDropped() {
        // A forced sync still on the old token fails after the user signed in again: writing its
        // auth error would bring the banner back and park the account.
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.authToken = "old"; a.lastError = "auth: expired"; a.lastSyncAt = 77;
        const qint64 acc = rill::AccountFixture::insert(s, a);
        SyncEngine e(s); e.setClock([] { return kNow; });
        QStringList tokens;
        e.setSourceFactory([&](const AccountRecord& account, QObject* parent) -> Source* {
            tokens << account.authToken;
            auto* src = new FakeSource(parent);
            if (account.authToken == "old") {
                src->itemsError = "auth: token expired";
                src->onFetchItems = [&] {                                     // what AppController::reloginAccount does
                    s.setAccountAuthToken(acc, "new");
                    s.setAccountSyncResult(acc, s.account(acc)->lastSyncAt, QString());
                    e.refreshAll(true);
                };
            }
            return src;
        });
        QSignalSpy finishedAcc(&e, &SyncEngine::accountFinished);
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(tokens, (QStringList{"old", "new"}));                      // the re-login's refresh ran after the stale one
        QCOMPARE(finishedAcc.count(), 2);
        QCOMPARE(finishedAcc[0][1].toString(), QString());
        QCOMPARE(finishedAcc[1][1].toString(), QString());
        QCOMPARE(s.account(acc)->lastError, QString());
        QCOMPARE(s.account(acc)->lastSyncAt, kNow);
    }
    void refreshAllDuringASyncRunsAgainAfterward() {
        // Ctrl+R, pull-to-refresh, an import or a timer tick mid-run used to be dropped silently.
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord parked; parked.kind = "freshrss"; parked.name = "Parked"; parked.lastError = "auth: expired";
        const qint64 parkedId = rill::AccountFixture::insert(s, parked);
        AccountRecord live; live.kind = "freshrss"; live.name = "Live"; const qint64 liveId = rill::AccountFixture::insert(s, live);
        SyncEngine e(s); e.setClock([] { return kNow; });
        QList<qint64> runs;
        e.setSourceFactory([&](const AccountRecord& account, QObject* parent) -> Source* {
            runs << account.id;
            auto* src = new FakeSource(parent);
            if (runs.size() == 1) src->onFetchItems = [&] { e.refreshAll(false); e.refreshAll(true); e.refreshAll(false); };
            return src;
        });
        QSignalSpy syncing(&e, &SyncEngine::syncingChanged);
        RUN_AND_WAIT(e, e.refreshAll(false));
        QCOMPARE(runs, (QList<qint64>{liveId, parkedId, liveId}));           // one follow-up, forced: the parked account runs too
        QCOMPARE(syncing.count(), 2);                                       // one busy period
        QVERIFY(!e.isSyncing());
        QCOMPARE(s.account(parkedId)->lastError, QString());
    }
    void failedStateFetchIsLogged() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
        SyncEngine e(s); e.setClock([] { return kNow; });
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* {
            auto* src = new FakeSource(parent);
            src->stateError = "http 500: boom";
            return src;
        });
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("read/starred state for \"FR\" failed: \"http 500: boom\""));
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(s.account(acc)->lastError, QString());                     // the items still landed
    }
    void refreshAllSkipsSignedOutAccountsUnlessForced() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.lastError = "auth: token expired";
        const qint64 acc = rill::AccountFixture::insert(s, a);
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
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = rill::AccountFixture::insert(s, a);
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
    // ---- rules that act on new articles --------------------------------------

    void rulesActAfterTheServerState_data() {
        QTest::addColumn<bool>("atomic");
        QTest::newRow("article by article") << false;
        QTest::newRow("in one import") << true;
    }
    void rulesActAfterTheServerState() {
        QFETCH(bool, atomic);
        QTemporaryDir dir;
        RuleEnv e(dir.filePath("rules.db"));
        e.atomic = atomic;
        QVERIFY(e.rule("rust", true, true));
        FilterRule save; save.pattern = "rust"; save.kind = FilterRule::Kind::Act; save.saveLater = true;
        QVERIFY(e.store.saveFilterRule(save).error.isEmpty());
        const auto saved = [&] {
            QStringList urls;
            for (const auto& a : e.store.articles({ViewKind::ReadLater})) urls << a.url;
            urls.sort();
            return urls;
        };
        e.arrive("1", "Rust news"); e.arrive("2", "Garden"); e.arrive("3", "Rust, read and starred elsewhere");
        e.state.unreadRemoteIds.remove("3"); e.state.starredRemoteIds << "3";
        e.refresh();
        QVERIFY(e.row("1").isRead && e.row("1").isStarred);                // the fetched state did not undo it
        QVERIFY(!e.row("2").isRead && !e.row("2").isStarred);
        QCOMPARE(e.queued(), (QStringList{"read 1", "star 1"}));           // nothing to send for the third
        QCOMPARE(saved(), (QStringList{"https://r/article/1", "https://r/article/3"}));
        QVERIFY(!e.store.hasArrivedArticles(e.account));
        // The next refresh sends both before it asks for the flags. Until the server lists them, they stay.
        e.state.unreadRemoteIds.remove("1"); e.state.starredRemoteIds << "1";
        e.refresh();
        QCOMPARE(e.pushed.size(), 2);
        QVERIFY(e.queued().isEmpty());
        QVERIFY(e.row("1").isRead && e.row("1").isStarred);
        // A later change made elsewhere wins: the rule has acted.
        e.state.unreadRemoteIds << "1"; e.state.starredRemoteIds.remove("1");
        e.batch.remoteArticles.first().title = "Rust news, updated";
        e.refresh();
        QVERIFY(!e.row("1").isRead && !e.row("1").isStarred);
        QCOMPARE(e.row("1").title, "Rust news, updated");
        QVERIFY(e.queued().isEmpty());
        QCOMPARE(saved().size(), 2);
    }
    // Read Later fetches pages after a refresh that shows a connection.
    void aRefreshTellsWhetherAnythingAnswered() {
        Store store; QVERIFY(store.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L";
        QVERIFY(store.addAccount(a));
        QStringList errors;
        QString serverError;
        SyncEngine engine(store);
        engine.setSourceFactory([&](const AccountRecord& account, QObject* parent) -> Source* {
            auto* source = new FakeSource(parent);
            if (account.kind != "local") source->itemsError = serverError;
            else for (const auto& error : errors) { FeedFetchResult r; r.error = error; source->batch.results << r; }
            return source;
        });
        QSignalSpy checked(&engine, &SyncEngine::connectionChecked);
        const auto online = [&]() -> QVariant {
            checked.clear();
            QSignalSpy done(&engine, &SyncEngine::finished);
            engine.refreshAll(true);
            if (!done.count()) done.wait();
            return checked.count() == 1 ? checked.first().first() : QVariant(QStringLiteral("%1 signals").arg(checked.count()));
        };
        QCOMPARE(online(), QVariant("0 signals"));                                   // no feed was asked
        errors = {"timeout", "timeout"};
        QCOMPARE(online(), QVariant(false));
        errors << "HTTP 404";                                              // a website that says no is there
        QCOMPARE(online(), QVariant(true));
        errors.last() = "";
        QCOMPARE(online(), QVariant(true));
        a.kind = "freshrss"; a.name = "R";
        AccountFixture::insert(store, a);
        errors = {"timeout"};
        QCOMPARE(online(), QVariant(true));                                // the server answered
        serverError = "network: request failed";
        QCOMPARE(online(), QVariant(false));
        for (const char* refusal : {"auth: http 401", "http 404: request rejected", "network: http 503"}) {
            serverError = refusal;
            QCOMPARE(online(), QVariant(true));
        }
        for (const char* own : {"keyring: locked", "Cannot acquire action queue lock"}) {   // nothing was asked
            serverError = own;
            QCOMPARE(online(), QVariant(false));
        }
    }
    void matchesOfOneRunAreAnnouncedTogether() {
        Store store; QVERIFY(store.open(":memory:"));
        FilterRule rule; rule.pattern = "rust"; rule.kind = FilterRule::Kind::Act; rule.notify = true;
        QVERIFY(store.saveFilterRule(rule).error.isEmpty());
        QHash<qint64, ItemBatch> batches;
        for (const char* name : {"A", "B"}) {
            AccountRecord a; a.kind = "freshrss"; a.name = name; a.endpoint = QStringLiteral("https://%1/").arg(name);
            FeedRecord f; f.accountId = AccountFixture::insert(store, a); f.title = name; f.remoteId = "feed/1";
            f.url = QStringLiteral("https://%1/feed").arg(name);
            QVERIFY(store.upsertFeed(f) && store.setAccountSyncResult(f.accountId, kRuleNow - 60, {}));
            for (const QString& title : {QStringLiteral("Rust "), QStringLiteral("Garden ")}) {
                ArticleRecord article; article.remoteId = article.guid = title + name; article.title = title + name;
                article.feedRemoteId = "feed/1"; article.publishedAt = kRuleNow;
                batches[f.accountId].remoteArticles << article;
            }
        }
        SyncEngine engine(store);
        engine.setClock([] { return kRuleNow; });
        engine.setSourceFactory([&](const AccountRecord& account, QObject* parent) {
            auto* source = new FakeSource(parent);
            source->batch = batches.value(account.id);
            source->state.available = true;
            for (const auto& article : source->batch.remoteArticles) source->state.unreadRemoteIds << article.remoteId;
            return source;
        });
        QList<QStringList> runs;
        connect(&engine, &SyncEngine::articlesMatched, this, [&](const QList<RuleNotice>& notices) {
            QStringList titles;
            for (const auto& notice : notices) titles << store.article(notice.article)->title;
            titles.sort();
            runs << titles;
        });
        const auto refresh = [&] { QSignalSpy done(&engine, &SyncEngine::finished); engine.refreshAll(true); return done.count() || done.wait(); };
        QVERIFY(refresh());
        QCOMPARE(runs, QList<QStringList>({{"Rust A", "Rust B"}}));
        QVERIFY(refresh());
        QCOMPARE(runs.size(), 1);
        // Asked for during a refresh, the next one follows without a pause. It does not hold up the news of this one.
        for (auto& batch : batches) {
            auto more = batch.remoteArticles.first();
            more.remoteId = more.guid = more.title = "More rust " + QString::number(batch.remoteArticles.size());
            batch.remoteArticles << more;
            break;
        }
        int finished = -1;
        QSignalSpy done(&engine, &SyncEngine::finished);
        connect(&engine, &SyncEngine::articlesMatched, this, [&] { finished = done.count(); });
        int accounts = 0;
        const auto again = connect(&engine, &SyncEngine::accountFinished, this, [&] {
            if (++accounts == 1) engine.refreshAll(true);
            if (accounts == 3) QCOMPARE(runs.size(), 2);                     // the next round has begun
        });
        engine.refreshAll(true);
        QVERIFY(done.count() || done.wait());
        disconnect(again);
        QCOMPARE(accounts, 4);
        QCOMPARE(runs.size(), 2);
        QCOMPARE(finished, 0);
    }
    void nothingIsAnnouncedBeforeItIsSaved_data() {
        QTest::addColumn<bool>("atomic");
        QTest::newRow("account") << false;
        QTest::newRow("import") << true;
    }
    void nothingIsAnnouncedBeforeItIsSaved() {
        QFETCH(bool, atomic);
        QTemporaryDir dir;
        RuleEnv e(dir.filePath("rules.db"));
        e.atomic = atomic;
        FilterRule rule; rule.pattern = "rust"; rule.kind = FilterRule::Kind::Act; rule.notify = rule.star = true;
        QVERIFY(e.store.saveFilterRule(rule).error.isEmpty());
        QSignalSpy matched(&e.engine, &SyncEngine::articlesMatched);
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().first()));
        QVERIFY(q.exec("CREATE TRIGGER stop BEFORE UPDATE OF is_starred ON articles BEGIN SELECT RAISE(ABORT,'stop'); END"));
        e.arrive("1", "Rust news");
        e.refresh();
        QCOMPARE(matched.count(), 0);
        QVERIFY(q.exec("DROP TRIGGER stop"));
        e.refresh();
        QCOMPARE(matched.count(), 1);
        QCOMPARE(matched.first().first().value<QList<RuleNotice>>(), (QList<RuleNotice>{{e.row("1").id}}));
    }
    // An edit that waits to be sent keeps the server's flags out of the library, but not out of this.
    void whatWasReadOnTheServerIsNotAnnounced() {
        RuleEnv e;
        FilterRule rule; rule.pattern = "rust"; rule.kind = FilterRule::Kind::Act; rule.notify = true;
        QVERIFY(e.store.saveFilterRule(rule).error.isEmpty());
        QSignalSpy matched(&e.engine, &SyncEngine::articlesMatched);
        e.arrive("1", "Rust read elsewhere");
        e.arrive("2", "Rust news");
        e.state.unreadRemoteIds.remove("1");
        e.onFetchItems = [&e] { e.engine.queue().recordMarkAllRead(e.account, "all", kRuleNow, kRuleNow); };
        e.refresh();
        QVERIFY(!e.row("1").isRead);
        QCOMPARE(matched.count(), 1);
        QCOMPARE(matched.first().first().value<QList<RuleNotice>>(), (QList<RuleNotice>{{e.row("2").id}}));
    }
    void rulesWaitForAStateThatFailedOrAQuit() {
        QTemporaryDir dir;
        const auto path = dir.filePath("rules.db");
        {
            RuleEnv e(path);
            QVERIFY(e.rule("rust", true, false));
            e.arrive("1", "Rust news");
            e.stateError = "network: offline";
            e.refresh();
            QVERIFY(e.row("1").id && !e.row("1").isRead);
            QVERIFY(e.queued().isEmpty());
            QVERIFY(e.store.hasArrivedArticles(e.account));
            e.rule("news", false, true);                                     // came after the article
        }
        RuleEnv e(path);                                                     // Rill quit and started again
        e.state.unreadRemoteIds << "1";
        e.refresh();                                                         // the article is not in this batch
        QVERIFY(e.row("1").isRead && !e.row("1").isStarred);
        QCOMPARE(e.queued(), QStringList{"read 1"});
        QVERIFY(!e.store.hasArrivedArticles(e.account));
    }
    void rulesWaitForTheStateOfTheirFeed() {
        RuleEnv e;
        QVERIFY(e.rule("rust", true, false));
        e.batch.remoteArticles.clear();
        e.arrive("1", "Rust", "feed/1"); e.arrive("2", "Rust", "feed/2");
        // Both feeds have articles already, so neither batch is a backlog.
        e.state = {}; e.state.available = true;
        e.state.byFeed = QHash<QString, RemoteStateIds>{{"feed/1", {.unreadRemoteIds = {"1"}, .starredRemoteIds = {}}}};
        e.refresh();
        QVERIFY(e.row("1").isRead && !e.row("2").isRead);
        QVERIFY(e.store.hasArrivedArticles(e.account));
        e.state.byFeed->insert("feed/2", {.unreadRemoteIds = {"2"}, .starredRemoteIds = {}});
        e.state.byFeed->insert("feed/1", {});
        e.refresh();
        QVERIFY(e.row("2").isRead);
        QVERIFY(!e.store.hasArrivedArticles(e.account));
    }
    void rulesSkipTheBacklogOfAnAccountOrFeed_data() { rulesActAfterTheServerState_data(); }
    void rulesSkipTheBacklogOfAnAccountOrFeed() {
        QFETCH(bool, atomic);
        QTemporaryDir dir;
        RuleEnv e(dir.filePath("rules.db"));
        e.atomic = atomic;
        QVERIFY(e.rule("rust", true, true));
        AccountRecord a; a.kind = "miniflux"; a.name = "New";
        e.account = rill::AccountFixture::insert(e.store, a);
        FeedRecord f; f.accountId = e.account; f.url = "https://m/1"; f.title = "M"; f.remoteId = "feed/1"; e.store.upsertFeed(f);
        f.url = "https://m/2"; f.remoteId = "feed/2"; e.store.upsertFeed(f);
        e.arrive("1", "Rust backlog");
        e.stateError = "auth: expired";                                      // the first sync has to start again
        e.refresh();
        e.stateError.clear();
        e.arrive("2", "Rust since then");
        e.refresh();
        QVERIFY(!e.row("1").isRead && !e.row("2").isRead);
        // That sync covered every feed, also one without articles.
        e.arrive("3", "Rust", "feed/2");
        e.refresh();
        QVERIFY(e.row("3").isRead);
        // A feed subscribed later brings its own backlog first.
        f.url = "https://m/3"; f.remoteId = "feed/3"; e.store.upsertFeed(f);
        e.refresh();                                                         // the server has not fetched it yet
        e.arrive("4", "Rust old", "feed/3");
        e.refresh();
        QVERIFY(e.row("4").id && !e.row("4").isRead);
        e.arrive("5", "Rust new", "feed/3");
        e.refresh();
        QVERIFY(e.row("5").isRead && !e.row("4").isRead);
        // The same address under a new stream returns everything with new ids, though not at once.
        f.remoteId = "feed/30"; e.store.upsertFeed(f);
        e.batch.remoteArticles.clear();
        e.refresh();
        e.arrive("40", "Rust old", "feed/30");
        e.refresh();
        QVERIFY(e.row("40").id && !e.row("40").isRead);
        // Or with the ids it had: those are its backlog, and what follows is new.
        f.remoteId = "feed/31"; e.store.upsertFeed(f);
        e.batch.remoteArticles.clear();
        e.arrive("40", "Rust old", "feed/31");
        e.refresh();
        e.arrive("41", "Rust new", "feed/31");
        e.refresh();
        QVERIFY(e.row("41").isRead && !e.row("40").isRead);
    }
    void rulesSurviveFeedsThatSwapAddresses() {
        RuleEnv e;
        QVERIFY(e.rule("rust", false, true));
        e.arrive("1", "Garden", "feed/1"); e.arrive("2", "Garden", "feed/2");
        e.refresh();
        auto listed = e.store.feeds(e.account);
        std::swap(listed[0].url, listed[1].url);
        e.engine.setRetentionDays(7);
        e.engine.setSourceFactory([&](const AccountRecord&, QObject* parent) {
            auto* source = new FakeSource(parent);
            source->batch = e.batch; source->state = e.state;
            source->subs.authoritative = true; source->subs.feeds = listed;
            return source;
        });
        e.arrive("3", "Rust", "feed/1", kRuleNow - 20 * 86400);
        e.refresh();
        QVERIFY(e.row("3").isStarred);
        // Later unstarred, read and deleted as old, and then listed again.
        e.store.removeActions({e.store.pendingActions(e.account).first().id});
        e.state.unreadRemoteIds.remove("3");
        e.engine.setClock([] { return kRuleNow + 2 * 86400; });
        e.refresh();
        QVERIFY(!e.row("3").id);
        e.state.unreadRemoteIds << "3";
        e.refresh();
        QVERIFY(e.row("3").id && !e.row("3").isStarred);
    }
    void rulesLeaveAReturningArticleAlone_data() { rulesActAfterTheServerState_data(); }
    void rulesLeaveAReturningArticleAlone() {
        // Miniflux lists recent entries again every day, and any entry that changed elsewhere.
        QFETCH(bool, atomic);
        QTemporaryDir dir;
        RuleEnv e(dir.filePath("rules.db"));
        e.atomic = atomic;
        QVERIFY(e.rule("rust", false, true));
        e.engine.setRetentionDays(7);
        e.arrive("1", "Garden", "feed/1", kNow - 20 * 86400);
        e.state.unreadRemoteIds.clear();
        e.refresh();
        QVERIFY(!e.row("1").id);                                              // read and old: deleted
        e.batch.remoteArticles.first().title = "Rust";
        e.state.unreadRemoteIds << "1";
        e.refresh();
        QVERIFY(e.row("1").id && !e.row("1").isStarred);
        QVERIFY(e.queued().isEmpty());
    }
    void anImportThatRemovesAFeedReportsItsRule() {
        QTemporaryDir dir;
        RuleEnv e(dir.filePath("rules.db"));
        FilterRule rule; rule.kind = FilterRule::Kind::Act; rule.star = true;
        rule.feedId = e.store.feeds(e.account).last().id;
        QVERIFY(e.store.saveFilterRule(rule).error.isEmpty());
        e.engine.setSourceFactory([&](const AccountRecord&, QObject* parent) {
            auto* source = new FakeSource(parent);
            source->subs.authoritative = source->subs.atomicImport = true;
            source->subs.feeds = {e.store.feeds(e.account).first()};
            source->state.available = true;
            return source;
        });
        QSignalSpy changed(&e.store, &Store::filterRulesChanged);
        e.refresh();
        QTRY_COMPARE(changed.count(), 1);
        QVERIFY(e.store.filterRules().isEmpty());
    }
    void rulesActOnLocalFeedsWithoutAQueue() {
        FakeHttpServer http;
        const auto feed = [](const QStringList& titles) {
            QByteArray items;
            for (const auto& t : titles) items += "<item><guid>" + t.toUtf8() + "</guid><title>" + t.toUtf8() + "</title></item>";
            return "<rss version=\"2.0\"><channel><title>F</title>" + items + "</channel></rss>";
        };
        http.routeStatic("/feed", 200, feed({"Rust one"}));
        Store s; QVERIFY(s.open(":memory:"));
        SyncEngine e(s); useLocal(e);
        FilterRule star; star.pattern = "rust"; star.kind = FilterRule::Kind::Act; star.star = star.markRead = true;
        QVERIFY(s.saveFilterRule(star).error.isEmpty());
        AccountRecord a; a.kind = "local"; a.name = "Local"; a.id = rill::AccountFixture::insert(s, a);
        OpmlDocument opml; opml.rootFeeds << OpmlFeed{.title = "F", .xmlUrl = http.baseUrl() + "/feed", .htmlUrl = {}};
        const auto imported = s.importOpml(a.id, opml);
        QVERIFY(imported && imported->imported == 1);
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(s.articles({ViewKind::All}).size(), 1);
        QVERIFY(!s.articles({ViewKind::All}).first().isStarred);              // an import brings a backlog
        http.routeStatic("/feed", 200, feed({"Rust one", "Rust two"}));
        RUN_AND_WAIT(e, e.refreshAll(true));
        const auto starred = s.articles({ViewKind::All, 0, 0, ViewFilter::Starred});
        QCOMPARE(starred.size(), 1);
        QCOMPARE(starred.first().title, "Rust two");
        QVERIFY(starred.first().isRead);
        QCOMPARE(s.pendingActionCount(), 0);
    }
};
QTEST_GUILESS_MAIN(tst_syncengine)
#include "tst_syncengine.moc"
