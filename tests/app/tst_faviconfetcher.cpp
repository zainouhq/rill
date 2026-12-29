#include "../AccountFixture.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDataStream>
#include <QImage>
#include <QPainter>
#include <QPdfWriter>
#include <QSqlQuery>
#include <QtTest>
#include <QTemporaryDir>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTcpServer>
#include <QTcpSocket>
#include <memory>
#include <vector>
#include "FaviconFetcher.h"
#include "store/Store.h"
#include "../core/FakeHttpServer.h"

using namespace rill;

static const QByteArray kPng = QByteArray::fromHex("89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000b49444154789c6360000200000500017a5eab3f0000000049454e44ae426082");
// Another picture of one pixel, in another format.
static const QByteArray kBmp = QByteArray::fromHex("424d3a0000000000000036000000280000000100000001000000010018000000000004000000130b0000130b000000000000000000005a3cdc00");

// A raw HTTP peer for what FakeHttpServer cannot do: it sends `head`, then `chunk` every
// `intervalMs` until the client hangs up.
class StreamServer : public QObject {
public:
    StreamServer(const QByteArray& head, const QByteArray& chunk, int intervalMs) {
        m_server.listen(QHostAddress::LocalHost, 0);
        connect(&m_server, &QTcpServer::newConnection, this, [this, head, chunk, intervalMs] {
            while (QTcpSocket* s = m_server.nextPendingConnection()) {
                connect(s, &QTcpSocket::disconnected, this, [this] { ++closed; });
                connect(s, &QTcpSocket::readyRead, this, [s, head, chunk, intervalMs] {
                    s->readAll();
                    if (s->property("seen").toBool()) return;
                    s->setProperty("seen", true);
                    s->write(head);
                    auto* t = new QTimer(s);
                    connect(t, &QTimer::timeout, s, [s, chunk] { if (s->state() == QAbstractSocket::ConnectedState) s->write(chunk); });
                    t->start(intervalMs);
                });
            }
        });
    }
    QString baseUrl() const { return QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort()); }
    int closed = 0;

private:
    QTcpServer m_server;
};

static const QByteArray kStreamHead = "HTTP/1.1 200 OK\r\nContent-Type: image/x-icon\r\nConnection: close\r\n\r\n";

// Where the fetcher saves `siteUrl`'s icon in `cacheDir`. A directory there makes the save fail
// while the cache itself stays writable, as on a full disk; it also blocks writes for root in CI.
static QString iconPath(const QString& cacheDir, const QString& siteUrl) {
    const auto key = QCryptographicHash::hash(FaviconFetcher::faviconUrl(siteUrl).toEncoded(), QCryptographicHash::Sha256).toHex();
    return cacheDir + "/" + QString::fromLatin1(key) + ".ico";
}

// Records the messages logged while it exists.
class LogCapture {
public:
    LogCapture() { s_messages.clear(); s_previous = qInstallMessageHandler(handle); }
    ~LogCapture() { qInstallMessageHandler(s_previous); }
    int count(QtMsgType type, const QString& text) const {
        int n = 0;
        for (const auto& [t, m] : s_messages) n += t == type && m.contains(text);
        return n;
    }

private:
    static void handle(QtMsgType type, const QMessageLogContext& context, const QString& message) {
        s_messages.append({type, message});
        s_previous(type, context, message);
    }
    static inline QList<std::pair<QtMsgType, QString>> s_messages;
    static inline QtMessageHandler s_previous = nullptr;
};

// Sends requests for www.youtube.com to a local server.
class YouTubeAt : public QNetworkAccessManager {
public:
    explicit YouTubeAt(const FakeHttpServer& server) : m_server(server.baseUrl()) {}

protected:
    QNetworkReply* createRequest(Operation op, const QNetworkRequest& request, QIODevice* data) override {
        QNetworkRequest local(request);
        QUrl url = request.url();
        if (url.host() == "www.youtube.com") {
            url.setScheme(m_server.scheme()); url.setHost(m_server.host()); url.setPort(m_server.port());
            local.setUrl(url);
        }
        return QNetworkAccessManager::createRequest(op, local, data);
    }

private:
    QUrl m_server;
};

class tst_faviconfetcher : public QObject {
    Q_OBJECT
    QNetworkAccessManager nam;

    struct Fixture {
        Store store;
        qint64 account = 0, feed = 0;
        explicit Fixture(const QString& siteUrl, const QString& db = ":memory:") {
            store.open(db);
            AccountRecord a; a.kind = "local"; a.name = "L"; account = store.addAccount(a);
            FeedRecord f; f.accountId = account; f.url = "https://example.com/feed"; f.title = "F"; f.siteUrl = siteUrl;
            feed = store.upsertFeed(f);
        }
        qint64 addFeed(const QString& siteUrl) {
            FeedRecord f; f.accountId = account; f.url = siteUrl + "/feed"; f.title = "G"; f.siteUrl = siteUrl;
            return store.upsertFeed(f);
        }
    };

private slots:
    // A download that a test leaves running must not finish in a later one, which counts its own.
    void cleanup() { qDeleteAll(nam.findChildren<QNetworkReply*>()); }

    void iconDuringImport_data() {
        QTest::addColumn<bool>("commit");
        QTest::addColumn<bool>("changeSite");
        QTest::newRow("commit") << true << false;
        QTest::newRow("rollback") << false << true;
        QTest::newRow("site changed") << true << true;
    }

    void iconDuringImport() {
        QFETCH(bool, commit);
        QFETCH(bool, changeSite);
        FakeHttpServer site, replacement;
        site.routeStatic("/favicon.ico", 200, kPng);
        replacement.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir dir;
        Fixture f(site.baseUrl(), dir.filePath("library.db"));
        FaviconFetcher fetcher(f.store, &nam, dir.filePath("icons"));
        QSignalSpy network(&nam, &QNetworkAccessManager::finished);
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        auto feed = *f.store.feed(f.feed);
        feed.siteUrl = replacement.baseUrl();
        auto release = std::make_shared<QSemaphore>();
        QString result;
        bool finished = false;
        fetcher.fetchMissing(f.account);
        f.store.publishImport(this, [] { return true; }, [=](Store& writer) {
            if (changeSite && !writer.updateFeed(feed)) return QString("update failed");
            if (!release->tryAcquire(1, 5000)) return QString("timeout");
            return commit ? QString() : QString("rollback");
        }, [&](QString error) { result = error; finished = true; });
        QTRY_COMPARE(network.size(), 1);
        QVERIFY(f.store.publishingImport());
        QCOMPARE(saved.size(), 0);
        release->release();
        QTRY_VERIFY(finished);
        QCOMPARE(result, commit ? QString() : QString("rollback"));
        if (changeSite && commit) {
            QVERIFY(f.store.feed(f.feed)->iconPath.isEmpty());
            QCOMPARE(saved.size(), 0);
            fetcher.fetchMissing(f.account);
            QTRY_COMPARE(saved.size(), 1);
            QCOMPARE(replacement.requests.size(), 1);
        }
        QCOMPARE(saved.size(), 1);
        QVERIFY(QFileInfo::exists(f.store.feed(f.feed)->iconPath));
        fetcher.fetchMissing(f.account);
        QCOMPARE(site.requests.size(), 1);
    }

