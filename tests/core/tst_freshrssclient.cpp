#include <QtTest>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include "sources/FreshRssClient.h"
#include "FakeGReaderServer.h"

using namespace rill;

// Answers every request with `head`, then writes `chunk` every `everyMs` for as long as the connection stays
// open (an empty chunk closes it instead): the slow drips and endless bodies FakeHttpServer can't produce.
class DripServer : public QObject {
public:
    DripServer(const QByteArray& head, const QByteArray& chunk, int everyMs) {
        if (!m_server.listen(QHostAddress::LocalHost, 0)) qFatal("DripServer: listen failed");
        connect(&m_server, &QTcpServer::newConnection, this, [this, head, chunk] {
            while (QTcpSocket* s = m_server.nextPendingConnection()) {
                connect(s, &QTcpSocket::readyRead, s, [this, s, head, chunk] {
                    s->readAll();
                    if (m_open.contains(s)) return;
                    s->write(head);
                    if (chunk.isEmpty()) s->disconnectFromHost(); else m_open << s;
                });
            }
        });
        connect(&m_timer, &QTimer::timeout, this, [this, chunk] { for (const auto& s : std::as_const(m_open)) if (s) s->write(chunk); });
        m_timer.start(everyMs);
    }
    QString baseUrl() const { return QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort()); }
private:
    QTcpServer m_server;
    QTimer m_timer;
    QList<QPointer<QTcpSocket>> m_open;
};

static QStringList g_logged;
static QtMessageHandler g_previousHandler = nullptr;
static void captureFreshRssLog(QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
    if (ctx.category && QByteArrayView(ctx.category) == "rill.freshrss") g_logged << msg;
    if (g_previousHandler) g_previousHandler(type, ctx, msg);
}

