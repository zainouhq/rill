#include <QtTest>
#include <QGuiApplication>
#include <QNetworkAccessManager>
#include <QSslKey>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QWebEnginePage>
#include <QWebEngineProfile>
#include <QWebEngineScript>
#include "reader/ArticleDocument.h"
#include "reader/ReaderExtractor.h"
#include "reader/WebEngineStart.h"
#include "theme/ThemeProvider.h"
#include "Url.h"
#include "../core/FakeHttpServer.h"

using namespace rill;

static QByteArray prose() {
    QByteArray body;
    for (int i = 0; i < 6; ++i)
        body += "<p>Paragraph " + QByteArray::number(i) + ": the quick brown fox jumps over the lazy dog again and again, "
                "producing enough prose for a readability heuristic to consider this the main content of the page. "
                "It keeps going with more sentences so that the scoring favours this block over the navigation.</p>";
    return body;
}

static QByteArray articlePage() {
    return "<!doctype html><html><head><title>Test Article | Site</title></head><body>"
           "<nav><ul><li><a href=\"/\">Home</a></li><li><a href=\"/about\">About</a></li></ul></nav>"
           "<article><h1>Test Article</h1><p class=\"byline\">By Ada</p>" + prose() + "</article>"
           "<footer>Copyright footer text</footer></body></html>";
}

// A raw HTTP peer for what FakeHttpServer cannot do: with an empty `head` it never answers;
// otherwise it sends `head`, then `chunk` every `intervalMs` until the client hangs up.
class StreamServer : public QObject {
public:
    explicit StreamServer(const QByteArray& head = {}, const QByteArray& chunk = {}, int intervalMs = 1) {
        m_server.listen(QHostAddress::LocalHost, 0);
        connect(&m_server, &QTcpServer::newConnection, this, [this, head, chunk, intervalMs] {
            while (QTcpSocket* s = m_server.nextPendingConnection()) {
                connect(s, &QTcpSocket::disconnected, this, [this] { ++closed; });
                connect(s, &QTcpSocket::readyRead, this, [this, s, head, chunk, intervalMs] {
                    const QByteArray request = s->readAll();
                    if (s->property("seen").toBool()) return;
                    s->setProperty("seen", true);
                    paths << QString::fromLatin1(request.split(' ').value(1));
                    if (head.isEmpty()) return;
                    s->write(head);
                    auto* t = new QTimer(s);
                    connect(t, &QTimer::timeout, s, [this, s, chunk] {
                        if (s->state() == QAbstractSocket::ConnectedState) { s->write(chunk); sent += chunk.size(); }
                    });
                    t->start(intervalMs);
                });
            }
        });
    }
    QString baseUrl() const { return QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort()); }

    QStringList paths;
    int closed = 0;
    qint64 sent = 0;

private:
    QTcpServer m_server;
};

static const QByteArray kStreamHead = "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\n\r\n"
                                      "<!doctype html><html><body><article>";

// Answers for YouTube from a local server.
class YouTubeNetwork : public QNetworkAccessManager {
public:
    explicit YouTubeNetwork(const QString& server) : m_server(server) {}
    QList<QNetworkRequest> asked;
protected:
    QNetworkReply* createRequest(Operation op, const QNetworkRequest& request, QIODevice* data) override {
        asked << request;
        QNetworkRequest local(request);
        local.setUrl(QUrl(m_server + request.url().path()));
        return QNetworkAccessManager::createRequest(op, local, data);
    }
private:
    QString m_server;
};

class tst_readerextractor : public QObject {
    Q_OBJECT
    QNetworkAccessManager nam;

    static std::optional<ExtractResult> run(ReaderExtractor& ex, const QUrl& url, int timeout = 30000) {
        std::optional<ExtractResult> result;
        ex.extract(url, [&](ExtractResult r) { result = r; });
        [&] { QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), timeout); }();
        return result;
    }

