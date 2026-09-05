#include <QtTest>
#include <QNetworkAccessManager>
#include "sources/FreshRssClient.h"
#include "FakeGReaderServer.h"

using namespace rill;

class tst_freshrssclient : public QObject {
    Q_OBJECT
    QNetworkAccessManager nam;
    static FakeGReaderServer::Item item(const QString& hex, const QString& title, qint64 published, bool read = false, bool star = false) {
        FakeGReaderServer::Item it; it.longId = "tag:google.com,2005:reader/item/" + hex; it.title = title; it.url = "https://site/" + title;
        it.author = "A"; it.content = "<p>" + title + "</p>"; it.feedStreamId = "feed/https://site/feed"; it.published = published; it.read = read; it.starred = star; return it;
    }
private slots:
    void idConversion() {
        QCOMPARE(FreshRssClient::longItemId("12345"), "tag:google.com,2005:reader/item/0000000000003039");
        QCOMPARE(FreshRssClient::longItemId("tag:google.com,2005:reader/item/0000000000003039"), "tag:google.com,2005:reader/item/0000000000003039");
        QCOMPARE(FreshRssClient::shortItemId("tag:google.com,2005:reader/item/0000000000003039"), "12345");
    }
    void setEndpointNormalises() {
        FreshRssClient c(&nam);
        c.setEndpoint("rss.example.com/");
        QCOMPARE(c.endpoint(), "https://rss.example.com");
        c.setEndpoint("https://rss.example.com/api/greader.php");
        QCOMPARE(c.endpoint(), "https://rss.example.com");
        c.setEndpoint("rss.example.com/api/greader.php/");
        QCOMPARE(c.endpoint(), "https://rss.example.com");
        c.setEndpoint("http://rss.example.com");
        QCOMPARE(c.endpoint(), "http://rss.example.com");   // an explicit scheme is left alone
        c.setEndpoint("freshrss.example.com:8080");
        QCOMPARE(c.endpoint(), "https://freshrss.example.com:8080");   // host:port is not a scheme
    }
    void loginStoresTokenAndRejectsBadPassword() {
        FakeGReaderServer srv;
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl());
        std::optional<Result<QString>> r;
        c.login("me@example.com", "secret", [&](Result<QString> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY2(r->ok, qPrintable(r->error));
        QCOMPARE(r->value, "AUTHTOKEN");
        QCOMPARE(c.authToken(), "AUTHTOKEN");
        std::optional<Result<QString>> bad;
        c.login("me@example.com", "wrong", [&](Result<QString> x) { bad = x; });
        QTRY_VERIFY(bad.has_value());
        QVERIFY(!bad->ok);
        QVERIFY(bad->error.startsWith("auth:"));
    }
    void subscriptionsParse() {
        FakeGReaderServer srv;
        srv.subscriptions << FakeGReaderServer::Subscription{"feed/https://site/feed", "Site", "https://site/feed", "https://site/", {{"user/-/label/News", "News"}}};
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(r->ok);
        QCOMPARE(r->value.size(), 1);
        QCOMPARE(r->value[0].id, "feed/https://site/feed");
        QCOMPARE(r->value[0].categories[0].second, "News");
        QCOMPARE(srv.requests()[0].headers.value("authorization"), "GoogleLogin auth=AUTHTOKEN");
    }
    void unauthorizedIsAuthError() {
        FakeGReaderServer srv;
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("STALE");
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
        QVERIFY(r->error.startsWith("auth:"));
    }
    void idsAndContents() {
        FakeGReaderServer srv;
        srv.items << item("0000000000000001", "one", 100) << item("0000000000000002", "two", 200, true, true) << item("0000000000000003", "three", 300);
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<QStringList>> unread;
        c.streamItemIds("user/-/state/com.google/reading-list", "user/-/state/com.google/read", 10000, [&](Result<QStringList> x) { unread = x; });
        QTRY_VERIFY(unread.has_value());
        // Newest (highest published) first.
        QCOMPARE(unread->value, (QStringList{"tag:google.com,2005:reader/item/0000000000000003", "tag:google.com,2005:reader/item/0000000000000001"}));
        std::optional<Result<QStringList>> starred;
        c.streamItemIds("user/-/state/com.google/starred", QString(), 10000, [&](Result<QStringList> x) { starred = x; });
        QTRY_VERIFY(starred.has_value());
        QCOMPARE(starred->value, (QStringList{"tag:google.com,2005:reader/item/0000000000000002"}));
        std::optional<Result<QList<GReaderItem>>> contents;
        c.itemContents(unread->value + starred->value, [&](Result<QList<GReaderItem>> x) { contents = x; });
        QTRY_VERIFY(contents.has_value());
        QCOMPARE(contents->value.size(), 3);
        const auto& two = contents->value[2];
        QCOMPARE(two.title, "two"); QCOMPARE(two.url, "https://site/two"); QCOMPARE(two.feedStreamId, "feed/https://site/feed");
        QVERIFY(two.categories.contains("user/-/state/com.google/read")); QVERIFY(two.categories.contains("user/-/state/com.google/starred"));
        QCOMPARE(two.published, 200);
    }
    void streamContentsSinceAndBatches() {
        FakeGReaderServer srv;
        for (int i = 1; i <= 250; ++i) srv.items << item(QString("%1").arg(i, 16, 16, QChar('0')), QString("n%1").arg(i), i);
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<GReaderContents>> r;
        c.streamContents("user/-/state/com.google/reading-list", 200, 500, QString(), [&](Result<GReaderContents> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QCOMPARE(r->value.items.size(), 51);
        QStringList ids; for (int i = 1; i <= 250; ++i) ids << ("tag:google.com,2005:reader/item/" + QString("%1").arg(i, 16, 16, QChar('0')));
        std::optional<Result<QList<GReaderItem>>> all;
        const int before = srv.requests().size();
        c.itemContents(ids, [&](Result<QList<GReaderItem>> x) { all = x; });
        QTRY_VERIFY_WITH_TIMEOUT(all.has_value(), 10000);
        QCOMPARE(all->value.size(), 250);
        QCOMPARE(srv.requests().size() - before, 3);                     // 100 + 100 + 50
    }
    void streamContentsPagesWithContinuation() {
        FakeGReaderServer srv;
        for (int i = 1; i <= 7; ++i) srv.items << item(QString("%1").arg(i, 16, 16, QChar('0')), QString("n%1").arg(i), i);
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        QStringList titles;
        QString continuation;
        int pages = 0;
        for (; pages < 10; ++pages) {
            std::optional<Result<GReaderContents>> r;
            c.streamContents("user/-/state/com.google/reading-list", 0, 3, continuation, [&](Result<GReaderContents> x) { r = x; });
            QTRY_VERIFY(r.has_value());
            QVERIFY2(r->ok, qPrintable(r->error));
            for (const auto& it : r->value.items) titles << it.title;
            continuation = r->value.continuation;
            if (continuation.isEmpty()) { ++pages; break; }
        }
        QCOMPARE(pages, 3);                                              // initial page + two continuations
        QCOMPARE(titles, (QStringList{"n7", "n6", "n5", "n4", "n3", "n2", "n1"}));   // newest first, no duplicates
        QVERIFY(continuation.isEmpty());
    }
    void malformedJsonIsAnError() {
        FakeGReaderServer srv;
        srv.overridePath = "/reader/api/0/subscription/list";
        srv.overrideBody = "<html>not json</html>";
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
        QVERIFY2(r->error.startsWith("bad response"), qPrintable(r->error));
    }
    void serverErrorIsHttpError() {
        FakeGReaderServer srv;
        srv.overridePath = "/reader/api/0/subscription/list";
        srv.overrideStatus = 500;
        srv.overrideBody = "boom";
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
        QVERIFY2(r->error.startsWith("http 500:"), qPrintable(r->error));
    }
    void editTagRefreshesWriteTokenOnce() {
        FakeGReaderServer srv;
        srv.items << item("0000000000000001", "one", 100);
        srv.rejectWriteTokenOnce = true;
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<Unit>> r;
        c.editTag({"tag:google.com,2005:reader/item/0000000000000001"}, "user/-/state/com.google/read", QString(), [&](Result<Unit> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY2(r->ok, qPrintable(r->error));
        QCOMPARE(srv.tokenCalls, 2);
        QCOMPARE(srv.editCalls.size(), 1);
        QVERIFY(srv.items[0].read);
        std::optional<Result<Unit>> m;
        c.markAllAsRead("feed/https://site/feed", 1700000000, [&](Result<Unit> x) { m = x; });
        QTRY_VERIFY(m.has_value());
        QVERIFY(m->ok);
        QCOMPARE(srv.markAllCalls, (QList<QString>{"feed/https://site/feed|1700000000000000"}));
        QCOMPARE(srv.tokenCalls, 2);                                      // cached write token reused
    }
};
QTEST_GUILESS_MAIN(tst_freshrssclient)
#include "tst_freshrssclient.moc"