class tst_freshrssclient : public QObject {
    Q_OBJECT
    QNetworkAccessManager nam;
    static FakeGReaderServer::Item item(const QString& hex, const QString& title, qint64 published, bool read = false, bool star = false) {
        FakeGReaderServer::Item it; it.longId = "tag:google.com,2005:reader/item/" + hex; it.title = title; it.url = "https://site/" + title;
        it.author = "A"; it.content = "<p>" + title + "</p>"; it.feedStreamId = "feed/https://site/feed"; it.published = published; it.read = read; it.starred = star; return it;
    }
private slots:
    void emptyLoginTokenFails() {
        FakeGReaderServer srv;
        srv.validToken = "  ";
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl());
        std::optional<Result<QString>> r;
        c.login("me@example.com", "secret", [&](Result<QString> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
    }
    void numericItemIdsAndContinuation() {
        FakeGReaderServer srv;
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        srv.overridePath = "/reader/api/0/stream/contents/user/-/state/com.google/reading-list";
        srv.overrideBody = R"({"items":[{"id":42,"origin":{"streamId":"feed/1"}}],"continuation":42})";
        std::optional<Result<GReaderContents>> r;
        c.streamContents("user/-/state/com.google/reading-list", 0, 500, {}, [&](Result<GReaderContents> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(r->ok);
        QCOMPARE(r->value.items.size(), 1);
        QCOMPARE(r->value.items.first().id, FreshRssClient::longItemId("42"));
        QCOMPARE(r->value.continuation, "42");
    }
    void longIdsKeepTheirStoredCase() {
        FakeGReaderServer srv;
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        const QString stream = "user/-/state/com.google/reading-list";
        const QString id = "tag:google.com,2005:reader/item/00000000000000AF";
        srv.overridePath = "/reader/api/0/stream/contents/" + stream;
        srv.overrideBody = R"({"items":[{"id":"tag:google.com,2005:reader/item/00000000000000AF","origin":{"streamId":"feed/1"}}]})";
        std::optional<Result<GReaderContents>> page;
        c.streamContents(stream, 0, 500, {}, [&](Result<GReaderContents> x) { page = x; });
        QTRY_VERIFY(page.has_value());
        QVERIFY(page->ok);
        QCOMPARE(page->value.items.size(), 1);
        QCOMPARE(page->value.items.first().id, id);

        srv.overridePath = "/reader/api/0/stream/items/ids";
        srv.overrideBody = R"({"itemRefs":[{"id":"tag:google.com,2005:reader/item/00000000000000AF"}]})";
        std::optional<Result<GReaderIds>> refs;
        c.streamItemIds(stream, {}, 500, {}, [&](Result<GReaderIds> x) { refs = x; });
        QTRY_VERIFY(refs.has_value());
        QVERIFY(refs->ok);
        QCOMPARE(refs->value.ids, QStringList{id});
    }
    void invalidContinuationCannotEndStateSync() {
        FakeGReaderServer srv;
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        srv.overridePath = "/reader/api/0/stream/items/ids";
        srv.overrideBody = R"({"itemRefs":[],"continuation":{}})";
        std::optional<Result<GReaderIds>> r;
        c.streamItemIds("user/-/state/com.google/reading-list", {}, 500, {}, [&](Result<GReaderIds> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
    }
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
    void invalidServerAddressFailsBeforeLogin() {
        FreshRssClient c(&nam);
        for (const auto* address : {"https://", "ftp://example.com", "https://example.com/?q=test", "https://example.com/#feed"}) {
            c.setEndpoint(address);
            QVERIFY(c.endpoint().isEmpty());
            std::optional<Result<QString>> r;
            c.login("me", "password", [&](Result<QString> x) { r = x; });
            QTRY_VERIFY(r.has_value());
            QVERIFY(!r->ok);
        }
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
        std::optional<Result<GReaderIds>> unread;
        c.streamItemIds("user/-/state/com.google/reading-list", "user/-/state/com.google/read", 10000, QString(), [&](Result<GReaderIds> x) { unread = x; });
        QTRY_VERIFY(unread.has_value());
        // Newest (highest published) first.
        QCOMPARE(unread->value.ids, (QStringList{"tag:google.com,2005:reader/item/0000000000000003", "tag:google.com,2005:reader/item/0000000000000001"}));
        QVERIFY(unread->value.continuation.isEmpty());
        std::optional<Result<GReaderIds>> starred;
        c.streamItemIds("user/-/state/com.google/starred", QString(), 10000, QString(), [&](Result<GReaderIds> x) { starred = x; });
        QTRY_VERIFY(starred.has_value());
        QCOMPARE(starred->value.ids, (QStringList{"tag:google.com,2005:reader/item/0000000000000002"}));
        std::optional<Result<QList<GReaderItem>>> contents;
        c.itemContents(unread->value.ids + starred->value.ids, [&](Result<QList<GReaderItem>> x) { contents = x; });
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
    void serverErrorIsNetworkError() {
        FakeGReaderServer srv;
        srv.overridePath = "/reader/api/0/subscription/list";
        srv.overrideStatus = 500;
        srv.overrideBody = "boom";
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
        QCOMPARE(r->error, "network: http 500");                  // transient: retried without counting an attempt
        QVERIFY(srv.overrideBody.isEmpty());                              // the one-shot override fully resets
    }
    void errorPrefixes_data() {
        QTest::addColumn<int>("status");
        QTest::addColumn<QString>("prefix");
        QTest::newRow("400") << 400 << "http 400: ";
        QTest::newRow("404") << 404 << "http 404: ";
        QTest::newRow("401") << 401 << "auth: ";
        QTest::newRow("403") << 403 << "auth: ";
        QTest::newRow("429") << 429 << "network: ";
        QTest::newRow("502") << 502 << "network: ";
        QTest::newRow("503") << 503 << "network: ";
    }
    void errorPrefixes() {
        QFETCH(int, status);
        QFETCH(QString, prefix);
        FakeGReaderServer srv;
        srv.overridePath = "/reader/api/0/subscription/list";
        srv.overrideStatus = status;
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
        QVERIFY2(r->error.startsWith(prefix), qPrintable(r->error));
    }
    void noResponseIsNetworkError() {
        FreshRssClient c(&nam); c.setEndpoint("http://127.0.0.1:1"); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
        QVERIFY2(r->error.startsWith("network: "), qPrintable(r->error));
        // A body cut short (the connection drops before Content-Length) is transient too, not a parse failure.
        DripServer cut("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 500\r\n\r\n{\"subscr", QByteArray(), 1000);
        c.setEndpoint(cut.baseUrl());
        std::optional<Result<QList<GReaderSubscription>>> t;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { t = x; });
        QTRY_VERIFY(t.has_value());
        QVERIFY(!t->ok);
        QVERIFY2(t->error.startsWith("network: "), qPrintable(t->error));
    }
    void diagnosticsExcludeResponseContent() {
        FakeGReaderServer srv;
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        const auto errorFor = [&](int status, const QByteArray& body) {
            srv.overridePath = "/reader/api/0/subscription/list"; srv.overrideStatus = status; srv.overrideBody = body;
            std::optional<Result<QList<GReaderSubscription>>> r;
            c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
            if (!QTest::qWaitFor([&] { return r.has_value(); }, 5000)) return QStringLiteral("timed out");
            return r->error;
        };
        for (const auto status : {400, 401, 403, 404, 429, 500}) {
            const auto error = errorFor(status, "SYNTHETIC_RESPONSE_MARKER");
            QVERIFY(error.contains(QString::number(status)));
            QVERIFY(!error.contains("SYNTHETIC_RESPONSE_MARKER"));
        }
    }
    void idsPageWithContinuation() {
        FakeGReaderServer srv;
        for (int i = 1; i <= 5; ++i) srv.items << item(QString("%1").arg(i, 16, 16, QChar('0')), QString("n%1").arg(i), i);
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        QStringList ids;
        QString continuation;
        int pages = 0;
        do {
            std::optional<Result<GReaderIds>> r;
            c.streamItemIds("user/-/state/com.google/reading-list", "user/-/state/com.google/read", 2, continuation, [&](Result<GReaderIds> x) { r = x; });
            QTRY_VERIFY(r.has_value());
            QVERIFY2(r->ok, qPrintable(r->error));
            ids << r->value.ids;
            continuation = r->value.continuation;
        } while (!continuation.isEmpty() && ++pages < 10);
        QCOMPARE(pages, 2);                                               // three requests: 2 + 2 + 1
        QStringList expected;
        for (int i = 5; i >= 1; --i) expected << "tag:google.com,2005:reader/item/" + QString("%1").arg(i, 16, 16, QChar('0'));
        QCOMPARE(ids, expected);
        QVERIFY(srv.requests().last().query.contains("c=2"));
    }
    void formAndQueryValuesAreFullyEscaped() {
        // PHP reads '+' as a space and decodes any %XX: both must reach FreshRSS literally.
        const QString label = "C++ & Go%20x=1";
        const QString stream = "user/-/label/" + label;
        FakeGReaderServer srv;
        auto tagged = item("0000000000000001", "one", 100); tagged.labels << label;
        srv.items << tagged << item("0000000000000002", "two", 200);
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<GReaderIds>> ids;
        c.streamItemIds(stream, QString(), 100, QString(), [&](Result<GReaderIds> x) { ids = x; });
        QTRY_VERIFY(ids.has_value());
        QCOMPARE(ids->value.ids, QStringList{"tag:google.com,2005:reader/item/0000000000000001"});
        QVERIFY2(srv.requests().last().query.startsWith("s=user%2F-%2Flabel%2FC%2B%2B%20%26%20Go%2520x%3D1&"), qPrintable(srv.requests().last().query));
        std::optional<Result<Unit>> m;
        c.markAllAsRead(stream, 1700000000, [&](Result<Unit> x) { m = x; });
        QTRY_VERIFY(m.has_value());
        QVERIFY2(m->ok, qPrintable(m->error));
        QCOMPARE(srv.markAllCalls, QList<QString>{stream + "|1700000000000000"});
        QCOMPARE(srv.requests().last().body, "s=user%2F-%2Flabel%2FC%2B%2B%20%26%20Go%2520x%3D1&ts=1700000000000000&T=WRITETOKEN");
        std::optional<Result<Unit>> e;
        c.editTag({"tag:google.com,2005:reader/item/0000000000000002"}, stream, QString(), [&](Result<Unit> x) { e = x; });
        QTRY_VERIFY(e.has_value());
        QVERIFY2(e->ok, qPrintable(e->error));
        QCOMPARE(srv.editCalls, QList<QString>{"add:" + stream + "|tag:google.com,2005:reader/item/0000000000000002"});
    }
    void loginEncodesCredentialsOnce() {
        FakeGReaderServer srv;
        srv.email = "me+tag@example.com"; srv.password = "p@ss+w rd%41&=x";
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl());
        std::optional<Result<QString>> r;
        c.login(srv.email, srv.password, [&](Result<QString> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY2(r->ok, qPrintable(r->error));
        QCOMPARE(srv.requests().last().body, "Email=me%2Btag%40example.com&Passwd=p%40ss%2Bw%20rd%2541%26%3Dx");
    }
    void loginWithoutTokenIsBadResponse() {
        FakeHttpServer portal;
        portal.routeStatic("/api/greader.php/accounts/ClientLogin", 200, "<html><body>Sign in to the Wi-Fi</body></html>");
        FreshRssClient c(&nam); c.setEndpoint(portal.baseUrl()); c.setAuthToken("PREVIOUS");
        std::optional<Result<QString>> r;
        c.login("me@example.com", "secret", [&](Result<QString> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
        QVERIFY2(r->error.startsWith("bad response: "), qPrintable(r->error));
        QCOMPARE(c.authToken(), "PREVIOUS");
    }
    void unfollowedRedirectsAndNonOkBodiesFailEdits() {
        FakeGReaderServer srv;
        srv.items << item("0000000000000001", "one", 100);
        FakeHttpServer elsewhere;
        const QString otherOrigin = QString(elsewhere.baseUrl()).replace("127.0.0.1", "localhost");
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        const auto edit = [&](int status, const QHash<QString, QString>& headers, const QByteArray& body) {
            srv.overridePath = "/reader/api/0/edit-tag"; srv.overrideStatus = status; srv.overrideHeaders = headers; srv.overrideBody = body;
            std::optional<Result<Unit>> r;
            c.editTag({"tag:google.com,2005:reader/item/0000000000000001"}, "user/-/state/com.google/read", QString(), [&](Result<Unit> x) { r = x; });
            if (!QTest::qWaitFor([&] { return r.has_value(); }, 5000)) return QStringLiteral("timed out");
            return r->ok ? QStringLiteral("ok") : r->error;
        };
        for (const auto& [status, location] : QList<QPair<int, QString>>{{302, {}}, {300, {}}, {301, "ftp://elsewhere/x"},
                                                                         {302, otherOrigin + "/api/greader.php/reader/api/0/edit-tag"}}) {
            const QString error = edit(status, location.isEmpty() ? QHash<QString, QString>{} : QHash<QString, QString>{{"Location", location}}, "<html>moved</html>");
            QVERIFY2(error.startsWith("network: ") && error.contains("redirect"), qPrintable(QString::number(status) + " " + location + " -> " + error));
        }
        QVERIFY(elsewhere.requests.isEmpty());
        // A 200 that isn't FreshRSS saying "OK" (a captive portal's page, say) is not a success either.
        const QString portal = edit(200, {}, "<html><body>Sign in to the Wi-Fi</body></html>");
        QVERIFY2(portal.startsWith("bad response: "), qPrintable(portal));
        QVERIFY(!portal.contains("Wi-Fi"));
        QCOMPARE(edit(200, {}, "OK\n"), "ok");                              // FreshRSS's own reply, newline and all
    }
    void writeTokenMustLookLikeOne() {
        FakeGReaderServer srv;
        srv.overridePath = "/reader/api/0/token";
        srv.overrideBody = "<html>\n<body>Sign in to the Wi-Fi</body>\n</html>";
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<Unit>> r;
        c.markAllAsRead("user/-/state/com.google/reading-list", 1700000000, [&](Result<Unit> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
        QVERIFY2(r->error.startsWith("bad response: "), qPrintable(r->error));
        QVERIFY(srv.markAllCalls.isEmpty());
        QVERIFY(std::none_of(srv.requests().begin(), srv.requests().end(), [](const auto& q) { return q.path.endsWith("mark-all-as-read"); }));
    }
    void sameHostHttpsUpgradeIsFollowed() {
        // http -> https on the same host is followed (the fake speaks plain http, so the TLS handshake then
        // fails), where any other cross-origin redirect is refused outright.
        FakeGReaderServer srv;
        srv.overridePath = "/reader/api/0/subscription/list"; srv.overrideStatus = 301;
        srv.overrideHeaders = {{"Location", QString(srv.baseUrl()).replace("http://", "https://") + "/api/greader.php/reader/api/0/subscription/list?output=json"}};
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        c.setLimits(1500, 1 << 20);                                          // the handshake may just stall
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY_WITH_TIMEOUT(r.has_value(), 10000);
        QVERIFY(!r->ok);
        QVERIFY2(r->error.startsWith("network: ") && !r->error.contains("not followed"), qPrintable(r->error));
    }
    void redirectsStayOnTheEndpointsOrigin() {
        // Cross-origin: neither the Authorization header nor a re-POSTed password may reach the other host.
        FakeHttpServer elsewhere;
        elsewhere.routeStatic("/api/greader.php/reader/api/0/subscription/list", 200, "{\"subscriptions\":[]}");
        elsewhere.routeStatic("/api/greader.php/accounts/ClientLogin", 200, "Auth=STOLEN\n");
        const QString otherOrigin = QString(elsewhere.baseUrl()).replace("127.0.0.1", "localhost");
        FakeGReaderServer srv;
        srv.overridePath = "/reader/api/0/subscription/list"; srv.overrideStatus = 302;
        srv.overrideHeaders = {{"Location", otherOrigin + "/api/greader.php/reader/api/0/subscription/list?output=json"}};
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
        QVERIFY2(r->error.startsWith("network: ") && r->error.contains("redirect") && !r->error.contains("localhost"), qPrintable(r->error));
        FakeHttpServer loginOrigin;
        loginOrigin.route("/api/greader.php/accounts/ClientLogin", [&](const FakeHttpServer::Request&) {
            FakeHttpServer::Response res; res.status = 307; res.headers["Location"] = otherOrigin + "/api/greader.php/accounts/ClientLogin"; return res; });
        FreshRssClient lc(&nam); lc.setEndpoint(loginOrigin.baseUrl());
        std::optional<Result<QString>> l;
        lc.login("me@example.com", "secret", [&](Result<QString> x) { l = x; });
        QTRY_VERIFY(l.has_value());
        QVERIFY(!l->ok);
        QVERIFY2(l->error.startsWith("network: "), qPrintable(l->error));
        QVERIFY(elsewhere.requests.isEmpty());
        // Same origin: followed, credentials intact.
        srv.overridePath = "/reader/api/0/subscription/list"; srv.overrideStatus = 302;
        srv.overrideHeaders = {{"Location", srv.baseUrl() + "/api/greader.php/reader/api/0/subscription/list?output=json"}};
        std::optional<Result<QList<GReaderSubscription>>> same;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { same = x; });
        QTRY_VERIFY(same.has_value());
        QVERIFY2(same->ok, qPrintable(same->error));
        QCOMPARE(srv.requests().last().headers.value("authorization"), "GoogleLogin auth=AUTHTOKEN");
    }
    void signInTimeout() {
        FakeHttpServer server;
        server.holdResponses = true;
        std::optional<Result<QString>> reply;
        FreshRssClient client(&nam);
        client.setEndpoint(server.baseUrl());
        client.setLimits(150, 1024);
        client.login("reader", "secret", [&](auto result) { reply = result; });
        QTRY_VERIFY(reply.has_value());
        QCOMPARE(server.held.size(), 1);
        QVERIFY(!reply->ok && client.timedOut());
    }
    void slowDripHitsTheDeadline() {
        // A byte every 50 ms never trips the 20 s inactivity timeout; only the hard deadline ends it.
        DripServer drip("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 1000000\r\n\r\n{", " ", 50);
        FreshRssClient c(&nam); c.setEndpoint(drip.baseUrl()); c.setAuthToken("AUTHTOKEN");
        c.setLimits(800, 50 << 20);
        QElapsedTimer clock; clock.start();
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY_WITH_TIMEOUT(r.has_value(), 5000);
        QVERIFY(!r->ok);
        QVERIFY2(r->error.startsWith("network: "), qPrintable(r->error));
        QVERIFY(clock.elapsed() >= 700);
    }
    void oversizedBodiesAreCut() {
        // Declared up front ...
        FakeGReaderServer srv;
        srv.overridePath = "/reader/api/0/subscription/list";
        srv.overrideBody = "{\"subscriptions\":[]}" + QByteArray(4096, ' ');
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        c.setLimits(60000, 1024);
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
        QVERIFY2(r->error.startsWith("network: "), qPrintable(r->error));
        // ... or streamed without end.
        DripServer endless("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n{", QByteArray(4096, ' '), 5);
        c.setEndpoint(endless.baseUrl());
        c.setLimits(60000, 64 * 1024);
        std::optional<Result<QList<GReaderSubscription>>> e;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { e = x; });
        QTRY_VERIFY_WITH_TIMEOUT(e.has_value(), 5000);
        QVERIFY(!e->ok);
        QVERIFY2(e->error.startsWith("network: "), qPrintable(e->error));
    }
    void failuresAreLoggedWithoutSecrets() {
        FakeGReaderServer srv;
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("SECRET-TOKEN");
        g_logged.clear();
        g_previousHandler = qInstallMessageHandler(captureFreshRssLog);
        const auto restore = qScopeGuard([] { qInstallMessageHandler(g_previousHandler); g_previousHandler = nullptr; });
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        std::optional<Result<QString>> l;
        c.login("me@example.com", "hunter2", [&](Result<QString> x) { l = x; });
        QTRY_VERIFY(l.has_value());
        QCOMPARE(g_logged.size(), 2);
        QVERIFY2(g_logged[0].startsWith("GET /reader/api/0/subscription/list failed: 401 auth: "), qPrintable(g_logged[0]));
        QVERIFY2(g_logged[1].startsWith("POST /accounts/ClientLogin failed: 401 auth: "), qPrintable(g_logged[1]));
        for (const auto& line : std::as_const(g_logged))
            QVERIFY2(!line.contains("SECRET-TOKEN") && !line.contains("hunter2") && !line.contains("output=json"), qPrintable(line));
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
