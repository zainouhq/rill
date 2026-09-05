#include <QtTest>
#include <QTemporaryDir>
#include <QNetworkAccessManager>
#include "FaviconFetcher.h"
#include "store/Store.h"
#include "../core/FakeHttpServer.h"

using namespace rill;

class tst_faviconfetcher : public QObject {
    Q_OBJECT
    QNetworkAccessManager nam;
private slots:
    void faviconUrlFromSite() {
        QCOMPARE(FaviconFetcher::faviconUrl("https://example.com/blog/"), QUrl("https://example.com/favicon.ico"));
        QCOMPARE(FaviconFetcher::faviconUrl("https://example.com"), QUrl("https://example.com/favicon.ico"));
        QVERIFY(!FaviconFetcher::faviconUrl("").isValid());
    }
    void fetchesAndStoresMissingIcons() {
        FakeHttpServer srv;
        const QByteArray png = QByteArray::fromHex("89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d49444154789c6360000002000154a24f5f0000000049454e44ae426082");
        srv.routeStatic("/favicon.ico", 200, png, {{"Content-Type", "image/png"}});
        QTemporaryDir cache;
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = srv.baseUrl() + "/feed"; f.title = "F"; f.siteUrl = srv.baseUrl() + "/"; const qint64 feed = s.upsertFeed(f);
        FeedRecord g; g.accountId = acc; g.url = "https://nosite/feed"; g.title = "G"; const qint64 noSite = s.upsertFeed(g);
        FaviconFetcher fetcher(s, &nam, cache.path());
        QSignalSpy spy(&fetcher, &FaviconFetcher::fetched);
        QSignalSpy state(&s, &Store::feedStateChanged);
        fetcher.fetchMissing(acc);
        QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 5000);
        QCOMPARE(spy[0][0].toLongLong(), feed);
        const QString path = spy[0][1].toString();
        QVERIFY(path.startsWith(cache.path()));
        QVERIFY(QFile::exists(path));
        QCOMPARE(s.feed(feed)->iconPath, path);
        QVERIFY(s.feed(noSite)->iconPath.isEmpty());
        QCOMPARE(state.count(), 1);
        fetcher.fetchMissing(acc);                                  // nothing left to fetch; no second request
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), 1);
    }
    void failureIsRememberedForTheProcess() {
        FakeHttpServer srv;
        QTemporaryDir cache;
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = srv.baseUrl() + "/feed"; f.title = "F"; f.siteUrl = srv.baseUrl() + "/"; s.upsertFeed(f);
        FaviconFetcher fetcher(s, &nam, cache.path());
        fetcher.fetchMissing(acc);
        QTRY_COMPARE_WITH_TIMEOUT(srv.requests.size(), 1, 5000);   // 404
        QTest::qWait(100);
        fetcher.fetchMissing(acc);
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), 1);
    }
};
QTEST_GUILESS_MAIN(tst_faviconfetcher)
#include "tst_faviconfetcher.moc"
