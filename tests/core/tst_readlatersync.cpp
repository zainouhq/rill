#include <QtTest>
#include <QCoreApplication>
#include <QProcess>
#include <QRandomGenerator>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUuid>
#include "FakeKeyring.h"
#include "FakeWebDav.h"
#include "ReadLaterPeer.h"
#include "sync/ReadLaterSync.h"

// Read Later sync as a person uses it (RILL-58): connect, go offline, lose the password, disconnect.
//
// The acceptance cases run against a fake server, or against a real one when RILL_WEBDAV_ENDPOINT,
// RILL_WEBDAV_USER and RILL_WEBDAV_PASSWORD name one (scripts/webdav-servers.sh does that). Each case
// works in a folder of its own there. RILL_WEBDAV_SET_PASSWORD is a program that gives the user the
// password in its first argument. The other cases need a server that misbehaves and always use the fake.

using namespace rill;
using State = ReadLaterSync::State;

namespace {

constexpr qint64 kStart = 1'797'724'800'000;        // 2026-12-20T00:00:00Z
constexpr qint64 kMinute = 60'000, kHour = 60 * kMinute;
constexpr int kPatience = 60'000;
const QString kOne = QStringLiteral("https://example.org/one");
const QString kTwo = QStringLiteral("https://example.org/two");
const QString kThree = QStringLiteral("https://example.org/three");
const QString kFour = QStringLiteral("https://example.org/four");

bool againstRealServer() { return qEnvironmentVariableIsSet("RILL_WEBDAV_ENDPOINT"); }

// Runs the event loop without a pause. QTest::qWaitFor sleeps between its rounds, and a request that
// passes the relay takes several rounds each way.
template <typename Condition> bool waitFor(Condition condition, int ms = kPatience) {
    bool met = condition();
    if (met) return true;
    QEventLoop loop;
    QTimer poll, limit;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] { if ((met = condition())) loop.quit(); });
    QObject::connect(&limit, &QTimer::timeout, &loop, &QEventLoop::quit);
    poll.start(1);
    limit.start(ms);
    loop.exec();
    return met;
}

// What a request meets on its way when the relay breaks it.
enum class Cut { None, Before, Half, Answered };

// Stands between the sync and the server, so that connections can be counted, refused and cut on any
// server. It never looks into the traffic further than to tell where one request ends.
class Relay {
public:
    explicit Relay(const QUrl& target) : m_host(target.host()), m_port(quint16(target.port(80))) {
        QObject::connect(&m_server, &QTcpServer::newConnection, &m_server, [this] {
            while (auto* client = m_server.nextPendingConnection()) serve(client);
        });
        if (!m_server.listen(QHostAddress::LocalHost)) qFatal("Relay: listen failed");
    }
    quint16 port() const { return m_server.serverPort(); }

    QStringList requests;                  // "PUT /path" for every one that arrived
    bool offline = false;                  // connections are closed at once
    int cutAt = 0;                         // the request to cut, counted from 1; 0 for none
    Cut cut = Cut::None;
    std::function<void()> onCut;

private:
    void serve(QTcpSocket* client) {
        QObject::connect(client, &QTcpSocket::disconnected, client, &QObject::deleteLater);
        if (offline) { client->abort(); return; }
        auto* server = new QTcpSocket(client);
        for (auto* socket : {client, server}) socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        server->connectToHost(m_host, m_port);
        struct Stream { QByteArray buffer; bool cutReply = false, halved = false; };
        const auto stream = std::make_shared<Stream>();
        // The sync must not see its connection close before onCut: it would report the failure and go on.
        const auto end = [this, client, server] {
            if (onCut) onCut();
            server->abort();
            client->abort();
        };
        QObject::connect(client, &QTcpSocket::readyRead, server, [this, client, server, stream, end] {
            stream->buffer += client->readAll();
            for (;;) {
                const auto head = stream->buffer.indexOf("\r\n\r\n");
                if (head < 0) return;
                qint64 length = 0;
                const auto lines = stream->buffer.left(head).split('\n');
                for (const auto& line : lines)
                    if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toLongLong();
                const qint64 whole = head + 4 + length;
                if (stream->buffer.size() < whole) return;
                const auto request = stream->buffer.left(whole);
                stream->buffer.remove(0, whole);
                requests << QString::fromLatin1(lines.first().trimmed().split(' ').mid(0, 2).join(' '));
                const bool mine = cutAt > 0 && requests.size() == cutAt;
                if (mine && cut == Cut::Before) return end();
                if (mine && cut == Cut::Half) {
                    server->write(length ? request.left(whole - (length + 1) / 2) : request.left(whole / 2));
                    if (server->state() != QAbstractSocket::ConnectedState) server->waitForConnected(5000);
                    server->flush();
                    // Closed, not reset: the server sees everything that was sent, then the end.
                    stream->halved = true;
                    server->disconnectFromHost();
                    return;
                }
                stream->cutReply = mine && cut == Cut::Answered;
                server->write(request);
            }
        });
        QObject::connect(server, &QTcpSocket::readyRead, client, [client, server, stream, end] {
            if (stream->cutReply) return end();
            client->write(server->readAll());
        });
        QObject::connect(server, &QTcpSocket::disconnected, client, [client, stream, end] {
            if (stream->halved) return end();
            client->disconnectFromHost();
        });
        QObject::connect(client, &QTcpSocket::disconnected, server, [server] { server->disconnectFromHost(); });
    }
    QTcpServer m_server;
    QString m_host;
    quint16 m_port;
};

// A location that does not exist yet, in a folder that does.
struct Site {
    std::unique_ptr<FakeWebDav> fake;
    std::unique_ptr<Relay> relay;
    QString endpoint, direct, username;
    QByteArray password;

    explicit Site(bool real) {
        QUrl url;
        if (real) {
            url = QUrl(qEnvironmentVariable("RILL_WEBDAV_ENDPOINT") + "/rill " + QUuid::createUuid().toString(QUuid::Id128).left(12));
            username = qEnvironmentVariable("RILL_WEBDAV_USER");
            password = realPassword;
        } else {
            fake = std::make_unique<FakeWebDav>(false);
            url = QUrl(fake->endpoint());
            username = fake->username;
            password = fake->password;
        }
        if (url.scheme() != "http") qFatal("The relay needs a server without TLS");
        relay = std::make_unique<Relay>(url);
        direct = url.toString(QUrl::FullyEncoded);
        url.setHost("127.0.0.1");
        url.setPort(relay->port());
        endpoint = url.toString(QUrl::FullyEncoded);
    }
    ~Site() { if (!fake) client().remove({}); }

