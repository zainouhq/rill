#include <QtTest>
#include <QFile>
#include "parse/Opml.h"

using namespace rill;

class tst_opml : public QObject {
    Q_OBJECT
    QByteArray fixture() {
        QFile f(QStringLiteral(RILL_FIXTURES_DIR "/opml/nested.opml"));
        if (!f.open(QIODevice::ReadOnly)) qFatal("cannot open fixture %s", qPrintable(f.fileName()));
        return f.readAll();
    }
private slots:
    void rejectsTrailingGarbageAndExcessiveDepth() {
        OpmlDocument doc; QString error;
        QVERIFY(!Opml::parse("<opml><body/></opml><opml/>", doc, &error));
        const auto deep = "<opml><body>" + QByteArray("<outline>").repeated(256)
                        + QByteArray("</outline>").repeated(256) + "</body></opml>";
        QVERIFY(!Opml::parse(deep, doc, &error));
    }
    void parsesNested() {
        OpmlDocument doc; QString err;
        QVERIFY2(Opml::parse(fixture(), doc, &err), qPrintable(err));
        QCOMPARE(doc.title, "My subscriptions");
        QCOMPARE(doc.rootFeeds.size(), 1);
        QCOMPARE(doc.rootFeeds[0].xmlUrl, "https://loose.example/rss");
        QCOMPARE(doc.rootFeeds[0].htmlUrl, "https://loose.example/");
        QCOMPARE(doc.folders.size(), 3);
        QCOMPARE(doc.folders[0].title, "Tech");
        QCOMPARE(doc.folders[0].feeds.size(), 1);
        QCOMPARE(doc.folders[0].feeds[0].title, "Ars");
        QCOMPARE(doc.folders[1].title, "Tech / Deep");
        QCOMPARE(doc.folders[1].feeds[0].xmlUrl, "https://nested.example/feed");
        QCOMPARE(doc.folders[2].title, "Empty folder");
        QVERIFY(doc.folders[2].feeds.isEmpty());
    }
    void rejectsNonOpml() {
        OpmlDocument doc; QString err;
        QVERIFY(!Opml::parse("<rss/>", doc, &err));
        QVERIFY(!err.isEmpty());
    }
    void roundTrips() {
        OpmlDocument doc; QString err;
        QVERIFY(Opml::parse(fixture(), doc, &err));
        const QByteArray out = Opml::write(doc);
        QVERIFY(out.contains("<opml version=\"2.0\">"));
        OpmlDocument again;
        QVERIFY2(Opml::parse(out, again, &err), qPrintable(err));
        QCOMPARE(again.title, doc.title);
        QCOMPARE(again.rootFeeds.size(), doc.rootFeeds.size());
        QCOMPARE(again.folders.size(), doc.folders.size());
        QCOMPARE(again.folders[1].title, "Tech / Deep");
        QCOMPARE(again.folders[1].feeds[0].xmlUrl, "https://nested.example/feed");
    }
    void outlineVariantsAndFlattening() {
        // xmlurl in any case, url= on rss/atom outlines, and folders nested deeper than Rill's one
        // level: an outline holding only folders is a path prefix, not an empty folder.
        const QByteArray in = "<?xml version='1.0'?><opml version='1.0'><head><title>t</title></head><body>"
            "<outline text='A'><outline text='B'><outline text='C'><outline text='deep' xmlUrl='https://deep.example/'/></outline></outline>"
            "<outline text='b-sibling' xmlUrl='https://bs.example/'/></outline>"
            "<outline text='lower' xmlurl='https://lower.example/' HTMLURL='https://lower.example/home'/>"
            "<outline text='urlattr' type='RSS' url='https://urlattr.example/'/>"
            "<outline text='Only folders'><outline text='Inner'><outline text='f' xmlUrl='https://f.example/'/></outline></outline>"
            "<outline text='Empty'/>"
            "</body></opml>";
        OpmlDocument doc; QString err;
        QVERIFY2(Opml::parse(in, doc, &err), qPrintable(err));
        QCOMPARE(doc.rootFeeds.size(), 2);
        QCOMPARE(doc.rootFeeds[0].xmlUrl, "https://lower.example/");
        QCOMPARE(doc.rootFeeds[0].htmlUrl, "https://lower.example/home");
        QCOMPARE(doc.rootFeeds[1].xmlUrl, "https://urlattr.example/");
        QStringList titles;
        for (const auto& f : doc.folders) titles << f.title;
        QCOMPARE(titles, QStringList({"A", "A / B / C", "Only folders / Inner", "Empty"}));
        QCOMPARE(doc.folders[0].feeds[0].xmlUrl, "https://bs.example/");
        QCOMPARE(doc.folders[1].feeds[0].xmlUrl, "https://deep.example/");
        QCOMPARE(doc.folders[2].feeds[0].xmlUrl, "https://f.example/");
    }
    void escapesAttributes() {
        OpmlDocument doc;
        doc.rootFeeds.append({"A & B \"quoted\"", "https://x/?a=1&b=2", ""});
        const QByteArray out = Opml::write(doc);
        QVERIFY(out.contains("A &amp; B &quot;quoted&quot;"));
        QVERIFY(out.contains("a=1&amp;b=2"));
    }
};
QTEST_GUILESS_MAIN(tst_opml)
#include "tst_opml.moc"
