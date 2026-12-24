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
        QCOMPARE(doc.folders.size(), 2);
        QCOMPARE(doc.folders[0].title, "Tech");
        QCOMPARE(doc.folders[0].feeds.size(), 1);
        QCOMPARE(doc.folders[0].feeds[0].title, "Ars");
        QCOMPARE(doc.folders[0].children.size(), 1);
        QCOMPARE(doc.folders[0].children[0].title, "Deep");
        QCOMPARE(doc.folders[0].children[0].feeds[0].xmlUrl, "https://nested.example/feed");
        QCOMPARE(doc.folders[1].title, "Empty folder");
        QVERIFY(doc.folders[1].feeds.isEmpty());
    }
    void roundTripKeepsBranchesAndLiteralSlashes() {
        const QByteArray input = "<opml><body>"
            "<outline text='A / B'><outline text='Shared'><outline text='Leaf'>"
            "<outline xmlUrl='https://one.example/rss'/></outline></outline></outline>"
            "<outline text='Other'><outline text='Shared'><outline text='Leaf'>"
            "<outline xmlUrl='https://two.example/rss'/></outline></outline></outline>"
            "</body></opml>";
        OpmlDocument doc, again;
        QVERIFY(Opml::parse(input, doc));
        QVERIFY(Opml::parse(Opml::write(doc), again));
        QCOMPARE(again.folders.size(), 2);
        QCOMPARE(again.folders[0].title, "A / B");
        QCOMPARE(again.folders[1].title, "Other");
        for (const auto& root : again.folders) {
            QCOMPARE(root.children.size(), 1);
            QCOMPARE(root.children.first().title, "Shared");
            QCOMPARE(root.children.first().children.size(), 1);
            const auto& leaf = root.children.first().children.first();
            QCOMPARE(leaf.title, "Leaf");
            QCOMPARE(leaf.feeds.size(), 1);
            QCOMPARE(leaf.feeds.first().xmlUrl, root.title == "Other" ? "https://two.example/rss" : "https://one.example/rss");
        }
    }
#ifndef Q_OS_WIN
    void legacyEncoding() {
        OpmlDocument doc;
        QString error;
        QVERIFY2(Opml::parse("<?xml version=\"1.0\" encoding=\"koi8-r\"?><opml version=\"2.0\"><head><title>"
                             "\xf0\xd2\xc9\xd7\xc5\xd4</title></head><body/></opml>", doc, &error), qPrintable(error));
        QCOMPARE(doc.title, QStringLiteral("Привет"));
    }
#endif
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
        QCOMPARE(again.folders[0].children[0].title, "Deep");
        QCOMPARE(again.folders[0].children[0].feeds[0].xmlUrl, "https://nested.example/feed");
    }
    void outlineVariantsAndIntermediateFolders() {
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
        QCOMPARE(titles, QStringList({"A", "Only folders", "Empty"}));
        QCOMPARE(doc.folders[0].feeds[0].xmlUrl, "https://bs.example/");
        const auto& b = doc.folders[0].children.first();
        QCOMPARE(b.title, "B");
        QVERIFY(b.feeds.isEmpty());
        QCOMPARE(b.children.first().title, "C");
        QCOMPARE(b.children.first().feeds[0].xmlUrl, "https://deep.example/");
        QCOMPARE(doc.folders[1].children.first().feeds[0].xmlUrl, "https://f.example/");
    }
    void flattensNestedPathsForFlatCategories() {
        OpmlDocument doc; QString err;
        QVERIFY2(Opml::parse(fixture(), doc, &err), qPrintable(err));
        const auto entries = Opml::entries(doc);
        QCOMPARE(entries.size(), 3);
        QCOMPARE(entries[0].feed.xmlUrl, "https://loose.example/rss");
        QVERIFY(entries[0].path.isEmpty());
        QCOMPARE(entries[1].path, QStringList{"Tech"});
        QCOMPARE(entries[2].path, (QStringList{"Tech", "Deep"}));
        QCOMPARE(entries[2].feed.title, "Nested feed");
        QCOMPARE(Opml::categoryName({}), QString());
        QCOMPARE(Opml::categoryName({"Tech"}), "Tech");
        QCOMPARE(Opml::categoryName({"Tech", "Deep"}), "Tech › Deep");
        // A literal slash in one folder's name stays distinct from nesting.
        QVERIFY(Opml::categoryName({"A / B"}) != Opml::categoryName({"A", "B"}));
        // Untitled levels add nothing; an untitled folder alone is the root.
        QCOMPARE(Opml::categoryName({"  ", "News ", ""}), "News");
        QCOMPARE(Opml::categoryName({" "}), QString());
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
