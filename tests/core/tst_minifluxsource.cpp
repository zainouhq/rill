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
        QVERIFY(store.account(a.id)->lastError.startsWith("auth:"));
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
        server.onPage = [&] { reopened.setAccountAuthToken(a.id, "new-reference"); };
        refresh();
        QVERIFY(reopened.feed(missing));
        QCOMPARE(reopened.account(a.id)->lastSyncAt, now - 600);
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
