#include <QtTest>
#include <QFile>
#include "parse/Opml.h"

using namespace rill;

class tst_opml : public QObject {
    Q_OBJECT
    QByteArray fixture() {
        QFile f(QStringLiteral(RILL_FIXTURES_DIR "/opml/nested.opml"));
        f.open(QIODevice::ReadOnly);
        return f.readAll();
    }
private slots:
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