    WebDavClient client() const { return WebDavClient(direct, username, password); }
    // Every file at the location.
    QMap<QString, QByteArray> files() const {
        QMap<QString, QByteArray> out;
        auto c = client();
        const auto walk = [&](auto&& self, const QString& folder) -> void {
            const auto listing = c.list(folder);
            for (auto it = listing.entries.cbegin(); it != listing.entries.cend(); ++it) {
                const QString path = folder.isEmpty() ? it.key() : folder + '/' + it.key();
                if (it->folder) self(self, path);
                else out.insert(path, c.get(path, 64 * 1024 * 1024).data);
            }
        };
        walk(walk, {});
        return out;
    }
    // As if it was changed on the website.
    bool changePassword(const QByteArray& now) {
        password = now;
        if (fake) { fake->password = now; return true; }
        realPassword = now;
        QProcess p;
        p.start(qEnvironmentVariable("RILL_WEBDAV_SET_PASSWORD"), {QString::fromUtf8(now)});
        return p.waitForFinished(kPatience) && p.exitCode() == 0;
    }
    static inline QByteArray realPassword = qgetenv("RILL_WEBDAV_PASSWORD");
};

// One Rill installation: its library, its keyring, its sync.
struct Device {
    Peer peer;
    std::shared_ptr<FakeKeyring> keys = std::make_shared<FakeKeyring>();
    std::unique_ptr<ReadLaterSync> sync;
    // Nothing by itself unless a test asks for it.
    ReadLaterSync::Timing timing{int(kHour), int(kHour), int(kHour), int(kHour), int(kHour), 0};

    explicit Device(qint64* wall, qint64 skew = 0) : peer(wall, skew) {}
    bool open() { return peer.open() && begin(); }
    bool begin() {
        sync = std::make_unique<ReadLaterSync>(peer.store, keys);
        sync->setTiming(timing);
        sync->setClock([this] { return peer.now(); });
        sync->start();
        return true;
    }
    State state() const { return sync->status().state; }
    // Waits until nothing runs.
    bool settle() { return waitFor([&] { return state() != State::Syncing; }); }
    SyncFailure connectTo(const Site& site) { return connectTo(site.endpoint, site.username, site.password); }
    SyncFailure connectTo(const QString& endpoint, const QString& username, const QByteArray& password) {
        return answer([&](auto done) { sync->connectTo(endpoint, username, password, done); });
    }
    SyncFailure signIn(const QByteArray& password) { return answer([&](auto done) { sync->signIn(password, done); }); }
    SyncFailure disconnectLocation() { return answer([&](auto done) { sync->disconnectLocation(done); }); }
    ReadLaterPreview preview(const Site& site) {
        ReadLaterPreview out;
        answer([&](auto done) {
            sync->preview(site.endpoint, site.username, site.password, [&out, done](const ReadLaterPreview& p) { out = p; done(p.failure); });
        });
        return out;
    }
    // One sync, successful or not.
    ReadLaterSync::Status syncNow() {
        settle();
        sync->syncNow();
        settle();
        return sync->status();
    }

private:
    template <typename Start> SyncFailure answer(Start start) {
        std::optional<SyncFailure> out;
        start([&out](const SyncFailure& f) { out = f; });
        if (!waitFor([&] { return out.has_value() && state() != State::Syncing; })) return {SyncError::Timeout, 0, 0, "no answer in the test"};
        return *out;
    }
};

QString describe(const ReadLaterSync::Status& s) {
    QStringList waiting;
    for (const auto& w : s.waiting) waiting << w.device + ": " + w.message;
    return QStringLiteral("state %1, error %2 (%3) \"%4\", unsent %5, new id %6, waiting [%7]").arg(int(s.state)).arg(int(s.failure.error))
        .arg(s.failure.status).arg(s.failure.message).arg(s.unsent).arg(s.newDeviceId).arg(waiting.join("; "));
}
bool good(const ReadLaterSync::Status& s) { return s.state == State::Idle && !s.failure && s.waiting.isEmpty() && !s.unsent; }

#define OK(call) do { const SyncFailure f_ = (call); QVERIFY2(!f_, qPrintable(QStringLiteral("%1 (%2) %3").arg(int(f_.error)).arg(f_.status).arg(f_.message))); } while (false)
#define FAILS(call, expected) do { const SyncFailure f_ = (call); QVERIFY2(f_.error == expected, qPrintable(QStringLiteral("%1 (%2) %3").arg(int(f_.error)).arg(f_.status).arg(f_.message))); } while (false)
#define SYNCED(device) do { const auto s_ = (device).syncNow(); QVERIFY2(good(s_), qPrintable(describe(s_))); } while (false)
#define SAME(x, y) do { const auto d_ = firstDifference(x, y); QVERIFY2(d_.isEmpty(), qPrintable(d_)); } while (false)
#define CONVERGED(a, b) do { SYNCED(a); SYNCED(b); SYNCED(a); SYNCED(b); SAME((a).peer.everything(), (b).peer.everything()); } while (false)

// Reading that has nothing to do with Read Later: what must never leave this computer. Tags and
// highlights exist only on saved articles.
struct Private {
    static inline const QStringList kMarkers{"PRIVATE-FEED", "PRIVATE-ARTICLE", "PRIVATE-ACCOUNT"};
    qint64 account = 0, feed = 0, article = 0;
    bool add(Peer& p) {
        AccountRecord a; a.kind = "local"; a.name = "PRIVATE-ACCOUNT";
        account = p.store.addAccount(a);
        FeedRecord f; f.accountId = account; f.url = "https://feeds.example/PRIVATE-FEED?token=1"; f.title = "PRIVATE-FEED";
        feed = p.store.upsertFeed(f);
        ParsedItem r; r.guid = "PRIVATE-ARTICLE"; r.url = "https://feeds.example/PRIVATE-ARTICLE";
        r.title = "PRIVATE-ARTICLE"; r.publishedAt = QDateTime::fromSecsSinceEpoch(p.nowS());
        p.store.upsertArticles(feed, {r}, p.nowS());
        article = p.store.articles({ViewKind::Feed, feed}, 10).value(0).id;
        p.store.setStarred(article, true);
        return article > 0;
    }
    // The account as it is stored, to compare before and after.
    QStringList dump(const Peer& p) const {
        QStringList out;
        for (const auto& a : p.store.accounts()) out << a.kind + ' ' + a.name;
        for (const auto& f : p.store.feeds(account)) out << f.title + ' ' + f.url;
        for (const auto& a : p.store.articles({ViewKind::Feed, feed}, 100)) out << QStringLiteral("%1 %2 %3 %4").arg(a.guid, a.title).arg(a.isRead).arg(a.isStarred);
        return out;
    }
};

bool contains(const QString& folder, const QByteArray& needle) {
    for (const auto& name : QDir(folder).entryList(QDir::Files)) {
        QFile f(QDir(folder).filePath(name));
        if (f.open(QIODevice::ReadOnly) && f.readAll().contains(needle)) return true;
    }
    return false;
}

QStringList logged;
void keepLog(QtMsgType, const QMessageLogContext&, const QString& message) { logged << message; }

// Answers for every slot: the device of the restart test in its own process.
struct AnyKeyring : FakeKeyring {
    QByteArray password;
    QByteArray read(const QString&) override { return password; }
};

}

class tst_readlatersync : public QObject {
    Q_OBJECT
    const bool real = againstRealServer();

private slots:
    void initTestCase() { QLoggingCategory::setFilterRules(QStringLiteral("rill.*=true")); }

    // ---- the acceptance cases, on two profiles ------------------------------------------------

