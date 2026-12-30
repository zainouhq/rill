#include <QtTest>
#include <QNetworkAccessManager>
#include <QNetworkCookie>
#include <QNetworkCookieJar>
#include "FakeHttpServer.h"
#include "YouTubeAt.h"
#include "sources/FeedDiscovery.h"

using namespace rill;
using Candidates = Result<QList<FeedCandidate>>;

class tst_feeddiscovery : public QObject {
    Q_OBJECT
    QNetworkAccessManager nam;
    const QByteArray rss = "<rss version='2.0'><channel><title>Daily</title></channel></rss>";

    const QString channelFeed = "https://www.youtube.com/feeds/videos.xml?channel_id=UCaaaaaaaaaaaaaaaaaaaa_-";

    // As from the EU: every page goes through the consent site, which stops whoever kept YouTube's cookie.
    void routeYouTube(FakeHttpServer& server, bool alwaysConsent = false) {
        server.fallback = [this](const FakeHttpServer::Request& r) {
            if (!r.query.contains("ucbcb=1"))
                return FakeHttpServer::Response{302, {}, {{"Location", "https://consent.youtube.com/m?continue=" + r.path}, {"Set-Cookie", "SOCS=1; Path=/"}}};
            return FakeHttpServer::Response{200, "<html><head><link rel='alternate' type='application/rss+xml' title='RSS' href='" + channelFeed.toLatin1() + "'></head></html>",
                                            {{"Content-Type", "text/html"}}};
        };
        server.route("/m", [alwaysConsent](const FakeHttpServer::Request& r) {
            if (alwaysConsent || r.headers.contains("cookie")) return FakeHttpServer::Response{200, "<html><title>Before you continue</title></html>", {{"Content-Type", "text/html"}}};
            return FakeHttpServer::Response{302, {}, {{"Location", "https://www.youtube.com" + r.query.section('=', 1) + "?cbrd=1&ucbcb=1"}}};
        });
        server.routeStatic("/feeds/videos.xml", 200, rss, {{"Set-Cookie", "YSC=1; Path=/"}});
    }

private slots:
    void youtubeAddresses_data() {
        QTest::addColumn<QString>("address");
        QTest::addColumn<QString>("feed");
        QTest::addColumn<bool>("readsPage");
        const QString id = "UCaaaaaaaaaaaaaaaaaaaa_-", playlist = "https://www.youtube.com/feeds/videos.xml?playlist_id=PLa_-1";
        QTest::newRow("handle") << "https://www.youtube.com/@name" << channelFeed << true;
        QTest::newRow("tab") << "https://youtube.com/@name/videos" << channelFeed << true;
        QTest::newRow("mobile") << "https://m.youtube.com/@name" << channelFeed << true;
        QTest::newRow("custom") << "https://www.youtube.com/c/name/streams" << channelFeed << true;
        QTest::newRow("user") << "https://www.youtube.com/user/name" << channelFeed << true;
        QTest::newRow("malformed id") << "https://www.youtube.com/channel/UCshort" << channelFeed << true;
        QTest::newRow("id") << "https://www.youtube.com/channel/" + id << channelFeed << false;
        QTest::newRow("id with tab") << "http://m.youtube.com/channel/" + id + "/videos?view=0#top" << channelFeed << false;
        QTest::newRow("playlist") << "https://www.youtube.com/playlist?si=x&list=PLa_-1" << playlist << false;
        QTest::newRow("feed") << channelFeed << channelFeed << false;
    }
    void youtubeAddresses() {
        QFETCH(QString, address); QFETCH(QString, feed); QFETCH(bool, readsPage);
        FakeHttpServer server;
        routeYouTube(server);
        YouTubeAt network(server);
        FeedDiscovery discovery(&network);
        // The second time shows whether the first left a cookie behind.
        for (int i = 0; i < 2; ++i) {
            network.asked.clear();
            std::optional<Candidates> result;
            discovery.discover(QUrl(address), [&](Candidates r) { result = r; });
            QTRY_VERIFY(result);
            QVERIFY2(result->ok, qPrintable(result->error));
            QCOMPARE(result->value.size(), 1);
            const auto& found = result->value.first();
            QCOMPARE(found.url.toString(), feed);
            QCOMPARE(found.title, "Daily");
            // It is subscribed by the feed's own address, not by the page's.
            QVERIFY(found.validated);
            QCOMPARE(found.validated->requestedUrl, feed);
            QCOMPARE(network.asked.size(), readsPage ? 4 : 1);
            QCOMPARE(network.asked.first(), readsPage ? address : feed);
            QCOMPARE(network.asked.last(), feed);
        }
        for (const auto& request : std::as_const(server.requests)) QVERIFY(!request.headers.contains("cookie"));
        QVERIFY(network.cookieJar()->cookiesForUrl(QUrl(server.baseUrl())).isEmpty());
    }
    void youtubeAfterAnotherSitesRedirect() {
        FakeHttpServer server;
        routeYouTube(server);
        server.routeStatic("/short", 302, {}, {{"Location", "https://www.youtube.com/@name"}, {"Set-Cookie", "seen=1; Path=/"}});
        YouTubeAt network(server);
        FeedDiscovery discovery(&network);
        std::optional<Candidates> result;
        discovery.discover(QUrl(server.baseUrl() + "/short"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY2(result->ok, qPrintable(result->error));
        QCOMPARE(result->value.first().validated->requestedUrl, channelFeed);
        QCOMPARE(network.cookieJar()->cookiesForUrl(QUrl(server.baseUrl())).size(), 1);
        for (const auto& request : std::as_const(server.requests)) QVERIFY(!request.headers.contains("cookie"));
    }
    void youtubeConsentPage() {
        FakeHttpServer server;
        routeYouTube(server, true);
        YouTubeAt network(server);
        FeedDiscovery discovery(&network);
        std::optional<Candidates> result;
        discovery.discover(QUrl("https://www.youtube.com/@name"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(!result->ok);
        QVERIFY2(result->error.contains("consent") && result->error.contains("youtube.com/feeds/videos.xml?channel_id="), qPrintable(result->error));
        // The way out that the message names.
        result.reset();
        discovery.discover(QUrl(channelFeed), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(result->ok);
    }
    void youtubeFeedFailureAndLoop() {
        FakeHttpServer server;
        routeYouTube(server);
        YouTubeAt network(server);
        FeedDiscovery discovery(&network);
        const auto page = [&](const QByteArray& feedAnswer, int status) {
            server.routeStatic("/feeds/videos.xml", status, feedAnswer, {{"Content-Type", "text/html"}});
            network.asked.clear();
            std::optional<Candidates> result;
            discovery.discover(QUrl("https://www.youtube.com/@name"), [&](Candidates r) { result = r; });
            [&] { QTRY_VERIFY(result); }();
            return result.value_or(Candidates::failure("none"));
        };
        QCOMPARE(page("gone", 404).error, "HTTP 404");
        // A page in the feed's place that names itself is not followed again.
        const auto again = page("<link rel='alternate' type='application/rss+xml' href='" + channelFeed.toLatin1() + "'>", 200);
        QVERIFY(!again.ok || !again.value.first().validated);
        QCOMPARE(network.asked.size(), 4);
    }
    void youtubePageNamesAnotherSite() {
        FakeHttpServer server;
        YouTubeAt network(server);
        FeedDiscovery discovery(&network);
        for (const QString feed : {"http://127.0.0.1/feed", "https://user:secret@www.youtube.com/feeds/videos.xml", "http://www.youtube.com/feeds/videos.xml"}) {
            server.routeStatic("/@name", 200, "<link rel='alternate' type='application/rss+xml' href='" + feed.toLatin1() + "'>");
            network.asked.clear();
            std::optional<Candidates> result;
            discovery.discover(QUrl("https://www.youtube.com/@name"), [&](Candidates r) { result = r; });
            QTRY_VERIFY(result);
            QVERIFY(result->ok);
            QCOMPARE(result->value.first().url.toString(), feed);
            QVERIFY(!result->value.first().validated);
            QCOMPARE(network.asked.size(), 1);
        }
    }
    void cookiesDuringRedirects() {
        FakeHttpServer server;
        server.route("/feed", [this](const FakeHttpServer::Request& r) {
            if (r.headers.value("cookie").contains("seen=1")) return FakeHttpServer::Response{200, rss, {}};
            return FakeHttpServer::Response{302, {}, {{"Location", "/feed"}, {"Set-Cookie", "seen=1; Path=/"}}};
        });
        QNetworkAccessManager own;
        FeedDiscovery discovery(&own);
        std::optional<Candidates> result;
        discovery.discover(QUrl(server.baseUrl() + "/feed"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY2(result->ok, qPrintable(result->error));
        QCOMPARE(result->value.first().validated->redirectHashes.size(), 1);
        QCOMPARE(server.requests.size(), 2);
    }
    void endlessAndInsecureRedirects() {
        FakeHttpServer server;
        server.routeStatic("/loop", 302, {}, {{"Location", "/loop"}});
        server.routeStatic("/file", 302, {}, {{"Location", "file:///etc/passwd"}});
        FeedDiscovery discovery(&nam);
        for (const auto& [path, error] : {std::pair{"/loop", "Too many redirects"}, std::pair{"/file", "Insecure redirect"}}) {
            std::optional<Candidates> result;
            discovery.discover(QUrl(server.baseUrl() + path), [&](Candidates r) { result = r; });
            QTRY_VERIFY(result);
            QVERIFY(!result->ok);
            QCOMPARE(result->error, error);
        }
    }
    void alternateUsesDeclaredCharset() {
        FakeHttpServer server;
        server.routeStatic("/home", 200, "<link rel='alternate' type='application/rss+xml' title='Caf\xe9' href='caf\xe9'>",
                           {{"Content-Type", "text/html; charset=ISO-8859-1"}});
        FeedDiscovery discovery(&nam);
        std::optional<Candidates> result;
        discovery.discover(QUrl(server.baseUrl() + "/home"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(result->ok);
        QCOMPARE(result->value.first().title, QStringLiteral("Café"));
        QCOMPARE(result->value.first().url, QUrl(server.baseUrl() + QStringLiteral("/café")));
    }
    void directFeed() {
        FakeHttpServer server;
        server.routeStatic("/feed", 200, rss, {{"ETag", "v1"}});
        FeedDiscovery discovery(&nam);
        std::optional<Candidates> result;
        const QUrl url(server.baseUrl() + "/feed");
        discovery.discover(url, [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(result->ok);
        QCOMPARE(result->value.size(), 1);
        const auto candidate = result->value.first();
        QCOMPARE(candidate.url, url);
        QCOMPARE(candidate.title, "Daily");
        QVERIFY(candidate.validated);
        QCOMPARE(candidate.validated->etag, "v1");
        QCOMPARE(server.requests.size(), 1);
    }

    void alternatesAfterRedirect() {
        FakeHttpServer server;
        server.routeStatic("/home", 302, {}, {{"Location", "news/index.html"}});
        QFile html(QStringLiteral(RILL_FIXTURES_DIR "/alternates.html"));
        QVERIFY(html.open(QIODevice::ReadOnly));
        server.routeStatic("/news/index.html", 200, html.readAll());
        FeedDiscovery discovery(&nam);
        std::optional<Candidates> result;
        discovery.discover(QUrl(server.baseUrl() + "/home"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(result->ok);
        const auto& items = result->value;
        QCOMPARE(items.size(), 3);
        QCOMPARE(items[0].url.toString(), server.baseUrl() + "/news/rss?a=1&b=2");
        QCOMPARE(items[0].title, "News & views");
        QCOMPARE(items[1].url.toString(), server.baseUrl() + "/atom");
        QCOMPARE(items[2].url.toString(), server.baseUrl() + "/json");
        for (const auto& item : items) QVERIFY(!item.validated);
        QCOMPARE(server.requests.size(), 2);
    }

    void htmlBaseAndCharset() {
        FakeHttpServer server;
        server.routeStatic("/start", 302, {}, {{"Location", "/news/home"}});
        server.routeStatic("/news/home", 200,
                           "<base target='_blank'><base href='feeds/'><base href='/ignored/'>"
                           "<link rel='alternate' type='application/rss+xml' title='Caf\xe9' href='caf\xe9'>",
                           {{"Content-Type", "text/html; charset=windows-1252"}});
        FeedDiscovery discovery(&nam);
        std::optional<Candidates> result;
        discovery.discover(QUrl(server.baseUrl() + "/start"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(result->ok);
        QCOMPARE(result->value.first().title, "Café");
        QCOMPARE(result->value.first().url, QUrl(server.baseUrl() + "/news/feeds/café"));
    }
    void ignoresInertTemplates() {
        FakeHttpServer server;
        server.routeStatic("/news/home", 200,
                           "<TEMPLATE id='x'><base href='/wrong/'><template></template>"
                           "<script>const text = '</template>'</script>"
                           "<link rel='alternate' type='application/rss+xml' href='fake'></TEMPLATE>"
                           "<template-card><link rel='alternate' type='application/rss+xml' href='real'></template-card>");
        FeedDiscovery discovery(&nam);
        std::optional<Candidates> result;
        discovery.discover(QUrl(server.baseUrl() + "/news/home"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(result->ok);
        QCOMPARE(result->value.size(), 1);
        QCOMPARE(result->value.first().url, QUrl(server.baseUrl() + "/news/real"));
    }
    void equivalentRootUrlsOfferOneChoice() {
        FakeHttpServer server;
        QByteArray html;
        for (const auto url : {"https://site.test", "https://site.test:443/#news", "https://site.test?list=1",
                               "https://site.test/?list=1", "https://site.test/rss", "https://site.test/rss/"})
            html += QByteArray("<link rel='alternate' type='application/rss+xml' href='") + url + "'>";
        server.routeStatic("/", 200, html);
        FeedDiscovery discovery(&nam);
        std::optional<Candidates> result;
        discovery.discover(QUrl(server.baseUrl()), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(result->ok);
        QCOMPARE(result->value.size(), 4);
        QCOMPARE(result->value[1].url.query(), "list=1");
        QCOMPARE(result->value[2].url.path(), "/rss");
        QCOMPARE(result->value[3].url.path(), "/rss/");
    }
    void defaultPortsAreEquivalent() {
        FakeHttpServer server;
        QByteArray html;
        for (const auto url : {"https://site.test:443/rss", "https://site.test/rss#other", "http://site.test/rss",
                               "http://site.test:80/rss", "https://site.test:80/rss"})
            html += QByteArray("<link rel='alternate' type='application/rss+xml' href='") + url + "'>";
        server.routeStatic("/", 200, html);
        FeedDiscovery discovery(&nam);
        std::optional<Candidates> result;
        discovery.discover(QUrl(server.baseUrl() + "/"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(result->ok);
        QCOMPARE(result->value.size(), 3);
        QCOMPARE(result->value[0].url, QUrl("https://site.test/rss"));
        QCOMPARE(result->value[1].url, QUrl("http://site.test/rss"));
        QCOMPARE(result->value[2].url, QUrl("https://site.test:80/rss"));
    }
    void templateOnlyPageOffersNoFeeds() {
        FakeHttpServer server;
        server.routeStatic("/page", 200, "<template><link rel='alternate' type='application/atom+xml' href='/draft'></template>");
        FeedDiscovery discovery(&nam);
        std::optional<Candidates> result;
        discovery.discover(QUrl(server.baseUrl() + "/page"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(!result->ok);
        QVERIFY(result->value.isEmpty());
        QCOMPARE(server.requests.size(), 1);
    }
    void failedDiscoveryLogsOnlyRedirectOrigin() {
        FakeHttpServer server;
        server.routeStatic("/start", 302, {}, {{"Location", "/private/subscriber-42/rss?key=secret"}});
        server.routeStatic("/private/subscriber-42/rss", 200, "<rss><channel>");
        FeedDiscovery discovery(&nam);
        std::optional<Candidates> result;
        // Expect the real warning, including the port, with no private URL components.
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("^\"" + QRegularExpression::escape(server.baseUrl())
                                                            + "\" \"XML error at line [0-9]+: "));
        discovery.discover(QUrl(server.baseUrl() + "/start"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(!result->ok);
        QVERIFY(!result->error.contains("subscriber-42"));
        QVERIFY(!result->error.contains("secret"));
        QCOMPARE(server.requests.size(), 2);
    }
    void reportsRecognizedFeedErrors() {
        FakeHttpServer server;
        server.routeStatic("/rss", 200, "<rss><channel>");
        server.routeStatic("/json", 200, "{\"version\":\"https://jsonfeed.org/version/1.1\",\"items\":[null]}");
        server.routeStatic("/site", 200, "<html><head></head></html>");
        FeedDiscovery discovery(&nam);
        for (const auto& path : {QString("/rss"), QString("/json"), QString("/site")}) {
            std::optional<Candidates> result;
            discovery.discover(QUrl(server.baseUrl() + path), [&](Candidates r) { result = r; });
            QTRY_VERIFY(result);
            QVERIFY(!result->ok);
            const auto prefix = path == "/rss" ? "XML error" : path == "/json" ? "Invalid JSON Feed" : "No feeds found";
            QVERIFY2(result->error.startsWith(prefix), qPrintable(result->error));
        }
    }
    void legacyJsonOnlyWhenNoSpecificJson() {
        FakeHttpServer server;
        const QByteArray links = "<link rel='alternate' type='application/json; charset=utf-8' href='legacy'>"
                                 "<link rel='alternate' type='application/rss+xml' href='rss'>";
        server.routeStatic("/legacy-site", 200, links);
        server.routeStatic("/modern-site", 200, links + "<link rel='alternate' type='application/feed+json' href='modern'>");
        FeedDiscovery discovery(&nam);
        for (const auto& path : {QString("/legacy-site"), QString("/modern-site")}) {
            std::optional<Candidates> result;
            discovery.discover(QUrl(server.baseUrl() + path), [&](Candidates r) { result = r; });
            QTRY_VERIFY(result);
            QVERIFY(result->ok);
            QSet<QString> urls;
            for (const auto& candidate : result->value) urls.insert(candidate.url.path());
            QCOMPARE(result->value.size(), 2);
            QVERIFY(urls.contains("/rss"));
            QVERIFY(urls.contains(path == "/legacy-site" ? "/legacy" : "/modern"));
        }
        QCOMPARE(server.requests.size(), 2);
    }
    void explicitJsonTypeOnDuplicateStillSuppressesGenericJson() {
        FakeHttpServer server;
        server.routeStatic("/", 200, "<link rel='alternate' type='application/json' href='/api'>"
                                     "<link rel='alternate' type='application/rss+xml' href='/feed'>"
                                     "<link rel='alternate' type='application/feed+json' href='/feed#json'>");
        FeedDiscovery discovery(&nam);
        std::optional<Candidates> result;
        discovery.discover(QUrl(server.baseUrl() + "/"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(result->ok);
        QCOMPARE(result->value.size(), 1);
        QCOMPARE(result->value.first().url.path(), "/feed");
    }
    void limitsUniqueChoicesAfterFiltering() {
        FakeHttpServer server;
        QByteArray html;
        for (int i = 0; i < 100; ++i)
            html += "<link rel='stylesheet' href='style'><link rel='alternate' type='application/rss+xml' href='0'>";
        for (int i = 1; i < 1000; ++i)
            html += "<link rel='alternate' type='application/rss+xml' href='" + QByteArray::number(i) + "'>";
        server.routeStatic("/", 200, html + "<base href='/feeds/'>");
        FeedDiscovery discovery(&nam);
        std::optional<Candidates> result;
        discovery.discover(QUrl(server.baseUrl() + "/"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(result->ok);
        QCOMPARE(result->value.size(), 50);
        QCOMPARE(result->value.first().url.path(), "/feeds/0");
        QCOMPARE(result->value.last().url.path(), "/feeds/49");
        QCOMPARE(server.requests.size(), 1);
    }
    void emptyRdfChannel() {
        FakeHttpServer server;
        server.routeStatic("/empty", 200, "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
                                          "xmlns='http://purl.org/rss/1.0/'><channel/></rdf:RDF>");
        FeedDiscovery discovery(&nam);
        std::optional<Candidates> result;
        discovery.discover(QUrl(server.baseUrl() + "/empty"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(result->ok && result->value.first().validated);
    }
    void noFeedOrHttpFailure() {
        FakeHttpServer server;
        server.routeStatic("/empty", 200, "<html>No feeds</html>");
        server.routeStatic("/error", 404, rss);
        server.routeStatic("/redirect", 302, rss);
        FeedDiscovery discovery(&nam);
        for (const auto path : {"/empty", "/error", "/redirect"}) {
            std::optional<Candidates> result;
            discovery.discover(QUrl(server.baseUrl() + path), [&](Candidates r) { result = r; });
            QTRY_VERIFY(result);
            QVERIFY(!result->ok);
            QVERIFY(result->value.isEmpty());
            QVERIFY(!result->error.isEmpty());
        }
    }

    void timeoutAndSupersession() {
        FakeHttpServer server;
        server.route("/slow", [](const auto&) { return FakeHttpServer::Response{200, " ", {}, 10}; });
        server.routeStatic("/rss", 200, rss);
        FeedDiscovery discovery(&nam);
        const QUrl slow(server.baseUrl() + "/slow");
        std::optional<Candidates> result;
        discovery.setRequestTimeout(150);
        discovery.discover(slow, [&](Candidates r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result, 1500);
        QVERIFY(!result->ok);
        QCOMPARE(result->error, "Timed out");

        discovery.setRequestTimeout(3000);
        bool stale = false;
        discovery.discover(slow, [&](Candidates) { stale = true; });
        QTRY_COMPARE(server.requests.size(), 2);
        result.reset();
        discovery.discover(QUrl(server.baseUrl() + "/rss"), [&](Candidates r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(result->ok);
        QVERIFY(!stale);
    }
};
QTEST_GUILESS_MAIN(tst_feeddiscovery)
#include "tst_feeddiscovery.moc"
