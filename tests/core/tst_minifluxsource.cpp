#include "../AccountFixture.h"
#include <QtTest>
#include <QJsonArray>
#include <QJsonObject>
#include <QSqlQuery>
#include "FakeMinifluxServer.h"
#include "FakeKeyring.h"
#include "sources/MinifluxSource.h"
#include "sync/SyncEngine.h"

using namespace rill;

class tst_minifluxsource : public QObject {
    Q_OBJECT
    static QHash<QString, SyncEngine::Provider> providersFor(Store& store, std::shared_ptr<FakeKeyring> keys) {
        return {{"miniflux", {MinifluxSource::providerCapabilities(), [&store, keys](const AccountRecord& a, QObject* parent) {
            return new MinifluxSource(store, a, keys, parent);
        }}}};
    }


    // Like QTest::qWaitFor, but wakes for each event. qWaitFor sleeps 10 ms between
    // passes, and macOS stretches that for a background job until a fake server in
    // this same thread misses the short deadline below.
    template <typename Done>
    static bool waitFor(Done done, int ms) {
        QDeadlineTimer deadline(ms);
        QTimer wake;
        wake.start(ms);
        while (!done()) {
            if (deadline.hasExpired()) return false;
            QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        return true;
    }

    // One account on a fake server, refreshed through a SyncEngine whose
    // sources give up on a stalled reply quickly.
    struct Env {
        Store store;
        FakeMinifluxServer server;
        std::shared_ptr<FakeKeyring> keys = std::make_shared<FakeKeyring>();
        SyncEngine engine{store};
        qint64 id = 0;
        QSignalSpy finished{&engine, &SyncEngine::finished};
        Env() {
            if (!store.open(":memory:")) qFatal("store");
            id = add(server, "Work");
            engine.setClock([] { return 1797555600; });
            auto providers = providersFor(store, keys);
            providers["miniflux"].create = [this](const AccountRecord& account, QObject* parent) {
                auto* source = new MinifluxSource(store, account, keys, parent);
                source->setDeadline(250);
                return source;
            };
            engine.setProviders(providers);
        }
        qint64 add(FakeMinifluxServer& on, const QString& name) {
            AccountRecord a;
            a.kind = "miniflux"; a.name = name; a.endpoint = on.endpoint(); a.username = "7"; a.authToken = "slot-" + name;
            a.id = store.addAccount(a);
            keys->write(MinifluxKeyring::slotFor(a), on.key.toUtf8());
            return a.id;
        }
        bool refresh() {
            const auto n = finished.size();
            engine.refreshAll(true);
            return waitFor([&] { return finished.size() > n; }, 10000);
        }
        qint64 article(const QString& remoteId, qint64 account = 0) {
            const auto a = store.articleByRemoteId(account ? account : id, remoteId);
            return a ? a->id : 0;
        }
        void queue(const QString& remoteId, const QString& action, qint64 account = 0) {
            const auto articleId = article(remoteId, account);
            if (action == "star" || action == "unstar") store.setStarred(articleId, action == "star");
            else store.setRead(articleId, action == "read");
            engine.queue().record(account ? account : id, articleId, action, 1797555600);
        }
        Result<Unit> change(SubscriptionChange c, qint64 account = 0) {
            c.accountId = account ? account : id;
            std::optional<Result<Unit>> reply;
            engine.applySubscriptionChange(c, [&](Result<Unit> r) { reply = r; });
            if (!waitFor([&] { return reply.has_value() && !engine.isSyncing(); }, 10000))
                return Result<Unit>::failure("timed out");
            return *reply;
        }
        qint64 feed(const QString& remoteId, qint64 account = 0) {
            for (const auto& f : store.feeds(account ? account : id)) if (f.remoteId == remoteId) return f.id;
            return 0;
        }
        qint64 folder(const QString& remoteId, qint64 account = 0) {
            for (const auto& f : store.folders(account ? account : id)) if (f.remoteId == remoteId) return f.id;
            return 0;
        }
        QStringList writes(const QString& method) const {
            QStringList out;
            for (const auto& w : server.writes)
                if (w.method == method) out << w.path.mid(QStringLiteral("/reader/v1/").size()) + ' ' + QString::fromUtf8(w.body);
            return out;
        }
    };

private slots:
    void fullPagesAndUnchangedRefresh() {
        QTemporaryDir dir;
        Store store;
        QVERIFY(store.open(dir.filePath("articles.db")));
        FakeMinifluxServer server;
        auto keys = std::make_shared<FakeKeyring>();
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        SyncEngine engine(store);
        engine.setProviders(providersFor(store, keys));
        engine.setClock([] { return 1797555600; });
        server.routeStatic("/reader/v1/me", 200, R"({"id":7})", {{"Date", "Fri, 18 Dec 2026 00:00:00 GMT"}});
        int drift = 0, starts = 0;
        QString first = "https://example.test/1";
        server.route("/reader/v1/entries", [&](const FakeHttpServer::Request& req) {
            QUrlQuery q(req.query);
            const auto offset = q.queryItemValue("offset").toInt();
            const bool unread = q.hasQueryItem("status");
            if (unread && offset == 0) ++starts;
            int total = unread ? 101 : 0;
            if (offset && drift > 0) { ++total; --drift; }
            QJsonArray rows;
            for (int id = offset + 1; id <= qMin(total, offset + 100); ++id) {
                rows.append(QJsonObject{{"id", id}, {"feed_id", 3}, {"title", "Story"},
                    {"url", id == 1 ? first : id == 101 ? QString("mailto:test@example.org") : QString("")},
                    {"status", "unread"}, {"starred", false}, {"content", "Article"},
                    {"published_at", "2026-12-17T00:01:00+01:00"}});
            }
            return FakeHttpServer::Response{200, QJsonDocument(QJsonObject{{"total", total},{"entries", rows}}).toJson(), {}};
        });
        QSignalSpy finished(&engine, &SyncEngine::finished);
        QSignalSpy results(&engine, &SyncEngine::accountFinished);
        auto refresh = [&] {
            auto n = finished.size();
            engine.refreshAll(false);
            QTRY_COMPARE(finished.size(), n+1);
        };
        refresh();
        QCOMPARE(store.remoteIdsForAccount(a.id).size(), 101);
        QVERIFY(store.articleByRemoteId(a.id,"101")->url.isEmpty());
        QVERIFY(store.articleByRemoteId(a.id,"2")->url.isEmpty());
        const auto item = store.articleByRemoteId(a.id,"1");
        QVERIFY(item && store.setReaderHtml(item->id, first, "cached"));
        QCOMPARE(store.account(a.id)->lastSyncAt, 1797552000);
        first = "";
        QSignalSpy changed(&store, &Store::articlesChanged);
        refresh();
        QCOMPARE(changed.size(), 0);
        QCOMPARE(store.article(item->id)->url, item->url);
        QCOMPARE(store.article(item->id)->readerHtml, "cached");
        QVERIFY(server.requests.last().query.contains("changed_after=1797551700"));
        starts = 0; drift = 1;
        refresh();
        QCOMPARE(starts, 2);
        QVERIFY(results.last().at(1).toString().isEmpty());
        starts = 0; drift = 3;
        refresh();
        QCOMPARE(starts, 2);
        QVERIFY(!results.last().at(1).toString().isEmpty());
        QCOMPARE(store.remoteIdsForAccount(a.id).size(), 101);
        QCOMPARE(changed.size(), 0);
    }
    void sameSizeShift_data() {
        QTest::addColumn<bool>("ids");
        QTest::addColumn<int>("pageSize");
        QTest::newRow("entries") << false << 100;
        QTest::newRow("ids") << true << 100;
        QTest::newRow("one-row") << false << 1;
    }

    void sameSizeShift() {
        QFETCH(bool, ids);
        QFETCH(int, pageSize);
        const auto boundary = QString::number(pageSize + 1);
        QTemporaryDir dir;
        const auto path = dir.filePath("articles.db");
        Store store;
        QVERIFY(store.open(path));
        FakeMinifluxServer server;
        auto keys = std::make_shared<FakeKeyring>();
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        SyncEngine engine(store);
        engine.setProviders(providersFor(store, keys));
        qint64 now = 1797552000;
        engine.setClock([&] { return now; });
        engine.setRetentionDays(0);
        bool shift = false, stable = false, sawIds = false;
        auto entries = [&](const FakeHttpServer::Request& req) {
            const QUrlQuery q(req.query);
            const int offset = q.queryItemValue("offset").toInt();
            const bool idsOnly = req.path.endsWith("/ids");
            sawIds |= idsOnly;
            // A deletion before the boundary and an addition after it leave
            // the count unchanged. The skipped article stays starred.
            const int total = q.hasQueryItem("starred") ? pageSize + 1 : 0;
            const bool recheck = q.queryItemValue("limit") == "1";
            const int first = (stable || (shift && (offset || recheck))) ? 2 : 1;
            QJsonArray rows;
            for (int i = offset; i < qMin(total, offset + pageSize); ++i) {
                const int id = first + i;
                if (idsOnly) rows.append(id);
                else rows.append(QJsonObject{{"id", id}, {"feed_id", 3}, {"title", "Story"},
                    {"url", "https://example.test/" + QString::number(id)}, {"status", "read"},
                    {"starred", true}, {"content", "Article"}, {"published_at", "2010-01-01T00:00:00Z"}});
            }
            return FakeHttpServer::Response{200, QJsonDocument(QJsonObject{{"total", total},
                {idsOnly ? "entry_ids" : "entries", rows}}).toJson(), {}};
        };
        server.route("/reader/v1/entries", entries);
        server.route("/reader/v1/entries/ids", entries);
        QSignalSpy finished(&engine, &SyncEngine::finished);
        auto refresh = [&] {
            auto n = finished.size();
            engine.refreshAll(!ids);
            QTRY_COMPARE(finished.size(), n+1);
        };
        refresh();
        const auto old = store.articleByRemoteId(a.id, boundary);
        QVERIFY(old && old->isStarred && store.setReaderHtml(old->id, old->url, "cached"));
        const auto cursor = now;
        now += 600;
        engine.setRetentionDays(30);
        shift = true;
        refresh();
        QCOMPARE(sawIds, ids);
        Store reopened;
        QVERIFY(reopened.open(path));
        QCOMPARE(reopened.account(a.id)->lastSyncAt, cursor);
        QVERIFY(reopened.article(old->id) && reopened.article(old->id)->isStarred);
        stable = true;
        refresh();
        QCOMPARE(reopened.account(a.id)->lastSyncAt, now);
        QVERIFY(!reopened.articleByRemoteId(a.id, "1"));
        const auto added = reopened.articleByRemoteId(a.id, QString::number(pageSize + 2));
        QVERIFY(added && added->isStarred);
        const auto retained = reopened.articleByRemoteId(a.id, boundary);
        QVERIFY(retained && retained->isStarred);
        QCOMPARE(retained->id, old->id);
        QCOMPARE(retained->readerHtml, "cached");
    }

    void refreshEditedContent() {
        Store store;
        QVERIFY(store.open(":memory:"));
        FakeMinifluxServer server;
        auto keys = std::make_shared<FakeKeyring>();
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        SyncEngine engine(store);
        engine.setProviders(providersFor(store, keys));
        qint64 now = 1797552000;
        engine.setClock([&] { return now; });
        QSignalSpy finished(&engine, &SyncEngine::finished);
        auto refresh = [&](bool force) {
            const auto prior = finished.size();
            engine.refreshAll(force);
            QTRY_COMPARE(finished.size(), prior + 1);
            QVERIFY(store.account(a.id)->lastError.isEmpty());
        };
        refresh(false);
        const auto old = store.articleByRemoteId(a.id, "1");
        QVERIFY(old && old->isStarred);
        server.route("/reader/v1/entries/ids", [](const auto& req) {
            return FakeHttpServer::Response{200, req.query.contains("starred")
                ? R"({"total":1,"entry_ids":[1]})" : R"({"total":0,"entry_ids":[]})", {}};
        });
        // Miniflux leaves changed_at untouched when only the title or body changes.
        QString title = "Revised";
        server.route("/reader/v1/entries", [&](const auto& req) {
            if (!req.query.contains("starred")) return FakeHttpServer::Response{200, R"({"total":0,"entries":[]})", {}};
            QJsonObject row{{"id",1},{"feed_id",3},{"title",title},{"content",title + " text"},
                            {"url",old->url},{"published_at","2010-01-01T00:00:00Z"},{"status","read"},{"starred",true}};
            return FakeHttpServer::Response{200, QJsonDocument(QJsonObject{{"total",1},{"entries",QJsonArray{row}}}).toJson(), {}};
        });
        now += 600;
        refresh(false);
        QCOMPARE(store.article(old->id)->title, old->title);
        refresh(true);
        QCOMPARE(store.article(old->id)->title, title);
        QCOMPARE(store.article(old->id)->contentHtml, title + " text");
        title = "Corrected";
        now += 86400;
        refresh(false);
        QCOMPARE(store.article(old->id)->title, title);
        QVERIFY(store.article(old->id)->isStarred);
    }

    void incrementalStateAndMissingArticle() {
        Store store;
        QVERIFY(store.open(":memory:"));
        FakeMinifluxServer server;
        auto keys = std::make_shared<FakeKeyring>();
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        SyncEngine engine(store);
        engine.setProviders(providersFor(store, keys));
        engine.setRetentionDays(0);
        QSignalSpy finished(&engine, &SyncEngine::finished);
        auto refresh = [&] {
            auto n = finished.size();
            server.requests.clear();
            engine.refreshAll(false);
            QTRY_COMPARE(finished.size(), n+1);
        };
        refresh();
        auto old = store.articleByRemoteId(a.id, "1");
        QVERIFY(old && old->isStarred);
        bool missing = false;
        server.route("/reader/v1/entries/ids", [&](const auto& req) {
            const bool unread = req.query.contains("status=unread");
            const QByteArray body = unread ? R"({"total":2,"entry_ids":[21,22]})"
                : missing ? R"({"total":2,"entry_ids":[1,42]})" : R"({"total":1,"entry_ids":[1]})";
            return FakeHttpServer::Response{200, body, {}};
        });
        int fullPages = 0;
        server.route("/reader/v1/entries", [&](const auto& req) {
            if (!req.query.contains("changed_after")) {
                ++fullPages;
                return FakeHttpServer::Response{500, {}, {}};
            }
            return FakeHttpServer::Response{200, R"({"total":0,"entries":[]})", {}};
        });
        refresh();
        QCOMPARE(fullPages, 0);
        QVERIFY(store.account(a.id)->lastError.isEmpty());
        QVERIFY(!store.articleByRemoteId(a.id, "21")->isStarred);
        QVERIFY(store.article(old->id)->isStarred);
        const auto cursor = store.account(a.id)->lastSyncAt;
        engine.setClock([cursor] { return cursor + 600; });
        missing = true;
        refresh();
        QCOMPARE(fullPages, 1);
        QCOMPARE(store.account(a.id)->lastSyncAt, cursor);
        QVERIFY(store.article(old->id)->isStarred);
    }

    void signInTimeout() {
        FakeHttpServer server;
        server.holdResponses = true;
        std::optional<Result<QString>> reply;
        MinifluxClient client;
        client.setDeadline(150);
        client.authenticate(server.baseUrl(), "secret", [&](auto result) { reply = result; });
        QTRY_VERIFY(reply.has_value());
        QCOMPARE(server.held.size(), 1);
        QVERIFY(!reply->ok && client.timedOut());
    }
    void proxyHeaders() {
        FakeMinifluxServer server;
        MinifluxClient client;
        auto request = [&](int status, const QString& link) {
            server.routeStatic("/reader/v1/me", status, R"({"id":7})", {{"Link", link}});
            std::optional<Result<QString>> r;
            client.authenticate(server.endpoint(), server.key.toUtf8(), [&](auto result) { r = result; });
            QTRY_VERIFY(r.has_value());
            if (status == 403) QVERIFY(!r->ok && r->error.startsWith("network: http 403"));
            else QCOMPARE(r->ok, link.contains("preload"));
        };
        request(403, "");
        request(200, "</asset>; rel=preload");
        request(200, "</a>; rel=canonical, </b>; REL = \"next\"");
    }

    void rejectRedirectAndPartialResponses() {
        FakeHttpServer redirect;
        FakeMinifluxServer server;
        MinifluxClient client;
        auto authenticate = [&] {
            std::optional<Result<QString>> result;
            client.authenticate(server.endpoint(), server.key.toUtf8(), [&](auto r) { result = r; });
            QTRY_VERIFY(result.has_value());
            QVERIFY(!result->ok);
            QVERIFY(!result->error.contains(server.key));
        };
        server.routeStatic("/reader/v1/me", 302, {}, {{"Location", redirect.baseUrl()}});
        authenticate();
        QVERIFY(redirect.requests.isEmpty());
        server.routeStatic("/reader/v1/me", 200, R"({"id":7})", {{"Content-Range", "bytes 0-7/100"}});
        authenticate();
    }
    void limitCombinedReplies() {
        FakeMinifluxServer server;
        server.routeStatic("/reader/v1/me", 200, R"({"id":7})");
        MinifluxClient client(nullptr, 12);
        std::optional<Result<QString>> result;
        client.authenticate(server.endpoint(), server.key.toUtf8(), [&](auto r) { result = r; });
        QTRY_VERIFY(result && result->ok);
        std::optional<Result<QJsonDocument>> page;
        client.get("me", {}, [&](auto r) { page = r; });
        QTRY_VERIFY(page.has_value());
        QVERIFY(!page->ok && page->error.contains("too large"));
    }
    void lookupDeadlineIgnoresLateKey() {
        struct SlowKeyring : FakeKeyring {
            QSemaphore release, returned;
            QByteArray read(const QString& slot) override {
                release.tryAcquire(1, 2000);
                returned.release();
                return FakeKeyring::read(slot);
            }
        };
        Store store;
        QVERIFY(store.open(":memory:"));
        FakeMinifluxServer server;
        auto keys = std::make_shared<SlowKeyring>();
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        SyncEngine engine(store);
        engine.setSourceFactory([&](const AccountRecord& account, QObject* parent) {
            auto* source = new MinifluxSource(store, account, keys, parent);
            source->setDeadline(100);
            return source;
        });
        QSignalSpy finished(&engine, &SyncEngine::finished);
        engine.refreshAccount(a.id);
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 1000);
        QVERIFY(store.account(a.id)->lastError.startsWith("keyring:"));
        keys->release.release();
        QTRY_VERIFY(keys->returned.available());
        QVERIFY(server.requests.isEmpty());
        QCOMPARE(finished.size(), 1);
    }
    void publishOffThreadAndRollback() {
        QTemporaryDir dir;
        Store store;
        QVERIFY(store.open(dir.filePath("rollback.db")));
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.id = rill::AccountFixture::insert(store, a);
        QSignalSpy changed(&store, &Store::accountsChanged);
        auto* caller = QThread::currentThread();
        std::optional<QString> result;
        store.publishImport(this, [] { return true; }, [=](Store& writer) -> QString {
            if (QThread::currentThread() == caller) return "on main thread";
            if (!writer.setAccountSyncResult(a.id, 123, {})) return "write failed";
            return "abort";
        }, [&](auto e) { result = e; });
        QTRY_VERIFY(result);
        QCOMPARE(*result, "abort");
        QCOMPARE(changed.size(), 0);
        QCOMPARE(store.account(a.id)->lastSyncAt, 0);
        QVERIFY(store.setAccountSyncResult(a.id, 456, {}));
        QCOMPARE(changed.size(), 1);
    }
    void changedEndpointCannotBorrowAKey() {
        Env e;
        FakeMinifluxServer other;
        other.key = "synthetic-other-token";
        const auto second = e.add(other, "Home");
        QVERIFY(e.id && second);
        auto account = *e.store.account(e.id);

        // Same user ID on both servers. Neither the old endpoint's key nor
        // the other account's key is valid for this changed account.
        account.endpoint = other.endpoint();
        QVERIFY(AccountFixture::changeEndpoint(e.store, account));
        e.engine.refreshAccount(e.id);
        QTRY_COMPARE(e.finished.size(), 1);
        QVERIFY(e.server.requests.isEmpty());
        QVERIFY(other.requests.isEmpty());
        const auto failed = e.store.account(e.id);
        QVERIFY(failed && failed->lastError.startsWith("keyring:"));
        QCOMPARE(failed->authToken, account.authToken);
        QCOMPARE(failed->lastSyncAt, 0);

        account.endpoint = e.server.endpoint();
        QVERIFY(AccountFixture::changeEndpoint(e.store, account));
        QVERIFY(e.refresh());
        QVERIFY(e.article("21") && e.article("21", second));
        QVERIFY(e.store.account(e.id)->lastError.isEmpty());
        QVERIFY(e.store.account(second)->lastError.isEmpty());
        for (const auto& req : std::as_const(e.server.requests))
            QVERIFY(req.headers.value("x-auth-token") == e.server.key);
        for (const auto& req : std::as_const(other.requests))
            QVERIFY(req.headers.value("x-auth-token") == other.key);
    }
    void unlockAndRetryAutomatically() {
        Store store;
        QVERIFY(store.open(":memory:"));
        FakeMinifluxServer server;
        auto keys = std::make_shared<FakeKeyring>();
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        SyncEngine engine(store);
        engine.setProviders(providersFor(store, keys));
        QSignalSpy finished(&engine, &SyncEngine::finished);
        FeedRecord feed;
        feed.accountId = a.id; feed.remoteId = "3"; feed.title = "Daily"; feed.url = "https://example.test/rss";
        ArticleRecord old;
        old.feedId = store.upsertFeed(feed);
        old.guid = old.remoteId = "88";
        old.title = "Expired"; old.publishedAt = old.fetchedAt = 1; old.isRead = true;
        const auto expired = store.insertRemoteArticle(old);
        QVERIFY(expired);
        QTest::failOnWarning(QRegularExpression(QRegularExpression::escape(server.key)));
        keys->available = false;
        engine.refreshAll(false);
        QTRY_COMPARE(finished.size(), 1);
        QVERIFY(server.requests.isEmpty());
        const auto failed = store.account(a.id);
        QVERIFY(failed && failed->lastError.startsWith("keyring:"));
        QVERIFY(!failed->lastError.contains(server.key));
        QCOMPARE(failed->authToken, a.authToken);
        QVERIFY(store.article(expired));
        keys->available = true;
        engine.refreshAll(false);
        QTRY_COMPARE(finished.size(), 2);
        QVERIFY(store.account(a.id)->lastSyncAt > 0);
        QVERIFY(store.account(a.id)->lastError.isEmpty());
        QCOMPARE(store.account(a.id)->authToken, a.authToken);
        QVERIFY(!store.article(expired));
        QVERIFY(store.articleByRemoteId(a.id, "1")->isStarred);
    }
    void interruptedReplyReleasesQueue_data() {
        QTest::addColumn<bool>("disconnectAccount");
        QTest::newRow("disconnect") << true;
        QTest::newRow("deadline") << false;
    }
    void interruptedReplyReleasesQueue() {
        QFETCH(bool, disconnectAccount);
        Store store;
        QVERIFY(store.open(":memory:"));
        FakeMinifluxServer first, second;
        auto keys = std::make_shared<FakeKeyring>();
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = first.endpoint(); a.username = "7"; a.authToken = "slot";
        const auto id = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), first.key.toUtf8());
        a.endpoint = second.endpoint();
        const auto other = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), second.key.toUtf8());
        SyncEngine engine(store);
        auto providers = providersFor(store, keys);
        providers["miniflux"].create = [&](const AccountRecord& account, QObject* parent) {
            auto* source = new MinifluxSource(store, account, keys, parent);
            if (!disconnectAccount && account.id == id) source->setDeadline(250);
            return source;
        };
        engine.setProviders(providers);
        QSignalSpy finished(&engine, &SyncEngine::finished);
        first.route("/reader/v1/entries", [&](const auto&) {
            if (disconnectAccount) QTimer::singleShot(20, &store, [&] { store.removeAccount(id); });
            return FakeHttpServer::Response{200, " ", {}, 100};
        });
        engine.refreshAll(true);
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 2000);
        QCOMPARE(first.requests.size(), 4);
        if (!disconnectAccount) {
            QCOMPARE(store.account(id)->lastSyncAt, 0);
            QVERIFY(store.account(id)->lastError.startsWith("network:"));
            QVERIFY(store.feeds(id).isEmpty());
        }
        QVERIFY(store.account(other)->lastSyncAt > 0);
    }
    void preserveReaderAndNewerSnapshot_data() {
        QTest::addColumn<int>("conflict");
        QTest::newRow("reader") << 0;
        QTest::newRow("different first URL") << 1;
        QTest::newRow("different second URL") << 2;
        QTest::newRow("missing duplicate date") << 3;
        QTest::newRow("same-second writer") << 4;
        QTest::newRow("unrelated writer") << 5;
    }
    void preserveReaderAndNewerSnapshot() {
        QFETCH(int, conflict);
        QTemporaryDir dir;
        const auto db = dir.filePath("test.db");
        Store store, writer;
        QVERIFY(store.open(db));
        QVERIFY(writer.open(db));
        FakeMinifluxServer server;
        auto keys = std::make_shared<FakeKeyring>();
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        SyncEngine engine(store);
        engine.setProviders(providersFor(store, keys));
        engine.setClock([] { return 1797552000; });
        QSignalSpy results(&engine, &SyncEngine::accountFinished);
        QSignalSpy finished(&engine, &SyncEngine::finished);
        engine.refreshAccount(a.id);
        QTRY_COMPARE(finished.size(), 1);
        const auto old = store.articleByRemoteId(a.id,"1");
        QVERIFY(old && old->isStarred);
        QVERIFY(store.setReaderHtml(old->id, old->url, "cached"));
        AccountRecord localAccount;
        localAccount.kind = "local"; localAccount.name = "Local";
        const auto local = store.addAccount(localAccount);
        qint64 added = 0;
        if (conflict >= 4) {
            server.onPage = [&] {
                // Last response, so only the check under the writer lock can stop the stale import.
                if (added || !server.requests.last().query.contains("offset=2")) return;
                FeedRecord f;
                f.accountId = conflict == 4 ? a.id : local; f.remoteId = "42"; f.url = "https://new.test/feed";
                QVERIFY(writer.beginBulk());
                added = writer.upsertFeed(f);
                if (conflict == 4) QVERIFY(writer.setAccountSyncResult(a.id, 1797552000, {}));
                QVERIFY(writer.endBulk());
            };
        } else {
            server.brokenUrl = conflict == 0;
            server.conflict = conflict;
            engine.setClock([] { return 1797552100; });
        }
        engine.refreshAccount(a.id);
        QTRY_COMPARE(finished.size(), 2);
        Store reopened;
        QVERIFY(reopened.open(db));
        if (conflict >= 4) QVERIFY(added && reopened.feed(added));
        QCOMPARE(results.size(), 2);
        QVERIFY(!results.last().at(1).toString().isEmpty());
        QCOMPARE(reopened.article(old->id)->readerHtml, "cached");
        QCOMPARE(reopened.account(a.id)->lastSyncAt, 1797552000);
        server.brokenUrl = false;
        server.conflict = 0;
        server.onPage = {};
        engine.refreshAccount(a.id);
        QTRY_COMPARE(finished.size(), 3);
        QCOMPARE(reopened.article(old->id)->readerHtml, "cached");
        if (conflict == 5) QVERIFY(reopened.feed(added));
        QVERIFY(results.last().at(1).toString().isEmpty());
        QVERIFY(reopened.account(a.id)->lastError.isEmpty());
    }
    void completeImportOrNothing() {
        QTemporaryDir dir;
        const auto db = dir.filePath("test.db");
        FakeMinifluxServer server;
        Store store;
        QVERIFY(store.open(db));
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Miniflux"; a.endpoint = server.endpoint();
        a.username = "7"; a.authToken = "reference";
        a.id = store.addAccount(a);
        AccountRecord fresh;
        fresh.kind = "freshrss"; fresh.name = "FreshRSS"; fresh.id = rill::AccountFixture::insert(store, fresh);
        FeedRecord f;
        f.accountId = fresh.id; f.remoteId = "3"; f.url = "https://example.test/rss";
        ArticleRecord art;
        art.feedId = store.upsertFeed(f); art.remoteId = art.guid = "21"; art.title = "FreshRSS";
        auto other = store.insertRemoteArticle(art);
        QVERIFY(other);
        SyncEngine engine(store);
        auto keys = std::make_shared<FakeKeyring>();
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        engine.setProviders(providersFor(store, keys));
        qint64 now = 1797552000;
        engine.setClock([&] { return now; });
        engine.setRetentionDays(0);
        auto refresh = [&] {
            QSignalSpy finished(&engine, &SyncEngine::finished);
            engine.refreshAccount(a.id);
            QTRY_COMPARE(finished.size(), 1);
        };
        refresh();
        QCOMPARE(store.account(a.id)->lastSyncAt, now);
        QVERIFY(server.secondPages >= 4);
        QCOMPARE(store.remoteIdsForAccount(a.id).size(), 4);
        QCOMPARE(store.articleByRemoteId(a.id,"21")->publishedAt, QDateTime(QDate(2026,12,16), QTime(23,1), QTimeZone::UTC).toSecsSinceEpoch());
        QVERIFY(store.articleByRemoteId(a.id,"9007199254740993")->isRead);
        const auto old = store.articleByRemoteId(a.id,"1");
        QVERIFY(old && old->isStarred);
        const auto item = store.articleByRemoteId(a.id,"21");
        QVERIFY(item && !item->isRead && item->isStarred);
        QCOMPARE(store.feed(item->feedId)->folderId, store.folders(a.id).first().id);
        f.accountId = a.id; f.remoteId = "4"; f.url += "2";
        const auto missing = store.upsertFeed(f);
        QVERIFY(missing);
        now += 600;
        keys->available = false;
        const auto before = server.requests.size();
        refresh();
        QCOMPARE(server.requests.size(), before);
        QVERIFY(store.account(a.id)->lastError.startsWith("keyring:"));
        keys->available = true;
        server.interrupted = true;
        refresh();
        QCOMPARE(store.account(a.id)->lastSyncAt, now - 600);
        QVERIFY(store.feed(missing));
        QVERIFY(!store.account(a.id)->lastError.contains(server.key));
        server.interrupted = false;
        server.omitFeed = true;
        refresh();
        QVERIFY(store.feed(missing));
        server.omitFeed = false;
        server.omitStars = true;
        refresh();
        QVERIFY(store.feed(missing));
        QVERIFY(store.article(old->id)->isStarred);
        server.omitStars = false;
        server.key = "rejected";
        refresh();
        QVERIFY(store.account(a.id)->lastError.startsWith("auth:"));
        QCOMPARE(store.account(a.id)->lastSyncAt, now - 600);
        server.key = "synthetic-token";
        Store reopened;
        QVERIFY(reopened.open(db));
        QVERIFY(reopened.article(old->id)->isStarred);
        QVERIFY(reopened.feed(missing));
        // A late failure after removing a subscription must roll that deletion back.
        {
            auto sql = QSqlDatabase::addDatabase("QSQLITE", db);
            sql.setDatabaseName(db);
            QVERIFY(sql.open());
            QSqlQuery q(sql);
            QVERIFY(q.exec("CREATE TRIGGER reject_cursor BEFORE UPDATE OF last_sync_at ON accounts "
                           "WHEN NEW.last_sync_at != OLD.last_sync_at BEGIN SELECT RAISE(ABORT,'stop'); END"));
            refresh();
            QCOMPARE(reopened.account(a.id)->lastSyncAt, now - 600);
            QVERIFY(reopened.feed(missing));
            QVERIFY(q.exec("DROP TRIGGER reject_cursor"));
        }
        QSqlDatabase::removeDatabase(db);
        // A re-login from another writer invalidates the response already on the wire.
        QSignalSpy results(&engine, &SyncEngine::accountFinished);
        const auto beforeRotation = server.requests.size();
        server.onPage = [&] { reopened.setAccountAuthToken(a.id, "new-reference"); };
        refresh();
        QVERIFY(reopened.feed(missing));
        QCOMPARE(reopened.account(a.id)->lastSyncAt, now - 600);
        QCOMPARE(server.requests.size() - beforeRotation, 4);
        QVERIFY(!results.last().at(1).toString().isEmpty());
        QVERIFY(!store.removeAccount(a.id, a.authToken));
        QVERIFY(reopened.account(a.id));
        server.onPage = {};
        keys->write(MinifluxKeyring::slotFor(*reopened.account(a.id)), server.key.toUtf8());
        refresh();
        QCOMPARE(reopened.account(a.id)->lastSyncAt, now);
        QVERIFY(!reopened.feed(missing));
        QCOMPARE(reopened.remoteIdsForAccount(a.id).size(), 4);
        QCOMPARE(reopened.articleByRemoteId(a.id,"1")->id, old->id);
        QVERIFY(!reopened.article(other)->isStarred);
        QCOMPARE(reopened.account(fresh.id)->lastSyncAt, 0);
        QVERIFY(server.requests.last().query.contains("changed_after=" + QString::number(now - 30 * 86400)));
        // An explicitly empty complete account is different from a partial response.
        server.routeStatic("/reader/v1/categories", 200, "[]");
        server.routeStatic("/reader/v1/feeds", 200, "[]");
        server.routeStatic("/reader/v1/entries", 200, R"({"total":0,"entries":[]})");
        now += 60;
        refresh();
        QCOMPARE(reopened.account(a.id)->lastSyncAt, now);
        QVERIFY(reopened.feeds(a.id).isEmpty());
        QVERIFY(reopened.folders(a.id).isEmpty());
        // The rejected request was sent before a newer sync completed elsewhere.
        server.route("/reader/v1/entries", [&](const auto&) {
            reopened.setAccountSyncResult(a.id, now + 60, {});
            return FakeHttpServer::Response{401, {}, {}};
        });
        refresh();
        QCOMPARE(store.account(a.id)->lastSyncAt, now + 60);
        QVERIFY(store.account(a.id)->lastError.isEmpty());
        QVERIFY(results.last().at(1).toString().contains("Refresh again"));
        server.route("/reader/v1/entries", [&](const auto&) {
            reopened.removeAccount(a.id);
            return FakeHttpServer::Response{200, R"({"total":0,"entries":[]})", {}};
        });
        refresh();
        QVERIFY(!store.account(a.id));
        QVERIFY(store.article(other));
    }

    void starSurvivesLostReply() {
        Env e;
        QVERIFY(e.refresh());
        QVERIFY(!e.store.account(e.id)->lastError.size());
        e.queue("22", "star");
        // The server stars the entry, but its reply never arrives.
        e.server.stallAfterApply = [](const auto& req) { return req.path.endsWith("/bookmark"); };
        QVERIFY(e.refresh());
        QCOMPARE(e.server.toggles, 1);
        QVERIFY(e.server.starred.contains(22));
        QVERIFY(e.store.account(e.id)->lastError.startsWith("network:"));
        QCOMPARE(e.store.pendingActions(e.id).size(), 1);
        QCOMPARE(e.store.pendingActions(e.id).first().attempts, 0);
        // The retry finds the star already set and leaves it alone.
        e.server.stallAfterApply = nullptr;
        QVERIFY(e.refresh());
        QCOMPARE(e.server.toggles, 1);
        QVERIFY(e.server.starred.contains(22));
        QCOMPARE(e.store.pendingActionCount(), 0);
        QVERIFY(e.store.article(e.article("22"))->isStarred);
        QVERIFY(e.store.account(e.id)->lastError.isEmpty());
        // Unstarring toggles once more, and an entry already in the desired state is not toggled.
        e.queue("22", "unstar");
        e.queue("21", "star");
        QVERIFY(e.refresh());
        QCOMPARE(e.server.toggles, 2);
        QVERIFY(!e.server.starred.contains(22));
        QVERIFY(e.server.starred.contains(21));
        QCOMPARE(e.store.pendingActionCount(), 0);
        QVERIFY(!e.store.article(e.article("22"))->isStarred);
    }

    void starOnDeletedEntryIsDropped() {
        Env e;
        QVERIFY(e.refresh());
        e.queue("22", "star");
        e.server.route("/reader/v1/entries/22", [](const auto&) {
            return FakeHttpServer::Response{404, R"({"error_message":"resource not found"})", {}};
        });
        QVERIFY(e.refresh());
        QCOMPARE(e.server.toggles, 0);
        QCOMPARE(e.store.pendingActionCount(), 0);
        // A proxy's plain 404 is no evidence about the entry.
        e.queue("21", "unstar");
        e.server.route("/reader/v1/entries/21", [](const auto&) {
            return FakeHttpServer::Response{404, "404 page not found", {}};
        });
        QVERIFY(e.refresh());
        QCOMPARE(e.server.toggles, 0);
        QCOMPARE(e.store.pendingActionCount(), 1);
    }

    void readStateIsSetNotToggled() {
        Env e;
        QVERIFY(e.refresh());
        e.queue("21", "read");
        e.queue("22", "read");
        // The server applies the batch, then the reply is lost.
        int stalls = 1;
        e.server.stallAfterApply = [&](const auto& req) { return req.path.endsWith("/v1/entries") && stalls-- > 0; };
        QVERIFY(e.refresh());
        QVERIFY(e.server.unread.isEmpty());
        QCOMPARE(e.store.pendingActionCount(), 2);
        QVERIFY(e.refresh());
        QCOMPARE(e.store.pendingActionCount(), 0);
        QVERIFY(e.server.unread.isEmpty());
        QCOMPARE(e.writes("PUT"), QStringList({R"(entries {"entry_ids":[21,22],"status":"read"})",
                                               R"(entries {"entry_ids":[21,22],"status":"read"})"}));
        e.queue("21", "unread");
        QVERIFY(e.refresh());
        QCOMPARE(e.server.unread, QSet<qint64>{21});
        QCOMPARE(e.writes("PUT").last(), R"(entries {"entry_ids":[21],"status":"unread"})");
        QVERIFY(!e.store.article(e.article("21"))->isRead);
        QVERIFY(e.store.article(e.article("22"))->isRead);
        for (const auto& w : e.server.writes) QCOMPARE(w.headers.value("content-type"), "application/json");
    }

    void lockedKeyringKeepsQueuedEdits() {
        Env e;
        QVERIFY(e.refresh());
        e.queue("22", "star");
        e.keys->available = false;
        QVERIFY(e.refresh());
        QVERIFY(e.store.account(e.id)->lastError.startsWith("keyring:"));
        QCOMPARE(e.store.pendingActions(e.id).size(), 1);
        QCOMPARE(e.store.pendingActions(e.id).first().attempts, 0);
        QVERIFY(e.server.writes.isEmpty());
        e.keys->available = true;
        QVERIFY(e.refresh());
        QCOMPARE(e.store.pendingActionCount(), 0);
        QVERIFY(e.server.starred.contains(22));
    }

    void editsStayWithTheirAccount() {
        Env e;
        FakeMinifluxServer other;
        const auto second = e.add(other, "Home");
        QVERIFY(e.refresh());
        QVERIFY(e.article("22", second) && e.article("22", second) != e.article("22"));
        e.queue("22", "star");
        e.queue("21", "read");
        QVERIFY(e.refresh());
        QVERIFY(e.server.starred.contains(22));
        QVERIFY(!e.server.unread.contains(21));
        QVERIFY(other.writes.isEmpty());
        QCOMPARE(other.starred, (QSet<qint64>{1, 21}));
        QCOMPARE(other.unread, (QSet<qint64>{21, 22}));
        QVERIFY(!e.store.article(e.article("22", second))->isStarred);
        QVERIFY(!e.store.article(e.article("21", second))->isRead);
    }

    void subscribeAfterLostReplyAddsOneFeed() {
        using Kind = SubscriptionChange::Kind;
        Env e;
        QVERIFY(e.refresh());
        SubscriptionChange add{Kind::Subscribe};
        add.url = "https://example.test/new";
        add.title = " Morning ";
        e.server.stallAfterApply = [](const auto& req) { return req.method == "POST"; };
        auto reply = e.change(add);
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QCOMPARE(e.server.feeds.size(), 2);
        QVERIFY(e.feed("100"));
        // The chosen title follows the subscription, as on FreshRSS.
        QCOMPARE(e.server.feeds.last().title, "Morning");
        QCOMPARE(e.store.feed(e.feed("100"))->title, "Morning");
        QCOMPARE(e.store.feed(e.feed("100"))->folderId, e.folder("2"));
        // Repeating the request finds the subscription instead of adding another.
        e.server.stallAfterApply = nullptr;
        reply = e.change(add);
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QCOMPARE(e.writes("POST").size(), 1);
        QCOMPARE(e.writes("PUT").size(), 1);
        QCOMPARE(e.server.feeds.size(), 2);
        QCOMPARE(e.store.feeds(e.id).size(), 2);
        // Closing the dialog after the feed was created still reports and keeps the subscription.
        SubscriptionChange late{Kind::Subscribe};
        late.url = "https://example.test/late";
        late.title = "Evening";
        bool closed = false;
        late.cancelled = [&] { return closed; };
        e.server.onWrite = [&](const auto& req) { if (req.method == "POST") closed = true; };
        reply = e.change(late);
        e.server.onWrite = nullptr;
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QCOMPARE(e.server.feeds.last().title, "New feed");
        QVERIFY(e.feed(QString::number(e.server.feeds.last().id)));
        QCOMPARE(e.writes("PUT").size(), 1);
        QVERIFY2(reply.notice.contains("kept the name “New feed”"), qPrintable(reply.notice));
        // A feed another client added is never renamed by a stale subscribe.
        e.server.feeds.append({50, "Theirs", "https://example.test/theirs", 2});
        SubscriptionChange stale{Kind::Subscribe};
        stale.url = "https://example.test/theirs";
        stale.title = "Mine";
        reply = e.change(stale);
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QCOMPARE(e.server.feeds.last().title, "Theirs");
        QCOMPARE(e.store.feed(e.feed("50"))->title, "Theirs");
        QCOMPARE(e.writes("PUT").size(), 1);
        // Say so instead of a plain success, and that the typed title was not applied.
        QVERIFY2(reply.notice.contains("already on Miniflux") && reply.notice.contains("“Theirs”") && reply.notice.contains("“Mine”"),
                 qPrintable(reply.notice));
        // Nor is one another client adds between Rill's listing and its rejected POST.
        e.server.route("/reader/v1/feeds", [&](const FakeHttpServer::Request& req) {
            if (req.method == "POST") e.server.feeds.append({60, "Racer", "https://example.test/race", 2});
            return e.server.fallback(req);
        });
        SubscriptionChange race{Kind::Subscribe};
        race.url = "https://example.test/race";
        race.title = "Mine";
        reply = e.change(race);
        e.server.route("/reader/v1/feeds", e.server.fallback);
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QCOMPARE(e.server.feeds.last().title, "Racer");
        QCOMPARE(e.store.feed(e.feed("60"))->title, "Racer");
        QCOMPARE(e.writes("PUT").size(), 1);
        // A proxy's 403 is a definite refusal too, even though Rill reports it as a network problem.
        e.server.route("/reader/v1/feeds", [&](const FakeHttpServer::Request& req) {
            if (req.method != "POST") return e.server.fallback(req);
            e.server.feeds.append({61, "Guarded", "https://example.test/guarded", 2});
            return FakeHttpServer::Response{403, "forbidden", {}};
        });
        SubscriptionChange guarded{Kind::Subscribe};
        guarded.url = "https://example.test/guarded";
        guarded.title = "Mine";
        reply = e.change(guarded);
        e.server.route("/reader/v1/feeds", e.server.fallback);
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QCOMPARE(e.server.feeds.last().title, "Guarded");
        QCOMPARE(e.writes("PUT").size(), 1);
        // A title request lost before it reached the server is sent once more.
        int lost = 1;
        e.server.refuse = [&](const auto& req) { return req.method == "PUT" && lost-- > 0 ? -1 : 0; };
        SubscriptionChange retried{Kind::Subscribe};
        retried.url = "https://example.test/retried";
        retried.title = "Again";
        reply = e.change(retried);
        QVERIFY2(reply.ok && reply.notice.isEmpty(), qPrintable(reply.error + reply.notice));
        QCOMPARE(e.server.feeds.last().title, "Again");
        QCOMPARE(e.store.feed(e.feed(QString::number(e.server.feeds.last().id)))->title, "Again");
        // A title lost twice is not sent a third time; the dialog hears which name Miniflux kept.
        lost = 2;
        e.server.refuse = [&](const auto& req) { return req.method == "PUT" && lost-- > 0 ? -1 : 0; };
        SubscriptionChange twice{Kind::Subscribe};
        twice.url = "https://example.test/twice";
        twice.title = "Twice";
        const auto putsBefore = e.writes("PUT").size();
        reply = e.change(twice);
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QCOMPARE(e.writes("PUT").size(), putsBefore + 2);
        QCOMPARE(e.server.feeds.last().title, "New feed");
        QVERIFY2(reply.notice.contains("kept the name “New feed”"), qPrintable(reply.notice));
        // A refused title keeps the subscription and says which name Miniflux kept.
        e.server.refuse = [](const auto& req) { return req.method == "PUT" ? 400 : 0; };
        SubscriptionChange refused{Kind::Subscribe};
        refused.url = "https://example.test/refused";
        refused.title = "Bad";
        reply = e.change(refused);
        e.server.refuse = nullptr;
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QVERIFY2(reply.notice.contains("“New feed”") && reply.notice.contains("cannot be used"), qPrintable(reply.notice));
        QVERIFY(e.feed(QString::number(e.server.feeds.last().id)));
        const auto puts = e.writes("PUT").size();
        // Without a title, Miniflux keeps the feed's own.
        SubscriptionChange plain{Kind::Subscribe};
        plain.url = "https://example.test/plain";
        reply = e.change(plain);
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QCOMPARE(e.server.feeds.last().title, "New feed");
        QCOMPARE(e.writes("PUT").size(), puts);
        QVERIFY(reply.notice.isEmpty());
    }

    void renameAndMoveFeeds() {
        using Kind = SubscriptionChange::Kind;
        Env e;
        e.server.categories.insert(5, "Tech");
        QVERIFY(e.refresh());
        const auto daily = e.feed("3");
        auto edit = [&](Kind kind, const QString& title, const QString& category) {
            SubscriptionChange c{kind};
            c.feedId = daily;
            c.title = title;
            c.category = category;
            return e.change(c);
        };
        auto reply = edit(Kind::RenameFeed, " Morning ", {});
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QCOMPARE(e.server.feeds.first().title, "Morning");
        QCOMPARE(e.store.feed(daily)->title, "Morning");
        // Miniflux matches category names without regard to case.
        reply = edit(Kind::MoveFeed, {}, "tech");
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QCOMPARE(e.server.feeds.first().category, 5);
        QCOMPARE(e.store.feed(daily)->folderId, e.folder("5"));
        QVERIFY(e.writes("POST").isEmpty());
        // A new category is created once, even when the reply is lost.
        e.server.stallAfterApply = [](const auto& req) { return req.method == "POST"; };
        reply = edit(Kind::MoveFeed, "Evening", "Science");
        QVERIFY2(reply.ok, qPrintable(reply.error));
        e.server.stallAfterApply = nullptr;
        QCOMPARE(e.writes("POST").size(), 1);
        QCOMPARE(e.server.categories.size(), 3);
        QCOMPARE(e.server.feeds.first().category, 100);
        QCOMPARE(e.server.feeds.first().title, "Evening");
        QCOMPARE(e.store.folder(*e.store.feed(daily)->folderId)->title, "Science");
        QCOMPARE(e.store.feed(daily)->id, daily);
        // Miniflux has no default category to fall back to.
        const auto before = e.server.writes.size();
        reply = edit(Kind::MoveFeed, {}, "");
        QVERIFY(!reply.ok);
        QVERIFY2(reply.error.contains("category"), qPrintable(reply.error));
        QCOMPARE(e.server.writes.size(), before);
        QCOMPARE(e.store.feed(daily)->folderId, e.folder("100"));
    }

    void categoryRemovalNeverDeletesFeeds() {
        using Kind = SubscriptionChange::Kind;
        Env e;
        e.server.categories.insert(5, "Empty");
        QVERIFY(e.refresh());
        const auto article = e.article("21");
        auto folderChange = [&](Kind kind, const QString& remote, const QString& title = {}) {
            SubscriptionChange c{kind};
            c.folderId = e.folder(remote);
            c.title = title;
            return e.change(c);
        };
        // Deleting a Miniflux category deletes its feeds and their starred entries.
        auto reply = folderChange(Kind::RemoveFolder, "2");
        QVERIFY(!reply.ok);
        QVERIFY2(reply.error.contains("Move or unsubscribe"), qPrintable(reply.error));
        QVERIFY(e.server.writes.isEmpty());
        QCOMPARE(e.server.feeds.size(), 1);
        QVERIFY(e.folder("2") && e.feed("3") && e.store.article(article));
        // The server is checked too: a feed added elsewhere protects the category.
        e.server.feeds.append({4, "Elsewhere", "https://example.test/else", 5});
        reply = folderChange(Kind::RemoveFolder, "5");
        QVERIFY(!reply.ok);
        QVERIFY(e.server.writes.isEmpty());
        e.server.feeds.removeLast();
        reply = folderChange(Kind::RenameFolder, "2", "empty");
        QVERIFY(!reply.ok);
        QVERIFY2(reply.error.contains("already has a category"), qPrintable(reply.error));
        reply = folderChange(Kind::RenameFolder, "2", "Headlines");
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QCOMPARE(e.server.categories.value(2), "Headlines");
        QCOMPARE(e.store.folder(e.folder("2"))->title, "Headlines");
        e.server.stallAfterApply = [](const auto& req) { return req.method == "DELETE"; };
        reply = folderChange(Kind::RemoveFolder, "5");
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QVERIFY(!e.server.categories.contains(5));
        QVERIFY(!e.folder("5"));
        // Unsubscribing empties the last category, which Miniflux needs to keep.
        SubscriptionChange drop{Kind::Unsubscribe};
        drop.feedId = e.feed("3");
        reply = e.change(drop);
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QVERIFY(e.server.feeds.isEmpty());
        QVERIFY(!e.feed("3"));
        e.server.stallAfterApply = nullptr;
        const auto writes = e.server.writes.size();
        reply = folderChange(Kind::RemoveFolder, "2");
        QVERIFY(!reply.ok);
        QVERIFY2(reply.error.contains("at least one category"), qPrintable(reply.error));
        QCOMPARE(e.server.writes.size(), writes);
        QVERIFY(e.folder("2"));
    }

    void categoryRemovalWindowIsTheServersDelete() {
        // RILL-65: Miniflux deletes a category with whatever feeds it holds when the delete runs,
        // and no API of any supported version deletes one only while it is empty. Neither REST nor
        // the Google Reader API's disable-tag keeps a feed another client moves in during the
        // request: checked against real 2.0.49 and 2.3.6 servers, see PR #29. The fake below models
        // that cascade. Rill can only decide on a listing taken right before the delete.
        using Kind = SubscriptionChange::Kind;
        Env e;
        FakeMinifluxServer other;
        const auto second = e.add(other, "Home");
        other.categories.insert(5, "Empty");
        e.server.categories.insert(5, "Empty");
        e.server.categories.insert(6, "Spare");
        QVERIFY(e.refresh());
        const auto starred = e.article("21");
        QVERIFY(starred && e.store.article(starred)->isStarred);
        auto remove = [&](const QString& remote) {
            SubscriptionChange c{Kind::RemoveFolder};
            c.folderId = e.folder(remote);
            return e.change(c);
        };
        auto sent = [&](qsizetype from) {
            QStringList out;
            for (const auto& r : e.server.requests.mid(from)) out << r.method + ' ' + r.path.mid(QStringLiteral("/reader/v1/").size());
            return out;
        };
        // Another client adds a feed to the empty category just before the delete runs.
        e.server.refuse = [&](const auto& req) {
            if (req.method == "DELETE") e.server.feeds.append({40, "Theirs", "https://example.test/theirs", 5});
            return 0;
        };
        auto from = e.server.requests.size();
        auto reply = remove("5");
        e.server.refuse = nullptr;
        // Nothing but the delete itself separates Rill's fresh listing from the server's decision.
        QCOMPARE(sent(from), QStringList({"GET me", "GET categories", "GET feeds", "DELETE categories/5",
                                          "GET categories", "GET feeds"}));
        // Rill never listed that feed, so the removal looks clean.
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QVERIFY(!e.folder("5"));
        const auto kept = [&](qint64 id) {
            return std::any_of(e.server.feeds.cbegin(), e.server.feeds.cend(), [id](const auto& f) { return f.id == id; });
        };
        QEXPECT_FAIL("", "RILL-65: Miniflux deletes a feed moved into the category while the delete runs", Continue);
        QVERIFY(kept(40));

        // A feed Rill did list, moved in by another client just before the delete, is lost the
        // same way, starred entries included. Rill says so instead of asking for a retry. Its
        // local copy stays until the next refresh shows what the server holds.
        e.server.refuse = [&](const auto& req) {
            if (req.method == "DELETE") e.server.feeds.first().category = 6;
            return 0;
        };
        from = e.server.requests.size();
        reply = remove("6");
        e.server.refuse = nullptr;
        QCOMPARE(sent(from), QStringList({"GET me", "GET categories", "GET feeds", "DELETE categories/6",
                                          "GET categories", "GET feeds"}));
        QEXPECT_FAIL("", "RILL-65: Miniflux deletes a feed moved into the category while the delete runs", Continue);
        QVERIFY(kept(3));
        QVERIFY(!reply.ok);
        QCOMPARE(reply.error, QStringLiteral("Miniflux removed the category, but “Daily” is also gone from the server, "
                                             "with its articles, starred ones included. Another client may have moved it "
                                             "into the category or removed it. Rill keeps its local copies until the next refresh."));
        QVERIFY(e.feed("3") && e.folder("6") && e.store.article(starred));
        QVERIFY(e.store.article(starred)->isStarred);
        QVERIFY(e.refresh());
        QVERIFY(!e.feed("3") && !e.folder("6"));
        QVERIFY(!e.store.article(starred));
        QVERIFY(e.folder("2"));
        // One that arrived on the server after the last refresh has no local name yet.
        e.server.categories.insert(7, "Late");
        QVERIFY(e.refresh());
        e.server.feeds.append({41, "Unseen", "https://example.test/unseen", 2});
        e.server.refuse = [&](const auto& req) {
            if (req.method == "DELETE") e.server.feeds.last().category = 7;
            return 0;
        };
        reply = remove("7");
        e.server.refuse = nullptr;
        QVERIFY(!reply.ok);
        // Rill never stored its articles, so it claims no copies.
        QVERIFY2(reply.error.contains("removed the category, but a feed is also gone")
                     && reply.error.endsWith("moved it into the category or removed it."), qPrintable(reply.error));
        // Several are counted.
        e.server.categories.insert(8, "Twice");
        e.server.feeds = {{42, "One", "https://example.test/one", 2}, {43, "Two", "https://example.test/two", 2}};
        QVERIFY(e.refresh());
        e.server.refuse = [&](const auto& req) {
            if (req.method == "DELETE") for (auto& f : e.server.feeds) f.category = 8;
            return 0;
        };
        reply = remove("8");
        e.server.refuse = nullptr;
        QVERIFY(!reply.ok);
        QVERIFY2(reply.error.contains("but 2 feeds are also gone from the server, with their articles")
                     && reply.error.contains("moved them into the category or removed them. Rill keeps their local copies"),
                 qPrintable(reply.error));
        QVERIFY(e.refresh());
        QVERIFY(!e.feed("42") && !e.feed("43") && !e.folder("8"));
        // Copies are claimed only for the feeds Rill stored.
        e.server.categories.insert(9, "Mixed");
        e.server.feeds = {{45, "Stored", "https://example.test/stored", 2}};
        QVERIFY(e.refresh());
        e.server.feeds.append({46, "Fresh", "https://example.test/fresh", 2});
        e.server.refuse = [&](const auto& req) {
            if (req.method == "DELETE") for (auto& f : e.server.feeds) f.category = 9;
            return 0;
        };
        reply = remove("9");
        e.server.refuse = nullptr;
        QVERIFY2(!reply.ok && reply.error.contains("but 2 feeds are also gone")
                     && reply.error.endsWith("Rill keeps local copies of 1 of them until the next refresh."),
                 qPrintable(reply.error));
        QVERIFY(e.refresh());

        // The refusals and the other account are unchanged.
        reply = remove("2");
        QVERIFY(!reply.ok);
        QVERIFY2(reply.error.contains("at least one category"), qPrintable(reply.error));
        QCOMPARE(e.writes("DELETE"), QStringList({"categories/5 ", "categories/6 ", "categories/7 ", "categories/8 ", "categories/9 "}));
        QVERIFY(other.writes.isEmpty());
        QCOMPARE(other.categories.size(), 2);
        QVERIFY(e.feed("3", second) && e.folder("5", second));
    }

    void subscriptionEditsStayWithTheirAccount() {
        using Kind = SubscriptionChange::Kind;
        Env e;
        FakeMinifluxServer other;
        const auto second = e.add(other, "Home");
        QVERIFY(e.refresh());
        SubscriptionChange move{Kind::MoveFeed};
        move.feedId = e.feed("3");
        move.category = "Elsewhere";
        auto reply = e.change(move);
        QVERIFY2(reply.ok, qPrintable(reply.error));
        QCOMPARE(e.server.categories.size(), 2);
        QVERIFY(other.writes.isEmpty());
        QCOMPARE(other.categories.size(), 1);
        QCOMPARE(e.store.folders(second).size(), 1);
        QCOMPARE(e.store.feed(e.feed("3", second))->folderId, e.folder("2", second));
        // A feed from the other account is never a valid target.
        move.feedId = e.feed("3", second);
        reply = e.change(move);
        QVERIFY(!reply.ok);
        QVERIFY(other.writes.isEmpty());
        QCOMPARE(e.server.writes.size(), 2);
    }
};
QTEST_GUILESS_MAIN(tst_minifluxsource)
#include "tst_minifluxsource.moc"
