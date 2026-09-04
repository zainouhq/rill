#include <QtTest>
#include <QFile>
#include <QNetworkAccessManager>
#include "sources/LocalSource.h"
#include "FakeHttpServer.h"

using namespace rill;

static QByteArray fixture(const char* name) {
    QFile f(QStringLiteral(RILL_FIXTURES_DIR "/feeds/") + name);
    f.open(QIODevice::ReadOnly);
    return f.readAll();
}

static FeedRecord feedFor(qint64 id, const QString& url) {
    FeedRecord f; f.id = id; f.accountId = 1; f.url = url; f.title = "F"; return f;
}

class tst_localsource : public QObject {
    Q_OBJECT
    QNetworkAccessManager nam;
private slots:
    void fetchesSeveralFeeds() {
        FakeHttpServer srv;
        srv.routeStatic("/a.xml", 200, fixture("rss2.xml"), {{"ETag", "\"a1\""}, {"Last-Modified", "Mon, 01 Sep 2025 10:00:00 GMT"}});
        srv.routeStatic("/b.json", 200, fixture("jsonfeed.json"));
        LocalSource src(&nam);
        QSignalSpy spy(&src, &Source::feedFetched);
        std::optional<Result<ItemBatch>> result;
        src.fetchItems({feedFor(1, srv.baseUrl() + "/a.xml"), feedFor(2, srv.baseUrl() + "/b.json")}, {}, [&](Result<ItemBatch> r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 5000);
        QVERIFY(result->ok);
        QCOMPARE(result->value.results.size(), 2);
        QCOMPARE(spy.count(), 2);
        QCOMPARE(spy.last()[2].toInt(), 2);
        for (const auto& r : result->value.results) {
            QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
            QVERIFY(!r.notModified);
            if (r.feedId == 1) { QCOMPARE(r.feed.items.size(), 3); QCOMPARE(r.etag, "\"a1\""); QCOMPARE(r.lastModified, "Mon, 01 Sep 2025 10:00:00 GMT"); }
            else { QCOMPARE(r.feed.items.size(), 2); QVERIFY(r.etag.isEmpty()); }
        }
        const auto& req = srv.requests[0];
        QVERIFY(req.headers.value("user-agent").startsWith("Rill/"));
    }
    void sendsConditionalHeadersAndHandles304() {
        FakeHttpServer srv;
        srv.route("/f.xml", [](const FakeHttpServer::Request& req) {
            FakeHttpServer::Response res;
            if (req.headers.value("if-none-match") == "\"v1\"") { res.status = 304; return res; }
            res.body = fixture("atom.xml"); res.headers["ETag"] = "\"v1\""; return res;
        });
        LocalSource src(&nam);
        FeedRecord f = feedFor(1, srv.baseUrl() + "/f.xml");
        std::optional<Result<ItemBatch>> first;
        src.fetchItems({f}, {}, [&](Result<ItemBatch> r) { first = r; });
        QTRY_VERIFY_WITH_TIMEOUT(first.has_value(), 5000);
        QCOMPARE(first->value.results[0].etag, "\"v1\"");
        f.etag = "\"v1\""; f.lastModified = "Tue, 02 Sep 2025 00:00:00 GMT";
        std::optional<Result<ItemBatch>> second;
        src.fetchItems({f}, {}, [&](Result<ItemBatch> r) { second = r; });
        QTRY_VERIFY_WITH_TIMEOUT(second.has_value(), 5000);
        QVERIFY(second->value.results[0].notModified);
        QVERIFY(second->value.results[0].error.isEmpty());
        QCOMPARE(srv.requests[1].headers.value("if-none-match"), "\"v1\"");
        QCOMPARE(srv.requests[1].headers.value("if-modified-since"), "Tue, 02 Sep 2025 00:00:00 GMT");
    }
    void reportsHttpParseAndConnectionErrors() {
        FakeHttpServer srv;
        srv.routeStatic("/broken.xml", 200, fixture("broken.xml"));
        LocalSource src(&nam);
        std::optional<Result<ItemBatch>> result;
        src.fetchItems({feedFor(1, srv.baseUrl() + "/missing"), feedFor(2, srv.baseUrl() + "/broken.xml"), feedFor(3, "http://127.0.0.1:1/closed")},
                       {}, [&](Result<ItemBatch> r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 10000);
        QVERIFY(result->ok);
        QCOMPARE(result->value.results.size(), 3);
        for (const auto& r : result->value.results) {
            QVERIFY2(!r.error.isEmpty(), qPrintable(QString("feed %1 should have an error").arg(r.feedId)));
            QVERIFY(!r.notModified);
        }
    }
    void emptyListCompletesImmediately() {
        LocalSource src(&nam);
        std::optional<Result<ItemBatch>> result;
        src.fetchItems({}, {}, [&](Result<ItemBatch> r) { result = r; });
        QTRY_VERIFY(result.has_value());
        QVERIFY(result->value.results.isEmpty());
    }
    void limitsConcurrency() {
        FakeHttpServer srv;
        int inFlight = 0, peak = 0;
        srv.route("/slow.xml", [&](const FakeHttpServer::Request&) {
            ++inFlight; peak = std::max(peak, inFlight);
            QTest::qWait(30);
            --inFlight;
            FakeHttpServer::Response res; res.body = fixture("rss2.xml"); return res;
        });
        LocalSource src(&nam);
        src.setMaxConcurrent(2);
        QList<FeedRecord> feeds;
        for (int i = 1; i <= 6; ++i) feeds << feedFor(i, srv.baseUrl() + "/slow.xml");
        std::optional<Result<ItemBatch>> result;
        src.fetchItems(feeds, {}, [&](Result<ItemBatch> r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 10000);
        QCOMPARE(result->value.results.size(), 6);
        QVERIFY2(peak <= 2, qPrintable(QString("peak %1").arg(peak)));
    }
    void pushActionSucceedsLocally() {
        LocalSource src(&nam);
        bool ok = false;
        src.pushAction(PendingAction{}, std::nullopt, [&](Result<Unit> r) { ok = r.ok; });
        QTRY_VERIFY(ok);
        QVERIFY(src.supportsMarkAllRead());
    }
};
QTEST_GUILESS_MAIN(tst_localsource)
#include "tst_localsource.moc"
