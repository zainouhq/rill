#include <QtTest>
#include <QGuiApplication>
#include <QNetworkAccessManager>
#include <QtWebEngineQuick/qtwebenginequickglobal.h>
#include "reader/ReaderExtractor.h"
#include "../core/FakeHttpServer.h"

using namespace rill;

static QByteArray articlePage() {
    QByteArray body;
    for (int i = 0; i < 6; ++i)
        body += "<p>Paragraph " + QByteArray::number(i) + ": the quick brown fox jumps over the lazy dog again and again, "
                "producing enough prose for a readability heuristic to consider this the main content of the page. "
                "It keeps going with more sentences so that the scoring favours this block over the navigation.</p>";
    return "<!doctype html><html><head><title>Test Article | Site</title></head><body>"
           "<nav><ul><li><a href=\"/\">Home</a></li><li><a href=\"/about\">About</a></li></ul></nav>"
           "<article><h1>Test Article</h1><p class=\"byline\">By Ada</p>" + body + "</article>"
           "<footer>Copyright footer text</footer></body></html>";
}

class tst_readerextractor : public QObject {
    Q_OBJECT
    QNetworkAccessManager nam;
private slots:
    void extractsMainContentFromUrl() {
        FakeHttpServer srv;
        srv.routeStatic("/post", 200, articlePage(), {{"Content-Type", "text/html; charset=utf-8"}});
        ReaderExtractor ex(&nam);
        std::optional<ExtractResult> result;
        ex.extract(QUrl(srv.baseUrl() + "/post"), [&](ExtractResult r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 30000);
        QVERIFY2(result->ok, qPrintable(result->error));
        QVERIFY(result->title.contains("Test Article"));
        QVERIFY(result->contentHtml.contains("Paragraph 3"));
        QVERIFY(!result->contentHtml.contains("Copyright footer"));
    }
    void reportsHttpFailure() {
        FakeHttpServer srv;
        ReaderExtractor ex(&nam);
        std::optional<ExtractResult> result;
        ex.extract(QUrl(srv.baseUrl() + "/missing"), [&](ExtractResult r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 10000);
        QVERIFY(!result->ok);
        QVERIFY(!result->error.isEmpty());
    }
    void reportsNoArticle() {
        ReaderExtractor ex(&nam);
        std::optional<ExtractResult> result;
        ex.extractFromHtml("<html><body><p>tiny</p></body></html>", QUrl("https://x/"), [&](ExtractResult r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 30000);
        QVERIFY(!result->ok);
    }
    void stripsScriptsBeforeParsing() {
        FakeHttpServer srv;
        // Same body prose as articlePage(), with a trailing script that would rewrite the body if
        // it were ever allowed to run.
        QByteArray body;
        for (int i = 0; i < 6; ++i)
            body += "<p>Paragraph " + QByteArray::number(i) + ": the quick brown fox jumps over the lazy dog again and again, "
                    "producing enough prose for a readability heuristic to consider this the main content of the page. "
                    "It keeps going with more sentences so that the scoring favours this block over the navigation.</p>";
        QByteArray page = "<!doctype html><html><head><title>Test Article | Site</title></head><body>"
               "<nav><ul><li><a href=\"/\">Home</a></li><li><a href=\"/about\">About</a></li></ul></nav>"
               "<article><h1>Test Article</h1><p class=\"byline\">By Ada</p>" + body +
               "<script>document.body.innerHTML = 'HIJACKED_BY_SCRIPT';</script></article>"
               "<footer>Copyright footer text</footer></body></html>";
        srv.routeStatic("/post", 200, page, {{"Content-Type", "text/html; charset=utf-8"}});
        ReaderExtractor ex(&nam);
        std::optional<ExtractResult> result;
        ex.extract(QUrl(srv.baseUrl() + "/post"), [&](ExtractResult r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 30000);
        QVERIFY2(result->ok, qPrintable(result->error));
        QVERIFY(result->contentHtml.contains("Paragraph 3"));
        QVERIFY(!result->contentHtml.contains("HIJACKED_BY_SCRIPT"));
    }
    void decodesDeclaredCharset() {
        FakeHttpServer srv;
        QByteArray body;
        for (int i = 0; i < 6; ++i)
            body += "<p>Paragraph " + QByteArray::number(i) + ": the quick brown fox jumps over the lazy dog again and again, "
                    "producing enough prose for a readability heuristic to consider this the main content of the page. "
                    "It keeps going with more sentences so that the scoring favours this block over the navigation.</p>";
        QByteArray page = QByteArray("<!doctype html><html><head><meta charset=\"iso-8859-1\">"
                                      "<title>Test caf\xe9 Article | Site</title></head><body>"
                                      "<article><h1>Test caf\xe9 Article</h1><p class=\"byline\">By Ada</p>") + body +
                           "<footer>Copyright footer text</footer></article></body></html>";
        srv.routeStatic("/post", 200, page, {{"Content-Type", "text/html"}});
        ReaderExtractor ex(&nam);
        std::optional<ExtractResult> result;
        ex.extract(QUrl(srv.baseUrl() + "/post"), [&](ExtractResult r) { result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 30000);
        QVERIFY2(result->ok, qPrintable(result->error));
        QVERIFY2(result->title.contains(QString::fromUtf8("café")), qPrintable(result->title));
    }
    void timesOutWithoutSecondCallback() {
        FakeHttpServer srv;
        srv.routeStatic("/post", 200,
                        "<!doctype html><html><head><meta http-equiv=\"refresh\" content=\"0;url=/again\"></head>"
                        "<body><p>redirecting</p></body></html>");
        ReaderExtractor ex(&nam);
        int calls = 0;
        std::optional<ExtractResult> result;
        ex.extract(QUrl(srv.baseUrl() + "/post"), [&](ExtractResult r) { ++calls; result = r; });
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), 30000);
        // Give any (incorrectly) queued second callback a chance to fire before we count.
        QTest::qWait(1000);
        QCOMPARE(calls, 1);
    }
};

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QTWEBENGINE_CHROMIUM_FLAGS", "--no-sandbox --disable-gpu");
    QtWebEngineQuick::initialize();
    QGuiApplication app(argc, argv);
    tst_readerextractor test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_readerextractor.moc"