    void redirectedFailureLogsOnlyStatus() {
        FakeHttpServer site;
        site.routeStatic("/favicon.ico", 302, {}, {{"Location", "/missing?demo=synthetic"}});
        QTemporaryDir cache;
        Fixture f(site.baseUrl());
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy finished(&nam, &QNetworkAccessManager::finished);
        QTest::ignoreMessage(QtInfoMsg, "favicon request failed, HTTP status 404");
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE(finished.size(), 2);                     // the icon and the page
    }
    void redirectedInvalidImageHidesPath() {
        FakeHttpServer site;
        site.routeStatic("/favicon.ico", 302, {}, {{"Location", "/private-token/icon"}});
        site.routeStatic("/private-token/icon", 200, "not an image");
        QTemporaryDir cache;
        Fixture f(site.baseUrl());
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy finished(&nam, &QNetworkAccessManager::finished);
        QTest::ignoreMessage(QtInfoMsg, "favicon is not an image");
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE(finished.size(), 2);                     // the icon and the page
    }
    void correctedSiteRetriesAfterFailure() {
        FakeHttpServer oldSite, newSite;
        newSite.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir cache;
        Fixture f(oldSite.baseUrl());
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy finished(&nam, &QNetworkAccessManager::finished);
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE(finished.size(), 2);                     // the icon and the page
        QCOMPARE(saved.size(), 0);
        auto feed = *f.store.feed(f.feed);
        feed.siteUrl = newSite.baseUrl();
        QVERIFY(f.store.updateFeed(feed));
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 1500);
        QCOMPARE(newSite.requests.size(), 1);
    }
    void refetchesIconAfterCacheWasCleared() {
        FakeHttpServer srv;
        srv.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir cache;
        Fixture f(srv.baseUrl());
        auto feed = *f.store.feed(f.feed);
        feed.iconPath = cache.filePath("missing.ico");
        f.store.updateFeedState(feed);
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy spy(&fetcher, &FaviconFetcher::fetched);
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(spy.size(), 1, 1500);
        QVERIFY(QFile::exists(f.store.feed(f.feed)->iconPath));
    }
    // A sync that changes a feed's website drops its icon with the same write. The new site's icon follows, if it has one.
    void changedSiteReplacesItsIcon_data() {
        QTest::addColumn<bool>("hasIcon");
        QTest::addColumn<bool>("hasSite");
        QTest::newRow("new icon") << true << true;
        QTest::newRow("no icon") << false << true;
        QTest::newRow("no website") << false << false;
    }
    void changedSiteReplacesItsIcon() {
        QFETCH(bool, hasIcon);
        QFETCH(bool, hasSite);
        FakeHttpServer before, after;
        before.routeStatic("/favicon.ico", 200, kPng);
        if (hasIcon) after.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir cache;
        Fixture f(before.baseUrl());
        const qint64 neighbor = f.addFeed(before.baseUrl());
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 2, 5000);
        const auto requests = before.requests.size();
        const QString old = iconPath(cache.path(), before.baseUrl());
        QCOMPARE(f.store.feed(f.feed)->iconPath, old);

        // Other changes keep the icon and download nothing.
        auto feed = *f.store.feed(f.feed);
        feed.title = "Renamed";
        f.store.upsertFeed(feed);
        fetcher.fetchMissing(f.account);
        QTest::qWait(100);
        QCOMPARE(f.store.feed(f.feed)->iconPath, old);
        QCOMPARE(before.requests.size(), requests);

        feed.siteUrl = hasSite ? after.baseUrl() : QString();
        f.store.upsertFeed(feed);
        QVERIFY(f.store.feed(f.feed)->iconPath.isEmpty());
        QCOMPARE(f.store.feed(neighbor)->iconPath, old);
        fetcher.fetchMissing(f.account);
        if (hasIcon) QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 3, 5000);
        else QTest::qWait(300);
        const QString now = hasIcon ? iconPath(cache.path(), after.baseUrl()) : QString();
        QCOMPARE(f.store.feed(f.feed)->iconPath, now);
        const auto found = after.requests.size();
        fetcher.fetchMissing(f.account);
        QTest::qWait(100);
        QCOMPARE(f.store.feed(f.feed)->iconPath, now);
        QCOMPARE(after.requests.size(), found);
        QCOMPARE(before.requests.size(), requests);
    }
    void independentLibrariesDoNotOverwriteIcons() {
        FakeHttpServer first, second;
        first.routeStatic("/favicon.ico", 200, kPng);
        second.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir cache;
        Fixture a(first.baseUrl()), b(second.baseUrl());
        QCOMPARE(a.feed, b.feed);
        FaviconFetcher one(a.store, &nam, cache.path()), two(b.store, &nam, cache.path());
        QSignalSpy savedA(&one, &FaviconFetcher::fetched), savedB(&two, &FaviconFetcher::fetched);
        one.fetchMissing(a.account);
        two.fetchMissing(b.account);
        QTRY_COMPARE(savedA.size(), 1);
        QTRY_COMPARE(savedB.size(), 1);
        const auto pathA = a.store.feed(a.feed)->iconPath;
        const auto pathB = b.store.feed(b.feed)->iconPath;
        QVERIFY(QFile::exists(pathA));
        QVERIFY(QFile::exists(pathB));
        QVERIFY(pathA != pathB);
    }
    void faviconUrlFromSite() {
        QCOMPARE(FaviconFetcher::faviconUrl("https://example.com/blog/"), QUrl("https://example.com/favicon.ico"));
        QCOMPARE(FaviconFetcher::faviconUrl("https://example.com"), QUrl("https://example.com/favicon.ico"));
        QCOMPARE(FaviconFetcher::faviconUrl("http://example.com:8080/x"), QUrl("http://example.com:8080/favicon.ico"));
        QVERIFY(!FaviconFetcher::faviconUrl("").isValid());
        // Feed metadata is untrusted: only web sites are asked for an icon.
        QVERIFY(FaviconFetcher::faviconUrl("file://host/etc/").isEmpty());
        QVERIFY(FaviconFetcher::faviconUrl("ftp://example.com/").isEmpty());
        QVERIFY(FaviconFetcher::faviconUrl("smb://example.com/share").isEmpty());
    }
    void fetchesAndStoresMissingIcons() {
        FakeHttpServer srv;
        srv.routeStatic("/favicon.ico", 200, kPng, {{"Content-Type", "image/png"}});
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
        QFile saved(path);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(saved.readAll(), kPng);
        QCOMPARE(s.feed(feed)->iconPath, path);
        QVERIFY(s.feed(noSite)->iconPath.isEmpty());
        QCOMPARE(state.count(), 1);
        fetcher.fetchMissing(acc);                                  // nothing left to fetch; no second request
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), 1);
    }
    // A large import must not start every search at once: the ones waiting would time out.
    void searchesAFewSitesAtATime() {
        std::vector<std::unique_ptr<FakeHttpServer>> sites;
        QTemporaryDir cache;
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        for (int i = 0; i < 20; ++i) {
            auto& site = *sites.emplace_back(std::make_unique<FakeHttpServer>());
            site.holdResponses = true;
            if (i % 2) site.routeStatic("/favicon.ico", 200, kPng);       // the others have no icon and still make room
            FeedRecord f; f.accountId = acc; f.url = site.baseUrl() + "/feed"; f.title = "F"; f.siteUrl = site.baseUrl() + "/"; s.upsertFeed(f);
        }
        FaviconFetcher fetcher(s, &nam, cache.path());
        QSignalSpy spy(&fetcher, &FaviconFetcher::fetched);
        fetcher.fetchMissing(acc);
        const auto started = [&] { return std::count_if(sites.cbegin(), sites.cend(), [](const auto& site) { return !site->requests.isEmpty(); }); };
        QTRY_COMPARE(started(), 6);
        QTest::qWait(200);
        QCOMPARE(started(), 6);
        fetcher.fetchMissing(acc);                                          // a second check does not add the waiting ones again
        for (auto& site : sites) {
            site->holdResponses = false;
            for (const auto& answer : std::exchange(site->held, {})) answer();
        }
        QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 10, 10000);
        QTRY_COMPARE(started(), 20);
        QTest::qWait(100);
        for (const auto& site : sites) QVERIFY(site->requests.size() <= 2);
    }
    // Removing an account ends the searches still waiting for it, and the next ones get their turn.
    void removedFeedsAreNotSearched() {
        std::vector<std::unique_ptr<FakeHttpServer>> sites;
        QTemporaryDir cache;
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 removed = rill::AccountFixture::insert(s, a);
        a.kind = "local"; a.name = "L"; const qint64 kept = s.addAccount(a);
        for (int i = 0; i < 12; ++i) {
            auto& site = *sites.emplace_back(std::make_unique<FakeHttpServer>());
            site.holdResponses = true;
            site.routeStatic("/favicon.ico", 200, kPng);
            FeedRecord f; f.accountId = i < 10 ? removed : kept; f.url = site.baseUrl() + "/feed"; f.title = "F"; f.siteUrl = site.baseUrl() + "/"; s.upsertFeed(f);
        }
        FaviconFetcher fetcher(s, &nam, cache.path());
        QSignalSpy spy(&fetcher, &FaviconFetcher::fetched);
        fetcher.fetchMissing(removed);
        fetcher.fetchMissing(kept);
        const auto asked = [&] { return std::count_if(sites.cbegin(), sites.cbegin() + 10, [](const auto& site) { return !site->requests.isEmpty(); }); };
        QTRY_COMPARE(asked(), 6);
        QVERIFY(s.removeAccount(removed));
        for (auto& site : sites) {
            site->holdResponses = false;
            for (const auto& answer : std::exchange(site->held, {})) answer();
        }
        QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 2, 10000);
        QTest::qWait(100);
        QCOMPARE(asked(), 6);
    }
    void failureIsRememberedForTheProcess() {
        FakeHttpServer srv;
        QTemporaryDir cache;
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = srv.baseUrl() + "/feed"; f.title = "F"; f.siteUrl = srv.baseUrl() + "/"; s.upsertFeed(f);
        FaviconFetcher fetcher(s, &nam, cache.path());
        fetcher.fetchMissing(acc);
        QTRY_COMPARE_WITH_TIMEOUT(srv.requests.size(), 2, 5000);   // the icon and the page, both 404
        QTest::qWait(100);
        fetcher.fetchMissing(acc);
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), 2);
    }
    // A soft 404 (or anything else that does not decode as an image) is not saved, so the next
    // run asks again instead of showing a broken icon for good.
    void rejectsResponsesThatAreNotImages_data() {
        QTest::addColumn<QString>("type");
        QTest::addColumn<QByteArray>("body");
        const QByteArray page = "<!doctype html><html><body><h1>Page not found</h1><p>Try the home page.</p></body></html>";
        QTest::newRow("soft 404") << "text/html" << page;
        QTest::newRow("mislabelled") << "image/png" << page;
        QTest::newRow("truncated png") << "image/png" << kPng.left(40);
        QTest::newRow("svg") << "image/x-icon" << QByteArray("<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16'><rect width='16' height='16'/></svg>");
        QImage huge(4096, 1, QImage::Format_Mono);
        huge.fill(0);
        QByteArray png;
        QBuffer buffer(&png);
        QVERIFY(buffer.open(QIODevice::WriteOnly) && huge.save(&buffer, "PNG"));
        QTest::newRow("huge dimensions") << "image/png" << png;
        // One directory entry that says 16 by 16, for the same picture.
        QByteArray ico;
        QDataStream out(&ico, QIODevice::WriteOnly);
        out.setByteOrder(QDataStream::LittleEndian);
        out << quint16(0) << quint16(1) << quint16(1) << quint8(16) << quint8(16) << quint8(0) << quint8(0)
            << quint16(1) << quint16(32) << quint32(png.size()) << quint32(22);
        QTest::newRow("huge picture in an ico") << "image/x-icon" << ico + png;
        QByteArray pdf;
        QBuffer document(&pdf);
        QVERIFY(document.open(QIODevice::WriteOnly));
        {
            QPdfWriter writer(&document);
            QPainter(&writer).drawRect(0, 0, 100, 100);
        }
        QTest::newRow("pdf") << "image/x-icon" << pdf;
    }
    void rejectsResponsesThatAreNotImages() {
        QFETCH(QString, type);
        QFETCH(QByteArray, body);
        FakeHttpServer srv;
        srv.routeStatic("/favicon.ico", 200, body, {{"Content-Type", type}});
        QTemporaryDir cache;
        Fixture fx(srv.baseUrl() + "/");
        FaviconFetcher fetcher(fx.store, &nam, cache.path());
        QSignalSpy spy(&fetcher, &FaviconFetcher::fetched);
        fetcher.fetchMissing(fx.account);
        QTRY_COMPARE_WITH_TIMEOUT(srv.requests.size(), 2, 5000);     // then the page, which names none
        QTest::qWait(300);
        QCOMPARE(spy.count(), 0);
        QVERIFY(fx.store.feed(fx.feed)->iconPath.isEmpty());
        QVERIFY(QDir(cache.path()).isEmpty());
    }
    // A failed save stays missing without retrying by itself; the next normal check
    // downloads again, saves once and then has nothing left to fetch. A cache directory that
    // cannot be written is found before anything is downloaded.
    void cacheWriteFailureCanRetry_data() {
        QTest::addColumn<bool>("blockDirectory");
        QTest::newRow("directory") << true;
        QTest::newRow("icon file") << false;
    }
    void cacheWriteFailureCanRetry() {
        QFETCH(bool, blockDirectory);
        FakeHttpServer srv;
        srv.routeStatic("/favicon.ico", 200, kPng, {{"Content-Type", "image/png"}});
        QTemporaryDir cache;
        Fixture fx(srv.baseUrl() + "/");
        // A file in place of the cache directory blocks writes even for root in CI.
        QFile blocked(cache.filePath("icons"));
        const QString icon = iconPath(blocked.fileName(), srv.baseUrl() + "/");
        if (blockDirectory) {
            QVERIFY(blocked.open(QIODevice::WriteOnly));
            blocked.close();
        } else QVERIFY(QDir().mkpath(icon));
        FaviconFetcher fetcher(fx.store, &nam, blocked.fileName());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        QSignalSpy done(&nam, &QNetworkAccessManager::finished);
        fetcher.fetchMissing(fx.account);
        const int first = blockDirectory ? 0 : 1;
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), first, 5000);
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), first);
        QCOMPARE(saved.size(), 0);
        QVERIFY(fx.store.feed(fx.feed)->iconPath.isEmpty());
        QVERIFY(blockDirectory ? blocked.remove() : QDir().rmdir(icon));
        fetcher.fetchMissing(fx.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        const QString path = fx.store.feed(fx.feed)->iconPath;
        QCOMPARE(saved.first().at(1).toString(), path);
        QCOMPARE(path, icon);
        QVERIFY(QFileInfo::exists(path));
        fetcher.fetchMissing(fx.account);
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), first + 1);
        QCOMPARE(saved.size(), 1);
    }
    // While the cache directory cannot be written, checks download nothing and warn once.
    // The first check after it recovers saves every missing icon.
    void unwritableCacheSkipsDownloads() {
        FakeHttpServer first, second;
        first.routeStatic("/favicon.ico", 200, kPng);
        second.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir dir;
        Fixture f(first.baseUrl());
        const qint64 other = f.addFeed(second.baseUrl());
        QFile blocked(dir.filePath("icons"));
        QVERIFY(blocked.open(QIODevice::WriteOnly));
        blocked.close();
        LogCapture log;
        FaviconFetcher fetcher(f.store, &nam, blocked.fileName());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        for (int check = 0; check < 3; ++check) fetcher.fetchMissing(f.account);
        QTest::qWait(300);
        QCOMPARE(first.requests.size() + second.requests.size(), 0);
        QCOMPARE(log.count(QtWarningMsg, "favicon"), 1);
        QVERIFY(blocked.remove());
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 2, 5000);
        QVERIFY(QFileInfo::exists(f.store.feed(f.feed)->iconPath));
        QVERIFY(QFileInfo::exists(f.store.feed(other)->iconPath));
        QCOMPARE(log.count(QtInfoMsg, "favicon cache is writable again"), 1);
        fetcher.fetchMissing(f.account);
        QTest::qWait(200);
        QCOMPARE(first.requests.size(), 1);
        QCOMPARE(second.requests.size(), 1);
        QCOMPARE(saved.size(), 2);
        QCOMPARE(log.count(QtWarningMsg, "favicon"), 1);
        // Only the icons remain: the writability test leaves nothing behind.
        QCOMPARE(QDir(blocked.fileName()).entryList(QDir::Files | QDir::Hidden).size(), 2);
    }
    // Saves that keep failing while the directory looks writable, as on a full disk: after the
    // first failure each check downloads one icon, and the warning is not repeated.
    void failingSavesDownloadOneIconPerCheck() {
        FakeHttpServer first, second;
        first.routeStatic("/favicon.ico", 200, kPng);
        second.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir cache;
        Fixture f(first.baseUrl());
        const qint64 other = f.addFeed(second.baseUrl());
        const QStringList icons{iconPath(cache.path(), first.baseUrl()), iconPath(cache.path(), second.baseUrl())};
        for (const auto& icon : icons) QVERIFY(QDir().mkpath(icon));
        LogCapture log;
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        QSignalSpy network(&nam, &QNetworkAccessManager::finished);
        const auto requests = [&] { return first.requests.size() + second.requests.size(); };
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(network.size(), 2, 5000);
        QCOMPARE(log.count(QtWarningMsg, "favicon"), 1);
        for (int check = 0; check < 3; ++check) {
            fetcher.fetchMissing(f.account);
            fetcher.fetchMissing(f.account);              // another check while that download runs
            QTRY_COMPARE_WITH_TIMEOUT(network.size(), 3 + check, 5000);
            QTest::qWait(100);
            QCOMPARE(requests(), 3 + check);
        }
        QCOMPARE(saved.size(), 0);
        QCOMPARE(log.count(QtWarningMsg, "favicon"), 1);
        for (const auto& icon : icons) QVERIFY(QDir().rmdir(icon));
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 2, 5000);
        QCOMPARE(f.store.feed(f.feed)->iconPath, icons[0]);
        QCOMPARE(f.store.feed(other)->iconPath, icons[1]);
        QCOMPARE(log.count(QtInfoMsg, "favicon cache is writable again"), 1);
        fetcher.fetchMissing(f.account);
        QTest::qWait(200);
        QCOMPARE(requests(), 7);
        QCOMPARE(saved.size(), 2);
        QCOMPARE(log.count(QtWarningMsg, "favicon"), 1);
    }
    // One icon that cannot be saved takes its turn: the others still get theirs.
    void oneFailingIconDoesNotHoldBackTheOthers() {
        FakeHttpServer bad, late;
        bad.routeStatic("/favicon.ico", 200, kPng);
        late.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir cache;
        Fixture f(bad.baseUrl());
        QVERIFY(QDir().mkpath(iconPath(cache.path(), bad.baseUrl())));
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        QSignalSpy network(&nam, &QNetworkAccessManager::finished);
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(network.size(), 1, 5000);
        const qint64 other = f.addFeed(late.baseUrl());
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        QCOMPARE(saved.first().at(0).toLongLong(), other);
        QVERIFY(f.store.feed(f.feed)->iconPath.isEmpty());
    }
    // The same across accounts: one checked while another's icon fails to save gets its own turn.
    void oneFailingIconDoesNotHoldBackOtherAccounts() {
        FakeHttpServer bad, good;
        bad.routeStatic("/favicon.ico", 200, kPng);
        good.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir cache;
        Fixture f(bad.baseUrl());
        QVERIFY(QDir().mkpath(iconPath(cache.path(), bad.baseUrl())));
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        QSignalSpy network(&nam, &QNetworkAccessManager::finished);
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(network.size(), 1, 5000);
        AccountRecord a; a.kind = "local"; a.name = "Second"; const qint64 second = rill::AccountFixture::insert(f.store, a);
        FeedRecord feed; feed.accountId = second; feed.url = good.baseUrl() + "/feed"; feed.title = "S"; feed.siteUrl = good.baseUrl();
        const qint64 other = f.store.upsertFeed(feed);
        fetcher.fetchMissing(f.account);
        fetcher.fetchMissing(second);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        QCOMPARE(saved.first().at(0).toLongLong(), other);
    }
    // An older download that fails during another account's trial is not its account's turn.
    void olderDownloadDoesNotTakeAnAccountsTurn() {
        FakeHttpServer first, second, good;
        for (auto* s : {&first, &second, &good}) s->routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir cache;
        Fixture f(first.baseUrl());
        AccountRecord a; a.kind = "local"; a.name = "Second"; const qint64 account = rill::AccountFixture::insert(f.store, a);
        const auto add = [&](const QString& site) {
            FeedRecord feed; feed.accountId = account; feed.url = site + "/feed"; feed.title = "S"; feed.siteUrl = site;
            return f.store.upsertFeed(feed);
        };
        add(second.baseUrl());
        for (const auto* s : {&first, &second}) QVERIFY(QDir().mkpath(iconPath(cache.path(), s->baseUrl())));
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        QSignalSpy network(&nam, &QNetworkAccessManager::finished);
        second.holdResponses = true;
        fetcher.fetchMissing(account);                        // the older download
        QTRY_COMPARE_WITH_TIMEOUT(second.held.size(), 1, 5000);
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(network.size(), 1, 5000);   // the cache fails
        first.holdResponses = true;
        fetcher.fetchMissing(f.account);                      // the trial
        QTRY_COMPARE_WITH_TIMEOUT(first.held.size(), 1, 5000);
        const qint64 other = add(good.baseUrl());
        fetcher.fetchMissing(account);
        second.held[0]();
        QTRY_COMPARE_WITH_TIMEOUT(network.size(), 2, 5000);
        first.held[0]();
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        QCOMPARE(saved.first().at(0).toLongLong(), other);
    }
    // After the cache recovers, a first feed whose site has no icon does not end the check.
    void recoveryGoesPastAFeedWithoutAnIcon() {
        FakeHttpServer noIcon, site;
        site.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir dir;
        Fixture f(noIcon.baseUrl());
        const qint64 other = f.addFeed(site.baseUrl());
        QFile blocked(dir.filePath("icons"));
        QVERIFY(blocked.open(QIODevice::WriteOnly));
        blocked.close();
        LogCapture log;
        FaviconFetcher fetcher(f.store, &nam, blocked.fileName());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        fetcher.fetchMissing(f.account);
        QTest::qWait(100);
        QCOMPARE(noIcon.requests.size() + site.requests.size(), 0);
        QVERIFY(blocked.remove());
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        QCOMPARE(saved.first().at(0).toLongLong(), other);
        QCOMPARE(log.count(QtInfoMsg, "favicon cache is writable again"), 1);
        fetcher.fetchMissing(f.account);
        QTest::qWait(200);
        QCOMPARE(noIcon.requests.size(), 2);                  // the icon and the page
        QCOMPARE(site.requests.size(), 1);
        QCOMPARE(saved.size(), 1);
    }
    // Another account's check that arrives during the one running download goes on once it saves.
    void recoveryResumesSkippedAccounts() {
        FakeHttpServer first, second;
        first.routeStatic("/favicon.ico", 200, kPng);
        first.holdResponses = true;
        second.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir dir;
        Fixture f(first.baseUrl());
        AccountRecord a; a.kind = "local"; a.name = "M";
        const qint64 account = rill::AccountFixture::insert(f.store, a);
        FeedRecord g; g.accountId = account; g.url = second.baseUrl() + "/feed"; g.title = "G"; g.siteUrl = second.baseUrl();
        const qint64 other = f.store.upsertFeed(g);
        QFile blocked(dir.filePath("icons"));
        QVERIFY(blocked.open(QIODevice::WriteOnly));
        blocked.close();
        FaviconFetcher fetcher(f.store, &nam, blocked.fileName());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        fetcher.fetchMissing(f.account);
        fetcher.fetchMissing(account);
        QVERIFY(blocked.remove());
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(first.held.size(), 1, 5000);
        fetcher.fetchMissing(account);
        QTest::qWait(100);
        QCOMPARE(second.requests.size(), 0);
        first.held[0]();
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 2, 5000);
        QVERIFY(QFileInfo::exists(f.store.feed(f.feed)->iconPath));
        QVERIFY(QFileInfo::exists(f.store.feed(other)->iconPath));
        QCOMPARE(first.requests.size(), 1);
        QCOMPARE(second.requests.size(), 1);
    }
    // While saves fail, a check that arrives during the one running download skips. If that
    // download ends without testing the cache, here because the site moved, its check goes on.
    void addressChangeDuringTheTrialIsFetched() {
        FakeHttpServer moved, site;
        moved.routeStatic("/favicon.ico", 200, kPng);
        moved.holdResponses = true;
        site.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir cache;
        Fixture f(moved.baseUrl());
        const QString icon = iconPath(cache.path(), moved.baseUrl());
        QVERIFY(QDir().mkpath(icon));
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        QSignalSpy network(&nam, &QNetworkAccessManager::finished);
        moved.holdResponses = false;
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(network.size(), 1, 5000);   // the save fails
        QVERIFY(QDir().rmdir(icon));
        moved.holdResponses = true;
        fetcher.fetchMissing(f.account);                      // the one download while saves fail
        QTRY_COMPARE_WITH_TIMEOUT(moved.held.size(), 1, 5000);
        auto feed = *f.store.feed(f.feed);
        feed.siteUrl = site.baseUrl();
        QVERIFY(f.store.updateFeed(feed));
        fetcher.fetchMissing(f.account);
        QTest::qWait(100);
        QCOMPARE(site.requests.size(), 0);
        moved.held[0]();
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        QCOMPARE(f.store.feed(f.feed)->iconPath, iconPath(cache.path(), site.baseUrl()));
        QCOMPARE(site.requests.size(), 1);
        QCOMPARE(moved.requests.size(), 2);
    }
    // The site changes away and back while the first download is pending. The older reply
    // fails to save or arrives late; the newer download still saves the icon, once.
    void staleReplyLeavesTheNewerDownload_data() {
        QTest::addColumn<QString>("failure");
        QTest::addColumn<bool>("newerFirst");
        QTest::newRow("cache, older first") << "cache" << false;
        QTest::newRow("database, older first") << "database" << false;
        QTest::newRow("newer first") << "" << true;
    }
    void staleReplyLeavesTheNewerDownload() {
        QFETCH(QString, failure);
        QFETCH(bool, newerFirst);
        FakeHttpServer site, away;
        site.routeStatic("/favicon.ico", 200, kPng);
        site.holdResponses = true;
        QTemporaryDir cache;
        Fixture f(site.baseUrl());
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        QSignalSpy network(&nam, &QNetworkAccessManager::finished);
        const auto moveTo = [&](const QString& siteUrl) {
            auto feed = *f.store.feed(f.feed);
            feed.siteUrl = siteUrl;
            QVERIFY(f.store.updateFeed(feed));
            fetcher.fetchMissing(f.account);
        };
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(site.held.size(), 1, 5000);
        moveTo(away.baseUrl());
        QTRY_COMPARE_WITH_TIMEOUT(network.size(), 2, 5000);   // no icon and no page on the other site
        moveTo(site.baseUrl());
        QTRY_COMPARE_WITH_TIMEOUT(site.held.size(), 2, 5000);
        const QString icon = iconPath(cache.path(), site.baseUrl());
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().filter("rill_").value(0)));
        if (newerFirst) {
            site.held[1]();
            QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
            site.held[0]();
            QTRY_COMPARE_WITH_TIMEOUT(network.size(), 4, 5000);
        } else {
            if (failure == "cache") QVERIFY(QDir().mkpath(icon));
            else QVERIFY(q.exec("CREATE TRIGGER stop BEFORE UPDATE OF icon_path ON feeds BEGIN SELECT RAISE(ABORT,'stop'); END"));
            site.held[0]();
            QTRY_COMPARE_WITH_TIMEOUT(network.size(), 3, 5000);
            QTest::qWait(100);
            if (failure == "cache") QVERIFY(QDir().rmdir(icon));
            else QVERIFY(q.exec("DROP TRIGGER stop"));
            site.held[1]();
        }
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        QTest::qWait(200);
        QCOMPARE(saved.size(), 1);
        QCOMPARE(f.store.feed(f.feed)->iconPath, icon);
        QVERIFY(QFileInfo::exists(icon));
        fetcher.fetchMissing(f.account);
        QTest::qWait(200);
        QCOMPARE(site.requests.size(), 2);
    }
    void databaseWriteFailureCanRetry() {
        FakeHttpServer srv;
        srv.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir cache;
        Fixture f(srv.baseUrl());
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        QSignalSpy done(&nam, &QNetworkAccessManager::finished);
        const QStringList connections = QSqlDatabase::connectionNames().filter("rill_");
        QCOMPARE(connections.size(), 1);
        QSqlQuery q(QSqlDatabase::database(connections.first()));
        QVERIFY(q.exec("CREATE TRIGGER stop BEFORE UPDATE OF icon_path ON feeds BEGIN SELECT RAISE(ABORT,'stop'); END"));
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 5000);
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), 1);
        QCOMPARE(saved.size(), 0);
        QVERIFY(f.store.feed(f.feed)->iconPath.isEmpty());
        QVERIFY(q.exec("DROP TRIGGER stop"));
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        const QString path = f.store.feed(f.feed)->iconPath;
        QCOMPARE(saved.first().at(1).toString(), path);
        QVERIFY(QFileInfo::exists(path));
        fetcher.fetchMissing(f.account);
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), 1);                  // the icon was on disk already
        QCOMPARE(saved.size(), 1);
    }
    // The same failures while an import holds the writer, where the database save waits for release.
    void saveFailureDuringImportCanRetry_data() {
        QTest::addColumn<bool>("blockCache");
        QTest::newRow("cache") << true;
        QTest::newRow("database") << false;
    }
    void saveFailureDuringImportCanRetry() {
        QFETCH(bool, blockCache);
        FakeHttpServer srv;
        srv.routeStatic("/favicon.ico", 200, kPng);
        QTemporaryDir dir;
        Fixture f(srv.baseUrl(), dir.filePath("library.db"));
        const QString icon = iconPath(dir.filePath("icons"), srv.baseUrl());
        if (blockCache) QVERIFY(QDir().mkpath(icon));
        FaviconFetcher fetcher(f.store, &nam, dir.filePath("icons"));
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        QSignalSpy network(&nam, &QNetworkAccessManager::finished);
        const QStringList connections = QSqlDatabase::connectionNames().filter("rill_");
        QCOMPARE(connections.size(), 1);
        QSqlQuery q(QSqlDatabase::database(connections.first()));
        if (!blockCache)
            QVERIFY(q.exec("CREATE TRIGGER stop BEFORE UPDATE OF icon_path ON feeds BEGIN SELECT RAISE(ABORT,'stop'); END"));
        auto release = std::make_shared<QSemaphore>();
        QString result;
        bool finished = false;
        fetcher.fetchMissing(f.account);
        f.store.publishImport(this, [] { return true; }, [=](Store&) {
            return release->tryAcquire(1, 5000) ? QString() : QString("timeout");
        }, [&](QString error) { result = error; finished = true; });
        QTRY_COMPARE_WITH_TIMEOUT(network.size(), 1, 5000);
        QVERIFY(f.store.publishingImport());
        release->release();
        QTRY_VERIFY(finished);
        QCOMPARE(result, QString());
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), 1);
        QCOMPARE(saved.size(), 0);
        QVERIFY(f.store.feed(f.feed)->iconPath.isEmpty());
        if (blockCache) QVERIFY(QDir().rmdir(icon));
        else QVERIFY(q.exec("DROP TRIGGER stop"));
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        QVERIFY(QFileInfo::exists(f.store.feed(f.feed)->iconPath));
        fetcher.fetchMissing(f.account);
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), blockCache ? 2 : 1);
        QCOMPARE(saved.size(), 1);
    }
    void ranksThePagesIcons_data() {
        QTest::addColumn<QString>("html");
        QTest::addColumn<QStringList>("expected");
        QTest::newRow("relative") << "<link rel='icon' href='img/i.png'>" << QStringList{"https://example.com/blog/img/i.png"};
        QTest::newRow("shortcut, upper case") << "<LINK REL='Shortcut Icon' HREF='/i.ico'>" << QStringList{"https://example.com/i.ico"};
        QTest::newRow("base") << "<link rel=icon href=i.png><base href='https://cdn.example.net/a/'>" << QStringList{"https://cdn.example.net/a/i.png"};
        QTest::newRow("smallest that is sharp") << "<link rel='icon' sizes='16x16' href='/16.png'><link rel='apple-touch-icon' href='/touch.png'>"
            "<link rel='icon' sizes='32x32' href='/32.png'><link rel='icon' sizes='96x96' href='/96.png'><link rel='icon' sizes='512x512' href='/512.png'>"
            << QStringList{"https://example.com/96.png", "https://example.com/touch.png", "https://example.com/512.png"};
        QTest::newRow("largest of the small") << "<link rel='icon' sizes='16x16' href='/16.png'><link rel='icon' sizes='16x16 32x32' href='/32.ico'>"
            << QStringList{"https://example.com/32.ico", "https://example.com/16.png"};
        QTest::newRow("repeated") << "<link rel='shortcut icon' href='/i.png'><link rel='icon' href='/i.png'>" << QStringList{"https://example.com/i.png"};
        QTest::newRow("refused") << "<link rel='icon' href='http://example.com/i.png'><link rel='icon' href='file:///etc/i.png'>"
            "<link rel='icon' href='data:image/png;base64,AA'><link rel='mask-icon' href='/m.png'><link rel='icon' type='image/svg+xml' href='/i'>"
            "<link rel='icon' href='/i.svg?v=1'><link rel='stylesheet' href='/icon.css'><!-- <link rel='icon' href='/c.png'> -->" << QStringList{};
    }
    void ranksThePagesIcons() {
        QFETCH(QString, html);
        QFETCH(QStringList, expected);
        QStringList found;
        for (const auto& url : FaviconFetcher::pageIcons(html, QUrl("https://example.com/blog/"))) found << url.toString();
        QCOMPARE(found, expected);
    }
    void usesTheIconAPageNames_data() {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("favicon");
        QTest::newRow("missing") << 404 << QByteArray();
        QTest::newRow("soft 404") << 200 << QByteArray("<html>Not here</html>");
    }
    // Also when the best icon is gone, and only once per feed.
    void usesTheIconAPageNames() {
        QFETCH(int, status);
        QFETCH(QByteArray, favicon);
        FakeHttpServer srv;
        srv.routeStatic("/favicon.ico", status, favicon);
        srv.routeStatic("/home", 302, {}, {{"Location", "/en/"}});
        srv.routeStatic("/en/", 200, "<html><head><link rel='apple-touch-icon' href='gone.png'><link rel='icon' href='small.png'></head><body></body></html>");
        srv.routeStatic("/en/small.png", 200, kPng);
        QTemporaryDir cache;
        Fixture f(srv.baseUrl() + "/home");
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        fetcher.fetchMissing(f.account);
        fetcher.fetchMissing(f.account);                      // another check while the search runs
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        QVERIFY(QFileInfo::exists(f.store.feed(f.feed)->iconPath));
        QStringList paths;
        for (const auto& r : srv.requests) paths << r.path;
        QCOMPARE(paths, QStringList({"/favicon.ico", "/home", "/en/", "/en/gone.png", "/en/small.png"}));
        fetcher.fetchMissing(f.account);
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), 5);
    }
    void feedsOnOneHostKeepTheirOwnIcons() {
        FakeHttpServer srv;
        const QByteArray other = kBmp;
        srv.routeStatic("/a/", 200, "<link rel='icon' href='i.png'>");
        srv.routeStatic("/b/", 200, "<link rel='icon' href='i.png'>");
        srv.routeStatic("/a/i.png", 200, kPng);
        srv.routeStatic("/b/i.png", 200, other);
        QTemporaryDir cache;
        Fixture f(srv.baseUrl() + "/a/");
        const qint64 second = f.addFeed(srv.baseUrl() + "/b/");
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 2, 5000);
        QFile a(f.store.feed(f.feed)->iconPath), b(f.store.feed(second)->iconPath);
        QVERIFY(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly));
        QCOMPARE(a.readAll(), kPng);
        QCOMPARE(b.readAll(), other);
    }
    // The feed moves to another page of the same host while the old page's icon downloads.
    void movedFeedIgnoresTheOldPagesIcon() {
        FakeHttpServer srv;
        srv.routeStatic("/a/", 200, "<link rel='icon' href='i.png'>");
        srv.routeStatic("/b/", 200, "<link rel='icon' href='i.png'>");
        srv.routeStatic("/a/i.png", 200, kPng);
        srv.routeStatic("/b/i.png", 200, kPng);
        QTemporaryDir cache;
        Fixture f(srv.baseUrl() + "/a/");
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        QSignalSpy network(&nam, &QNetworkAccessManager::finished);
        srv.holdResponses = true;
        fetcher.fetchMissing(f.account);
        for (int step = 0; step < 2; ++step) {                // /favicon.ico, then the page
            QTRY_COMPARE_WITH_TIMEOUT(srv.held.size(), step + 1, 5000);
            srv.held[step]();
        }
        QTRY_COMPARE_WITH_TIMEOUT(srv.held.size(), 3, 5000);  // the old page's icon
        auto feed = *f.store.feed(f.feed);
        feed.siteUrl = srv.baseUrl() + "/b/";
        QVERIFY(f.store.updateFeed(feed));
        srv.holdResponses = false;
        srv.held[2]();
        QTRY_COMPARE_WITH_TIMEOUT(network.size(), 3, 5000);
        QTest::qWait(100);
        QCOMPARE(saved.size(), 0);
        QVERIFY(f.store.feed(f.feed)->iconPath.isEmpty());
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        QCOMPARE(srv.requests.last().path, "/b/i.png");
    }
    // The page is read only up to the end of its head, even if it never ends.
    void stopsReadingThePageAfterItsHead() {
        const QByteArray head = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n"
                                "<html><head><link rel=icon href=\"%1/i.png\"></he";
        FakeHttpServer icons;
        icons.routeStatic("/i.png", 200, kPng);
        StreamServer page(QByteArray(head).replace("%1", icons.baseUrl().toLatin1()), "ad><body>", 50);
        QTemporaryDir cache;
        Fixture f(page.baseUrl() + "/");
        FaviconFetcher fetcher(f.store, &nam, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        fetcher.setDeadline(1000);                            // /favicon.ico streams the same page
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        QTRY_COMPARE(page.closed, 2);
    }
    void youTubeChannels_data() {
        QTest::addColumn<QString>("url");
        QTest::addColumn<bool>("channel");
        QTest::newRow("id") << "https://www.youtube.com/channel/UC123" << true;
        QTest::newRow("old http") << "http://youtube.com/channel/UC123/" << true;
        QTest::newRow("handle") << "https://www.youtube.com/@name/videos" << true;
        QTest::newRow("user") << "https://m.youtube.com/user/name" << true;
        QTest::newRow("home") << "https://www.youtube.com/" << false;
        QTest::newRow("no id") << "https://www.youtube.com/channel/" << false;
        QTest::newRow("playlist") << "https://www.youtube.com/playlist?list=PL1" << false;
        QTest::newRow("video") << "https://www.youtube.com/watch?v=1" << false;
        QTest::newRow("other host") << "https://youtube.com.example.net/channel/UC123" << false;
    }
    void youTubeChannels() {
        QFETCH(QString, url);
        QTEST(FaviconFetcher::isYouTubeChannel(QUrl(url)), "channel");
    }
    // Channels from an earlier version have YouTube's logo. It stays until the picture is saved.
    void channelPictureReplacesTheLogo_data() {
        QTest::addColumn<bool>("logo");
        QTest::newRow("existing feed") << true;
        QTest::newRow("new feed") << false;
    }
    void channelPictureReplacesTheLogo() {
        QFETCH(bool, logo);
        FakeHttpServer srv;
        const QByteArray picture = kBmp;
        srv.routeStatic("/favicon.ico", 200, kPng);
        srv.routeStatic("/channel/UC1", 200, "<html><head><link rel='icon' href='/favicon.ico'></head><body><script>if (a<b) {</script>"
            + QByteArray(900 * 1024, 'x') + "<link rel=\"image_src\" href=\"" + srv.baseUrl().toLatin1() + "/pic=s900-c-k\"><div>" + QByteArray(1024, 'y'));
        srv.routeStatic("/pic=s176-c-k", 200, picture);
        YouTubeAt net(srv);
        QTemporaryDir cache;
        const QString site = "https://www.youtube.com/channel/UC1";
        Fixture f(site);
        const QString logoPath = iconPath(cache.path(), site);
        if (logo) {
            QFile file(logoPath);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(kPng) == kPng.size());
            file.close();
            QVERIFY(f.store.setFeedIcon(*f.store.feed(f.feed), logoPath));
        }
        FaviconFetcher fetcher(f.store, &net, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        srv.holdResponses = true;
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(srv.held.size(), 1, 5000);
        QCOMPARE(f.store.feed(f.feed)->iconPath, logo ? logoPath : QString());
        srv.holdResponses = false;
        srv.held[0]();
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        QFile file(f.store.feed(f.feed)->iconPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), picture);
        FaviconFetcher restarted(f.store, &net, cache.path());
        for (auto* each : {&fetcher, &restarted}) each->fetchMissing(f.account);
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), 2);                     // the page and the picture, never the logo
    }
    // Without a picture the logo is used or kept, and asked for once per start.
    void channelWithoutAPictureKeepsTheLogo() {
        FakeHttpServer srv;
        srv.routeStatic("/favicon.ico", 200, kPng);
        srv.routeStatic("/channel/UC1", 200, "<html><head></head><body>No picture</body></html>");
        YouTubeAt net(srv);
        QTemporaryDir cache;
        const QString site = "https://www.youtube.com/channel/UC1";
        Fixture f(site);
        FaviconFetcher fetcher(f.store, &net, cache.path());
        QSignalSpy saved(&fetcher, &FaviconFetcher::fetched);
        fetcher.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 5000);
        QCOMPARE(f.store.feed(f.feed)->iconPath, iconPath(cache.path(), site));
        fetcher.fetchMissing(f.account);
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), 2);
        // The website goes and comes back: so does the logo.
        auto feed = *f.store.feed(f.feed);
        for (const auto& now : {QString(), site}) {
            feed.siteUrl = now;
            f.store.upsertFeed(feed);
            QVERIFY(f.store.feed(f.feed)->iconPath.isEmpty());
            fetcher.fetchMissing(f.account);
        }
        QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 2, 5000);
        QCOMPARE(srv.requests.size(), 4);
        FaviconFetcher restarted(f.store, &net, cache.path());
        restarted.fetchMissing(f.account);
        restarted.fetchMissing(f.account);
        QTRY_COMPARE_WITH_TIMEOUT(srv.requests.size(), 5, 5000);
        QTest::qWait(200);
        QCOMPARE(srv.requests.size(), 5);                     // the page only
        QCOMPARE(f.store.feed(f.feed)->iconPath, iconPath(cache.path(), site));
        QVERIFY(QFileInfo::exists(iconPath(cache.path(), site)));
    }
    void stopsAnEndlessIcon() {
        StreamServer endless(kStreamHead, QByteArray(64 * 1024, '\0'), 1);
        QTemporaryDir cache;
        Fixture fx(endless.baseUrl() + "/");
        FaviconFetcher fetcher(fx.store, &nam, cache.path());
        QSignalSpy spy(&fetcher, &FaviconFetcher::fetched);
        fetcher.fetchMissing(fx.account);
        QTRY_COMPARE_WITH_TIMEOUT(endless.closed, 1, 5000);
        QCOMPARE(spy.count(), 0);
        QVERIFY(fx.store.feed(fx.feed)->iconPath.isEmpty());
    }
    void deadlineStopsATricklingIcon() {
        StreamServer trickle(kStreamHead, QByteArray(1, '\0'), 100);
        QTemporaryDir cache;
        Fixture fx(trickle.baseUrl() + "/");
        FaviconFetcher fetcher(fx.store, &nam, cache.path());
        fetcher.setDeadline(1000);
        fetcher.fetchMissing(fx.account);
        QTRY_COMPARE_WITH_TIMEOUT(trickle.closed, 1, 5000);
        QVERIFY(fx.store.feed(fx.feed)->iconPath.isEmpty());
    }
};
QTEST_GUILESS_MAIN(tst_faviconfetcher)
#include "tst_faviconfetcher.moc"
