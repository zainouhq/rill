#ifdef __linux__
#include <sched.h>
#endif
#include <QtTest>
#include <QSslCertificate>
#include <QSslKey>
#include <QStandardPaths>
#include <QThread>
#include "FakeWebDav.h"
#include "sync/WebDavClient.h"

// The WebDAV client (RILL-58) against servers that are wrong, hostile or somebody else.

using namespace rill;
using Condition = ReadLaterTransport::Condition;
using Request = FakeWebDav::Request;
using Response = FakeWebDav::Response;

namespace {

Response answer(int status, const QByteArray& body = {}, const QHash<QString, QString>& headers = {}) {
    Response r;
    r.status = status;
    r.body = body;
    r.headers = headers;
    return r;
}
// A listing entry with whatever the test puts in.
QByteArray entry(const QByteArray& href, bool folder = false, const QByteArray& etag = "&quot;e&quot;") {
    return "<d:response><d:href>" + href + "</d:href><d:propstat><d:prop><d:getetag>" + etag + "</d:getetag><d:resourcetype>"
           + (folder ? "<d:collection/>" : "") + "</d:resourcetype></d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>";
}
QByteArray multistatus(const QByteArray& entries) {
    return "<?xml version=\"1.0\"?><d:multistatus xmlns:d=\"DAV:\">" + entries + "</d:multistatus>";
}

// Keeps this thread, and those it starts, on one processor while it exists. Linux only.
struct OneProcessor {
#ifdef Q_OS_LINUX
    OneProcessor() {
        known = sched_getaffinity(0, sizeof before, &before) == 0;
        cpu_set_t one;
        CPU_ZERO(&one);
        CPU_SET(sched_getcpu(), &one);
        if (known) sched_setaffinity(0, sizeof one, &one);
    }
    ~OneProcessor() { if (known) sched_setaffinity(0, sizeof before, &before); }
    cpu_set_t before;
    bool known = false;
#endif
};

#define ERROR(failure, expected) do { const SyncFailure f_ = (failure); \
    QVERIFY2(f_.error == expected, qPrintable(QStringLiteral("%1 (%2) %3").arg(int(f_.error)).arg(f_.status).arg(f_.message))); } while (false)

}

class tst_webdavclient : public QObject {
    Q_OBJECT
    QTemporaryDir m_tls;