    void differentExistingSavesComeTogether() {
        qint64 wall = kStart;
        Site site(real);
        Device a(&wall), b(&wall, -kHour);
        QVERIFY(a.open() && b.open());
        Private pa, pb;
        QVERIFY(pa.add(a.peer) && pb.add(b.peer));
        const auto privateA = pa.dump(a.peer), privateB = pb.dump(b.peer);
        a.peer.save(kOne, "One"); a.peer.save(kTwo, "Two at A"); a.peer.tag(kOne, "Work");
        a.peer.highlight(kOne, "quote", 3, "A's note"); a.peer.star(kOne);
        b.peer.save(kTwo, "Two at B"); b.peer.save(kThree, "Three"); b.peer.tag(kTwo, "Home"); b.peer.read(kThree);
        b.peer.highlight(kTwo, "other", 9, "B's note");

        // Looking first changes nothing anywhere, not even a folder.
        const auto before = a.peer.dump();
        auto p = a.preview(site);
        OK(p.failure);
        QVERIFY(!p.folderExists);
        QCOMPARE(p.here, 2); QCOMPARE(p.there, 0);
        QVERIFY(site.client().list({}).missing);
        QVERIFY(!a.peer.store.readLaterLocation() && !a.peer.store.readLaterSyncState());
        QCOMPARE(a.keys->writes, 0);

        OK(a.connectTo(site));
        QVERIFY2(good(a.sync->status()), qPrintable(describe(a.sync->status())));
        SAME(a.peer.dump(), before);
        QCOMPARE(a.sync->status().lastSuccess, wall / 1000);
        p = b.preview(site);
        OK(p.failure);
        QVERIFY(p.folderExists && p.waiting.isEmpty());
        QCOMPARE(p.here, 2); QCOMPARE(p.there, 2); QCOMPARE(p.both, 1); QCOMPARE(p.devices, 1);
        OK(b.connectTo(site));
        CONVERGED(a, b);

        QCOMPARE(a.peer.dump().size(), 3);
        QCOMPARE(a.peer.tags(kOne), QStringList{"Work"});
        QCOMPARE(a.peer.tags(kTwo), QStringList{"Home"});
        QVERIFY(a.peer.highlightId(kTwo, "other") && b.peer.highlightId(kOne, "quote"));

        // Nothing outside Read Later left either library, or changed in it.
        QCOMPARE(pa.dump(a.peer), privateA);
        QCOMPARE(pb.dump(b.peer), privateB);
        const auto files = site.files();
        QVERIFY(files.size() >= 4);
        for (auto it = files.cbegin(); it != files.cend(); ++it) {
            for (const auto& marker : Private::kMarkers) QVERIFY2(!it->contains(marker.toUtf8()), qPrintable(it.key() + " has " + marker));
            QVERIFY2(!it->contains("BODY-MARKER"), qPrintable(it.key() + " has the text of a page"));
        }
    }

    void changesMadeOfflineOnBothSidesMerge() {
        qint64 wall = kStart;
        Site site(real);
        Device a(&wall), b(&wall, kMinute);
        QVERIFY(a.open() && b.open());
        for (const auto& url : {kOne, kTwo, kThree}) a.peer.save(url, "Page");
        a.peer.highlight(kOne, "quote", 3, "first");
        OK(a.connectTo(site)); OK(b.connectTo(site));
        CONVERGED(a, b);

        site.relay->offline = true;
        wall += kHour;
        a.peer.note(kOne, "quote", "from A"); b.peer.note(kOne, "quote", "from B");
        a.peer.remove(kTwo); b.peer.tag(kTwo, "Keep"); b.peer.highlight(kTwo, "kept", 1, "on a deleted page");
        a.peer.star(kThree); b.peer.read(kThree);
        a.peer.save(kFour, "Four"); b.peer.save(kFour, "Four");
        for (auto* d : {&a, &b}) {
            const auto s = d->syncNow();
            QVERIFY2(s.state == State::Waiting && s.failure.error == SyncError::Offline && s.unsent > 0 && s.nextAttempt > 0, qPrintable(describe(s)));
            QCOMPARE(s.lastSuccess, d->peer.nowS() - kHour / 1000);
        }
        site.relay->offline = false;
        CONVERGED(a, b);
        // Both notes are there: one as the note, the other recovered.
        QByteArray view = QJsonDocument(a.peer.view()).toJson();
        QVERIFY(view.contains("from A") && view.contains("from B"));
        // Deleted here, annotated there: the page stays deleted, the note can be recovered.
        QVERIFY(!b.peer.article(kTwo) && view.contains("on a deleted page"));
        QCOMPARE(a.peer.dump().size(), 3);
        SYNCED(a);
        QVERIFY(site.relay->requests.last().startsWith("GET ") || site.relay->requests.last().startsWith("PROPFIND "));
    }

    void restartInTheMiddleOfATransfer_data() {
        QTest::addColumn<int>("cut");
        QTest::newRow("unsent") << int(Cut::Before);
        QTest::newRow("half") << int(Cut::Half);
        QTest::newRow("unanswered") << int(Cut::Answered);
    }
    // Rill is killed at every request of a sync that sends edits, compacts and reads another device's:
    // before the request reaches the server, with half of it sent, and before the answer arrives.
    void restartInTheMiddleOfATransfer() {
#ifdef Q_OS_WIN
        QSKIP("Uses SIGKILL");
#endif
        QFETCH(int, cut);
        int killed = 0;
        for (int at = 1; at < 40; ++at) {
            qint64 wall = kStart;
            Site site(real);
            Device a(&wall), b(&wall);
            QVERIFY(a.open() && b.open());
            a.peer.save(kOne, "One");
            a.peer.highlight(kOne, "quote", 3, "first");
            OK(a.connectTo(site));
            // Enough files that the next sync puts them together.
            for (int i = 0; i < 8; ++i) { wall += kMinute; a.peer.tag(kOne, QStringLiteral("Tag %1").arg(i)); SYNCED(a); }
            OK(b.connectTo(site));
            wall += kMinute;
            b.peer.save(kTwo, "Two"); b.peer.note(kOne, "quote", "from B");
            SYNCED(b);
            a.peer.save(kThree, "Three"); a.peer.untag(kOne, "Tag 0"); a.peer.note(kOne, "quote", "from A");
            const auto device = a.peer.store.readLaterSyncState()->device;
            const auto mine = a.peer.dump();
            a.sync.reset();

            QProcess child;
            site.relay->requests.clear();
            site.relay->cutAt = at;
            site.relay->cut = Cut(cut);
            site.relay->onCut = [&] { child.kill(); child.waitForFinished(5000); };
            child.start(QCoreApplication::applicationFilePath(), {"--sync-child", a.peer.path(), toArgument(site.password), QString::number(wall)});
            QVERIFY(waitFor([&] { return child.state() == QProcess::NotRunning; }));
            const auto where = QStringLiteral("killed at request %1 (%2)").arg(at).arg(site.relay->requests.value(at - 1));
            site.relay->cut = Cut::None;
            site.relay->onCut = {};
            if (child.exitStatus() == QProcess::NormalExit) {
                QVERIFY2(child.exitCode() == 0 && site.relay->requests.size() < at, qPrintable(where + child.readAllStandardOutput()));
                break;
            }
            ++killed;
            // Whatever A applied or not, its own edits are all there.
            QVERIFY2(a.peer.dump().size() >= mine.size(), qPrintable(where));
            QVERIFY(a.begin());
            const auto s = a.syncNow();
            QVERIFY2(good(s), qPrintable(where + ", then " + describe(s)));
            for (auto* d : {&b, &a, &b}) { const auto t = d->syncNow(); QVERIFY2(good(t), qPrintable(where + ", then " + describe(t))); }
            const auto differs = firstDifference(a.peer.everything(), b.peer.everything());
            QVERIFY2(differs.isEmpty(), qPrintable(where + ": " + differs));
            QCOMPARE(b.peer.dump().size(), 3);
            QVERIFY(!b.peer.tags(kOne).contains("Tag 0") && b.peer.tags(kOne).size() == 7);
            const auto view = QJsonDocument(b.peer.view()).toJson();
            QVERIFY2(view.contains("from A") && view.contains("from B"), qPrintable(where));
            // It went on as the device it was.
            QCOMPARE(a.peer.store.readLaterSyncState()->device, device);
            QVERIFY(!s.newDeviceId);
            // A new device reads the same from the files alone.
            Device c(&wall);
            QVERIFY(c.open());
            OK(c.connectTo(site));
            SYNCED(c);
            const auto third = firstDifference(c.peer.dump(), a.peer.dump());
            QVERIFY2(third.isEmpty(), qPrintable(where + ", new device: " + third));
        }
        qInfo("killed at %d requests", killed);
        QVERIFY(killed >= 7);
    }

