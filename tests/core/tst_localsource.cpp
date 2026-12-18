#include <QtTest>
#include <QFile>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include "sources/LocalSource.h"
#include "FakeHttpServer.h"

using namespace rill;

static QByteArray fixture(const char* name) {
    QFile f(QStringLiteral(RILL_FIXTURES_DIR "/feeds/") + name);
    if (!f.open(QIODevice::ReadOnly)) qFatal("cannot open fixture %s", qPrintable(f.fileName()));
    return f.readAll();
}

static FeedRecord feedFor(qint64 id, const QString& url) {
    FeedRecord f; f.id = id; f.accountId = 1; f.url = url; f.title = "F"; return f;
}

// Simulate TLS without a certificate fixture. The second hop never finishes
// on its own, so only the request deadline can complete that fetch.
class HopReply : public QNetworkReply {
public:
    HopReply(const QNetworkRequest& req, const QUrl& target, QObject* parent) : QNetworkReply(parent) {
        setUrl(req.url());
        setRequest(req);
        open(ReadOnly);
        if (target.isEmpty()) return;
        QTimer::singleShot(400, this, [this, target] {
            if (isFinished()) return;
            setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 302);
            setAttribute(QNetworkRequest::RedirectionTargetAttribute, target);
            setFinished(true);
            emit finished();
        });
    }
    void abort() override {
        setError(OperationCanceledError, "aborted");
        setFinished(true);
        emit finished();
    }
    qint64 readData(char*, qint64) override { return -1; }
};

