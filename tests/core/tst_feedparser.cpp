#include <QtTest>
#include <QFile>
#include "parse/FeedParser.h"

using namespace rill;

static QByteArray fixture(const char* name) {
    QFile f(QStringLiteral(RILL_FIXTURES_DIR "/feeds/") + name);
    if (!f.open(QIODevice::ReadOnly)) qFatal("missing fixture %s", name);
    return f.readAll();
}

class tst_feedparser : public QObject {
    Q_OBJECT
private slots:
    void rss2() {
        auto r = FeedParser::parse(fixture("rss2.xml"), QUrl("https://example.com/feed.xml"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, "Example Blog");
        QCOMPARE(r.feed.siteUrl, "https://example.com/");
        QCOMPARE(r.feed.items.size(), 3);
        const auto& a = r.feed.items[0];
        QCOMPARE(a.title, "First post");
        QCOMPARE(a.url, "https://example.com/first");
        QCOMPARE(a.guid, "post-1");
        QCOMPARE(a.author, "Ada");
        QCOMPARE(a.contentHtml, "<p>Full <b>content</b> here</p>");   // content:encoded wins
        QCOMPARE(a.summary, "Full content here");
        QCOMPARE(a.publishedAt.toUTC(), QDateTime({2025, 9, 1}, {10, 0}, QTimeZone::UTC));
        const auto& b = r.feed.items[1];
        QCOMPARE(b.url, "https://example.com/second");            // resolved
        QCOMPARE(b.guid, "https://example.com/second");           // link fallback
        QCOMPARE(b.contentHtml, "Only a description");
        QCOMPARE(b.publishedAt.toUTC(), QDateTime({2025, 9, 2}, {8, 30}, QTimeZone::UTC));
        const auto& c = r.feed.items[2];
        QVERIFY(c.title.startsWith("Untitled item with a fairly long"));
        QVERIFY(!c.guid.isEmpty());                               // hash fallback
        QVERIFY(!c.publishedAt.isValid());
    }
    void rss2WithDefaultNamespace() {
        // A default xmlns on <rss> makes every descendant - including <channel> - inherit that
        // namespace instead of being empty; the bare-name RSS 2.0 matcher must still recognise
        // them (while continuing to reject atom:link, which lives in a different namespace).
        auto r = FeedParser::parse(fixture("rss2-default-ns.xml"), QUrl("https://default-ns.example.com/feed.xml"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, "Default NS Blog");
        QCOMPARE(r.feed.siteUrl, "https://default-ns.example.com/");   // not clobbered by atom:link
        QCOMPARE(r.feed.items.size(), 1);
        QCOMPARE(r.feed.items[0].title, "First post");
    }
    void atom() {
        auto r = FeedParser::parse(fixture("atom.xml"), QUrl("https://example.org/feed.atom"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, "Atom Example");
        QCOMPARE(r.feed.siteUrl, "https://example.org/");
        QCOMPARE(r.feed.items.size(), 2);
        const auto& a = r.feed.items[0];
        QCOMPARE(a.guid, "urn:uuid:1");
        QCOMPARE(a.title, "Entry one");                          // html title stripped
        QCOMPARE(a.url, "https://example.org/1");
        QCOMPARE(a.author, "Grace");
        QCOMPARE(a.contentHtml, "<p>HTML content</p>");
        QCOMPARE(a.publishedAt.toUTC(), QDateTime({2025, 9, 1}, {7, 15}, QTimeZone::UTC));
        const auto& b = r.feed.items[1];
        QCOMPARE(b.url, "https://example.org/2");
        QVERIFY(b.contentHtml.contains("<p>XHTML <i>body</i></p>"));
        QCOMPARE(b.publishedAt.toUTC(), QDateTime({2025, 9, 2}, {10, 0}, QTimeZone::UTC)); // updated fallback
    }
    void rdf() {
        auto r = FeedParser::parse(fixture("rdf.xml"), QUrl("https://rdf.example/feed"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, "RDF Feed");
        QCOMPARE(r.feed.items.size(), 1);
        QCOMPARE(r.feed.items[0].author, "Linus");
        QCOMPARE(r.feed.items[0].guid, "https://rdf.example/a");
        QCOMPARE(r.feed.items[0].publishedAt.toUTC(), QDateTime({2025, 8, 30}, {7, 0}, QTimeZone::UTC));
    }
    void jsonFeed() {
        auto r = FeedParser::parse(fixture("jsonfeed.json"), QUrl("https://json.example/feed.json"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, "JSON Feed Example");
        QCOMPARE(r.feed.siteUrl, "https://json.example/");
        QCOMPARE(r.feed.items.size(), 2);
        QCOMPARE(r.feed.items[0].author, "Margaret");
        QCOMPARE(r.feed.items[0].contentHtml, "<p>JSON <b>html</b></p>");
        QCOMPARE(r.feed.items[1].author, "Legacy");
        QCOMPARE(r.feed.items[1].contentHtml, "Plain text body");
    }
    void brokenXmlFails() {
        auto r = FeedParser::parse(fixture("broken.xml"), QUrl("https://x/"));
        QVERIFY(!r.ok);
        QVERIFY(!r.error.isEmpty());
    }
    void unknownRootFails() {
        auto r = FeedParser::parse("<html><body>nope</body></html>", QUrl("https://x/"));
        QVERIFY(!r.ok);
    }
    void dedupeKeyOrder() {
        const QDateTime t({2025, 1, 1}, {0, 0}, QTimeZone::UTC);
        QCOMPARE(FeedParser::dedupeKey("g", "l", "t", t), "g");
        QCOMPARE(FeedParser::dedupeKey("", "l", "t", t), "l");
        const QString h = FeedParser::dedupeKey("", "", "t", t);
        QCOMPARE(h.size(), 40);                                  // sha1 hex
        QCOMPARE(h, FeedParser::dedupeKey("", "", "t", t));      // stable
        QVERIFY(h != FeedParser::dedupeKey("", "", "u", t));
    }
    void parseDateVariants_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QDateTime>("expected");
        const QDateTime u({2025, 9, 1}, {10, 0}, QTimeZone::UTC);
        QTest::newRow("rfc822 +0000") << "Mon, 01 Sep 2025 10:00:00 +0000" << u;
        QTest::newRow("rfc822 GMT") << "Mon, 01 Sep 2025 10:00:00 GMT" << u;
        QTest::newRow("rfc822 EST") << "Mon, 01 Sep 2025 05:00:00 EST" << u;
        QTest::newRow("iso Z") << "2025-09-01T10:00:00Z" << u;
        QTest::newRow("iso ms offset") << "2025-09-01T12:00:00.000+02:00" << u;
        QTest::newRow("date only") << "2025-09-01" << QDateTime({2025, 9, 1}, {0, 0}, QTimeZone::UTC);
        QTest::newRow("garbage") << "yesterday" << QDateTime();
    }
    void parseDateVariants() {
        QFETCH(QString, text);
        QFETCH(QDateTime, expected);
        const QDateTime got = FeedParser::parseDate(text);
        QCOMPARE(got.isValid(), expected.isValid());
        if (expected.isValid()) QCOMPARE(got.toUTC(), expected);
    }
};
QTEST_GUILESS_MAIN(tst_feedparser)
#include "tst_feedparser.moc"