    void aLostPasswordStopsRequestsUntilTheNextSignIn() {
        qint64 wall = kStart;
        Site site(real);
        Device a(&wall), b(&wall);
        a.timing.retryMs = a.timing.retryMaxMs = a.timing.pollMs = a.timing.changeMs = 50;
        QVERIFY(a.open() && b.open());
        a.peer.save(kOne, "One");
        OK(a.connectTo(site)); OK(b.connectTo(site));
        const QByteArray old = site.password;
        QVERIFY(site.changePassword("made-up-Second-9c41"));
        QTRY_COMPARE_WITH_TIMEOUT(a.state(), State::SignInNeeded, kPatience);
        auto s = a.sync->status();
        QCOMPARE(s.failure.error, SyncError::Unauthorized);
        QCOMPARE(s.nextAttempt, 0);
        // Not one more request, although time passes and edits are made: they wait.
        site.relay->requests.clear();
        a.peer.save(kTwo, "Two"); a.peer.tag(kOne, "Later");
        QTest::qWait(400);
        QCOMPARE(site.relay->requests, QStringList());
        QVERIFY(a.sync->status().unsent > 0);
        // A wrong one is refused and changes nothing.
        const auto kept = a.keys->values();
        FAILS(a.signIn("made-up-wrong"), SyncError::Unauthorized);
        QCOMPARE(a.state(), State::SignInNeeded);
        QCOMPARE(a.keys->values(), kept);
        OK(a.signIn(site.password));
        QTRY_VERIFY2_WITH_TIMEOUT(good(a.sync->status()), qPrintable(describe(a.sync->status())), kPatience);
        QCOMPARE(a.keys->values().size(), 1);
        QCOMPARE(a.keys->values().values().first(), site.password);
        OK(b.signIn(site.password));
        a.sync->setTiming({int(kHour), int(kHour), int(kHour), int(kHour), int(kHour), 0});
        CONVERGED(a, b);
        QCOMPARE(b.peer.tags(kOne), QStringList{"Later"});
        QCOMPARE(b.peer.dump().size(), 2);
        // For the cases after this one on the same server.
        QVERIFY(site.changePassword(old));
    }

    void disconnectingKeepsTheLibraryAndStopsRequests() {
        qint64 wall = kStart;
        Site site(real);
        Device a(&wall), b(&wall);
        a.timing = {20, 50, 20, 20, 50, 0};
        QVERIFY(a.open() && b.open());
        a.peer.save(kOne, "One"); b.peer.save(kTwo, "Two");
        OK(a.connectTo(site)); OK(b.connectTo(site));
        a.sync->setTiming({int(kHour), int(kHour), int(kHour), int(kHour), int(kHour), 0});
        CONVERGED(a, b);
        a.sync->setTiming(a.timing);
        SYNCED(a);
        const auto before = a.peer.dump();
        const auto device = a.peer.store.readLaterSyncState()->device;
        const auto files = site.files();

        // In the middle of a sync. When the call has returned, nothing starts any more.
        a.peer.star(kOne);
        a.sync->syncNow();
        QCOMPARE(a.state(), State::Syncing);
        site.relay->requests.clear();
        QTRY_VERIFY_WITH_TIMEOUT(!site.relay->requests.isEmpty(), kPatience);
        std::optional<SyncFailure> gone;
        a.sync->disconnectLocation([&](const SyncFailure& f) { gone = f; });
        const auto sent = site.relay->requests.size();
        QCOMPARE(a.state(), State::Off);
        QVERIFY(!a.peer.store.readLaterLocation());
        QTRY_VERIFY_WITH_TIMEOUT(gone, kPatience);
        OK(*gone);
        QVERIFY(a.keys->values().isEmpty());
        QTest::qWait(100);                           // what was on its way through the relay
        QVERIFY2(site.relay->requests.size() <= sent + 1, qPrintable(site.relay->requests.join(", ")));
        site.relay->requests.clear();
        a.peer.star(kOne, false);
        SAME(a.peer.dump(), before);
        a.peer.save(kThree, "Three"); a.peer.remove(kTwo); a.peer.tag(kOne, "Alone");
        a.sync->syncNow();
        QVERIFY(a.begin());                          // also after a restart
        a.sync->syncNow();
        QTest::qWait(400);
        QCOMPARE(site.relay->requests, QStringList());
        QCOMPARE(a.state(), State::Off);
        // What it wrote stays for the other device.
        const auto left = site.files();
        for (auto it = files.cbegin(); it != files.cend(); ++it) QVERIFY(left.contains(it.key()));
        wall += kHour;
        b.peer.tag(kOne, "Meanwhile");
        SYNCED(b);
        SAME(b.peer.dump().size(), 2);

        // Connected again it goes on as the same device.
        a.timing = {int(kHour), int(kHour), int(kHour), int(kHour), int(kHour), 0};
        QVERIFY(a.begin());
        const auto p = a.preview(site);
        OK(p.failure);
        QCOMPARE(p.here, 2); QCOMPARE(p.there, 2); QCOMPARE(p.both, 1);
        OK(a.connectTo(site));
        CONVERGED(a, b);
        QCOMPARE(a.peer.store.readLaterSyncState()->device, device);
        QCOMPARE(a.peer.dump().size(), 2);
        QVERIFY(a.peer.article(kThree) && !b.peer.article(kTwo));
        QCOMPARE(b.peer.tags(kOne), (QStringList{"Alone", "Meanwhile"}));
    }