private slots:
    void extractsMainContentFromUrl() {
        FakeHttpServer srv;
        srv.routeStatic("/post", 200, articlePage(), {{"Content-Type", "text/html; charset=utf-8"}});
        ReaderExtractor ex(&nam);
        const auto result = run(ex, QUrl(srv.baseUrl() + "/post"));
        QVERIFY(result);
        QVERIFY2(result->ok, qPrintable(result->error));
        QVERIFY(result->title.contains("Test Article"));
        QVERIFY(result->contentHtml.contains("Paragraph 3"));
        QVERIFY(!result->contentHtml.contains("Copyright footer"));
    }
    void takesVideoDescriptionFromItsPage() {
        FakeHttpServer srv;
        const QByteArray data = "{\"title\":\"A \\\"quoted\\\" caf\\u00e9\",\"keywords\":[\"author\"],"
            "\"shortDescription\":\"Say \\\"author\\\":\\\"Mallory\\\" <b>\\nhttps://trains.example/plan?a=1\\u0026b=2\","
            "\"author\":\"Night Trains\"}";
        srv.routeStatic("/watch", 200, "<!doctype html><title>YouTube</title><script>var x = {\"title\":\"Other\",\"videoDetails\":" + data + "};</script>",
                        {{"Content-Type", "text/html; charset=utf-8"}, {"Set-Cookie", "SOCS=pending"}});
        YouTubeNetwork network(srv.baseUrl());
        ReaderExtractor ex(&network);
        for (const char* link : {"https://youtu.be/aaaaaaaaaaa", "https://www.youtube.com/shorts/aaaaaaaaaaa"}) {
            const auto result = run(ex, QUrl(link));
            QVERIFY(result);
            QVERIFY2(result->ok, qPrintable(result->error));
            QCOMPARE(result->title, QStringLiteral("A \"quoted\" caf\u00e9"));
            QCOMPARE(result->byline, "Night Trains");
            QVERIFY(isVideoText(result->contentHtml));
            QCOMPARE(result->contentHtml, "<p class=\"rill-video\">Say &quot;author&quot;:&quot;Mallory&quot; &lt;b&gt;<br><a href=\"https://trains.example/plan?a=1&amp;b=2\">"
                                          "https://trains.example/plan?a=1&amp;b=2</a></p>");
            QCOMPARE(network.asked.last().url(), QUrl("https://www.youtube.com/watch?v=aaaaaaaaaaa"));
        }
        // Keeping cookies leads to the consent page.
        QCOMPARE(srv.requests.size(), 2);
        for (const auto& request : std::as_const(srv.requests)) QVERIFY(!request.headers.contains("cookie") && !request.headers.contains("Cookie"));

        srv.routeStatic("/watch", 200, "\"videoDetails\":{\"title\":\"Quiet\",\"shortDescription\":\"\"}", {{"Content-Type", "text/html"}});
        const auto quiet = run(ex, QUrl("https://youtu.be/bbbbbbbbbbb"));
        QVERIFY(quiet && !quiet->ok);              // nothing to read, but the title is known
        QCOMPARE(quiet->title, "Quiet");
        QCOMPARE(quiet->error, "this video has no description");
        QVERIFY(quiet->contentHtml.isEmpty());
        for (const QByteArray& page : {QByteArray("<title>Before you continue to YouTube</title>" + prose()), QByteArray("\"videoDetails\":{\"title\":\"cut \\"),
                                       QByteArray("\"videoDetails\":{},\"other\":{\"title\":\"Before you continue\"}")}) {
            srv.routeStatic("/watch", 200, page, {{"Content-Type", "text/html"}});
            const auto result = run(ex, QUrl("https://youtu.be/bbbbbbbbbbb"));
            QVERIFY(result && !result->ok && result->title.isEmpty());
        }
    }
    void reportsHttpFailure() {
        FakeHttpServer srv;
        ReaderExtractor ex(&nam);
        const auto result = run(ex, QUrl(srv.baseUrl() + "/private-token/missing?secret=test"), 10000);
        QVERIFY(result);
        QVERIFY(!result->ok);
        QCOMPARE(result->error, "HTTP 404");
        QVERIFY(result->answered);
    }
    void publicAddresses_data() {
        QTest::addColumn<QString>("address");
        QTest::addColumn<bool>("isPublic");
        for (const char* a : {"127.0.0.1", "0.0.0.0", "10.1.2.3", "172.16.0.1", "192.168.1.1", "169.254.169.254", "100.100.1.1", "192.0.0.8", "198.19.0.1", "224.0.0.1",
                              "::1", "::", "fe80::1", "fd12::1", "ff02::1", "::ffff:192.168.1.1", "::ffff:127.0.0.1",
                              "64:ff9b::192.168.1.1", "64:ff9b::7f00:1", "64:ff9b:1::1", "2002:c0a8:101::1", "2001:0:1:2::3", "::192.168.1.1"})
            QTest::newRow(a) << QString::fromLatin1(a) << false;
        for (const char* a : {"9.9.9.9", "172.32.0.1", "100.128.0.1", "2620:fe::fe", "::ffff:9.9.9.9", "64:ff9b::9.9.9.9"}) QTest::newRow(a) << QString::fromLatin1(a) << true;
    }
    void publicAddresses() {
        QFETCH(QString, address); QFETCH(bool, isPublic);
        QCOMPARE(ReaderExtractor::isPublic(QHostAddress(address)), isPublic);
    }
    // At home every device can have a global IPv6 address, and an office a public IPv4 network.
    void whatSharesANetworkWithThisComputerIsLocal() {
        const auto entry = [](const char* ip, int prefix) {
            QNetworkAddressEntry e;
            e.setIp(QHostAddress(QString::fromLatin1(ip)));
            e.setPrefixLength(prefix);
            return e;
        };
        const QList<QNetworkAddressEntry> own{entry("127.0.0.1", 8), entry("198.51.100.7", 24), entry("2a01:db8:1:2::7", 128), entry("fe80::1", 64)};
        for (const char* a : {"198.51.100.7", "198.51.100.200", "::ffff:198.51.100.200", "2a01:db8:1:2::7", "2a01:db8:1:2:3:4:5:6"})
            QVERIFY2(!ReaderExtractor::isPublic(QHostAddress(QString::fromLatin1(a)), own), a);
        for (const char* a : {"9.9.9.9", "2a01:db8:1:3::1"}) QVERIFY2(ReaderExtractor::isPublic(QHostAddress(QString::fromLatin1(a)), own), a);
    }
    // A link that another device brought may name anything. The request is not even made, however the
    // address is written and whether the link or a redirect leads there.
    void aPageNobodyAskedForNeverReachesTheLocalNetwork() {
        // "localhost" plays the public site here.
        struct Extractor : ReaderExtractor {
            using ReaderExtractor::ReaderExtractor;
            QList<QHostAddress> answer{QHostAddress("9.9.9.9")};
            void lookUp(const QString& host, std::function<void(const QList<QHostAddress>&)> done) override {
                if (host != "localhost") return ReaderExtractor::lookUp(host, std::move(done));
                QTimer::singleShot(0, this, [this, done] { done(answer); });
            }
        } ex(&nam);
        FakeHttpServer srv;
        const QString local = srv.baseUrl(), site = QString(local).replace("127.0.0.1", "localhost");
        srv.routeStatic("/post", 200, articlePage(), {{"Content-Type", "text/html; charset=utf-8"}});
        srv.routeStatic("/moved", 302, {}, {{"Location", site + "/post"}});
        srv.routeStatic("/inside", 302, {}, {{"Location", local + "/post"}});
        srv.routeStatic("/twice", 302, {}, {{"Location", site + "/inside"}});
        const auto get = [&](const QString& url) {
            std::optional<ExtractResult> result;
            ex.extractPublic(QUrl(url), [&](ExtractResult r) { result = r; });
            return QTest::qWaitFor([&] { return result.has_value(); }, 30000) ? *result : ExtractResult{};
        };
        const auto paths = [&] {
            QStringList out;
            for (const auto& r : std::exchange(srv.requests, {})) out << r.path;
            return out;
        };
        for (const char* path : {"/post", "/moved"}) {
            const auto result = get(site + path);
            QVERIFY2(result.ok && result.contentHtml.contains("Paragraph 3"), qPrintable(result.error));
        }
        QCOMPARE(paths(), (QStringList{"/post", "/moved", "/post"}));
        auto result = get(local + "/post");
        QVERIFY(!result.ok);
        QCOMPARE(result.error, QStringLiteral("the address is in a local network"));
        QVERIFY(!result.answered);
        QCOMPARE(paths(), QStringList());
        QVERIFY(!get(site + "/inside").ok);
        QCOMPARE(paths(), QStringList("/inside"));
        QVERIFY(!get(site + "/twice").ok);
        QCOMPARE(paths(), (QStringList{"/twice", "/inside"}));
        ex.answer << QHostAddress("192.168.1.1");       // one of several is enough
        QVERIFY(!get(site + "/post").ok);
        ex.answer.clear();                              // no such name, or no network
        result = get(site + "/post");
        QCOMPARE(result.error, QStringLiteral("the address was not found"));
        QVERIFY(!result.answered);
        QCOMPARE(paths(), QStringList());
        // Someone who asks for the page gets it, and does not share the refusal.
        std::optional<ExtractResult> refused, asked;
        ex.extractPublic(QUrl(local + "/post"), [&](ExtractResult r) { refused = r; });
        ex.extract(QUrl(local + "/post"), [&](ExtractResult r) { asked = r; });
        QTRY_VERIFY_WITH_TIMEOUT(refused && asked, 30000);
        QVERIFY(!refused->ok && asked->ok);
    }
    // Nor does it go from https to http, as with a page saved here.
    void aPageNobodyAskedForStaysEncrypted() {
        QTemporaryDir dir;
        QProcess openssl;
        openssl.setWorkingDirectory(dir.path());
        openssl.start("openssl", {"req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes", "-keyout", "key", "-out", "crt",
                                  "-days", "2", "-subj", "/CN=localhost"});
        if (!openssl.waitForFinished(20000) || openssl.exitCode() != 0) QSKIP("needs openssl");
        QFile key(dir.filePath("key"));
        QVERIFY(key.open(QIODevice::ReadOnly));
        auto tls = QSslConfiguration::defaultConfiguration();
        tls.setLocalCertificateChain(QSslCertificate::fromPath(dir.filePath("crt")));
        tls.setPrivateKey(QSslKey(&key, QSsl::Ec));
        FakeHttpServer secure(tls), plain;
        struct Extractor : ReaderExtractor {
            using ReaderExtractor::ReaderExtractor;
            void lookUp(const QString&, std::function<void(const QList<QHostAddress>&)> done) override {
                QTimer::singleShot(0, this, [done] { done({QHostAddress("9.9.9.9")}); });
            }
        };
        QNetworkAccessManager trusting;
        connect(&trusting, &QNetworkAccessManager::sslErrors, this, [](QNetworkReply* reply) { reply->ignoreSslErrors(); });
        Extractor ex(&trusting);
        for (auto* server : {&secure, &plain}) server->routeStatic("/post", 200, articlePage(), {{"Content-Type", "text/html; charset=utf-8"}});
        secure.routeStatic("/moved", 302, {}, {{"Location", secure.baseUrl() + "/post"}});
        secure.routeStatic("/down", 302, {}, {{"Location", plain.baseUrl() + "/post"}});
        plain.routeStatic("/up", 302, {}, {{"Location", secure.baseUrl() + "/down"}});
        const auto get = [&](const QString& url) {
            std::optional<ExtractResult> result;
            ex.extractPublic(QUrl(url), [&](ExtractResult r) { result = r; });
            return QTest::qWaitFor([&] { return result.has_value(); }, 30000) ? *result : ExtractResult{};
        };
        const auto moved = get(secure.baseUrl() + "/moved");
        QVERIFY2(moved.ok, qPrintable(moved.error));
        for (const QString& url : {secure.baseUrl() + "/down", plain.baseUrl() + "/up"}) QCOMPARE(get(url).error, QStringLiteral("insecure redirect"));
        QCOMPARE(plain.requests.size(), 1);             // only /up
    }
    void reportsNoArticle() {
        ReaderExtractor ex(&nam);
        std::optional<ExtractResult> result;
        ex.extractFromHtml("<html><body><p>tiny</p></body></html>", QUrl("https://x/"), [&](ExtractResult r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 30000);
        QVERIFY(!result->ok);
    }
    void resolvesRelativeLinksAgainstThePage() {
        ReaderExtractor ex(&nam);
        std::optional<ExtractResult> result;
        ex.extractFromHtml("<html><body><article>" + QString::fromUtf8(prose()) + "<p><a href=\"next/page\">next</a></p></article></body></html>",
                           QUrl("https://example.com/blog/post"), [&](ExtractResult r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 30000);
        QVERIFY2(result->ok, qPrintable(result->error));
        QVERIFY2(result->contentHtml.contains("https://example.com/blog/next/page"), qPrintable(result->contentHtml));
    }
    // A login in the address opens the page. Its images keep it: Chromium loads them with it in an article whose
    // address has the same one.
    void fetchesWithALogin() {
        FakeHttpServer srv;
        srv.route("/blog/post", [](const FakeHttpServer::Request& request) {
            if (request.headers.value("authorization") != "Basic " + QByteArray("me:SECRET").toBase64())
                return FakeHttpServer::Response{401, "no", {{"WWW-Authenticate", "Basic realm=\"private\""}}};
            return FakeHttpServer::Response{200, "<html><body><article>" + prose() + "<p><a href=\"next/page\">next</a> <img src=\"/a.png\"></p></article></body></html>",
                                            {{"Content-Type", "text/html"}}};
        });
        ReaderExtractor ex(&nam);
        const auto result = run(ex, QUrl(QString(srv.baseUrl()).replace("http://", "http://me:SECRET@") + "/blog/post"));
        QVERIFY(result);
        QVERIFY2(result->ok, qPrintable(result->error));
        QVERIFY2(result->contentHtml.contains("me:SECRET@127.0.0.1"), qPrintable(result->contentHtml));
    }
    // The browser writes the login into the links. Saving takes it out again, however it is written there.
    void aFetchedLoginCanBeTakenOut_data() {
        QTest::addColumn<QString>("login");
        QTest::addColumn<QString>("host");
        for (const char* login : {"me:SECRET", "SECRET", "SECRET:", ":SECRET", "m&e:O'SECRET", "me:SEC%40%2F%3F%23%22%3C%3E%27%25RET", "me:SECRET[]^{}|!$()*+,;=", "m\u00e9:SECRET\u00e9", "me:SECRET:"})
            QTest::addRow("%s", login) << QString::fromUtf8(login) << "example.com";
        QTest::newRow("IPv6") << "me:SECRET" << "[::1]:8080";
        QTest::newRow("international") << "me:SECRET" << "b\u00fccher.example";
    }
    void aFetchedLoginCanBeTakenOut() {
        QFETCH(QString, login);
        QFETCH(QString, host);
        const QUrl page("https://" + login + "@" + host + "/blog/post");
        QVERIFY(page.isValid());
        ReaderExtractor ex(&nam);
        std::optional<ExtractResult> result;
        ex.extractFromHtml("<html><body><article>" + QString::fromUtf8(prose()) + "<p><a href=\"next\">next</a> <img src=\"/a.png\" srcset=\"/b.png 1x, /c.png 2x\"> "
                           "<code>https://x:TOKEN@" + host + "/r.git</code> me@example.com</p></article></body></html>", page, [&](ExtractResult r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 30000);
        QVERIFY2(result->ok, qPrintable(result->error));
        QVERIFY2(result->contentHtml.contains("SEC"), qPrintable(result->contentHtml));
        const QString clean = withoutLoginOf(page, result->contentHtml);
        QVERIFY2(!clean.contains("SEC"), qPrintable(clean));
        const QString site = "https://" + QString::fromLatin1(QUrl::toAce(host).isEmpty() ? host.toLatin1() : QUrl::toAce(host));
        for (const QString& link : {"\"" + site + "/blog/next\"", "\"" + site + "/a.png\"", site + "/b.png 1x", site + "/c.png 2x"}) QVERIFY2(clean.contains(link), qPrintable(clean));
        // A login that the page itself shows is its text.
        for (const QString& text : {"https://x:TOKEN@" + host + "/r.git", QString("me@example.com")}) QVERIFY2(clean.contains(text), qPrintable(clean));
        QCOMPARE(withoutLoginOf(QUrl("https://example.com/"), result->contentHtml), result->contentHtml);
        // Half a character, as a broken UTF-16 page can have.
        QVERIFY(!withoutLoginOf(page, result->contentHtml + QChar(0xD83D)).contains("SEC"));
    }
    void stripsScriptsBeforeParsing() {
        FakeHttpServer srv;
        // Same prose as articlePage(), with a trailing script that would rewrite the body if it
        // were ever allowed to run.
        QByteArray page = "<!doctype html><html><head><title>Test Article | Site</title></head><body>"
               "<nav><ul><li><a href=\"/\">Home</a></li><li><a href=\"/about\">About</a></li></ul></nav>"
               "<article><h1>Test Article</h1><p class=\"byline\">By Ada</p>" + prose() +
               "<script>document.body.innerHTML = 'HIJACKED_BY_SCRIPT';</script></article>"
               "<footer>Copyright footer text</footer></body></html>";
        srv.routeStatic("/post", 200, page, {{"Content-Type", "text/html; charset=utf-8"}});
        ReaderExtractor ex(&nam);
        const auto result = run(ex, QUrl(srv.baseUrl() + "/post"));
        QVERIFY(result);
        QVERIFY2(result->ok, qPrintable(result->error));
        QVERIFY(result->contentHtml.contains("Paragraph 3"));
        QVERIFY(!result->contentHtml.contains("HIJACKED_BY_SCRIPT"));
    }
    // No event handler runs and nothing the page references is fetched, so a dead embed cannot
    // stall the extraction. `<header>` without a `<head>` used to catch the CSP meta, and the
    // onload handler then ran.
    void pageNeverRunsOrLoadsAnything() {
        FakeHttpServer srv;
        StreamServer dead;
        // Readability keeps the handler attributes, so the marker is assembled only when one runs.
        const QByteArray hijack = "document.querySelector('article').insertAdjacentHTML('afterbegin','<p>HIJ' + 'ACKED</p>')";
        const QByteArray page = "<!doctype html><html><body onload=\"" + hijack + "\"><header>Site header</header>"
                                "<link rel=\"stylesheet\" href=\"/style.css\"><article><h1>Test Article</h1>" + prose() +
                                "<img src=\"/pixel.png\" onerror=\"" + hijack + "\"><iframe src=\"" + dead.baseUrl().toUtf8() + "/embed\"></iframe>"
                                "</article></body></html>";
        srv.routeStatic("/post", 200, page, {{"Content-Type", "text/html"}});
        ReaderExtractor ex(&nam);
        QElapsedTimer clock;
        clock.start();
        const auto result = run(ex, QUrl(srv.baseUrl() + "/post"));
        QVERIFY(result);
        QVERIFY2(result->ok, qPrintable(result->error));
        QVERIFY2(clock.elapsed() < 10000, qPrintable(QString::number(clock.elapsed())));
        QVERIFY(!result->contentHtml.contains("HIJACKED"));
        QTest::qWait(300);
        QCOMPARE(dead.paths, QStringList());
        QStringList paths; for (const auto& r : srv.requests) paths << r.path;
        QVERIFY2(paths == QStringList{"/post"}, qPrintable(paths.join(", ")));
    }
    void decodesDeclaredCharset() {
        FakeHttpServer srv;
        QByteArray page = QByteArray("<!doctype html><html><head><meta charset=\"iso-8859-1\">"
                                      "<title>Test caf\xe9 Article | Site</title></head><body>"
                                      "<article><h1>Test caf\xe9 Article</h1><p class=\"byline\">By Ada</p>") + prose() +
                           "<footer>Copyright footer text</footer></article></body></html>";
        srv.routeStatic("/post", 200, page, {{"Content-Type", "text/html"}});
        ReaderExtractor ex(&nam);
        const auto result = run(ex, QUrl(srv.baseUrl() + "/post"));
        QVERIFY(result);
        QVERIFY2(result->ok, qPrintable(result->error));
        QVERIFY2(result->title.contains(QString::fromUtf8("café")), qPrintable(result->title));
    }
    void decodesHeaderCharset() {
        FakeHttpServer srv;
        // windows-1251 "Привет", with no <meta> declaration: only the header names the charset.
        const QByteArray word = "\xCF\xF0\xE8\xE2\xE5\xF2";
        srv.routeStatic("/post", 200, "<!doctype html><html><head><title>" + word + " Title</title></head><body><article><h1>" + word +
                                      "</h1>" + prose() + "</article></body></html>",
                        {{"Content-Type", "text/html; charset=\"windows-1251\""}});
        ReaderExtractor ex(&nam);
        const auto result = run(ex, QUrl(srv.baseUrl() + "/post"));
        QVERIFY(result);
        QVERIFY2(result->ok, qPrintable(result->error));
        QVERIFY2(result->title.contains(QString::fromUtf8("Привет")), qPrintable(result->title));
    }
    void rejectsNonHtmlResponses_data() {
        QTest::addColumn<QString>("type");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QString>("error");
        QByteArray rss = "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>Feed</title>";
        for (int i = 0; i < 5; ++i)
            rss += "<item><title>Item</title><description>A summary long enough to be counted as prose by a readability "
                   "heuristic, repeated for every item in the channel.</description></item>";
        rss += "</channel></rss>";
        QByteArray text;
        for (int i = 0; i < 20; ++i) text += "Line of a plain text file with <angle> brackets and enough words to count as prose.\n";
        const QByteArray pdf = "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n1 0 obj << /Type /Catalog >> endobj\n" + QByteArray(4000, 'x');
        QTest::newRow("pdf") << "application/pdf" << pdf << "not an HTML page (application/pdf)";
        QTest::newRow("rss") << "application/rss+xml" << rss << "not an HTML page (application/rss+xml)";
        QTest::newRow("text") << "Text/Plain; charset=utf-8" << text << "not an HTML page (text/plain)";
        QTest::newRow("sniffed pdf") << QString() << pdf << "not an HTML page (application/pdf)";
    }
    void rejectsNonHtmlResponses() {
        QFETCH(QString, type);
        QFETCH(QByteArray, body);
        QFETCH(QString, error);
        FakeHttpServer srv;
        QHash<QString, QString> headers;
        if (!type.isEmpty()) headers["Content-Type"] = type;
        srv.routeStatic("/doc", 200, body, headers);
        ReaderExtractor ex(&nam);
        const auto result = run(ex, QUrl(srv.baseUrl() + "/doc"));
        QVERIFY(result);
        QVERIFY(!result->ok);
        QCOMPARE(result->error, error);
        QVERIFY(result->contentHtml.isEmpty());
    }
    void acceptsHtmlWithoutContentTypeAndXhtml() {
        FakeHttpServer srv;
        srv.routeStatic("/bare", 200, articlePage());
        srv.routeStatic("/xhtml", 200, articlePage(), {{"Content-Type", "application/xhtml+xml"}});
        ReaderExtractor ex(&nam);
        for (const char* path : {"/bare", "/xhtml"}) {
            const auto result = run(ex, QUrl(srv.baseUrl() + path));
            QVERIFY(result);
            QVERIFY2(result->ok, qPrintable(QString::fromLatin1(path) + ": " + result->error));
        }
    }
    void refusesNonWebUrls() {
        QTemporaryDir dir;
        QFile secret(dir.filePath("notes.html"));
        QVERIFY(secret.open(QIODevice::WriteOnly));
        secret.write("<html><body><article>SECRET " + prose() + "</article></body></html>");
        secret.close();
        ReaderExtractor ex(&nam);
        for (const QUrl& url : {QUrl::fromLocalFile(secret.fileName()), QUrl("ftp://example.com/a.html"), QUrl("data:text/html,<p>x</p>"), QUrl("/relative")}) {
            const auto result = run(ex, url, 5000);
            QVERIFY(result);
            QVERIFY2(!result->ok, qPrintable(url.toString()));
            QCOMPARE(result->error, QStringLiteral("not an http(s) URL"));
            QVERIFY(!result->contentHtml.contains("SECRET"));
        }
    }
    void rejectsOversizedPages() {
        FakeHttpServer srv;
        QByteArray page = "<!doctype html><html><body><article>" + prose();
        while (page.size() <= ReaderExtractor::kMaxPageBytes) page += prose();
        srv.routeStatic("/big", 200, page, {{"Content-Type", "text/html"}});
        ReaderExtractor ex(&nam);
        const auto result = run(ex, QUrl(srv.baseUrl() + "/big"));
        QVERIFY(result);
        QCOMPARE(result->error, QStringLiteral("page too large for Reader View"));
    }
    void stopsAnEndlessPage() {
        StreamServer endless(kStreamHead, QByteArray(64 * 1024, 'a'));
        ReaderExtractor ex(&nam);
        const auto result = run(ex, QUrl(endless.baseUrl() + "/endless"));
        QVERIFY(result);
        QCOMPARE(result->error, QStringLiteral("page too large for Reader View"));
        QTRY_COMPARE_WITH_TIMEOUT(endless.closed, 1, 5000);
    }
    void deadlineStopsATricklingPage() {
        StreamServer trickle(kStreamHead, "<p>.</p>", 100);
        ReaderExtractor ex(&nam);
        ex.setDeadline(1500);
        const auto result = run(ex, QUrl(trickle.baseUrl() + "/slow"), 10000);
        QVERIFY(result && result->answered);
        QCOMPARE(result->error, QStringLiteral("timed out"));
        QTRY_COMPARE_WITH_TIMEOUT(trickle.closed, 1, 5000);
    }
    // setHtml() goes through a data: URL capped at 2 MB once percent-encoded; such a page used
    // to fail with "page failed to load".
    void extractsPagesBeyondTheDataUrlLimit() {
        FakeHttpServer srv;
        QByteArray page = "<!doctype html><html><head><meta charset=\"utf-8\"><title>Big</title></head><body><article><h1>Big</h1>" + prose();
        while (page.size() < 3 * 1024 * 1024)
            page += "<p>Žluťoučký kůň úpěl ďábelské ódy, again and again and again, with more prose here.</p>\n";
        page += "</article></body></html>";
        srv.routeStatic("/big", 200, page, {{"Content-Type", "text/html; charset=utf-8"}});
        ReaderExtractor ex(&nam);
        const auto result = run(ex, QUrl(srv.baseUrl() + "/big"), 60000);
        QVERIFY(result);
        QVERIFY2(result->ok, qPrintable(result->error));
        QVERIFY(result->contentHtml.contains(QString::fromUtf8("ďábelské")));
    }
    void timesOutWithoutSecondCallback() {
        FakeHttpServer srv;
        srv.routeStatic("/post", 200,
                        "<!doctype html><html><head><meta http-equiv=\"refresh\" content=\"0;url=/again\"></head>"
                        "<body><p>redirecting</p></body></html>", {{"Content-Type", "text/html"}});
        ReaderExtractor ex(&nam);
        int calls = 0;
        std::optional<ExtractResult> result;
        ex.extract(QUrl(srv.baseUrl() + "/post"), [&](ExtractResult r) { ++calls; result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 30000);
        // Give any (incorrectly) queued second callback a chance to fire before we count.
        QTest::qWait(1000);
        QCOMPARE(calls, 1);
        QStringList paths; for (const auto& r : srv.requests) paths << r.path;
        QVERIFY2(paths == QStringList{"/post"}, qPrintable(paths.join(", ")));   // no refresh, no favicon
    }
    // The deadline timer and the hidden page are released however an extraction ends.
    void releasesTimersAndPagesOnEveryPath() {
        StreamServer dead;
        ReaderExtractor ex(&nam);
        const auto settle = [&] {
            QTest::qWait(100);
            QVERIFY(ex.findChildren<QTimer*>(Qt::FindDirectChildrenOnly).isEmpty());
            QVERIFY(ex.findChildren<QWebEnginePage*>(Qt::FindDirectChildrenOnly).isEmpty());
        };
        std::optional<ExtractResult> result;
        ex.extractFromHtml("<html><body><article>" + QString::fromUtf8(prose()) + "</article></body></html>", QUrl("https://example.com/a"),
                           [&](ExtractResult r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 30000);
        QVERIFY(result->ok);
        settle();
        ex.setDeadline(1000);
        result = run(ex, QUrl(dead.baseUrl() + "/never"), 10000);
        QCOMPARE(result->error, QStringLiteral("timed out"));
        QVERIFY(!result->answered);
        QTcpServer closed;                                          // a port that nobody listens on
        QVERIFY(closed.listen(QHostAddress::LocalHost));
        const QUrl refused(QStringLiteral("http://127.0.0.1:%1/").arg(closed.serverPort()));
        closed.close();
        result = run(ex, refused, 10000);
        QVERIFY(result && !result->answered);
        settle();
        ex.setDeadline(1);                                          // expires while the page loads
        result.reset();
        ex.extractFromHtml("<html><body><p>x</p></body></html>", QUrl("https://example.com/a"), [&](ExtractResult r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 10000);
        QCOMPARE(result->error, QStringLiteral("timed out"));
        settle();
    }
    // Pages are released before their profile, and nothing calls back into a caller that is
    // being torn down alongside the extractor.
    void destroyingMidExtractionIsQuiet() {
        QTest::failOnWarning(QRegularExpression("Release of profile requested"));
        StreamServer dead;
        int calls = 0;
        auto* ex = new ReaderExtractor(&nam);
        ex->extract(QUrl(dead.baseUrl() + "/never"), [&](ExtractResult) { ++calls; });
        QTRY_COMPARE_WITH_TIMEOUT(dead.paths.size(), 1, 10000);
        ex->extractFromHtml("<html><body><article>" + QString::fromUtf8(prose()) + "</article></body></html>", QUrl("https://example.com/a"),
                            [&](ExtractResult) { ++calls; });
        QCOMPARE(ex->findChildren<QWebEnginePage*>().size(), 1);
        delete ex;
        QTRY_COMPARE_WITH_TIMEOUT(dead.closed, 1, 5000);
        QTest::qWait(500);
        QCOMPARE(calls, 0);
    }
    // Two at a time, newest first: the article on screen is the latest request.
    void limitsConcurrentExtractions() {
        StreamServer dead;
        ReaderExtractor ex(&nam);
        ex.setDeadline(1500);
        QStringList errors;
        for (int i = 0; i < 5; ++i)
            ex.extract(QUrl(dead.baseUrl() + "/" + QString::number(i)), [&](ExtractResult r) { errors << r.error; });
        QTRY_COMPARE_WITH_TIMEOUT(dead.paths.size(), 2, 10000);
        QTest::qWait(500);
        QCOMPARE(dead.paths.size(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(errors.size(), 5, 20000);
        QCOMPARE(errors, QStringList(5, "timed out"));
        QCOMPARE(QSet<QString>(dead.paths.cbegin(), dead.paths.cbegin() + 2), (QSet<QString>{"/0", "/1"}));
        QCOMPARE(QSet<QString>(dead.paths.cbegin() + 2, dead.paths.cbegin() + 4), (QSet<QString>{"/3", "/4"}));
        QCOMPARE(dead.paths.value(4), "/2");
    }
    // A page that nobody asked for waits for those that someone did, also when it came later.
    void aPersonsPageGoesFirst() {
        StreamServer dead;
        ReaderExtractor ex(&nam);
        ex.setDeadline(1500);
        for (int i = 0; i < 4; ++i) ex.extract(QUrl(dead.baseUrl() + "/" + QString::number(i)), [](ExtractResult) {});
        qsizetype askedBefore = -1;
        ex.extractPublic(QUrl(dead.baseUrl() + "/background"), [&](ExtractResult) { askedBefore = dead.paths.size(); });   // refused at once
        QTRY_VERIFY_WITH_TIMEOUT(askedBefore >= 0, 10000);
        QCOMPARE(askedBefore, 4);
    }
    // Nor does it hold up the next one while it is under way itself.
    void aPageNobodyAskedForTakesNoPlace() {
        // Every name is public here, but the connection goes to this computer.
        struct Extractor : ReaderExtractor {
            using ReaderExtractor::ReaderExtractor;
            void lookUp(const QString&, std::function<void(const QList<QHostAddress>&)> done) override {
                QTimer::singleShot(0, this, [done] { done({QHostAddress("9.9.9.9")}); });
            }
        } ex(&nam);
        StreamServer dead;
        ex.setDeadline(20'000);
        const auto url = [&](const char* path) { return QUrl(QString(dead.baseUrl()).replace("127.0.0.1", "localhost") + path); };
        ex.extractPublic(url("/slow"), [](ExtractResult) {});
        QTRY_COMPARE_WITH_TIMEOUT(dead.paths.size(), 1, 10'000);
        ex.extract(url("/slow"), [](ExtractResult) {});
        ex.extract(url("/next"), [](ExtractResult) {});
        ex.extract(url("/third"), [](ExtractResult) {});
        ex.extractPublic(url("/other"), [](ExtractResult) {});
        QTRY_COMPARE_WITH_TIMEOUT(dead.paths.size(), 3, 5000);
        QTest::qWait(300);
        QCOMPARE(dead.paths.first(), "/slow");
        dead.paths.sort();                                    // the other two connect at once, in either order
        QCOMPARE(dead.paths, (QStringList{"/next", "/slow", "/slow"}));
    }
    void sharesOneFetchForTheSameUrl() {
        FakeHttpServer srv;
        srv.routeStatic("/post", 200, articlePage(), {{"Content-Type", "text/html"}});
        ReaderExtractor ex(&nam);
        QList<ExtractResult> results;
        for (int i = 0; i < 2; ++i) ex.extract(QUrl(srv.baseUrl() + "/post"), [&](ExtractResult r) { results << r; });
        QTRY_COMPARE_WITH_TIMEOUT(results.size(), 2, 30000);
        QVERIFY2(results[0].ok && results[1].ok, qPrintable(results[0].error));
        QCOMPARE(results[0].contentHtml, results[1].contentHtml);
        QStringList paths; for (const auto& r : srv.requests) paths << r.path;
        QVERIFY2(paths == QStringList{"/post"}, qPrintable(paths.join(", ")));
    }
    // ArticleDocument's CSS, rendered: embeds scale to the column at their width/height ratio
    // (a 560x315 YouTube frame used to render 150 px tall), and form controls follow the theme.
    void articleCssKeepsEmbedProportions() {
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        theme.setFontResolver([](const QString&) { return "TestSans"; });
        const QString body = "<div style=\"width: 400px\"><iframe id=\"video\" width=\"560\" height=\"315\"></iframe>"
                             "<iframe id=\"audio\" width=\"100%\" height=\"166\"></iframe><iframe id=\"bare\"></iframe>"
                             "<iframe id=\"small\" width=\"200\" height=\"300\"></iframe></div>";
        QWebEnginePage page;
        QSignalSpy loaded(&page, &QWebEnginePage::loadFinished);
        page.setHtml(articleDocument(body, QUrl("https://example.com/"), theme, {}), QUrl("https://example.com/"));
        QVERIFY(loaded.wait(20000));
        std::optional<QVariant> sizes;
        page.runJavaScript("[...document.querySelectorAll('iframe')].map(f => { const r = f.getBoundingClientRect();"
                           " return f.id + ' ' + Math.round(r.width) + 'x' + Math.round(r.height); }).join(', ')"
                           " + ' / ' + getComputedStyle(document.documentElement).colorScheme",
                           QWebEngineScript::ApplicationWorld, [&](const QVariant& v) { sizes = v; });
        QTRY_VERIFY_WITH_TIMEOUT(sizes.has_value(), 10000);
        QCOMPARE(sizes->toString(), QStringLiteral("video 400x225, audio 400x166, bare 400x225, small 200x300 / dark"));
    }
};

int main(int argc, char* argv[]) {
#ifndef Q_OS_MACOS
    qputenv("QT_QPA_PLATFORM", "offscreen");    // headless Linux; on macOS WebEngine needs the Cocoa platform
#endif
    qputenv("QTWEBENGINE_CHROMIUM_FLAGS", "--no-sandbox --disable-gpu");
    rill::startWebEngine();
    QGuiApplication app(argc, argv);
    tst_readerextractor test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_readerextractor.moc"
