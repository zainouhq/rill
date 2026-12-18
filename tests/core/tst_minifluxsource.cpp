#include <QtTest>
#include <QNetworkAccessManager>
#include <QSqlQuery>
#include "FakeMinifluxServer.h"
#include "FakeKeyring.h"
#include "../../src/app/Providers.h"

using namespace rill;

class tst_minifluxsource : public QObject {
    Q_OBJECT
private slots:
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
    void unlockAndRetryAutomatically() {
        Store store;
        QVERIFY(store.open(":memory:"));
        FakeMinifluxServer server;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        SyncEngine engine(store);
        engine.setProviders(appProviders(store, nam, keys));
        QSignalSpy finished(&engine, &SyncEngine::finished);
        keys->available = false;
        engine.refreshAll(false);
        QTRY_COMPARE(finished.size(), 1);
        QVERIFY(server.requests.isEmpty());
        keys->available = true;
        engine.refreshAll(false);
        QTRY_COMPARE(finished.size(), 2);
        QVERIFY(store.account(a.id)->lastSyncAt > 0);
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
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = first.endpoint(); a.username = "7"; a.authToken = "slot";
        const auto id = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), first.key.toUtf8());
        a.endpoint = second.endpoint();
        const auto other = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), second.key.toUtf8());
        SyncEngine engine(store);
        auto providers = appProviders(store, nam, keys);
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
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        SyncEngine engine(store);
        engine.setProviders(appProviders(store, nam, keys));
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
        QNetworkAccessManager nam;
        Store store;
        QVERIFY(store.open(db));
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Miniflux"; a.endpoint = server.endpoint();
        a.username = "7"; a.authToken = "reference";
        a.id = store.addAccount(a);
        AccountRecord fresh;
        fresh.kind = "freshrss"; fresh.name = "FreshRSS"; fresh.id = store.addAccount(fresh);
        FeedRecord f;
        f.accountId = fresh.id; f.remoteId = "3"; f.url = "https://example.test/rss";
        ArticleRecord art;
        art.feedId = store.upsertFeed(f); art.remoteId = art.guid = "21"; art.title = "FreshRSS";
        auto other = store.insertRemoteArticle(art);
        QVERIFY(other);
        SyncEngine engine(store);
        auto keys = std::make_shared<FakeKeyring>();
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        engine.setProviders(appProviders(store, nam, keys));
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
        QVERIFY(server.requests.last().query.contains("changed_after=" + QString::number(now - 900)));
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
};
QTEST_GUILESS_MAIN(tst_minifluxsource)
#include "tst_minifluxsource.moc"