    // A copied library must not write as the device it was copied from, and must not use its password.
    void aCopiedLibraryAsksToSignInAndTakesItsOwnId() {
        qint64 wall = kStart;
        Site site(real);
        Device a(&wall), b(&wall), copy(&wall);
        QVERIFY(a.open() && b.open());
        a.peer.save(kOne, "One");
        OK(a.connectTo(site)); OK(b.connectTo(site));
        CONVERGED(a, b);
        a.peer.tag(kOne, "Unsent");
        QVERIFY(a.peer.copyTo(copy.peer.path()));
        copy.keys = a.keys;                          // the same person on the same computer
        copy.timing.startMs = 0;
        QVERIFY(copy.open());
        site.relay->requests.clear();
        QTRY_COMPARE_WITH_TIMEOUT(copy.state(), State::SignInNeeded, kPatience);
        QCOMPARE(copy.sync->status().failure.error, SyncError::NoCredential);
        QCOMPARE(site.relay->requests, QStringList());
        wall += kMinute;
        a.peer.save(kTwo, "Two"); copy.peer.save(kThree, "Three");
        SYNCED(a);
        OK(copy.signIn(site.password));
        QVERIFY(copy.settle());
        const auto s = copy.sync->status();
        QVERIFY2(s.state == State::Idle && s.newDeviceId, qPrintable(describe(s)));
        QVERIFY(copy.peer.store.readLaterSyncState()->device != a.peer.store.readLaterSyncState()->device);
        QCOMPARE(a.keys->values().size(), 2);
        CONVERGED(a, copy);
        CONVERGED(a, b);
        SAME(copy.peer.dump(), b.peer.dump());
        QCOMPARE(b.peer.dump().size(), 3);
        QVERIFY(!a.sync->status().newDeviceId);
    }

    void aWipedLocationIsFilledAgain() {
        qint64 wall = kStart;
        Site site(real);
        Device a(&wall), b(&wall), c(&wall);
        QVERIFY(a.open() && b.open() && c.open());
        a.peer.save(kOne, "One"); b.peer.save(kTwo, "Two");
        OK(a.connectTo(site)); OK(b.connectTo(site));
        CONVERGED(a, b);
        const auto before = a.peer.dump();
        OK(site.client().remove("devices/"));
        CONVERGED(a, b);
        SAME(a.peer.dump(), before);
        OK(c.connectTo(site));
        SAME(c.peer.dump(), before);
        // The folder itself is gone: said, not made anew.
        OK(site.client().remove({}));
        const auto s = a.syncNow();
        QVERIFY2(s.state == State::Waiting && s.failure.error == SyncError::MissingFolder, qPrintable(describe(s)));
        QVERIFY(site.client().list({}).missing);
        SAME(a.peer.dump(), before);
    }

    // What the design relies on, in the server's own words. Prints it for the design document.
    void whatThisServerSupports() {
        Site site(real);
        auto c = site.client();
        OK(c.makeFolder({}));
        OK(c.makeFolder({}));                        // there already
        OK(c.makeFolder("devices"));
        const auto first = c.put("devices/head.json", "one", {ReadLaterTransport::Condition::OnlyNew, {}});
        OK(first.failure);
        const auto again = c.put("devices/head.json", "two", {ReadLaterTransport::Condition::OnlyNew, {}});
        const auto file = c.get("devices/head.json", 100);
        const auto listing = c.list("devices");
        OK(listing.failure);
        QCOMPARE(listing.entries.size(), 1);
        const auto same = c.get("devices/head.json", 100, file.etag);
        const auto wrong = c.put("devices/head.json", "three", {ReadLaterTransport::Condition::Match, "\"other\""});
        const auto right = c.put("devices/head.json", "four", {ReadLaterTransport::Condition::Match, file.etag});
        QVERIFY(c.get("devices/none.json", 100).missing && c.list("devices/none").missing);
        qInfo().noquote() << QStringLiteral("If-None-Match: * %1; ETag of GET %2, of a PUT %3, in the listing %4; 304 %5; wrong If-Match %6, right If-Match %7")
            .arg(again.conflict ? "refused" : "IGNORED", file.etag, first.etag, listing.entries.value("head.json").etag, same.notModified ? "yes" : "no",
                 wrong.conflict ? "refused" : "IGNORED", right.conflict ? "REFUSED" : right.failure ? "FAILED" : "written");
        if (real) {
            QTest::qWait(2100);                      // Apache's ETags are weak while a file is this new
            const auto later = c.get("devices/head.json", 100);
            const auto match = c.put("devices/head.json", "five", {ReadLaterTransport::Condition::Match, later.etag});
            qInfo().noquote() << QStringLiteral("If-None-Match: 2 s later the ETag is %1; If-Match %2").arg(later.etag, match.conflict ? "REFUSED" : match.failure ? "FAILED" : "written");
        }
        OK(c.remove("devices/head.json"));
        OK(c.remove("devices/head.json"));
        QVERIFY(c.list("devices").entries.isEmpty());
    }

    // ---- the engine's own promises, against the fake --------------------------------------------

    void nothingStartsUnlessConnected() {
        qint64 wall = kStart;
        Site site(false);
        Device a(&wall);
        a.timing = {0, 10, 10, 10, 10, 0};
        QVERIFY(a.open());
        a.peer.save(kOne, "One");
        a.sync->syncNow();
        QTest::qWait(150);
        QCOMPARE(a.state(), State::Off);
        QVERIFY(site.relay->requests.isEmpty());
        QCOMPARE(a.keys->writes, 0);
        QVERIFY(!a.peer.store.readLaterSyncState() && !a.peer.store.readLaterLocation());
        FAILS(a.signIn("x"), SyncError::Refused);
        OK(a.disconnectLocation());
        // A library in memory cannot sync, and says so.
        Store memory;
        QVERIFY(memory.open(":memory:"));
        ReadLaterSync sync(memory, std::make_shared<FakeKeyring>());
        sync.start();
        std::optional<SyncFailure> answer;
        sync.connectTo(site.endpoint, site.username, site.password, [&](const SyncFailure& f) { answer = f; });
        QVERIFY(answer);
        FAILS(*answer, SyncError::LocalWrite);
        QVERIFY(site.relay->requests.isEmpty());
    }

