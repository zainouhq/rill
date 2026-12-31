#include <QtTest>
#include <QElapsedTimer>
#include <QFile>
#include <QSet>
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
    void invalidJsonFeedShapes() {
        const QUrl url("https://site.example/feed");
        for (const auto& items : {"null", "false", "{}", "[null]", "[{}]", "[42]", "[{\"id\":\"1\"}]",
                                  "[{\"url\":\"file:///local\"}]", "[{\"title\":\"valid\"}, null]"}) {
            const QByteArray json = QByteArray("{\"version\":\"https://jsonfeed.org/version/1.1\",\"items\":") + items + "}";
            QVERIFY2(!FeedParser::parse(json, url).ok, items);
        }
        QVERIFY(!FeedParser::parse("{\"version\":\"https://jsonfeed.org/version/1.1\"}", url).ok);
        QVERIFY(!FeedParser::parse("{\"version\":\"https://jsonfeed.org/docs\",\"items\":[]}", url).ok);
        QVERIFY(FeedParser::parse("{\"version\":\"https://jsonfeed.org/version/1.1\",\"items\":[]}", url).ok);
    }
    void requireRssStructure() {
        const QUrl url("https://example.test/feed");
        QVERIFY(!FeedParser::parse("<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'><rdf:Description/></rdf:RDF>", url).ok);
        QVERIFY(!FeedParser::parse("<rss><description>Metadata</description></rss>", url).ok);
        QVERIFY(FeedParser::parse("<rss><channel/></rss>", url).ok);
        QVERIFY(FeedParser::parse("<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' xmlns='http://purl.org/rss/1.0/'><channel/></rdf:RDF>", url).ok);
    }
    void rejectsTrailingXml() {
        QVERIFY(!FeedParser::parse("<rss><channel/></rss><rss/>", QUrl("https://example.test/feed")).ok);
    }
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
    // A link of spaces is none. Completed, it would be the folder of the feed's address.
    void blankLinks() {
        const auto r = FeedParser::parse(R"(<feed xmlns="http://www.w3.org/2005/Atom"><title>F</title><link href=" "/>
            <entry><id>1</id><title>A</title><link href="  "/></entry></feed>)", QUrl("https://feed.example/private/key/feed.xml"));
        QVERIFY2(r.ok && r.feed.items.size() == 1, qPrintable(r.error));
        QCOMPARE(r.feed.items[0].url, QString());
        QVERIFY(!r.feed.siteUrl.contains("key"));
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
    void jsonLegacyItems_data() {
        QTest::addColumn<QByteArray>("item");
        QTest::addColumn<QString>("id");
        QTest::addColumn<QString>("url");
        QTest::newRow("numeric-id") << QByteArray(R"({"id":9007199254740993,"content_text":"post"})")
                                    << QString("9007199254740993") << QString();
        QTest::newRow("nullable-text") << QByteArray(R"({"id":"1","title":null,"summary":null,"content_html":null,"content_text":"post"})")
                                       << QString("1") << QString();
        QTest::newRow("url-only") << QByteArray(R"({"id":"2","url":"/post"})") << QString("2") << QString("https://site.test/post");
        QTest::newRow("blank-url") << QByteArray(R"({"id":"5","url":"  ","content_text":"post"})") << QString("5") << QString();
        QTest::newRow("image-only") << QByteArray(R"({"id":"3","image":"image.png"})") << QString("3") << QString("https://site.test/image.png");
        QTest::newRow("attachment-only") << QByteArray(R"({"id":"4","attachments":[{"url":"audio.mp3"}]})")
                                         << QString("4") << QString("https://site.test/audio.mp3");
    }
    void jsonLegacyItems() {
        QFETCH(QByteArray, item);
        QFETCH(QString, id);
        QFETCH(QString, url);
        const QByteArray json = "{\"version\":\"https://jsonfeed.org/version/1.1\",\"title\":\"News\",\"items\":[";
        const auto result = FeedParser::parse(json + item + "]}", QUrl("https://site.test/feed"));
        QVERIFY2(result.ok, qPrintable(result.error));
        QCOMPARE(result.feed.items.size(), 1);
        QCOMPARE(result.feed.items.first().guid, id);
        QCOMPARE(result.feed.items.first().url, url);
        if (url.isEmpty()) QCOMPARE(result.feed.items.first().contentHtml, "post");
    }
    void malformedJsonItemDiscardsEarlierItems() {
        const QUrl url("https://example.test/feed");
        const QByteArray first = "{\"version\":\"https://jsonfeed.org/version/1.1\",\"title\":\"News\","
                                 "\"items\":[{\"id\":\"1\",\"content_text\":\"First\"}";
        const auto broken = FeedParser::parse(first + ",null]}", url);
        QVERIFY(!broken.ok);
        QVERIFY(!broken.error.isEmpty());
        QVERIFY(broken.feed.items.isEmpty());

        const auto retry = FeedParser::parse(first + "]}", url);
        QVERIFY2(retry.ok, qPrintable(retry.error));
        QCOMPARE(retry.feed.items.size(), 1);
        QCOMPARE(retry.feed.items.first().guid, "1");
    }
    void emptyXmlFeedsAndMixedRefresh() {
        const QUrl url("https://site.test/feed");
        for (const auto xml : {"<rss><channel/></rss>", "<feed xmlns='http://www.w3.org/2005/Atom'/>"}) {
            const auto empty = FeedParser::parse(xml, url);
            QVERIFY(empty.ok);
            QVERIFY(empty.feed.items.isEmpty());
            QVERIFY(!empty.feed.skippedItems);
        }
        const auto mixed = FeedParser::parse("<rss><channel><item/><item><link>/post</link></item></channel></rss>",
                                             url, {}, FeedParser::Mode::Refresh);
        QVERIFY(mixed.ok);
        QVERIFY(mixed.feed.skippedItems);
        QCOMPARE(mixed.feed.items.size(), 1);
        QCOMPARE(mixed.feed.items.first().url, "https://site.test/post");
        QVERIFY(!FeedParser::parse("<rss><channel><item/></channel></rss>", url, {}, FeedParser::Mode::Refresh).ok);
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
        // Real-world RFC 822 defects that Qt's strict parser rejects.
        QTest::newRow("wrong weekday") << "Tue, 01 Sep 2025 10:00:00 GMT" << u;
        QTest::newRow("2-digit year") << "Mon, 01 Sep 25 10:00:00 GMT" << u;
        QTest::newRow("2-digit year 19xx") << "Wed, 01 Sep 99 10:00:00 GMT" << QDateTime({1999, 9, 1}, {10, 0}, QTimeZone::UTC);
        QTest::newRow("lowercase gmt") << "Mon, 01 Sep 2025 10:00:00 gmt" << u;
        QTest::newRow("colon offset") << "Mon, 01 Sep 2025 12:00:00 +02:00" << u;
        QTest::newRow("trailing comment") << "Mon, 01 Sep 2025 10:00:00 +0000 (UTC)" << u;
        QTest::newRow("full names") << "Monday, 01 September 2025 10:00:00 GMT" << u;
        QTest::newRow("Sept") << "Mon, 01 Sept 2025 10:00:00 GMT" << u;
        QTest::newRow("no space after comma") << "Mon,01 Sep 2025 10:00:00 GMT" << u;
        QTest::newRow("CEST") << "Mon, 01 Sep 2025 12:00:00 CEST" << u;
        QTest::newRow("BST") << "Mon, 01 Sep 2025 11:00:00 BST" << u;
        QTest::newRow("no seconds, no weekday") << "1 Sep 2025 10:00 GMT" << u;
        QTest::newRow("rfc822 no zone") << "Mon, 01 Sep 2025 10:00:00" << u;
        QTest::newRow("bad day") << "Mon, 31 Feb 2025 10:00:00 GMT" << QDateTime();
        // A zone-less ISO timestamp is UTC, not local time.
        QTest::newRow("iso no zone") << "2025-09-01T10:00:00" << u;
        QTest::newRow("iso space no zone") << "2025-09-01 10:00:00" << u;
    }
    void parseDateVariants() {
        QFETCH(QString, text);
        QFETCH(QDateTime, expected);
        const QDateTime got = FeedParser::parseDate(text);
        QCOMPARE(got.isValid(), expected.isValid());
        if (expected.isValid()) QCOMPARE(got.toUTC(), expected);
    }
    void zonelessIsoIsUtcWhateverTheLocalZone() {
        qputenv("TZ", "Pacific/Auckland");
        const QDateTime got = FeedParser::parseDate("2025-09-01T10:00:00");
        qunsetenv("TZ");
        QCOMPARE(got.timeSpec(), Qt::UTC);
        QCOMPARE(got, QDateTime({2025, 9, 1}, {10, 0}, QTimeZone::UTC));
    }
    void collidingKeysAreReKeyed() {
        // Guid-less items sharing one link (and a repeated guid) would otherwise be stored as a
        // single article: each colliding item gets its own key, stable across fetches.
        const QByteArray xml = R"(<rss version='2.0'><channel><title>T</title>
<item><title>Day 1</title><link>https://example.com/</link><pubDate>Mon, 01 Sep 2025 10:00:00 GMT</pubDate></item>
<item><title>Day 2</title><link>https://example.com/</link><pubDate>Tue, 02 Sep 2025 10:00:00 GMT</pubDate></item>
<item><title>Day 3</title><link>https://example.com/</link><pubDate>Wed, 03 Sep 2025 10:00:00 GMT</pubDate></item>
<item><title>A</title><guid>dup</guid></item><item><title>B</title><guid>dup</guid></item>
<item><title>Unique</title><guid>u-1</guid><link>https://example.com/</link></item>
</channel></rss>)";
        const auto r = FeedParser::parse(xml, QUrl("https://example.com/feed"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QSet<QString> keys;
        for (const auto& it : r.feed.items) keys.insert(it.guid);
        QCOMPARE(keys.size(), 6);
        QCOMPARE(r.feed.items[5].guid, "u-1");                     // non-colliding keys are untouched
        const auto again = FeedParser::parse(xml, QUrl("https://example.com/feed"));
        for (int i = 0; i < r.feed.items.size(); ++i) QCOMPARE(again.feed.items[i].guid, r.feed.items[i].guid);
    }
    void leadingWhitespaceAndBom_data() {
        QTest::addColumn<QByteArray>("data");
        const QByteArray rss = "<rss version=\"2.0\"><channel><title>WS</title></channel></rss>";
        const QByteArray json = "{\"version\":\"https://jsonfeed.org/version/1.1\",\"title\":\"WS\",\"items\":[]}";
        QTest::newRow("newline before decl") << "\n<?xml version=\"1.0\" encoding=\"UTF-8\"?>" + rss;
        QTest::newRow("spaces and crlf before decl") << "  \r\n<?xml version=\"1.0\"?>" + rss;
        QTest::newRow("bom, newline, decl") << "\xEF\xBB\xBF\n<?xml version=\"1.0\"?>" + rss;
        QTest::newRow("bom json") << "\xEF\xBB\xBF" + json;
        QTest::newRow("bom, whitespace, json") << "\xEF\xBB\xBF \n" + json;
        const QString u16 = "<?xml version=\"1.0\" encoding=\"UTF-16\"?>" + QString::fromLatin1(rss);
        QTest::newRow("utf-16le bom") << QByteArray("\xFF\xFE", 2) + QByteArray(reinterpret_cast<const char*>(u16.utf16()), u16.size() * 2);
    }
    void leadingWhitespaceAndBom() {
        QFETCH(QByteArray, data);
        const auto r = FeedParser::parse(data, QUrl("https://x.example/feed"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, "WS");
    }
    void bomOutranksDeclaredEncoding() {
        const auto r = FeedParser::parse("\xEF\xBB\xBF<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?><rss><channel><title>caf\xC3\xA9</title></channel></rss>",
                                         QUrl("https://x.example/feed"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, QString::fromUtf8("café"));
    }
    void atomIgnoresForeignNamespaces() {
        const auto r = FeedParser::parse(R"(<feed xmlns='http://www.w3.org/2005/Atom' xmlns:media='http://search.yahoo.com/mrss/'><title>T</title>
<entry><id>1</id><title>Real title</title><link href='https://e.com/1'/><content type='html'>&lt;p&gt;Body&lt;/p&gt;</content>
<media:content url='https://e.com/i.jpg'><media:title>Caption</media:title></media:content><media:title>Media title</media:title>
<media:link href='https://wrong.example/'/></entry></feed>)", QUrl("https://e.com/feed"));
        QVERIFY2(r.ok, qPrintable(r.error));
        const auto& it = r.feed.items[0];
        QCOMPARE(it.title, "Real title");
        QCOMPARE(it.contentHtml, "<p>Body</p>");
        QCOMPARE(it.url, "https://e.com/1");
    }
    void youTubeVideosHaveAPictureAndDescription() {
        const auto r = FeedParser::parse(fixture("youtube.xml"), QUrl("https://www.youtube.com/feeds/videos.xml?channel_id=UCabc"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.items.size(), 2);
        const auto& it = r.feed.items[0];
        QCOMPARE(it.title, "Vienna to Rome & back");
        QCOMPARE(it.guid, "yt:video:aaaaaaaaaaa");
        QCOMPARE(it.contentHtml, QString::fromUtf8(
            "<p><img src=\"https://i2.ytimg.com/vi/aaaaaaaaaaa/hqdefault.jpg\"></p>"
            "<p>Fourteen hours in a couchette. a &lt; b &lt;script&gt;alert(1)&lt;/script&gt;<br><br>"
            "Timetable → [<a href=\"https://trains.example/plan?from=vie&amp;to=rom\">https://trains.example/plan?from=vie&amp;to=rom</a>]<br>"
            "0:00 Departure</p>"));
        QVERIFY2(it.summary.startsWith("Fourteen hours in a couchette. a < b <script>"), qPrintable(it.summary));
        QCOMPARE(r.feed.items[1].contentHtml, "<p><img src=\"https://i2.ytimg.com/vi/bbbbbbbbbbb/hqdefault.jpg\"></p>");
        QCOMPARE(r.feed.items[1].summary, "");
    }
    void mediaContent_data() {
        QTest::addColumn<QString>("elements");
        QTest::addColumn<QString>("content");
        const QString thumb = "<media:thumbnail url='https://e.com/t.jpg'/>", about = "<media:description>About</media:description>";
        const QString both = "<p><img src=\"https://e.com/t.jpg\"></p><p>About</p>";
        QTest::newRow("directly in the item") << thumb + about << both;
        QTest::newRow("inside media:content") << "<media:content url='https://e.com/v.mp4' type='video/mp4'>" + about + thumb + "</media:content>" << both;
        QTest::newRow("content inside a group") << "<media:group><media:content url='https://e.com/v.mp4'>" + thumb + "</media:content>" + about + "</media:group>" << both;
        QTest::newRow("the first of several") << thumb + "<media:thumbnail url='https://e.com/2.jpg'/>" + about + "<media:description>Two</media:description>" << both;
        QTest::newRow("an image by medium") << "<media:content url='https://e.com/i' medium='image'/>" << "<p><img src=\"https://e.com/i\"></p>";
        QTest::newRow("an image by type") << "<media:content url='https://e.com/i' type='image/png'/>" << "<p><img src=\"https://e.com/i\"></p>";
        QTest::newRow("a thumbnail before a full image") << "<media:content url='https://e.com/i' medium='image'/>" + thumb << "<p><img src=\"https://e.com/t.jpg\"></p>";
        QTest::newRow("a video is no picture") << "<media:content url='https://e.com/v.mp4' type='video/mp4' medium='video'/>" << "";
        QTest::newRow("relative address") << "<media:thumbnail url='/a b.jpg?x=1&amp;y=2'/>" << "<p><img src=\"https://e.com/a%20b.jpg?x=1&amp;y=2\"></p>";
        QTest::newRow("unsafe address") << "<media:thumbnail url='javascript:alert(1)'/>" + about << "<p>About</p>";
        QTest::newRow("quotes in an address") << "<media:thumbnail url='https://e.com/\"onerror=\"x.jpg'/>" << "<p><img src=\"https://e.com/%22onerror=%22x.jpg\"></p>";
        QTest::newRow("nested base addresses") << "<media:group xml:base='https://cdn.example/a/'><media:content xml:base='b/'><media:title>T</media:title></media:content>"
                                                  "<media:thumbnail url='t.jpg'/></media:group>" << "<p><img src=\"https://cdn.example/a/t.jpg\"></p>";
        QTest::newRow("base of a content") << "<media:group xml:base='https://cdn.example/a/'><media:content xml:base='b/'>"
                                              "<media:thumbnail url='t.jpg'/></media:content></media:group>" << "<p><img src=\"https://cdn.example/a/b/t.jpg\"></p>";
        QTest::newRow("absurdly long base") << "<media:group xml:base='" + QString(5000, 'a') + "/'><media:thumbnail url='t.jpg'/></media:group>"
                                            << "<p><img src=\"https://e.com/t.jpg\"></p>";
        QTest::newRow("html description") << "<media:description type='html'>&lt;b&gt;Bold&lt;/b&gt;</media:description>" << "<b>Bold</b>";
        QTest::newRow("blank description") << "<media:description>  </media:description>" << "";
        QTest::newRow("own summary wins") << "<description>Own</description>" + thumb + about << "Own";
        QTest::newRow("own summary after it wins") << thumb + about + "<description>Own</description>" << "Own";
        QTest::newRow("blank summary") << "<description> </description>" + about << "<p>About</p>";
    }
    void mediaContent() {
        QFETCH(QString, elements);
        for (const auto ns : {"http://search.yahoo.com/mrss/", "http://search.yahoo.com/mrss"}) {
            const QString xml = QStringLiteral("<rss xmlns:media='%1'><channel><title>T</title><item><title>Real</title>"
                                               "<link>https://e.com/1</link>%2<guid>g</guid></item></channel></rss>").arg(ns, elements);
            const auto r = FeedParser::parse(xml.toUtf8(), QUrl("https://e.com/feed"));
            QVERIFY2(r.ok, qPrintable(r.error));
            QTEST(r.feed.items[0].contentHtml, "content");
            QCOMPARE(r.feed.items[0].title, "Real");
            QCOMPARE(r.feed.items[0].guid, "g");
        }
    }
    void mediaDoesNotChangeWhichArticleAnItemIs() {
        // Stored articles are found by key and title: neither may depend on what the media says.
        const QString items = "<item><guid>same</guid><pubDate>Mon, 21 Dec 2026 10:00:00 GMT</pubDate>%1</item>"
                              "<item><guid>same</guid><pubDate>Tue, 22 Dec 2026 10:00:00 GMT</pubDate>%2</item>"
                              "<item><title>News</title><link>https://e.com/1</link><description>Own</description></item>"
                              "<item><link>https://e.com/1</link>%3</item>";
        const auto parse = [](const QString& xml) {
            return FeedParser::parse(("<rss xmlns:media='http://search.yahoo.com/mrss/'><channel>" + xml + "</channel></rss>").toUtf8(), QUrl("https://e.com/feed"));
        };
        const QString about = "<media:description>%1</media:description>";
        const auto before = parse(items.arg("", "", ""));
        const auto after = parse(items.arg(about.arg("First"), about.arg("Second"), about.arg("News")));
        QCOMPARE(after.feed.items.size(), before.feed.items.size());
        QSet<QString> keys;
        for (qsizetype i = 0; i < after.feed.items.size(); ++i) {
            QCOMPARE(after.feed.items[i].guid, before.feed.items[i].guid);
            QCOMPARE(after.feed.items[i].title, before.feed.items[i].title);
            keys.insert(after.feed.items[i].guid);
        }
        QCOMPARE(keys.size(), after.feed.items.size());
        QCOMPARE(after.feed.items[0].summary, "First");
        // Nor may the limits on media: this link is the item's key.
        const auto longBase = parse("<item xml:base='https://p.example/blog/?key=" + QString(3000, 'a') + "'><link>story</link></item>");
        QCOMPARE(longBase.feed.items[0].guid, "https://p.example/blog/story");
        // Media alone doesn't identify an entry either.
        QVERIFY(!parse("<item><media:thumbnail url='https://e.com/a.jpg'/></item>").ok);
    }
    void deeplyNestedMediaIsHarmless() {
        // Each base would add to the one before it, so the deepest are not read at all.
        const int depth = 2000;
        const auto r = FeedParser::parse("<rss xmlns:media='http://search.yahoo.com/mrss/'><channel><item><title>R</title>"
            + QByteArray("<media:group xml:base='" + QByteArray(100, 'a') + "/'>").repeated(depth) + "<media:thumbnail url='deep.jpg'/>"
            + QByteArray("</media:group>").repeated(depth) + "<media:description>About</media:description><guid>g</guid></item></channel></rss>",
            QUrl("https://e.com/feed"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.items[0].contentHtml, "<p>About</p>");
        QCOMPARE(r.feed.items[0].guid, "g");
    }
    void mediaDescriptionLinks_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("link");
        QTest::newRow("end of a sentence") << "See https://e.com/a." << "https://e.com/a";
        QTest::newRow("before an ellipsis") << QString::fromUtf8("https://e.com/a…") << "https://e.com/a";
        QTest::newRow("in parentheses") << "(https://e.com/a)" << "https://e.com/a";
        QTest::newRow("its own parentheses") << "https://e.com/A_(b), too" << "https://e.com/A_(b)";
        QTest::newRow("in brackets") << "[https://e.com/a]" << "https://e.com/a";
        QTest::newRow("upper case") << "HTTPS://e.com/a" << "HTTPS://e.com/a";
        QTest::newRow("in quotes") << "\"https://e.com/a\"" << "https://e.com/a";
        QTest::newRow("before another address") << "https://e.com/a,https://" << "https://e.com/a";
        QTest::newRow("before another address in Japanese") << QString::fromUtf8("公式：https://e.com/a、https://") << "https://e.com/a";
        QTest::newRow("holding another address") << "https://e.com/web/https://e.org/b" << "https://e.com/web/https://e.org/b";
        QTest::newRow("no host") << "https://" << "";
        QTest::newRow("other scheme") << "javascript://e.com/a" << "";
        QTest::newRow("inside a word") << "xhttps://e.com/a" << "";
        QTest::newRow("no spaces around it") << QString::fromUtf8("詳細はhttps://e.com/a。") << "https://e.com/a";
    }
    void mediaDescriptionLinks() {
        QFETCH(QString, text);
        QFETCH(QString, link);
        const QString xml = "<rss xmlns:media='http://search.yahoo.com/mrss/'><channel><item><title>R</title><media:description>"
                            + text.toHtmlEscaped() + "</media:description></item></channel></rss>";
        const auto r = FeedParser::parse(xml.toUtf8(), QUrl("https://e.com/feed"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QString expected = text.toHtmlEscaped();
        if (!link.isEmpty()) expected.replace(link, "<a href=\"" + link + "\">" + link + "</a>");
        QCOMPARE(r.feed.items[0].contentHtml, "<p>" + expected + "</p>");
    }
    void atomTextIsNotHtml() {
        const auto r = FeedParser::parse(R"(<feed xmlns='http://www.w3.org/2005/Atom'><title>T</title>
<entry><id>1</id><title>Using std::vector&lt;T&gt; in C++</title><summary>a &lt;script&gt; b
second line</summary></entry>
<entry><id>2</id><title type='text'>AT&amp;amp;T &amp; a &lt;b&gt;</title><content type='text'>x &amp; y</content></entry>
<entry><id>3</id><title type='html'>&lt;b&gt;Bold&lt;/b&gt; &amp;amp; co</title><content type='html'>&lt;p&gt;html&lt;/p&gt;</content></entry>
</feed>)", QUrl("https://e.com/feed"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.items[0].title, "Using std::vector<T> in C++");
        QCOMPARE(r.feed.items[0].contentHtml, "a &lt;script&gt; b<br>second line");
        QCOMPARE(r.feed.items[0].summary, "a <script> b second line");
        QCOMPARE(r.feed.items[1].title, "AT&amp;T & a <b>");
        QCOMPARE(r.feed.items[1].contentHtml, "x &amp; y");
        QCOMPARE(r.feed.items[2].title, "Bold & co");
        QCOMPARE(r.feed.items[2].contentHtml, "<p>html</p>");
    }
    void repeatedAuthorsDontEndTheItem() {
        // An <author> after dc:creator (or a second feed-level Atom author) used to be left
        // unconsumed, ending the item - or the whole feed - at that point.
        const auto rss = FeedParser::parse(R"(<rss version='2.0' xmlns:dc='http://purl.org/dc/elements/1.1/'><channel><title>T</title>
<item><title>A</title><dc:creator>Ada</dc:creator><author>ada@example.com</author><link>https://e.com/a</link></item>
<item><title>B</title><link>https://e.com/b</link></item></channel></rss>)", QUrl("https://e.com/f"));
        QVERIFY2(rss.ok, qPrintable(rss.error));
        QCOMPARE(rss.feed.items.size(), 2);
        QCOMPARE(rss.feed.items[0].author, "Ada");
        QCOMPARE(rss.feed.items[0].url, "https://e.com/a");
        const auto atom = FeedParser::parse(R"(<feed xmlns='http://www.w3.org/2005/Atom'><title>T</title><author><name>X</name></author>
<author><name>Y</name></author><entry><id>1</id><title>A</title></entry></feed>)", QUrl("https://e.com/f"));
        QVERIFY2(atom.ok, qPrintable(atom.error));
        QCOMPARE(atom.feed.items.size(), 1);
        QCOMPARE(atom.feed.items[0].author, "X");
    }
    void rssTitlesKeepNonHtmlAngleBrackets() {
        const auto r = FeedParser::parse(R"(<rss version='2.0'><channel><title>T</title>
<item><title>Why vector&lt;int&gt; beats List&lt;Header&gt;</title><link>https://e.com/a</link></item>
<item><title>&lt;b&gt;Bold&lt;/b&gt; &amp;amp; 1 &lt; 2</title><link>https://e.com/b</link></item>
</channel></rss>)", QUrl("https://e.com/feed"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.items[0].title, "Why vector<int> beats List<Header>");
        QCOMPARE(r.feed.items[1].title, "Bold & 1 < 2");
    }
    void guidPermalinkBecomesUrl() {
        const auto r = FeedParser::parse(R"(<rss version='2.0'><channel><title>T</title>
<item><title>A</title><guid>https://example.com/a</guid></item>
<item><title>B</title><guid isPermaLink='false'>https://example.com/b</guid></item>
<item><title>C</title><guid>tag:example.com,2025:c</guid></item>
<item><title>D</title><guid>https://example.com/d-guid</guid><link>https://example.com/d</link></item>
</channel></rss>)", QUrl("https://example.com/feed"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.items[0].url, "https://example.com/a");
        QVERIFY(r.feed.items[1].url.isEmpty());
        QVERIFY(r.feed.items[2].url.isEmpty());
        QCOMPARE(r.feed.items[3].url, "https://example.com/d");
    }
    void hugeBaseIsNotCopiedIntoEveryLink_data() {
        QTest::addColumn<QString>("xml");
        QTest::newRow("rss") << "<rss xml:base='%1'><channel><item><title>A</title><link>a</link></item></channel></rss>";
        QTest::newRow("rss item") << "<rss xml:base='%1'><channel><item xml:base='./'><title>A</title><link>a</link></item></channel></rss>";
        QTest::newRow("rdf") << "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' xmlns='http://purl.org/rss/1.0/' xml:base='%1'>"
                                "<channel/><item><title>A</title><link>a</link></item></rdf:RDF>";
        QTest::newRow("atom") << "<feed xmlns='http://www.w3.org/2005/Atom' xml:base='%1'><entry><title>A</title><link href='a'/></entry></feed>";
    }
    void hugeBaseIsNotCopiedIntoEveryLink() {
        QFETCH(QString, xml);
        const auto link = [&xml](const QString& base, const QUrl& feedUrl = QUrl("https://e.com/feed")) {
            const auto r = FeedParser::parse(xml.arg(base).toUtf8(), feedUrl);
            return r.ok && r.feed.items.size() == 1 ? r.feed.items[0].url : r.error;
        };
        const QString huge(5000, 'a');
        // Links find stored articles, so a base that is only long in parts they don't use still counts.
        QCOMPARE(link("https://p.example/blog/?key=" + huge), "https://p.example/blog/a");
        QCOMPARE(link("https://p.example/blog/#" + huge), "https://p.example/blog/a");
        QCOMPARE(link("https://p.example/story?id=12#" + huge), "https://p.example/a");
        for (const auto& folder : {QString(3000, 'b'), QString::fromUtf8("鉄道").repeated(150)})
            QCOMPARE(link("https://p.example/" + folder + "/"), "https://p.example/" + folder + "/a");
        QCOMPARE(link("https://p.example/" + huge + "/"), "https://e.com/a");
        const auto part = FeedParser::parse(("<rss xml:base='https://p.example/story?id=12#" + huge + "'><channel><item><title>A</title>"
            "<link>#part0</link></item></channel></rss>").toUtf8(), QUrl("https://e.com/feed"));
        QCOMPARE(part.feed.items[0].url, "https://p.example/story?id=12#part0");
        // The feed's own address can be as long after a redirect.
        QCOMPARE(link("", QUrl("https://e.com/blog/feed?key=" + huge)), "https://e.com/blog/a");
        QCOMPARE(link("", QUrl("https://e.com/" + huge + "/feed")), "https://e.com/a");
        QCOMPARE(link("", QUrl("https://" + huge + "@e.com/feed")), "");
    }
    void xmlBaseResolvesLinks() {
        const auto atom = FeedParser::parse(R"(<feed xmlns='http://www.w3.org/2005/Atom' xml:base='https://example.com/blog/'><title>T</title><link href='./'/>
<entry><id>1</id><title>A</title><link href='posts/a'/></entry>
<entry xml:base='https://other.example/x/'><id>2</id><title>B</title><link href='b.html'/></entry>
<entry><id>3</id><title>C</title><link xml:base='/root/' href='c'/></entry></feed>)", QUrl("https://feeds.example.net/feed.xml"));
        QVERIFY2(atom.ok, qPrintable(atom.error));
        QCOMPARE(atom.feed.siteUrl, "https://example.com/blog/");
        QCOMPARE(atom.feed.items[0].url, "https://example.com/blog/posts/a");
        QCOMPARE(atom.feed.items[1].url, "https://other.example/x/b.html");
        QCOMPARE(atom.feed.items[2].url, "https://example.com/root/c");
        const auto rss = FeedParser::parse(R"(<rss version='2.0' xml:base='https://example.com/blog/'><channel><title>T</title><link>./</link>
<item><title>A</title><link>post-a</link></item></channel></rss>)", QUrl("https://feeds.example.net/feed.xml"));
        QVERIFY2(rss.ok, qPrintable(rss.error));
        QCOMPARE(rss.feed.siteUrl, "https://example.com/blog/");
        QCOMPARE(rss.feed.items[0].url, "https://example.com/blog/post-a");
    }
    void jsonDateModifiedFallback() {
        const auto r = FeedParser::parse("{\"version\":\"https://jsonfeed.org/version/1.1\",\"title\":\"J\",\"items\":["
                                         "{\"id\":\"1\",\"title\":\"A\",\"date_modified\":\"2025-09-01T10:00:00Z\"},"
                                         "{\"id\":\"2\",\"title\":\"B\",\"date_published\":\"2025-09-02T10:00:00Z\",\"date_modified\":\"2025-09-03T10:00:00Z\"},"
                                         "{\"id\":\"3\",\"content_text\":\"line 1\\nline <2>\"}]}", QUrl("https://json.example/feed.json"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.items[0].publishedAt.toUTC(), QDateTime({2025, 9, 1}, {10, 0}, QTimeZone::UTC));
        QCOMPARE(r.feed.items[1].publishedAt.toUTC(), QDateTime({2025, 9, 2}, {10, 0}, QTimeZone::UTC));
        QCOMPARE(r.feed.items[2].contentHtml, "line 1<br>line &lt;2&gt;");
    }
    void atomFeedAuthorIsInherited() {
        const auto r = FeedParser::parse(R"(<feed xmlns='http://www.w3.org/2005/Atom'><title>T</title>
<entry><id>1</id><title>A</title></entry>
<entry><id>2</id><title>B</title><author><name>Own</name></author></entry>
<author><name>Feed Author</name></author></feed>)", QUrl("https://e.com/feed"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.items[0].author, "Feed Author");
        QCOMPARE(r.feed.items[1].author, "Own");
    }
    void atom03() {
        const auto r = FeedParser::parse(R"(<feed version='0.3' xmlns='http://purl.org/atom/ns#'><title>Old</title>
<link rel='alternate' type='text/html' href='https://old.example/'/>
<entry><id>1</id><title>A</title><link rel='alternate' href='https://old.example/1'/><issued>2025-09-01T10:00:00Z</issued>
<content type='text/html' mode='escaped'>&lt;p&gt;Hi&lt;/p&gt;</content><author><name>Ann</name></author></entry></feed>)", QUrl("https://old.example/atom"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, "Old");
        QCOMPARE(r.feed.siteUrl, "https://old.example/");
        QCOMPARE(r.feed.items.size(), 1);
        QCOMPARE(r.feed.items[0].url, "https://old.example/1");
        QCOMPARE(r.feed.items[0].author, "Ann");
        QCOMPARE(r.feed.items[0].contentHtml, "<p>Hi</p>");
        QCOMPARE(r.feed.items[0].publishedAt.toUTC(), QDateTime({2025, 9, 1}, {10, 0}, QTimeZone::UTC));
    }
    void fallbackTitleKeepsSurrogatePairs() {
        const QString text = QString(79, 'x') + QString::fromUtf8("\xF0\x9F\x98\x80") + " rest of it here";
        const auto r = FeedParser::parse("<rss version=\"2.0\"><channel><title>T</title><item><description>" + text.toUtf8()
                                         + "</description><link>https://e.com/1</link></item></channel></rss>", QUrl("https://e.com/f"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.items[0].title, QString(79, 'x'));
    }
    void htmlEntitiesInXml() {
        // With a DOCTYPE, undeclared entities used to vanish; without one they failed the feed.
        const auto dtd = FeedParser::parse(R"(<?xml version='1.0'?><!DOCTYPE rss PUBLIC '-//Netscape Communications//DTD RSS 0.91//EN' 'http://my.netscape.com/publish/formats/rss-0.91.dtd'>
<rss version='0.91'><channel><title>A&nbsp;B&eacute;C</title><item><title>x&mdash;y</title><link>https://e.com/x</link></item></channel></rss>)",
                                           QUrl("https://e.com/f"));
        QVERIFY2(dtd.ok, qPrintable(dtd.error));
        QCOMPARE(dtd.feed.title, QString::fromUtf8("A BéC"));
        QCOMPARE(dtd.feed.items[0].title, QString::fromUtf8("x—y"));
        const auto bare = FeedParser::parse("<rss version=\"2.0\"><channel><title>A&nbsp;B &LT;T&GT; &bogus; &AMP;</title></channel></rss>",
                                            QUrl("https://e.com/f"));
        QVERIFY2(bare.ok, qPrintable(bare.error));
        QCOMPARE(bare.feed.title, "A B <T> &bogus; &");
    }
    void unsafeLinksAreDropped() {
        const auto r = FeedParser::parse(R"(<rss version='2.0'><channel><title>T</title><link>file:///home/u/.config/rill/rill.conf</link>
<item><title>A</title><link>file:///etc/passwd</link></item>
<item><title>B</title><link>javascript:alert(1)</link></item>
<item><title>C</title><link>steam://run/123</link></item>
<item><title>D</title><link>/relative</link></item></channel></rss>)", QUrl("https://e.com/feed"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QVERIFY(r.feed.siteUrl.isEmpty());
        for (int i = 0; i < 3; ++i) QVERIFY2(r.feed.items[i].url.isEmpty(), qPrintable(r.feed.items[i].url));
        QCOMPARE(r.feed.items[3].url, "https://e.com/relative");
        QSet<QString> keys;
        for (const auto& it : r.feed.items) keys.insert(it.guid);
        QCOMPARE(keys.size(), 4);
    }
    void httpCharsetAppliesOnlyWithoutDeclaredEncoding() {
        const QByteArray latin1 = "<rss version=\"2.0\"><channel><title>caf\xE9</title></channel></rss>";
        auto r = FeedParser::parse(latin1, QUrl("https://e.com/f"), "ISO-8859-1");
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, QString::fromUtf8("café"));
        r = FeedParser::parse("<?xml version=\"1.0\"?>" + latin1, QUrl("https://e.com/f"), "ISO-8859-1");
        QCOMPARE(r.feed.title, QString::fromUtf8("café"));
        // A declared encoding wins over the header.
        r = FeedParser::parse("<?xml version=\"1.0\" encoding=\"windows-1252\"?><rss><channel><title>\x80</title></channel></rss>",
                              QUrl("https://e.com/f"), "ISO-8859-1");
        QCOMPARE(r.feed.title, QString::fromUtf8("€"));
        r = FeedParser::parse("<?xml version=\"1.0\" encoding=\"UTF-8\"?><rss><channel><title>caf\xC3\xA9</title></channel></rss>",
                              QUrl("https://e.com/f"), "ISO-8859-1");
        QCOMPARE(r.feed.title, QString::fromUtf8("café"));
    }
    void undeclaredNonUtf8FallsBackToWindows1252() {
        // No BOM, no declaration, no HTTP charset, and not valid UTF-8: read it as windows-1252.
        auto r = FeedParser::parse("<rss version=\"2.0\"><channel><title>caf\xE9 \x80</title></channel></rss>", QUrl("https://e.com/f"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, QString::fromUtf8("café €"));
        // Valid UTF-8 is left alone.
        r = FeedParser::parse("<rss version=\"2.0\"><channel><title>caf\xC3\xA9</title></channel></rss>", QUrl("https://e.com/f"));
        QCOMPARE(r.feed.title, QString::fromUtf8("café"));
    }
    void legacyXmlDeclarationOutranksHttpCharset() {
        const QByteArray xml = "<?xml version='1.0' encoding = 'WINDOWS-1251'?><rss><channel>"
                               "<title>\xcf\xf0\xe8\xe2\xe5\xf2</title></channel></rss>";
        const auto r = FeedParser::parse(xml, QUrl("https://e.com/f"), "windows-1252");
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, QStringLiteral("Привет"));
    }
#ifndef Q_OS_WIN
    void declaredLegacyEncodings_data() {
        QTest::addColumn<QByteArray>("title");
        QTest::addColumn<QString>("text");
        QTest::newRow("koi8-r") << QByteArray("\xf0\xd2\xc9\xd7\xc5\xd4") << QStringLiteral("Привет");
        QTest::newRow("Shift_JIS") << QByteArray("\x93\xfa\x96{") << QStringLiteral("日本");
        QTest::newRow("EUC-KR") << QByteArray("\xc7\xd1\xb1\xdb") << QStringLiteral("한글");
        QTest::newRow("GB2312") << QByteArray("\xd6\xd0\xce\xc4") << QStringLiteral("中文");
        QTest::newRow("ISO-8859-2") << QByteArray("\xb9koda") << QStringLiteral("škoda");
    }
    void declaredLegacyEncodings() {
        QFETCH(QByteArray, title);
        QFETCH(QString, text);
        const QByteArray xml = QByteArray("<?xml version=\"1.0\" encoding=\"") + QTest::currentDataTag()
            + "\"?><rss version=\"2.0\"><channel><title>" + title + "</title></channel></rss>";
        const auto r = FeedParser::parse(xml, QUrl("https://e.com/f"), "UTF-8");
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, text);
    }
#endif
    void unknownDeclaredEncodingIsAnError() {
        const auto r = FeedParser::parse("<?xml version=\"1.0\" encoding=\"no-such\"?><rss><channel><title>T</title></channel></rss>",
                                         QUrl("https://e.com/f"));
        QVERIFY(!r.ok);
        QVERIFY(!r.error.isEmpty());
    }
    void oversizedDatesAreRejectedQuickly() {
        // A feed-controlled "date" must not drive the RFC 822 regex into heavy backtracking.
        QElapsedTimer t; t.start();
        QVERIFY(!FeedParser::parseDate("01 Jan 2020 10:00" + QString(200000, ' ') + "x(").isValid());
        QVERIFY(!FeedParser::parseDate(QString(50000, '1') + " Jan 2020 10:00 GMT").isValid());
        QVERIFY(t.elapsed() < 500);
        QVERIFY(FeedParser::parseDate("Mon, 01 Sep 2025 10:00:00 GMT (UTC)").isValid());
    }
    void jsonFeedAcceptsHttpVersionUrl() {
        const auto r = FeedParser::parse("{\"version\":\"http://jsonfeed.org/version/1\",\"title\":\"J\",\"items\":[]}", QUrl("https://e.com/f"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.feed.title, "J");
    }
};
QTEST_GUILESS_MAIN(tst_feedparser)
#include "tst_feedparser.moc"