class HopManager : public QNetworkAccessManager {
public:
    QUrl target;
    int requests = 0;
    QNetworkReply* createRequest(Operation, const QNetworkRequest& req, QIODevice*) override {
        return new HopReply(req, ++requests == 1 ? target : QUrl(), this);
    }
};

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
    void hardDeadlineEndsEndlessStream() {
        // A trickle keeps the inactivity timeout from ever firing; only a hard deadline ends it.
        FakeHttpServer srv;
        srv.route("/radio", [](const FakeHttpServer::Request&) {
            FakeHttpServer::Response res; res.body = "<!-- -->"; res.streamIntervalMs = 20; return res;
        });
        srv.routeStatic("/ok.xml", 200, fixture("rss2.xml"));
        LocalSource src(&nam);
        src.setRequestTimeout(400);
        std::optional<Result<ItemBatch>> result;
        src.fetchItems({feedFor(1, srv.baseUrl() + "/radio"), feedFor(2, srv.baseUrl() + "/ok.xml")}, {}, [&](Result<ItemBatch> r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 5000);
        QVERIFY(result->ok);
        QCOMPARE(result->value.results.size(), 2);
        for (const auto& r : result->value.results) {
            if (r.feedId == 1) QCOMPARE(r.error, "Timed out");
            else { QVERIFY2(r.error.isEmpty(), qPrintable(r.error)); QCOMPARE(r.feed.items.size(), 3); }
        }
    }
    void sizeCapEndsHugeResponse() {
        FakeHttpServer srv;
        srv.route("/flood", [](const FakeHttpServer::Request&) {
            FakeHttpServer::Response res; res.body = QByteArray(64 * 1024, 'x'); res.streamIntervalMs = 1; return res;
        });
        srv.routeStatic("/big.xml", 200, QByteArray(300 * 1024, ' '));
        LocalSource src(&nam);
        src.setMaxResponseBytes(256 * 1024);
        std::optional<Result<ItemBatch>> result;
        src.fetchItems({feedFor(1, srv.baseUrl() + "/flood"), feedFor(2, srv.baseUrl() + "/big.xml")}, {}, [&](Result<ItemBatch> r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 5000);
        QCOMPARE(result->value.results.size(), 2);
        for (const auto& r : result->value.results) QCOMPARE(r.error, "Response too large");
    }
    void errorsAndLogsOmitCredentials() {
        static QStringList messages;
        messages.clear();
        QLoggingCategory::setFilterRules("rill.*=true");
        const auto previous = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& msg) { messages << msg; });
        FakeHttpServer srv;
        srv.routeStatic("/broken.xml", 200, fixture("broken.xml"));
        const QString host = srv.baseUrl().mid(7);
        LocalSource src(&nam);
        std::optional<Result<ItemBatch>> result;
        src.fetchItems({feedFor(1, "http://user:hunter2@" + host + "/missing?token=s3cret"),
                        feedFor(2, "http://user:hunter2@" + host + "/broken.xml?token=s3cret"),
                        feedFor(3, "http://user:hunter2@127.0.0.1:1/closed?token=s3cret")},
                       {}, [&](Result<ItemBatch> r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 10000);
        qInstallMessageHandler(previous);
        QLoggingCategory::setFilterRules(QString());
        QStringList errors;
        for (const auto& r : result->value.results) errors << r.error;
        errors.sort();
        QCOMPARE(errors.size(), 3);
        QCOMPARE(errors[0], "Connection refused");
        QCOMPARE(errors[1], "HTTP 404");
        QVERIFY(errors[2].startsWith("XML error"));
        QVERIFY(!messages.isEmpty());
        for (const QString& text : errors + messages) {
            QVERIFY2(!text.contains("hunter2") && !text.contains("s3cret"), qPrintable(text));
            QVERIFY2(!text.contains("/broken.xml") && !text.contains("/missing") && !text.contains("/closed"), qPrintable(text));
        }
    }
    void conditionalRedirectPolicy_data() {
        QTest::addColumn<bool>("downgrade");
        QTest::newRow("refuse-downgrade") << true;
        QTest::newRow("share-deadline") << false;
    }
    void conditionalRedirectPolicy() {
        QFETCH(bool, downgrade);
        HopManager network;
        network.target = QUrl(downgrade ? "http://site.test/feed" : "https://site.test/feed");
        LocalSource src(&network);
        src.setRequestTimeout(800);
        auto feed = feedFor(1, "https://site.test/stable");
        feed.etag = "old";
        QElapsedTimer clock;
        clock.start();
        qint64 elapsed = -1;
        std::optional<Result<ItemBatch>> result;
        src.fetchItems({feed}, {}, [&](Result<ItemBatch> r) { elapsed = clock.elapsed(); result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result, 2500);
        QCOMPARE(network.requests, downgrade ? 1 : 2);
        const auto& error = result->value.results.first().error;
        QVERIFY(!error.isEmpty());
        if (!downgrade) {
            QCOMPARE(error, "Timed out");
            QVERIFY2(elapsed < 1100, "A fresh timeout was granted after the first 400 ms hop");
        }
    }
    void unsolicited304AfterRedirectIsAnError() {
        FakeHttpServer srv;
        srv.routeStatic("/original", 302, {}, {{"Location", "/different"}});
        srv.routeStatic("/different", 304, {});
        auto feed = feedFor(1, srv.baseUrl() + "/original");
        feed.etag = "old";
        LocalSource src(&nam);
        std::optional<Result<ItemBatch>> result;
        src.fetchItems({feed}, {}, [&](Result<ItemBatch> r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(!srv.requests.last().headers.contains("if-none-match"));
        const auto& fetched = result->value.results.first();
        QVERIFY(!fetched.notModified);
        QCOMPARE(fetched.error, "HTTP 304");
    }
    void directFeedStartsRedirecting() {
        FakeHttpServer srv;
        srv.routeStatic("/original", 302, {}, {{"Location", "new/feed"}});
        srv.routeStatic("/new/feed", 200, fixture("atom.xml"), {{"ETag", "\"1\""}});
        LocalSource src(&nam);
        FeedRecord f = feedFor(1, srv.baseUrl() + "/original");
        f.etag = "\"1\"";
        f.lastModified = "Tue, 02 Sep 2025 00:00:00 GMT";
        std::optional<Result<ItemBatch>> result;
        src.fetchItems({f}, {}, [&](Result<ItemBatch> r) { result = r; });
        QTRY_VERIFY(result);
        QCOMPARE(srv.requests.first().headers.value("if-none-match"), f.etag);
        QCOMPARE(srv.requests.last().path, "/new/feed");
        QVERIFY(!srv.requests.last().headers.contains("if-none-match"));
        QVERIFY(!srv.requests.last().headers.contains("if-modified-since"));
        const auto& fetched = result->value.results.first();
        QVERIFY(fetched.error.isEmpty() && !fetched.feed.items.isEmpty());
        QCOMPARE(fetched.etag, "\"1\"");
        QVERIFY(!fetched.resolvedUrlHash.isEmpty());
    }
    void resolvesAgainstRedirectTargetAndHonoursHttpCharset() {
        FakeHttpServer srv;
        srv.route("/old.xml", [&srv](const FakeHttpServer::Request&) {
            FakeHttpServer::Response res; res.status = 301; res.headers["Location"] = srv.baseUrl() + "/new/feed.xml"; return res;
        });
        srv.routeStatic("/new/feed.xml", 200,
                        "<rss version=\"2.0\"><channel><title>caf\xE9</title><link>./</link>"
                        "<item><title>A</title><link>post-a</link></item></channel></rss>",
                        {{"Content-Type", "application/rss+xml; charset=ISO-8859-1"}});
        LocalSource src(&nam);
        std::optional<Result<ItemBatch>> result;
        src.fetchItems({feedFor(1, srv.baseUrl() + "/old.xml")}, {}, [&](Result<ItemBatch> r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 5000);
        const auto& r = result->value.results[0];
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QCOMPARE(r.feed.title, QString::fromUtf8("café"));
        QCOMPARE(r.feed.siteUrl, srv.baseUrl() + "/new/");
        QCOMPARE(r.feed.items[0].url, srv.baseUrl() + "/new/post-a");
    }
    void pushActionSucceedsLocally() {
        LocalSource src(&nam);
        bool ok = false;
        src.pushAction(PendingAction{}, std::nullopt, [&](Result<Unit> r) { ok = r.ok; });
        QTRY_VERIFY(ok);
        QVERIFY(src.capabilities().markAllRead);
    }
};
QTEST_GUILESS_MAIN(tst_localsource)
#include "tst_localsource.moc"