    void aConnectionThatFailsLeavesNothing_data() {
        QTest::addColumn<int>("status");
        QTest::addColumn<int>("error");
        QTest::newRow("refused password") << 401 << int(SyncError::Unauthorized);
        QTest::newRow("forbidden") << 403 << int(SyncError::Forbidden);
        QTest::newRow("not WebDAV") << 405 << int(SyncError::NotWebDav);
        QTest::newRow("a web page") << 200 << int(SyncError::NotWebDav);
        QTest::newRow("server error") << 503 << int(SyncError::Server);
        QTest::newRow("sent elsewhere") << 302 << int(SyncError::Redirected);
        QTest::newRow("folder above is missing") << 409 << int(SyncError::MissingFolder);
        QTest::newRow("keyring refuses") << 0 << int(SyncError::NoCredential);
    }
    void aConnectionThatFailsLeavesNothing() {
        QFETCH(int, status);
        QFETCH(int, error);
        qint64 wall = kStart;
        Site site(false);
        Device a(&wall);
        QVERIFY(a.open());
        a.peer.save(kOne, "One");
        FakeHttpServer elsewhere;
        if (status) site.fake->before = [&, status](const FakeWebDav::Request& r, const QString&) -> std::optional<FakeWebDav::Response> {
            if (status == 409 && r.method != "MKCOL") return std::nullopt;
            FakeWebDav::Response out;
            out.status = status;
            out.body = "<html>";
            if (status == 302) out.headers.insert("Location", elsewhere.baseUrl() + "/dav/");
            return out;
        };
        else a.keys->available = false;
        FAILS(a.connectTo(site), SyncError(error));
        QCOMPARE(a.state(), State::Off);
        QVERIFY(!a.peer.store.readLaterLocation());
        QVERIFY(a.keys->values().isEmpty());
        QVERIFY(elsewhere.requests.isEmpty());
        // And the next attempt works.
        site.fake->before = {};
        a.keys->available = true;
        OK(a.connectTo(site));
        QVERIFY(good(a.sync->status()));
    }

    void failuresAreRetriedMoreAndMoreRarely() {
        qint64 wall = kStart;
        Site site(false);
        Device a(&wall);
        a.timing = {0, int(kHour), int(kHour), 40, 200, 0};
        QVERIFY(a.open());
        OK(a.connectTo(site));
        QVERIFY(good(a.sync->status()));
        QList<qint64> attempts;
        QElapsedTimer clock;
        clock.start();
        site.fake->before = [&](const FakeWebDav::Request&, const QString&) -> std::optional<FakeWebDav::Response> {
            attempts << clock.elapsed();
            FakeWebDav::Response out;
            out.status = 503;
            return out;
        };
        a.sync->syncNow();
        QTRY_VERIFY_WITH_TIMEOUT(attempts.size() >= 7, kPatience);
        const auto gap = [&](int i) { return attempts.at(i) - attempts.at(i - 1); };
        // At least the backoff; how much longer depends on the machine.
        QVERIFY2(gap(1) >= 40 && gap(2) >= 80 && gap(3) >= 160 && gap(4) >= 200 && gap(6) >= 200, qPrintable(QStringLiteral("%1 %2 %3 %4").arg(gap(1)).arg(gap(2)).arg(gap(3)).arg(gap(4))));
        QCOMPARE(a.sync->status().lastSuccess, wall / 1000);
        // The server names its own time.
        site.fake->before = [&](const FakeWebDav::Request&, const QString&) -> std::optional<FakeWebDav::Response> {
            FakeWebDav::Response out;
            out.status = 429;
            out.headers.insert("Retry-After", "120");
            return out;
        };
        QTRY_VERIFY_WITH_TIMEOUT(a.sync->status().failure.error == SyncError::Throttled, kPatience);
        const auto wait = a.sync->status().nextAttempt - QDateTime::currentMSecsSinceEpoch();
        QVERIFY2(wait > 110'000 && wait <= 120'000, qPrintable(QString::number(wait)));
        // One success and the count starts again.
        site.fake->before = {};
        wall += kHour;
        SYNCED(a);
        QCOMPARE(a.sync->status().lastSuccess, wall / 1000);
        site.relay->offline = true;
        a.sync->setTiming({0, int(kHour), int(kHour), int(kMinute), int(kHour), 0});
        const auto s = a.syncNow();
        QCOMPARE(s.state, State::Waiting);
        QVERIFY(s.nextAttempt - QDateTime::currentMSecsSinceEpoch() <= kMinute);
    }

    void editsAreSentSoonAndOthersArriveByThemselves() {
        qint64 wall = kStart;
        Site site(false);
        Device a(&wall), b(&wall);
        a.timing.changeMs = 30;
        b.timing.pollMs = 50;
        QVERIFY(a.open() && b.open());
        OK(a.connectTo(site)); OK(b.connectTo(site));
        QSignalSpy arrived(&b.peer.store, &Store::articlesChanged);
        a.peer.save(kOne, "One");
        QTRY_VERIFY_WITH_TIMEOUT(b.peer.article(kOne), kPatience);
        // The list on screen is told.
        QTRY_VERIFY(!arrived.isEmpty());
        // An edit made while a sync runs is not forgotten.
        site.fake->http.holdResponses = true;
        a.sync->syncNow();
        QTRY_VERIFY_WITH_TIMEOUT(!site.fake->http.held.isEmpty(), kPatience);
        a.peer.save(kTwo, "Two");
        site.fake->http.holdResponses = false;
        for (const auto& send : std::exchange(site.fake->http.held, {})) send();
        QTRY_VERIFY_WITH_TIMEOUT(b.peer.article(kTwo), kPatience);
        // After a restart it goes on by itself.
        b.sync.reset();
        a.peer.save(kThree, "Three");
        b.timing.startMs = 0;
        QVERIFY(b.begin());
        QTRY_VERIFY_WITH_TIMEOUT(b.peer.article(kThree), kPatience);
    }

    // The person goes on reading while the worker writes to the same library through its own connection.
    void editsDuringASyncAreNeitherRefusedNorLost() {
        qint64 wall = kStart;
        Site site(false);
        Device a(&wall), b(&wall);
        a.timing.pollMs = b.timing.pollMs = 1;       // one sync after the other
        QVERIFY(a.open() && b.open());
        for (int i = 0; i < 30; ++i) a.peer.save(QStringLiteral("https://example.org/%1").arg(i), "Page");
        a.peer.highlight("https://example.org/0", "quote", 3, "first");
        OK(a.connectTo(site)); OK(b.connectTo(site));
        QTRY_VERIFY_WITH_TIMEOUT(b.peer.highlightId("https://example.org/0", "quote"), kPatience);
        QRandomGenerator random(58);
        int during = 0, notes = 0;
        QElapsedTimer slowest;
        qint64 longest = 0;
        for (int round = 0; round < 400; ++round) {
            QTest::qWait(1);
            wall += 1000;
            for (auto* d : {&a, &b}) {
                const auto url = QStringLiteral("https://example.org/%1").arg(random.bounded(30));
                const bool running = d->state() == State::Syncing;
                slowest.start();
                switch (random.bounded(5)) {
                case 0: QVERIFY(d->peer.star(url, random.bounded(2))); break;
                case 1: QVERIFY(d->peer.tag(url, QStringLiteral("Tag %1").arg(random.bounded(5)))); break;
                case 2: QVERIFY(d->peer.save(QStringLiteral("https://example.org/%1/%2").arg(d == &a ? "a" : "b").arg(round)) > 0); break;
                case 3: QVERIFY(d->peer.highlight(url, QStringLiteral("quote %1 %2").arg(round).arg(d == &a), round)); break;
                case 4: QVERIFY(d->peer.note("https://example.org/0", "quote", QStringLiteral("note %1 %2").arg(round).arg(d == &a))); ++notes; break;
                }
                longest = std::max(longest, slowest.elapsed());
                during += running;
                QCOMPARE(d->sync->status().failure.error, SyncError::None);
            }
        }
        qInfo("%d of 800 edits during a sync, the slowest took %lld ms, %lld requests", during, longest, qint64(site.relay->requests.size()));
        QVERIFY(during > 100 && notes > 50);
        for (auto* d : {&a, &b}) d->sync->setTiming({int(kHour), int(kHour), int(kHour), int(kHour), int(kHour), 0});
        CONVERGED(a, b);
        SAME(a.peer.dump(), b.peer.dump());
        // Every link that was saved is on both sides, whatever ran at that moment.
        QCOMPARE(a.peer.dump().size(), b.peer.dump().size());
        QVERIFY(a.peer.dump().size() > 100);
    }