    static WebDavClient client(const FakeWebDav& dav) { return WebDavClient(dav.endpoint(), dav.username, dav.password); }
    // A certificate for `name` signed by a made-up authority in `ca`.
    bool makeCertificate(const QString& name, const QString& subjectAltName) {
        const auto openssl = [&](const QStringList& args) {
            QProcess p;
            p.setWorkingDirectory(m_tls.path());
            p.start("openssl", args);
            return p.waitForFinished(20000) && p.exitCode() == 0;
        };
        if (!QFile::exists(m_tls.filePath("ca.crt"))
            && !openssl({"req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes", "-keyout", "ca.key", "-out", "ca.crt",
                         "-days", "2", "-subj", "/CN=Made-up authority"})) return false;
        QFile extensions(m_tls.filePath(name + ".ext"));
        if (!extensions.open(QIODevice::WriteOnly) || extensions.write("subjectAltName=" + subjectAltName.toUtf8()) < 0) return false;
        extensions.close();
        return openssl({"req", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes", "-keyout", name + ".key", "-out", name + ".csr", "-subj", "/CN=" + name})
            && openssl({"x509", "-req", "-in", name + ".csr", "-CA", "ca.crt", "-CAkey", "ca.key", "-CAcreateserial", "-out", name + ".crt",
                        "-days", "2", "-extfile", name + ".ext"});
    }
    QSslConfiguration serverTls(const QString& name) const {
        QSslConfiguration tls = QSslConfiguration::defaultConfiguration();
        QFile key(m_tls.filePath(name + ".key"));
        if (!key.open(QIODevice::ReadOnly)) return tls;
        tls.setLocalCertificateChain(QSslCertificate::fromPath(m_tls.filePath(name + ".crt")));
        tls.setPrivateKey(QSslKey(&key, QSsl::Ec));
        return tls;
    }

private slots:
    void addresses_data() {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("used");
        QTest::newRow("plain") << "https://cloud.example/remote.php/dav/files/me/Rill" << "https://cloud.example/remote.php/dav/files/me/Rill";
        QTest::newRow("slash and spaces around") << "  https://cloud.example/dav/ " << "https://cloud.example/dav";
        QTest::newRow("root") << "https://cloud.example" << "https://cloud.example";
        QTest::newRow("space and umlaut") << QString::fromUtf8("https://cloud.example/dav/Räder und mehr") << "https://cloud.example/dav/R%C3%A4der%20und%20mehr";
        QTest::newRow("encoded already") << "https://cloud.example/dav/a%20b%2Bc" << "https://cloud.example/dav/a%20b%2Bc";
        QTest::newRow("this machine") << "http://127.0.0.1:8080/dav" << "http://127.0.0.1:8080/dav";
        QTest::newRow("this machine by name") << "http://localhost/dav" << "http://localhost/dav";
        QTest::newRow("this machine, IPv6") << "http://[::1]:80/dav" << "http://[::1]/dav";
        QTest::newRow("no encryption") << "http://cloud.example/dav" << "";
        QTest::newRow("no encryption, in the local network") << "http://192.168.1.2/dav" << "";
        QTest::newRow("looks like this machine") << "http://127.0.0.1.example.org/dav" << "";
        QTest::newRow("localhost in front") << "http://localhost.example.org/dav" << "";
        QTest::newRow("credentials inside") << "https://me:secret@cloud.example/dav" << "";
        QTest::newRow("name inside") << "https://me@cloud.example/dav" << "";
        QTest::newRow("query") << "https://cloud.example/dav?token=1" << "";
        QTest::newRow("fragment") << "https://cloud.example/dav#a" << "";
        QTest::newRow("escaped slash") << "https://cloud.example/dav/a%2Fb" << "";
        QTest::newRow("escaped dots") << "https://cloud.example/dav/%2e%2e/b" << "https://cloud.example/b";
        QTest::newRow("a file") << "file:///home/me/dav" << "";
        QTest::newRow("nothing") << "" << "";
        QTest::newRow("words") << "my cloud" << "";
    }
    void addresses() {
        QFETCH(QString, typed);
        QFETCH(QString, used);
        SyncFailure why;
        const auto out = WebDavClient::normalizedEndpoint(typed, &why);
        QCOMPARE(out, used);
        QCOMPARE(bool(why), used.isEmpty());
        if (!used.isEmpty()) { QCOMPARE(WebDavClient::normalizedEndpoint(used), used); return; }
        QCOMPARE(why.error, SyncError::InvalidAddress);
        QVERIFY(!why.message.contains("secret"));
        // The client itself refuses too, whoever calls it.
        WebDavClient c(typed, "me", "pw");
        ERROR(c.probe().failure, SyncError::InvalidAddress);
        QCOMPARE(c.requests(), 0);
    }

    void credentialsThatCannotBeSent() {
        FakeWebDav dav;
        for (const auto& [user, password] : QList<std::pair<QString, QByteArray>>{{"", "x"}, {"a:b", "x"}, {"a\r\nX: 1", "x"}, {"a", ""}, {"a", "x\r\nX: 1"}, {"a", QByteArray("x\0y", 3)}}) {
            WebDavClient c(dav.endpoint(), user, password);
            ERROR(c.probe().failure, SyncError::InvalidAddress);
        }
        QVERIFY(dav.http.requests.isEmpty());
        // Outside ASCII they go as UTF-8, and only to the server asked for.
        ERROR(client(dav).probe().failure, SyncError::None);
        QCOMPARE(dav.http.requests.size(), 1);
        const auto headers = dav.http.requests.first().headers;
        QVERIFY(!headers.contains("cookie") && !headers.contains("referer"));
        QCOMPARE(headers.value("accept-encoding"), QStringLiteral("identity"));
        QVERIFY(headers.value("user-agent").startsWith("Rill/"));
    }

    void certificates_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("known");
        QTest::addColumn<bool>("accepted");
        QTest::newRow("from an authority nobody knows") << "good" << false << false;
        QTest::newRow("for another server") << "other" << true << false;
        QTest::newRow("right") << "good" << true << true;
    }
    void certificates() {
        QFETCH(QString, name);
        QFETCH(bool, known);
        QFETCH(bool, accepted);
        if (QStandardPaths::findExecutable("openssl").isEmpty()) QSKIP("Makes its certificates with openssl");
        QVERIFY(makeCertificate("good", "IP:127.0.0.1") && makeCertificate("other", "DNS:cloud.example"));
        const auto usual = QSslConfiguration::defaultConfiguration();
        const auto restore = qScopeGuard([&] { QSslConfiguration::setDefaultConfiguration(usual); });
        FakeWebDav dav(serverTls(name));
        auto trusting = usual;
        if (known) trusting.addCaCertificates(QSslCertificate::fromPath(m_tls.filePath("ca.crt")));
        QSslConfiguration::setDefaultConfiguration(trusting);
        QVERIFY(dav.endpoint().startsWith("https://"));
        auto c = client(dav);
        const auto probe = c.probe();
        const auto put = c.put("a.json", "x", {});
        const auto listing = c.list({});
        if (accepted) {
            ERROR(probe.failure, SyncError::None);
            ERROR(put.failure, SyncError::None);
            QCOMPARE(listing.entries.size(), 1);
            return;
        }
        for (const auto& f : {probe.failure, put.failure, listing.failure}) ERROR(f, SyncError::Tls);
        // Not one request, and so no password, left this side.
        QVERIFY(dav.http.requests.isEmpty());
        QCOMPARE(dav.nodes.size(), 1);
    }

    // The password goes to the address that was entered and nowhere else, whatever a server says.
    void redirectsAreNotFollowed_data() {
        QTest::addColumn<int>("status");
        for (int status : {300, 301, 302, 303, 305, 307, 308}) QTest::addRow("%d", status) << status;
    }
    void redirectsAreNotFollowed() {
        QFETCH(int, status);
        FakeWebDav dav, other;
        QString target = other.endpoint() + "/x";
        dav.before = [&](const Request&, const QString&) { return std::optional(answer(status, {}, {{"Location", target}})); };
        auto c = client(dav);
        const auto all = [&] {
            for (const auto& f : {c.list({}).failure, c.get("a.json", 100).failure, c.put("a.json", "x", {}).failure, c.remove("a.json"), c.makeFolder("devices")})
                ERROR(f, SyncError::Redirected);
        };
        all();
        const auto probe = c.probe();
        ERROR(probe.failure, SyncError::Redirected);
        QVERIFY(other.http.requests.isEmpty());
        // Not within the server either, except where probe() says so.
        target = FakeWebDav::kRoot + "/moved";
        all();
        for (const auto& r : dav.http.requests) QVERIFY(!r.path.contains("moved"));
    }

    void probeReturnsTheNewPathOnTheSameServer() {
        FakeWebDav dav, other;
        const QString elsewhere = dav.http.baseUrl() + "/old/place";
        QHash<QString, QString> moves{{"/old/place/", FakeWebDav::kRoot}};
        dav.before = [&](const Request& r, const QString&) -> std::optional<Response> {
            const auto to = moves.constFind(r.path);
            if (to == moves.cend()) return std::nullopt;
            return answer(301, {}, {{"Location", *to}});
        };
        const auto probe = [&] { WebDavClient c(elsewhere, dav.username, dav.password); return c.probe(); };
        auto p = probe();
        ERROR(p.failure, SyncError::None);
        QCOMPARE(p.endpoint, dav.endpoint());
        // Round in circles, to another server, to another port or scheme, to a file, into nothing.
        for (const QString& to : {QStringLiteral("/old/place/"), other.endpoint(), QStringLiteral("//evil.example/dav"), QStringLiteral("https://127.0.0.1/dav"),
                                  QStringLiteral("file:///etc/passwd"), QString(), QStringLiteral("http://user:pw@127.0.0.1/dav"), QStringLiteral("?x=1")}) {
            moves["/old/place/"] = to;
            p = probe();
            QVERIFY2(p.failure.error == SyncError::Redirected, qPrintable(to + ": " + p.failure.message));
        }
        moves = {{"/old/place/", "/b/"}, {"/b/", "/old/place/"}};
        dav.http.requests.clear();
        ERROR(probe().failure, SyncError::Redirected);
        QVERIFY(dav.http.requests.size() <= 5);
        QVERIFY(other.http.requests.isEmpty());
    }

    void whatIsNoWebDavFolder() {
        FakeWebDav dav;
        std::optional<Response> reply;
        dav.before = [&](const Request&, const QString&) { return reply; };
        const auto probe = [&](const Response& r) { reply = r; return client(dav).probe(); };
        ERROR(probe(answer(200, "<html>Welcome</html>")).failure, SyncError::NotWebDav);
        ERROR(probe(answer(207, "<html>Welcome</html>")).failure, SyncError::NotWebDav);
        ERROR(probe(answer(207)).failure, SyncError::NotWebDav);
        ERROR(probe(answer(405)).failure, SyncError::NotWebDav);
        ERROR(probe(answer(501)).failure, SyncError::NotWebDav);
        // A file where the folder should be.
        ERROR(probe(answer(207, multistatus(entry(FakeWebDav::kRoot.toUtf8())))).failure, SyncError::NotWebDav);
        reply.reset();
        dav.nodes.clear();
        const auto p = client(dav).probe();
        QVERIFY(!p.failure && p.missing);
    }

    void sizeLimits() {
        FakeWebDav dav;
        dav.put("a.json", QByteArray(1000, 'x'));
        auto c = client(dav);
        QCOMPARE(c.get("a.json", 1000).data.size(), 1000);
        ERROR(c.get("a.json", 999).failure, SyncError::TooLarge);
        // Announced: ended by the header alone, long before the file is through.
        dav.put("big.json", QByteArray(64 * 1024 * 1024, 'x'));
        ERROR(c.get("big.json", 1000).failure, SyncError::TooLarge);
        // Not announced, and without an end.
        dav.before = [](const Request&, const QString&) {
            auto r = answer(200, QByteArray(4096, 'x'));
            r.streamIntervalMs = 1;
            return std::optional(r);
        };
        ERROR(c.get("a.json", 100'000).failure, SyncError::TooLarge);
        dav.before = [](const Request&, const QString&) {
            auto r = answer(207, QByteArray(1024 * 1024, ' '));
            r.streamIntervalMs = 1;
            return std::optional(r);
        };
        ERROR(c.list({}).failure, SyncError::TooLarge);
        // The answer to a write is limited too.
        dav.before = [](const Request&, const QString&) { return std::optional(answer(201, QByteArray(1024 * 1024, 'x'))); };
        ERROR(c.put("a.json", "x", {}).failure, SyncError::TooLarge);
        ERROR(c.remove("a.json"), SyncError::TooLarge);
        // Compressed content is not asked for, and one sent all the same is not unpacked.
        dav.before = [](const Request&, const QString&) {
            return std::optional(answer(200, qCompress(QByteArray(10'000'000, 'x')).mid(4), {{"Content-Encoding", "deflate"}}));
        };
        const auto packed = c.get("a.json", 100'000);
        QVERIFY(!packed.failure);
        QCOMPARE(packed.data, qCompress(QByteArray(10'000'000, 'x')).mid(4));
        // An error page of any length is still the error it comes with.
        for (int status : {401, 429, 507}) {
            dav.before = [status](const Request&, const QString&) { return std::optional(answer(status, QByteArray(300 * 1024, 'x'), {{"Retry-After", "9"}})); };
            for (const auto& f : {c.put("a.json", "x", {}).failure, c.get("a.json", 1000).failure, c.remove("a.json")}) {
                ERROR(f, failureForStatus(status).error);
                QCOMPARE(f.retryAfter, 9);
            }
        }
    }

    void silenceAndDrip() {
        FakeWebDav dav;
        auto c = client(dav);
        c.setLimits({150, 400, 400});
        dav.http.holdResponses = true;
        QElapsedTimer clock;
        clock.start();
        ERROR(c.get("a.json", 1000).failure, SyncError::Timeout);
        ERROR(c.put("a.json", "x", {}).failure, SyncError::Timeout);
        QVERIFY(clock.elapsed() < 5000);
        // Always something, never everything: no silence, but there is a deadline.
        dav.http.holdResponses = false;
        dav.before = [](const Request&, const QString&) {
            auto r = answer(207, " ");
            r.streamIntervalMs = 20;
            return std::optional(r);
        };
        clock.start();
        ERROR(c.list({}).failure, SyncError::Timeout);
        ERROR(c.get("a.json", 100'000).failure, SyncError::Timeout);
        QVERIFY(clock.elapsed() >= 700 && clock.elapsed() < 5000);
    }

    void cutConnections() {
        FakeWebDav dav;
        dav.put("a.json", "0123456789");
        dav.after = [](const Request&, const QString&, Response& r) { r.cutAfter = 5; };
        auto c = client(dav);
        ERROR(c.get("a.json", 1000).failure, SyncError::Offline);      // half a file is no file
        ERROR(c.list({}).failure, SyncError::Offline);
        // The end comes later than the last byte.
        dav.after = [](const Request&, const QString&, Response& r) { r.cutAfter = 5; r.cutDelayMs = 100; };
        const auto half = c.get("a.json", 1000);
        ERROR(half.failure, SyncError::Offline);
        QVERIFY(half.data.isEmpty());
        ERROR(c.list({}).failure, SyncError::Offline);
        // Cut before the body began, too: an empty file is not what the server announced.
        dav.after = [](const Request&, const QString&, Response& r) { r.cutAfter = 0; r.cutDelayMs = 100; };
        ERROR(c.get("a.json", 1000).failure, SyncError::Offline);
        // Bytes and end arrive together, before the client reads: Qt then calls the reply complete. On one
        // processor the server here is always done before Qt's network thread, which inherits the choice.
        {
            [[maybe_unused]] OneProcessor pinned;
            dav.after = [](const Request&, const QString&, Response& r) { r.cutAfter = 5; };
            auto fresh = client(dav);
            for (int i = 0; i < 3; ++i) {
                ERROR(fresh.list({}).failure, SyncError::Offline);
                const auto file = fresh.get("a.json", 1000);
                ERROR(file.failure, SyncError::Offline);
                QVERIFY(file.data.isEmpty());
            }
        }
        dav.after = [](const Request&, const QString&, Response& r) { r.drop = true; };
        ERROR(c.get("a.json", 1000).failure, SyncError::Offline);
        ERROR(c.put("b.json", "x", {}).failure, SyncError::Offline);    // though it arrived
        QVERIFY(dav.nodes.contains("b.json"));
        WebDavClient nobody("http://127.0.0.1:9/dav", "me", "pw");
        ERROR(nobody.probe().failure, SyncError::Offline);
    }

    // The length counts only where it describes the body that was sent.
    void lengthsThatSayNothing() {
        FakeWebDav dav;
        dav.put("a.json", "0123456789");
        dav.put("empty.json", "");
        auto c = client(dav);
        QCOMPARE(c.get("a.json", 1000).data, QByteArray("0123456789"));
        const auto empty = c.get("empty.json", 1000);
        QVERIFY(!empty.failure);
        QVERIFY(!empty.missing && empty.data.isEmpty());
        const auto etag = c.get("a.json", 1000).etag;
        dav.before = [](const Request& q, const QString&) -> std::optional<Response> {
            Response r;
            r.status = q.method == "DELETE" ? 204 : 304;
            r.noLength = true;
            r.headers["Content-Length"] = "10";
            return r;
        };
        QVERIFY(c.get("a.json", 1000, etag).notModified);
        QVERIFY(!c.remove("a.json"));
        // Chunked: the chunks say where the body ends.
        dav.before = [](const Request&, const QString&) -> std::optional<Response> {
            Response r;
            r.noLength = true;
            r.headers["Transfer-Encoding"] = "chunked";
            r.headers["Content-Length"] = "10";
            r.body = "4\r\n0123\r\n0\r\n\r\n";
            return r;
        };
        const auto chunked = c.get("a.json", 1000);
        QVERIFY(!chunked.failure);
        QCOMPARE(chunked.data, QByteArray("0123"));
    }

    void cancelling() {
        FakeWebDav dav;
        const auto flag = std::make_shared<std::atomic_bool>(false);
        WebDavClient c(dav.endpoint(), dav.username, dav.password, flag);
        dav.http.holdResponses = true;
        QTimer::singleShot(50, this, [&] { *flag = true; });
        QElapsedTimer clock;
        clock.start();
        ERROR(c.get("a.json", 1000).failure, SyncError::Cancelled);
        QVERIFY(clock.elapsed() < 2000);
        const auto seen = dav.http.requests.size();
        ERROR(c.list({}).failure, SyncError::Cancelled);
        ERROR(c.put("a.json", "x", {}).failure, SyncError::Cancelled);
        ERROR(c.remove("a.json"), SyncError::Cancelled);
        QCoreApplication::processEvents();
        QCOMPARE(dav.http.requests.size(), seen);
    }

    void listingsInEveryShape_data() {
        QTest::addColumn<int>("hrefs");
        QTest::newRow("path") << int(FakeWebDav::Hrefs::Path);
        QTest::newRow("full address") << int(FakeWebDav::Hrefs::FullUrl);
        QTest::newRow("another host's name") << int(FakeWebDav::Hrefs::OtherHost);
        QTest::newRow("lower case escapes") << int(FakeWebDav::Hrefs::LowerCaseEscapes);
        QTest::newRow("everything escaped") << int(FakeWebDav::Hrefs::EscapeEverything);
    }
    void listingsInEveryShape() {
        QFETCH(int, hrefs);
        FakeWebDav dav;
        dav.hrefs = FakeWebDav::Hrefs(hrefs);
        dav.put("devices/dev-a/head.json", "x");
        dav.put("devices/dev-b/head.json", "y");
        auto c = client(dav);
        const auto devices = c.list("devices");
        QVERIFY(!devices.failure);
        auto names = devices.entries.keys();
        names.sort();
        QCOMPARE(names, (QStringList{"dev-a", "dev-b"}));
        QVERIFY(devices.entries.value("dev-a").folder);
        const auto files = c.list("devices/dev-a");
        QCOMPARE(files.entries.keys(), QStringList{"head.json"});
        QVERIFY(!files.entries.value("head.json").folder);
        QCOMPARE(files.entries.value("head.json").etag, QStringLiteral("\"v1\""));
        QCOMPARE(c.requests(), 2);
    }

    // Names that are not files directly in the folder are left out, however they are written.
    void namesFromOutsideAreIgnored() {
        FakeWebDav dav;
        const QByteArray root = FakeWebDav::kRoot.toUtf8();
        const QByteArrayList bad{root + "/../head.json", root + "/%2e%2e/head.json", root + "/a%2Fb.json", root + "/..", root + "/%2e%2e",
                                 root + "/sub/deep.json", "/etc/passwd", "/", "", root + "x/head.json", root + "/a%00b.json", root + "/.hidden",
                                 root + "/a%0d%0ab.json", root + "/a b.json", root + "/a%5Cb.json", root + "/" + QByteArray(300, 'a'),
                                 "javascript:alert(1)", "file:///etc/passwd", "http://[", root + "/%", root + "/\xd0\xb0.json"};
        QByteArray body = entry(root + "/", true) + entry(root + "/good.json");
        for (const auto& href : bad) body += entry(href);
        dav.before = [&](const Request&, const QString&) { return std::optional(answer(207, multistatus(body))); };
        const auto listing = client(dav).list({});
        QVERIFY2(!listing.failure, qPrintable(listing.failure.message));
        QCOMPARE(listing.entries.keys(), QStringList{"good.json"});
    }

    // An empty list means "the files are gone", so a broken one must never look like it.
    void brokenListingsAreFailures_data() {
        QTest::addColumn<QByteArray>("body");
        const QByteArray root = FakeWebDav::kRoot.toUtf8() + '/';
        const QByteArray whole = multistatus(entry(root, true) + entry(root + "a.json"));
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("cut") << whole.left(whole.size() - 20);
        QTest::newRow("cut after the first entry") << whole.left(whole.indexOf("</d:response>") + 13);
        QTest::newRow("not XML") << QByteArray("[1, 2]");
        QTest::newRow("another root") << QByteArray(whole).replace("multistatus", "list");
        QTest::newRow("another namespace") << QByteArray(whole).replace("DAV:", "urn:x");
        QTest::newRow("no entry for the folder") << multistatus(entry(root + "a.json"));
        QTest::newRow("no entry at all") << multistatus({});
        QTest::newRow("about another folder") << multistatus(entry("/dav/", true) + entry("/dav/a.json"));
        QTest::newRow("entities") << QByteArray(whole).replace("<d:multistatus", "<!DOCTYPE d [<!ENTITY a \"aaaa\"><!ENTITY b \"&a;&a;&a;\">]><d:multistatus");
        QTest::newRow("an outside entity") << QByteArray(whole).replace("<d:multistatus", "<!DOCTYPE d [<!ENTITY a SYSTEM \"file:///etc/passwd\">]><d:multistatus");
        QTest::newRow("two documents") << whole + whole;
        QTest::newRow("bytes that are no text") << QByteArray(whole).replace("a.json", "\xff\xfe\xfd");
        QByteArray many = entry(root, true);
        for (int i = 0; i <= WebDavClient::kMaxListingEntries; ++i) many += entry(root + QByteArray::number(i));
        QTest::newRow("too many entries") << multistatus(many);
        QTest::newRow("too deep") << multistatus(entry(root, true) + QByteArray("<d:x>").repeated(100'000));
    }
    void brokenListingsAreFailures() {
        QFETCH(QByteArray, body);
        FakeWebDav dav;
        dav.before = [&](const Request&, const QString&) { return std::optional(answer(207, body)); };
        const auto listing = client(dav).list({});
        QVERIFY2(listing.failure.error == SyncError::Malformed || listing.failure.error == SyncError::TooLarge, qPrintable(listing.failure.message));
        QVERIFY(listing.entries.isEmpty() && !listing.missing);
    }

    void etagsAreCheckedBeforeTheyAreSentBack() {
        FakeWebDav dav;
        const QByteArray root = FakeWebDav::kRoot.toUtf8() + '/';
        const QList<std::pair<QByteArray, QString>> cases{
            {"&quot;a-1&quot;", "\"a-1\""}, {"W/&quot;a&quot;", "W/\"a\""}, {" &quot;a&quot; ", "\"a\""}, {"a", ""}, {"&quot;a", ""}, {"&quot;", ""},
            {"", ""}, {"&quot;a&quot;b&quot;", ""}, {"&quot;a&#13;&#10;X: 1&quot;", ""}, {"&quot;\xc3\xa4&quot;", ""}, {"&quot;" + QByteArray(600, 'a') + "&quot;", ""}};
        for (const auto& [sent, kept] : cases) {
            dav.before = [&](const Request&, const QString&) { return std::optional(answer(207, multistatus(entry(root, true) + entry(root + "a.json", false, sent)))); };
            const auto listing = client(dav).list({});
            QVERIFY(listing.entries.contains("a.json"));
            QCOMPARE(listing.entries.value("a.json").etag, kept);
        }
        dav.before = {};
        dav.put("a.json", "x");
        dav.after = [](const Request&, const QString&, Response& r) { r.headers["ETag"] = "no quotes"; };
        QCOMPARE(client(dav).get("a.json", 100).etag, QString());
    }

    void everyStatusHasItsMeaning() {
        FakeWebDav dav;
        int status = 0;
        dav.before = [&](const Request&, const QString&) { return std::optional(answer(status, "some page with secrets", {{"Retry-After", "7"}})); };
        auto c = client(dav);
        const QHash<int, SyncError> expected{{400, SyncError::Refused}, {401, SyncError::Unauthorized}, {403, SyncError::Forbidden}, {405, SyncError::NotWebDav},
                                             {409, SyncError::MissingFolder}, {413, SyncError::StorageFull}, {418, SyncError::Refused}, {423, SyncError::Locked},
                                             {429, SyncError::Throttled}, {500, SyncError::Server}, {502, SyncError::Server}, {503, SyncError::Server},
                                             {504, SyncError::Server}, {507, SyncError::StorageFull}};
        for (auto it = expected.cbegin(); it != expected.cend(); ++it) {
            status = it.key();
            for (const auto& f : {c.list({}).failure, c.get("a.json", 100).failure, c.put("a.json", "x", {}).failure, c.remove("a.json")}) {
                ERROR(f, *it);
                QCOMPARE(f.status, status);
                QCOMPARE(f.retryAfter, 7);
                QVERIFY(!f.message.isEmpty() && !f.message.contains("secrets"));
            }
        }
        // A 404 is an answer about the file, not a failure.
        status = 404;
        QVERIFY(c.get("a.json", 100).missing && !c.get("a.json", 100).failure);
        QVERIFY(c.list({}).missing && !c.remove("a.json"));
        ERROR(c.put("a.json", "x", {}).failure, SyncError::MissingFolder);
        status = 412;
        QVERIFY(c.put("a.json", "x", {Condition::OnlyNew, {}}).conflict);
        // An answer that means nothing here is not taken for success.
        for (int odd : {202, 203, 205, 206, 226}) {
            status = odd;
            QVERIFY2(c.get("a.json", 100).failure, qPrintable(QString::number(odd)));
            QVERIFY2(c.put("a.json", "x", {}).failure, qPrintable(QString::number(odd)));
        }
        status = 304;
        QVERIFY(c.get("a.json", 100).failure);                       // to a request without a condition
        QVERIFY(c.get("a.json", 100, "\"v\"").notModified);
    }

    void retryAfterInEveryForm() {
        FakeWebDav dav;
        QString header;
        dav.before = [&](const Request&, const QString&) { return std::optional(answer(503, {}, {{"Retry-After", header}})); };
        auto c = client(dav);
        const auto seconds = [&](const QString& h) { header = h; return c.get("a.json", 100).failure.retryAfter; };
        QCOMPARE(seconds("120"), 120);
        QCOMPARE(seconds("-5"), 0);
        QCOMPARE(seconds("99999999999"), 86400);                     // a day at most
        QCOMPARE(seconds("soon"), 0);
        const auto in = QDateTime::currentDateTimeUtc().addSecs(90);
        const auto parsed = seconds(QLocale::c().toString(in, "ddd, dd MMM yyyy hh:mm:ss") + " GMT");
        QVERIFY2(parsed >= 85 && parsed <= 90, qPrintable(QString::number(parsed)));
        QCOMPARE(seconds("Tue, 01 Jan 2019 00:00:00 GMT"), 0);
    }
};

QTEST_GUILESS_MAIN(tst_webdavclient)
#include "tst_webdavclient.moc"