    void aLockedKeyringSendsNothingAndIsAskedAgain() {
        qint64 wall = kStart;
        Site site(false);
        Device a(&wall);
        a.timing.pollMs = 50; a.timing.retryMs = a.timing.retryMaxMs = 10;
        QVERIFY(a.open());
        OK(a.connectTo(site));
        a.keys->available = false;
        QTRY_COMPARE_WITH_TIMEOUT(a.state(), State::SignInNeeded, kPatience);
        site.relay->requests.clear();
        QCOMPARE(a.sync->status().failure.error, SyncError::NoCredential);
        QTest::qWait(150);
        QVERIFY(site.relay->requests.isEmpty());
        a.keys->available = true;
        QTRY_COMPARE_WITH_TIMEOUT(a.state(), State::Idle, kPatience);
        // The keyring does not let go of the password: sync is off all the same, and it is said.
        a.keys->available = false;
        FAILS(a.disconnectLocation(), SyncError::NoCredential);
        QCOMPARE(a.state(), State::Off);
        site.relay->requests.clear();
        QTest::qWait(150);
        QVERIFY(site.relay->requests.isEmpty());
        QVERIFY(!a.peer.store.readLaterLocation());
    }

    // A server that never answers holds up neither disconnecting nor quitting.
    void aSilentServerCanBeLeft() {
        qint64 wall = kStart;
        Site site(false);
        Device a(&wall);
        QVERIFY(a.open());
        a.peer.save(kOne, "One");
        OK(a.connectTo(site));
        site.fake->http.holdResponses = true;
        const auto hang = [&] {
            site.fake->http.held.clear();
            a.sync->syncNow();
            return waitFor([&] { return !site.fake->http.held.isEmpty(); });
        };
        QVERIFY(hang());
        QElapsedTimer clock;
        clock.start();
        a.sync.reset();
        QVERIFY2(clock.elapsed() < 1500, qPrintable(QString::number(clock.elapsed())));
        QVERIFY(a.begin());
        QVERIFY(hang());
        clock.start();
        a.sync->disconnectLocation();
        QVERIFY2(clock.elapsed() < 1500, qPrintable(QString::number(clock.elapsed())));
        const auto seen = site.fake->http.requests.size();
        for (const auto& send : std::exchange(site.fake->http.held, {})) send();
        QTest::qWait(150);
        QCOMPARE(site.fake->http.requests.size(), seen);
        QTRY_VERIFY(a.keys->values().isEmpty());
        // A person who gives up waiting while connecting gets an answer, and no connection.
        std::optional<SyncFailure> answer;
        a.sync->connectTo(site.endpoint, site.username, site.password, [&](const SyncFailure& f) { answer = f; });
        QTRY_VERIFY_WITH_TIMEOUT(!site.fake->http.held.isEmpty(), kPatience);
        a.sync->cancelRequest();
        QTRY_VERIFY(answer);
        FAILS(*answer, SyncError::Cancelled);
        QCOMPARE(a.state(), State::Off);
        QVERIFY(!a.peer.store.readLaterLocation() && a.keys->values().isEmpty());
    }

    // Turned off while a connection is being made, at every moment of it: nothing is left, nothing runs.
    void disconnectingWhileConnectingLeavesNothing() {
        qint64 wall = kStart;
        int undone = 0;
        for (int at = 1; at <= 6; ++at) {
            Site site(false);
            Device a(&wall);
            QVERIFY(a.open());
            a.peer.save(kOne, "One");
            std::optional<SyncFailure> connected, off;
            bool left = false;
            const auto leave = [&] {
                if (std::exchange(left, true)) return;
                a.sync->disconnectLocation([&](const SyncFailure& f) { off = f; });
            };
            int seen = 0;
            site.fake->before = [&](const FakeWebDav::Request&, const QString&) -> std::optional<FakeWebDav::Response> {
                if (++seen == at) QTimer::singleShot(0, a.sync.get(), leave);
                return std::nullopt;
            };
            a.sync->connectTo(site.endpoint, site.username, site.password, [&](const SyncFailure& f) {
                connected = f;
                if (at == 6) leave();                    // in the answer itself
            });
            QVERIFY(waitFor([&] { return connected && off; }));
            undone += connected->error == SyncError::Cancelled;
            OK(*off);
            QCOMPARE(a.state(), State::Off);
            QVERIFY(!a.peer.store.readLaterLocation());
            QVERIFY(a.keys->values().isEmpty());
            const auto requests = site.fake->http.requests.size();
            QTest::qWait(50);
            QCOMPARE(site.fake->http.requests.size(), requests);
            // And connecting again works.
            site.fake->before = {};
            OK(a.connectTo(site));
            QVERIFY(good(a.sync->status()));
        }
        QVERIFY(undone >= 2);
        // The worst moment: the worker is done, its answer is on the way.
        Site site(false);
        Device a(&wall);
        QVERIFY(a.open());
        a.keys->delayMs = 100;
        std::optional<SyncFailure> connected, off;
        a.sync->connectTo(site.endpoint, site.username, site.password, [&](const SyncFailure& f) { connected = f; });
        QVERIFY(waitFor([&] {
            if (a.keys->writes == 0) return false;
            QThread::msleep(300);                       // this thread hears nothing until it has left
            a.sync->disconnectLocation([&](const SyncFailure& f) { off = f; });
            return true;
        }));
        QVERIFY(waitFor([&] { return connected && off; }));
        FAILS(*connected, SyncError::Cancelled);
        OK(*off);
        QVERIFY(!a.peer.store.readLaterLocation() && a.keys->values().isEmpty());
        QCOMPARE(a.state(), State::Off);
    }

    // And the app quits before the connection has answered.
    void quittingAfterACancelledConnectionLeavesNothing() {
        qint64 wall = kStart;
        Site site(false);
        Device a(&wall);
        QVERIFY(a.open());
        a.keys->delayMs = 200;
        a.sync->connectTo(site.endpoint, site.username, site.password, [](const SyncFailure&) {});
        QVERIFY(waitFor([&] { return a.keys->writes > 0; }));
        QVERIFY(a.peer.store.readLaterLocation());      // the library comes first
        a.sync->disconnectLocation();
        a.sync.reset();
        QVERIFY(!a.peer.store.readLaterLocation());
        QVERIFY(a.keys->values().isEmpty());
        QVERIFY(a.begin());
        QCOMPARE(a.state(), State::Off);
    }

    void aDisconnectThatCannotBeStoredCanBeRepeated() {
        qint64 wall = kStart;
        Site site(false);
        Device a(&wall);
        QVERIFY(a.open());
        OK(a.connectTo(site));
        a.sync->setTiming({0, 10, 10, 10, 10, 0});
        Store holder;
        QVERIFY(holder.open(a.peer.path()) && holder.beginBulk(true));       // another program writes, for long
        FAILS(a.disconnectLocation(), SyncError::LocalWrite);
        QVERIFY(holder.endBulk(true));
        site.relay->requests.clear();
        a.peer.save(kOne, "One");
        QTest::qWait(100);
        QCOMPARE(site.relay->requests, QStringList());                       // still, nothing goes out
        QVERIFY(a.peer.store.readLaterLocation() && !a.keys->values().isEmpty());
        QCOMPARE(a.sync->status().nextAttempt, 0);
        OK(a.disconnectLocation());
        QCOMPARE(a.state(), State::Off);
        QVERIFY(!a.peer.store.readLaterLocation() && a.keys->values().isEmpty());
    }

    // Quitting right after a disconnect, with the keyring slow to answer the sync that was running.
    void quittingAfterADisconnectRemovesThePassword() {
        qint64 wall = kStart;
        Site site(false);
        Device a(&wall);
        QVERIFY(a.open());
        OK(a.connectTo(site));
        site.relay->requests.clear();
        a.keys->delayMs = 2500;
        a.sync->syncNow();
        QTest::qWait(20);
        a.sync->disconnectLocation();
        a.sync.reset();
        QVERIFY(a.keys->values().isEmpty());
        QVERIFY(!a.peer.store.readLaterLocation());
        QCOMPARE(site.relay->requests, QStringList());
    }

    void onlyOneConnectionWins() {
        qint64 wall = kStart;
        Site site(false);
        Device a(&wall);
        QVERIFY(a.open());
        QList<SyncFailure> answers;
        for (int i = 0; i < 2; ++i) a.sync->connectTo(site.endpoint, site.username, site.password, [&](const SyncFailure& f) { answers << f; });
        QTRY_COMPARE_WITH_TIMEOUT(answers.size(), 2, kPatience);
        QVERIFY(a.settle());
        OK(answers[0]);
        FAILS(answers[1], SyncError::Refused);
        QCOMPARE(a.keys->values().size(), 1);
        SYNCED(a);
        // Another process of the same library turned it off: this one stops too.
        Store other;
        QVERIFY(other.open(a.peer.path()) && other.disconnectReadLater());
        site.relay->requests.clear();
        QCOMPARE(a.syncNow().state, State::Off);
        QVERIFY(site.relay->requests.isEmpty());
    }

    // Where the password and the address may be seen: nowhere but the keyring, and the library for the address.
    void theCredentialsStayInTheKeyring() {
        qint64 wall = kStart;
        Site site(false);
        site.fake->username = site.username = "someone-4711";
        site.fake->password = site.password = "made-up-Secret-0815";
        const QByteArray basic = (site.username.toUtf8() + ':' + site.password).toBase64();
        Device a(&wall);
        QVERIFY(a.open());
        a.peer.save(kOne, "One");
        QStringList messages;
        logged.clear();
        const auto handler = qInstallMessageHandler(keepLog);
        const auto restore = qScopeGuard([&] { qInstallMessageHandler(handler); });
        messages << a.connectTo(site).message;
        for (int status : {200, 302, 400, 401, 403, 404, 409, 412, 423, 429, 500, 507}) {
            site.fake->before = [&](const FakeWebDav::Request&, const QString&) -> std::optional<FakeWebDav::Response> {
                FakeWebDav::Response out;
                out.status = status;
                out.headers.insert("Location", "/" + site.username + "/" + site.password);
                out.body = site.password;
                return out;
            };
            a.peer.tag(kOne, QString::number(status));
            messages << a.syncNow().failure.message << a.signIn(site.password).message << a.preview(site).failure.message;
        }
        site.relay->offline = true;
        messages << a.syncNow().failure.message;
        qInstallMessageHandler(handler);
        QVERIFY(logged.size() >= 10);
        for (const QString& text : messages + logged)
            for (const QString& secret : {site.username, QString::fromUtf8(site.password), QString::fromLatin1(basic), QStringLiteral("remote.php")})
                QVERIFY2(!text.contains(secret), qPrintable(text));
        // The library knows where and who, not the password; its files hold it nowhere.
        QCOMPARE(a.peer.store.readLaterLocation()->username, site.username);
        QVERIFY(contains(a.peer.dir.path(), site.username.toUtf8()));
        QVERIFY(!contains(a.peer.dir.path(), site.password) && !contains(a.peer.dir.path(), basic));
        // The keyring's entry does not say where the password belongs.
        for (const auto& slot : a.keys->values().keys()) QVERIFY(QRegularExpression("^[0-9a-f]{64}$").match(slot).hasMatch());
        const auto files = site.fake->nodes;
        for (const auto& node : files) QVERIFY(!node.data.contains(site.password) && !node.data.contains(site.username.toUtf8()));
    }

    // An import holds the library's writer for a while; sync waits for it and then runs.
    void syncWaitsForAnImport() {
        qint64 wall = kStart;
        Site site(false);
        Device a(&wall);
        QVERIFY(a.open());
        OK(a.connectTo(site));
        site.relay->requests.clear();
        std::atomic_bool release = false;
        bool imported = false;
        a.peer.store.publishImport(this, [] { return true; }, [&](Store&) -> QString {
            while (!release) QThread::msleep(5);
            return {};
        }, [&](const QString&) { imported = true; });
        QVERIFY(a.peer.store.publishingImport());
        a.sync->syncNow();
        a.sync->syncNow();
        QCOMPARE(a.state(), State::Idle);            // not in a transaction that would wait and fail
        QTest::qWait(100);
        QVERIFY(site.relay->requests.isEmpty());
        release = true;
        QTRY_VERIFY_WITH_TIMEOUT(imported && !site.relay->requests.isEmpty(), kPatience);
        QVERIFY(a.settle());
        QVERIFY2(good(a.sync->status()), qPrintable(describe(a.sync->status())));
        a.sync->disconnectLocation();
    }
};

// One sync of a library that is connected already, as Rill does it after it starts.
static int syncChild(const QStringList& args) {
    qint64 wall = args.at(3).toLongLong();
    Store store;
    if (!store.open(args.at(1))) return 3;
    store.setReadLaterClock([&] { return wall; });
    auto keys = std::make_shared<AnyKeyring>();
    keys->password = fromArgument(args.at(2));
    ReadLaterSync sync(store, keys);
    sync.setClock([&] { return wall; });
    sync.setTiming({0, int(kHour), int(kHour), int(kHour), int(kHour), 0});
    sync.start();
    if (!waitFor([&] { return sync.status().state == State::Syncing; })) return 5;
    if (!waitFor([&] { return sync.status().state != State::Syncing; })) return 5;
    QTextStream(stdout) << describe(sync.status());
    return good(sync.status()) ? 0 : 4;
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments().mid(1);
    if (args.value(0) == "--sync-child" && args.size() == 4) return syncChild(args);
    tst_readlatersync test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_readlatersync.moc"
