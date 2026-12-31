#include <QtTest>
#include <QSqlQuery>
#include "../core/FakeKeyring.h"
#include "../core/FakeHttpServer.h"
#include "../core/FakeSource.h"
#include "../core/FakeWebDav.h"
#include "../core/ReadLaterPeer.h"
#include "AppController.h"
#include "Settings.h"
#include "reader/OfflineImageCache.h"
#include "reader/ReaderExtractor.h"
#include "FakeLookupImageCache.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"

// Read Later sync as the window uses it (RILL-58): what the person is told, the recovered notes, the
// export, and the text of pages that arrive from another device.

using namespace rill;

namespace {

constexpr int kHour = 60 * 60'000;
const QString kOne = QStringLiteral("https://example.org/one");
const QString kTwo = QStringLiteral("https://example.org/two");

QString page(int n) { return QStringLiteral("https://example.org/page%1").arg(n); }
QString site(int n) { return QStringLiteral("https://site%1.example/page").arg(n); }

struct CountingKeyring : FakeKeyring {
    std::atomic_int reads = 0;
    QByteArray read(const QString& slot) override { ++reads; return FakeKeyring::read(slot); }
};

// Keeps every request until the test answers it.
class HeldExtractor : public ReaderExtractor {
public:
    HeldExtractor() : ReaderExtractor(nullptr) {}
    struct Request { QString url; std::function<void(ExtractResult)> done; };
    QList<Request> held;
    QStringList asked;
    QString more;                                       // at the end of every text
    int byThePerson = 0;
    void extractPublic(const QUrl& url, std::function<void(ExtractResult)> done) override { extract(url, std::move(done)); --byThePerson; }
    void extract(const QUrl& url, std::function<void(ExtractResult)> done) override {
        ++byThePerson;
        asked << url.toString();
        held.append({url.toString(), std::move(done)});
    }
    void succeed(const QString& title = QStringLiteral("The website's title")) {
        auto request = held.takeFirst();
        ExtractResult r;
        r.ok = r.answered = true;
        r.title = title;
        r.contentHtml = "<p>TEXT-OF " + request.url + "</p>" + more;
        request.done(r);
    }
    void fail(bool answered = true, const QString& title = {}) {
        auto request = held.takeFirst();
        ExtractResult r;
        r.title = title;
        r.error = answered ? QStringLiteral("HTTP 404") : QStringLiteral("timed out");
        r.answered = answered;
        request.done(r);
    }
};

class CopyingApp : public AppController {
public:
    using AppController::AppController;
    QStringList copies;
private:
    void copyText(const QString& text) override { copies << text; }
};

// One installation with its window's controller. The clocks are the real ones: what matters here is told
// in states and counts.
struct Device {
    static inline qint64 wall = 0;
    Peer peer{&wall};
    std::shared_ptr<CountingKeyring> keys = std::make_shared<CountingKeyring>();
    HeldExtractor extractor;
    QStringList messages;
    std::unique_ptr<SyncEngine> engine;
    std::unique_ptr<Settings> settings;
    std::unique_ptr<ThemeProvider> theme;
    std::unique_ptr<CopyingApp> app;
    ReadLaterController::Options options;

    Device() {
        // Behind the sync's own clock, so that a test can save one page after the other and none in the future.
        wall = QDateTime::currentMSecsSinceEpoch() - 60'000;
        options.keys = keys;
        options.notesFile = peer.dir.filePath("cache/notes.json");
        // Nothing by itself: the tests call syncNow().
        options.timing = {kHour, kHour, kHour, kHour, kHour, 0};
        options.pages.pauseMs = 0;
    }
    ~Device() { quit(); }
    bool open() { return peer.open() && launch(); }
    // What the next refresh of a local feed brings. Offline, the feed does not answer.
    QList<ParsedItem> news;
    bool online = true;
    // A feed with a rule that saves everything new in it.
    bool followFeed() {
        const auto local = peer.store.accountByKind("local");
        FeedRecord f; f.accountId = local ? local->id : 0; f.url = "https://example.org/feed"; f.title = "Feed";
        FilterRule rule; rule.kind = FilterRule::Kind::Act; rule.saveLater = true;
        rule.feedId = peer.store.upsertFeed(f);
        return rule.feedId && peer.store.saveFilterRule(rule).error.isEmpty() && refresh();      // the backlog
    }
    void publish(const QString& url, const QString& title) {
        ParsedItem it; it.guid = it.url = url; it.title = title; it.publishedAt = QDateTime::currentDateTimeUtc();
        news << it;
    }
    bool refresh() {
        QSignalSpy finished(engine.get(), &SyncEngine::finished);
        engine->refreshAll(true);
        return finished.count() || finished.wait();
    }
    bool launch() {
        engine = std::make_unique<SyncEngine>(peer.store);
        engine->setSourceFactory([this](const AccountRecord& account, QObject* parent) -> Source* {
            if (account.kind != "local") return nullptr;
            auto* source = new FakeSource(parent);
            for (const auto& feed : peer.store.feeds(account.id)) {
                FeedFetchResult r;
                r.feedId = feed.id; r.requestedUrl = feed.url; r.addressRevision = feed.addressRevision;
                if (online) r.feed.items = news; else r.error = "timeout";
                source->batch.results << r;
            }
            return source;
        });
        settings = std::make_unique<Settings>(peer.dir.filePath("settings.ini"));
        theme = std::make_unique<ThemeProvider>(peer.dir.path());
        theme->setFontResolver([](const QString&) { return "T"; });
        app = std::make_unique<CopyingApp>(peer.store, *engine, *settings, *theme, &extractor);
        app->ensureDefaultAccounts();
        QObject::connect(app.get(), &AppController::toast, app.get(), [this](const QString& text) { messages << text; });
        later().start(options);
        return true;
    }
    bool launchAgain() { quit(); return launch(); }
    void quit() { app.reset(); theme.reset(); settings.reset(); engine.reset(); }
    ReadLaterController& later() const { return *app->readLater(); }
    QVariant status(const char* key) const { return later().status().value(key); }
    QString state() const { return status("state").toString(); }

    QVariantMap preview(const FakeWebDav& server, const QString& password) {
        QSignalSpy found(&later(), &ReadLaterController::previewReady);
        later().preview(server.endpoint(), server.username, password);
        return found.count() || found.wait(30'000) ? found.first().first().toMap() : QVariantMap{};
    }
    // "" when it went well.
    QString connectTo(const FakeWebDav& server) { return connectTo(server, QString::fromUtf8(server.password)).value(0).toString(); }
    QVariantList connectTo(const FakeWebDav& server, const QString& password) {
        QSignalSpy finished(&later(), &ReadLaterController::connectFinished);
        later().connectTo(server.endpoint(), server.username, password);
        if (!finished.count() && !finished.wait(30'000)) return {"no answer in the test"};
        const QVariantList answer = finished.first();
        return QTest::qWaitFor([&] { return state() != "syncing"; }, 30'000) ? answer : QVariantList{"the first sync goes on"};
    }
    // One whole sync, successful or not.
    bool sync() {
        if (!QTest::qWaitFor([&] { return state() != "syncing"; }, 30'000)) return false;
        later().syncNow();
        return QTest::qWaitFor([&] { return state() != "syncing"; }, 30'000);
    }
    // The attempts written down for a page, and the pages asked for since the last call.
    int attempts(const QString& url) const {
        QFile f(options.notesFile);
        const auto all = f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object().value("attempts").toObject() : QJsonObject{};
        return all.value(peer.store.savedItemUid(peer.article(url)).value_or(QString())).toArray().at(0).toInt();
    }
    // Answers every page that is asked for: "ok", "404" or "" for silence. It ends once none was for `quietMs`, which
    // must be well over a rest that it is to outlast.
    QStringList serve(const std::function<QString(const QString& url)>& answer, int quietMs = 150) {
        QStringList urls;
        while (QTest::qWaitFor([&] { return !extractor.held.isEmpty(); }, quietMs)) {
            urls << extractor.held.first().url;
            const auto what = answer(urls.last());
            if (what == u"ok") extractor.succeed(); else extractor.fail(!what.isEmpty());
        }
        return urls;
    }
    QString text(const QString& url) const { return peer.store.article(peer.article(url)).value_or(ArticleRecord{}).readerHtml; }
};

bool converge(Device& a, Device& b) {
    return a.sync() && b.sync() && a.sync() && b.sync() && firstDifference(a.peer.dump(), b.peer.dump()).isEmpty()
        && firstDifference(a.peer.view(), b.peer.view()).isEmpty();
}

bool contains(const FakeWebDav& server, const QByteArray& needle) {
    return std::any_of(server.nodes.cbegin(), server.nodes.cend(), [&](const auto& n) { return n.data.contains(needle); });
}

}

class tst_readlatercontroller : public QObject {
    Q_OBJECT

private slots:
    // ---- off ---------------------------------------------------------------------------------------

    void nothingHappensWithoutAConnection() {
        FakeWebDav server;
        Device a;
        a.options.timing = {0, 1, 0, 0, 0, 0};          // whatever would run runs at once
        QVERIFY(a.open());
        QVERIFY(a.peer.save(kOne, "One") && a.peer.star(kOne));
        a.later().syncNow();
        QTest::qWait(300);                              // no state to wait for: nothing is meant to happen
        QCOMPARE(a.state(), QStringLiteral("off"));
        QVERIFY(a.status("available").toBool() && !a.status("connected").toBool());
        QVERIFY(a.later().notice().isEmpty() && a.later().notes().isEmpty() && a.later().notesError().isEmpty());
        QVERIFY(!a.peer.store.readLaterSyncState());
        QCOMPARE(a.keys->reads + a.keys->writes + a.keys->removals, 0);
        QVERIFY(server.http.requests.isEmpty() && a.extractor.asked.isEmpty());
        QVERIFY(!QFile::exists(a.options.notesFile));
    }

    void aLibraryInMemoryCannotSync() {
        QTemporaryDir dir;
        Store store;
        QVERIFY(store.open(":memory:"));
        SyncEngine engine(store);
        Settings settings(dir.filePath("settings.ini"));
        ThemeProvider theme(dir.path());
        AppController app(store, engine, settings, theme, nullptr);
        QVERIFY(!app.readLater()->status().value("available").toBool());
        ReadLaterController::Options options;
        options.keys = std::make_shared<FakeKeyring>();
        app.readLater()->start(options);
        QVERIFY(!app.readLater()->status().value("available").toBool());
        QVERIFY(app.readLater()->status().value("reason").toString().contains("not in a file"));
    }

    // ---- the connection ----------------------------------------------------------------------------

    void aPreviewWritesNothing() {
        FakeWebDav server(false);
        Device a, b;
        QVERIFY(a.open() && b.open());
        QVERIFY(a.peer.save(kOne, "One") && a.peer.save(kTwo, "Two") && b.peer.save(kTwo, "Two"));
        auto found = a.preview(server, QString::fromUtf8(server.password));
        QCOMPARE(found.value("error").toString(), QString());
        QCOMPARE(found.value("folderExists"), false);
        QCOMPARE(found.value("here"), 2);
        QVERIFY(found.value("lines").toStringList().first().contains("does not exist yet"));
        QVERIFY(server.nodes.isEmpty());
        for (const auto& request : server.takeLog()) QVERIFY2(request.startsWith("PROPFIND ") || request.startsWith("GET "), qPrintable(request));
        QVERIFY(!a.peer.store.readLaterSyncState() && !a.peer.store.readLaterLocation());
        QCOMPARE(a.keys->writes, 0);
        QCOMPARE(a.state(), QStringLiteral("off"));

        QCOMPARE(a.connectTo(server), QString());
        const auto nodes = server.nodes;
        found = b.preview(server, QString::fromUtf8(server.password));
        QCOMPARE(found.value("there"), 2);
        QCOMPARE(found.value("both"), 1);
        QCOMPARE(found.value("devices"), 1);
        QVERIFY(found.value("lines").toStringList().join(' ').contains("1 link saved here, 2 at the location, 1 on both sides."));
        QCOMPARE(server.nodes, nodes);
        QVERIFY(!b.peer.store.readLaterSyncState());
    }

    void whatToCorrect_data() {
        QTest::addColumn<QString>("username");
        QTest::addColumn<QString>("password");
        QTest::addColumn<QString>("field");
        QTest::addColumn<bool>("asks");                 // whether the server hears of it
        const QString user = FakeWebDav().username, password = QString::fromUtf8(FakeWebDav().password);
        QTest::newRow("no user name") << "" << password << "username" << false;
        QTest::newRow("a colon in the user name") << "a:b" << password << "username" << false;
        QTest::newRow("no password") << user << "" << "password" << false;
        QTest::newRow("a wrong password") << user << "wrong" << "password" << true;
    }
    void whatToCorrect() {
        QFETCH(QString, username); QFETCH(QString, password); QFETCH(QString, field); QFETCH(bool, asks);
        FakeWebDav server;
        Device a;
        QVERIFY(a.open());
        server.username = username.isEmpty() || username.contains(':') ? server.username : username;
        QSignalSpy previewed(&a.later(), &ReadLaterController::previewReady), finished(&a.later(), &ReadLaterController::connectFinished);
        a.later().preview(server.endpoint(), username, password);
        QTRY_COMPARE_WITH_TIMEOUT(previewed.count(), 1, 30'000);
        const auto answer = previewed.first().first().toMap();
        QVERIFY(!answer.value("error").toString().isEmpty());
        QCOMPARE(answer.value("field").toString(), field);
        QVERIFY(!answer.value("error").toString().contains(password) || password.isEmpty());
        a.later().connectTo(server.endpoint(), username, password);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 30'000);
        QCOMPARE(finished.first().at(2).toString(), field);
        QCOMPARE(!server.http.requests.isEmpty(), asks);
        QVERIFY(server.nodes.value("").folder && server.nodes.size() == 1);
        QCOMPARE(a.state(), QStringLiteral("off"));
        QCOMPARE(a.keys->writes, 0);
    }

    void anAddressThatIsNoWebDavFolder() {
        FakeHttpServer site;
        site.fallback = [](const auto&) { return FakeHttpServer::Response{200, "<html>Welcome</html>", {{"Content-Type", "text/html"}}}; };
        Device a;
        QVERIFY(a.open());
        QSignalSpy previewed(&a.later(), &ReadLaterController::previewReady);
        a.later().preview(site.baseUrl() + "/files", "me", "secret");
        QTRY_COMPARE_WITH_TIMEOUT(previewed.count(), 1, 30'000);
        const auto answer = previewed.first().first().toMap();
        QCOMPARE(answer.value("field").toString(), QStringLiteral("address"));
        QVERIFY(answer.value("advice").toString().contains("WebDAV address"));
    }

    void twoLibrariesComeTogether() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open());
        FeedRecord feed;
        feed.accountId = a.peer.store.accountByKind("local")->id;
        feed.url = "https://feeds.example/PRIVATE-FEED";
        feed.title = "PRIVATE-FEED";
        const auto privateFeed = a.peer.store.upsertFeed(feed);
        ParsedItem unrelated;
        unrelated.guid = "PRIVATE-ARTICLE"; unrelated.url = "https://feeds.example/PRIVATE-ARTICLE"; unrelated.title = "PRIVATE-ARTICLE";
        QVERIFY(a.peer.store.upsertArticles(privateFeed, {unrelated}, 1).ok);
        QVERIFY(a.peer.save(kOne, "One") && a.peer.tag(kOne, "Work") && b.peer.save(kTwo, "Two") && b.peer.star(kTwo));
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        QVERIFY(converge(a, b));
        QCOMPARE(a.peer.dump().size(), 2);
        // Offline on both, then together again.
        server.before = [](const auto&, const QString&) { FakeHttpServer::Response r; r.drop = true; return std::optional(r); };
        QVERIFY(a.peer.tag(kTwo, "Home") && a.peer.read(kOne) && b.peer.tag(kTwo, "Trip") && b.peer.star(kOne));
        QVERIFY(a.sync() && b.sync());
        QCOMPARE(a.state(), QStringLiteral("waiting"));
        QVERIFY(a.status("unsent").toInt() == 2 && b.status("unsent").toInt() == 2);
        QCOMPARE(a.later().notice(), QStringLiteral("Read Later is not syncing"));
        QVERIFY(!a.status("problem").toString().isEmpty() && a.status("advice").toString().contains("tries again by itself"));
        QVERIFY(a.status("nextAttempt").toLongLong() > QDateTime::currentMSecsSinceEpoch());
        server.before = {};
        QVERIFY(converge(a, b));
        QCOMPARE(a.peer.tags(kTwo), (QStringList{"Home", "Trip"}));
        QCOMPARE(a.state(), QStringLiteral("idle"));
        QCOMPARE(a.status("unsent"), 0);
        QVERIFY(a.status("lastSuccess").toLongLong() > 0 && a.status("problem").toString().isEmpty() && a.later().notice().isEmpty());
        // Nothing but Read Later left, and no page text.
        QVERIFY(contains(server, kOne.toUtf8()) && !contains(server, "PRIVATE-") && !contains(server, "BODY-MARKER"));
        QVERIFY(!contains(server, server.password));
    }

    void aRefusedPasswordAsksForSignIn() {
        FakeWebDav server;
        Device a;
        QVERIFY(a.open() && a.peer.save(kOne, "One"));
        QCOMPARE(a.connectTo(server), QString());
        server.password = "changed on the website";
        QVERIFY(a.peer.star(kOne) && a.sync());
        QCOMPARE(a.state(), QStringLiteral("signIn"));
        QCOMPARE(a.later().notice(), QStringLiteral("Read Later sync: sign in again"));
        QVERIFY(a.status("advice").toString().startsWith("Sign in again."));
        QCOMPARE(a.status("nextAttempt"), 0);
        QSignalSpy finished(&a.later(), &ReadLaterController::signInFinished);
        a.later().signIn("still wrong");
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 30'000);
        QVERIFY(!finished.takeFirst().at(0).toString().isEmpty());
        QCOMPARE(a.state(), QStringLiteral("signIn"));
        a.later().signIn(QString::fromUtf8(server.password));
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 30'000);
        QCOMPARE(finished.takeFirst().at(0).toString(), QString());
        QTRY_COMPARE_WITH_TIMEOUT(a.state(), QStringLiteral("idle"), 30'000);
        QCOMPARE(a.status("unsent"), 0);
        QVERIFY(a.later().notice().isEmpty());
    }

    void aConnectionGoesOnAfterARestartAndEndsWithDisconnect() {
        FakeWebDav server;
        Device a;
        QVERIFY(a.open() && a.peer.save(kOne, "One"));
        QCOMPARE(a.connectTo(server), QString());
        const auto dump = a.peer.dump();
        a.quit();
        a.options.timing.startMs = 0;
        const auto before = server.http.requests.size();
        QVERIFY(a.launch());
        QVERIFY(a.status("connected").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(a.state() == "idle" && server.http.requests.size() > before, 30'000);

        const auto files = server.nodes;
        QVERIFY(a.peer.star(kOne));
        QCOMPARE(a.later().disconnectLocation(), QString());
        QCOMPARE(a.state(), QStringLiteral("off"));
        QVERIFY(!a.status("connected").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(a.keys->values().isEmpty(), 30'000);
        QTRY_VERIFY(!a.messages.isEmpty());
        QVERIFY(a.messages.last().contains("Everything saved stays here"));
        const auto connections = server.http.requests.size();
        a.quit();
        a.options.timing = {0, 1, 0, 0, 0, 0};
        QVERIFY(a.launch());
        QVERIFY(a.peer.save(kTwo, "Two"));
        a.later().syncNow();
        QTest::qWait(300);                              // no state to wait for: nothing is meant to happen
        QCOMPARE(server.http.requests.size(), connections);
        QCOMPARE(server.nodes, files);
        QCOMPARE(a.peer.dump().size(), dump.size() + 1);
        // The star that was never sent is still waiting, and goes with the next connection.
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(a.status("unsent"), 0);
        Device b;
        QVERIFY(b.open());
        QCOMPARE(b.connectTo(server), QString());
        QVERIFY(firstDifference(a.peer.dump(), b.peer.dump()).isEmpty());
    }

    void otherDevicesFilesThatCannotBeUsed() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open() && a.peer.save(kOne, "One") && b.peer.save(kTwo, "Two"));
        QCOMPARE(a.connectTo(server), QString());
        const auto own = server.nodes.keys();
        QCOMPARE(b.connectTo(server), QString());
        for (auto it = server.nodes.begin(); it != server.nodes.end(); ++it)
            if (!it->folder && !own.contains(it.key()) && !it.key().endsWith("head.json")) server.put(it.key(), "not a segment");
        QVERIFY(a.sync());
        const auto waiting = a.status("waiting").toStringList();
        QCOMPARE(waiting.size(), 1);
        QVERIFY2(waiting.first().contains("cannot be used"), qPrintable(waiting.first()));
        QCOMPARE(a.later().notice(), QStringLiteral("Read Later sync: some changes are missing"));
        // However many of its files a device has written with a newer Rill, it is one device.
        for (auto it = server.nodes.begin(); it != server.nodes.end(); ++it) {
            if (it->folder || own.contains(it.key())) continue;
            const auto device = it.key().section('/', 1, 1), name = it.key().section('/', 2);
            const QString kind = name == "head.json" ? "head" : name.startsWith("snap-") ? "snapshot" : "segment";
            server.put(it.key(), readlater::encode(kind, device, {}, readlater::kFormatVersion + 1));
        }
        QVERIFY(a.sync());
        QVERIFY(a.later().sync()->status().waiting.size() > 1);
        QCOMPARE(a.status("waiting").toStringList(),
                 QStringList{"Another device writes files that need a newer Rill. Update Rill on this computer to get its changes."});
        QCOMPARE(a.later().notice(), QStringLiteral("Read Later sync: update Rill"));
    }

    // ---- recovered notes ---------------------------------------------------------------------------

    void aRecoveredNoteStaysUntilItIsDismissed() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open() && a.peer.save(kOne, "One") && a.peer.save(kTwo, "Two"));
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        QVERIFY(converge(a, b));
        // B deletes the page while A, offline, writes a note on it.
        QVERIFY(a.peer.highlight(kOne, "a passage", 3, "worth keeping") && b.peer.remove(kOne));
        QVERIFY(converge(a, b));
        QVERIFY(!a.peer.article(kOne) && !b.peer.article(kOne));
        for (auto* device : {&a, &b}) {
            QTRY_COMPARE_WITH_TIMEOUT(device->later().notes().size(), 1, 30'000);
            const auto note = device->later().notes().first().toMap();
            QCOMPARE(note.value("url").toString(), kOne);
            QCOMPARE(note.value("quote").toString(), QStringLiteral("a passage"));
            QCOMPARE(note.value("note").toString(), QStringLiteral("worth keeping"));
            QVERIFY(note.value("dismissable").toBool());
            QCOMPARE(device->later().notice(), QStringLiteral("1 recovered note"));
        }
        // Seen notes are not announced again, not even after a restart. They stay listed.
        a.later().markNotesSeen();
        QVERIFY(a.later().notice().isEmpty());
        a.quit();
        QVERIFY(a.launch());
        QTRY_COMPARE_WITH_TIMEOUT(a.later().notes().size(), 1, 30'000);
        QVERIFY(a.later().notice().isEmpty());

        const auto id = a.later().notes().first().toMap().value("id").toString(), key = a.later().notes().first().toMap().value("key").toString();
        a.later().copyNote(kOne, id);
        QCOMPARE(a.app->copies.size(), 1);
        for (const auto& part : {QStringLiteral("a passage"), QStringLiteral("worth keeping"), kOne}) QVERIFY(a.app->copies.first().contains(part));
        QCOMPARE(a.later().notes().size(), 1);

        // The notes outlive the connection.
        QCOMPARE(a.later().disconnectLocation(), QString());
        QCOMPARE(a.later().notes().size(), 1);
        QCOMPARE(a.connectTo(server), QString());

        QSignalSpy changed(&a.later(), &ReadLaterController::notesChanged);
        QCOMPARE(a.later().dismissNote(kOne, id, key), QString());
        QVERIFY(a.later().notes().isEmpty());           // at once, not after the next reading
        QVERIFY(!a.later().dismissNote(kOne, id, key).isEmpty());
        QVERIFY(converge(a, b));
        QTRY_VERIFY_WITH_TIMEOUT(b.later().notes().isEmpty(), 30'000);
        QVERIFY(b.later().notice().isEmpty() && a.later().notes().isEmpty());
        QCOMPARE(b.peer.dump().size(), 1);
    }

    void notesThatCannotBeReadAreNotCalledNone() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open() && a.peer.save(kOne, "One"));
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        QVERIFY(converge(a, b));
        QVERIFY(a.peer.highlight(kOne, "a passage", 3, "worth keeping") && b.peer.remove(kOne) && converge(a, b));
        QTRY_COMPARE_WITH_TIMEOUT(a.later().notes().size(), 1, 30'000);
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "other");
            db.setDatabaseName(a.peer.path());
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("SELECT name, sql FROM sqlite_master WHERE type = 'table' AND name LIKE 'readlater%record%'") && q.next());
            const auto table = q.value(0).toString();
            const auto column = q.value(1).toString().contains("data") ? QStringLiteral("data") : QStringLiteral("record");
            QVERIFY2(QSqlQuery(db).exec(QStringLiteral("UPDATE %1 SET %2 = 'damaged'").arg(table, column)), qPrintable(q.value(1).toString()));
        }
        QSqlDatabase::removeDatabase("other");
        a.later().refresh();
        QTRY_VERIFY_WITH_TIMEOUT(!a.later().notesError().isEmpty(), 30'000);
        QCOMPARE(a.later().notes().size(), 1);          // what was read before
    }

    // While the person looks at a recovered note, or at the question whether to dismiss it, another device
    // adds a text to it. Nobody here has read that one, so it is not dismissed with the other.
    void aNoteThatChangedMeanwhileIsNotDismissed() {
        FakeWebDav server;
        Device a, b, c;
        QVERIFY(a.open() && b.open() && c.open() && a.peer.save(kOne, "One") && a.peer.highlight(kOne, "a passage", 3, "first"));
        for (auto* device : {&a, &b, &c}) QCOMPARE(device->connectTo(server), QString());
        QVERIFY(b.peer.remove(kOne) && a.peer.note(kOne, "a passage", "written here") && c.peer.note(kOne, "a passage", "written elsewhere"));
        QVERIFY(converge(a, b));
        QTRY_COMPARE_WITH_TIMEOUT(a.later().notes().size(), 1, 30'000);
        const auto note = a.later().notes().first().toMap();
        QCOMPARE(note.value("note").toString(), QStringLiteral("written here"));
        const auto dismiss = [&](const QVariantMap& n) { return a.later().dismissNote(n["url"].toString(), n["id"].toString(), n["key"].toString()); };
        QVERIFY(c.sync() && a.sync());
        QVERIFY(dismiss(note).contains("changed meanwhile"));
        const auto texts = [&] {
            const auto n = a.later().notes().value(0).toMap();
            QStringList out = n["conflicts"].toStringList() << n["note"].toString();
            out.sort();
            return out;
        };
        QTRY_COMPARE_WITH_TIMEOUT(texts(), (QStringList{"written elsewhere", "written here"}), 30'000);
        QCOMPARE(dismiss(a.later().notes().first().toMap()), QString());
        QVERIFY(a.sync() && converge(b, c));
        for (auto* device : {&a, &b, &c}) QTRY_VERIFY_WITH_TIMEOUT(device->later().notes().isEmpty(), 30'000);
    }

    // ---- export ------------------------------------------------------------------------------------

    void theExportHoldsEverything() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open() && a.peer.save(kOne, "One") && a.peer.save(kTwo, "Two") && a.peer.tag(kTwo, "Work"));
        const QString path = a.peer.dir.filePath("later.json");
        QCOMPARE(a.later().exportTo(path), QStringLiteral("Exported 2 saved links"));
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        QVERIFY(converge(a, b));
        QVERIFY(a.peer.highlight(kOne, "a passage", 3, "worth keeping") && b.peer.remove(kOne) && converge(a, b));
        QCOMPARE(a.later().exportTo(path), QStringLiteral("Exported 1 saved link and 1 recovered note"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto data = file.readAll();
        const auto json = QJsonDocument::fromJson(data).object();
        QCOMPARE(json["items"].toArray().first()["url"].toString(), kTwo);
        QCOMPARE(json["recovered_notes"].toArray().size(), 1);
        QVERIFY(data.contains("worth keeping") && !data.contains("BODY-MARKER"));
        QVERIFY(a.later().exportTo(a.peer.dir.filePath("no/such/folder.json")).startsWith("Error: "));
    }

    // ---- pages that arrive ---------------------------------------------------------------------------

    void arrivingPagesGetTheirTextOneAtATime() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open());
        for (int i = 1; i <= 5; ++i) {
            Device::wall += 1000;
            QVERIFY(a.peer.save(page(i), QStringLiteral("Title %1").arg(i)));
        }
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        QCOMPARE(b.peer.dump().size(), 5);
        QVERIFY(a.extractor.asked.isEmpty());           // its own pages have their text
        // The latest first, and the next one only when this one is over.
        for (int i = 5; i >= 1; --i) {
            QTRY_COMPARE_WITH_TIMEOUT(b.extractor.held.size(), 1, 30'000);
            QCOMPARE(b.extractor.held.first().url, page(i));
            QCOMPARE(b.extractor.asked.size(), 6 - i);
            b.extractor.succeed();
            QVERIFY(b.text(page(i)).contains("TEXT-OF " + page(i)));
        }
        // The titles stay the synced ones, and getting the text is no change to send.
        QCOMPARE(b.status("unsent"), 0);
        QVERIFY(converge(a, b));
        QCOMPARE(b.peer.store.article(b.peer.article(page(3)))->title, QStringLiteral("Title 3"));
        QCOMPARE(b.extractor.asked.size(), 5);
        QVERIFY(QJsonDocument::fromJson([&] { QFile f(b.options.notesFile); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("{}"); }())
                    .object().value("attempts").toObject().isEmpty());
    }

    // A crash or a quit while a page is fetched loses nothing and repeats nothing.
    void aRestartGoesOnWithThePagesThatWait() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open());
        for (int i = 1; i <= 3; ++i) { Device::wall += 1000; QVERIFY(a.peer.save(page(i), "T")); }
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        QTRY_COMPARE_WITH_TIMEOUT(b.extractor.held.size(), 1, 30'000);
        b.extractor.succeed();
        QTRY_COMPARE_WITH_TIMEOUT(b.extractor.held.size(), 1, 30'000);
        QCOMPARE(b.extractor.held.first().url, page(2));
        b.quit();
        b.extractor.succeed();                          // too late: the window is gone
        b.extractor.asked.clear();
        QVERIFY(b.text(page(2)).isEmpty());
        QVERIFY(b.launch());
        QTest::qWait(100);                              // not before a sync has shown that there is a connection
        QVERIFY(b.extractor.asked.isEmpty());
        QVERIFY(b.sync());
        for (const int i : {2, 1}) {
            QTRY_COMPARE_WITH_TIMEOUT(b.extractor.held.size(), 1, 30'000);
            QCOMPARE(b.extractor.held.first().url, page(i));
            b.extractor.succeed();
        }
        QCOMPARE(b.extractor.asked.size(), 2);
        QVERIFY(!b.text(page(1)).isEmpty() && !b.text(page(2)).isEmpty());
    }

    void aPageThatFailsIsTriedLaterAndThenLeft() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open() && a.peer.save(kOne, "One"));
        QCOMPARE(a.connectTo(server), QString());
        qint64 clock = 1'000'000;
        b.later().pages()->setClock([&clock] { return clock; });
        QCOMPARE(b.connectTo(server), QString());
        QList<qint64> waits = b.options.pages.retryS;
        for (int attempt = 1; attempt <= 1 + waits.size(); ++attempt) {
            QTRY_COMPARE_WITH_TIMEOUT(b.extractor.held.size(), 1, 30'000);
            b.extractor.fail();
            QCOMPARE(b.extractor.asked.size(), attempt);
            if (attempt > waits.size()) break;
            clock += waits.at(attempt - 1) - 1;
            QVERIFY(b.sync());
            QTest::qWait(50);                           // too early: nothing is meant to happen
            QCOMPARE(b.extractor.asked.size(), attempt);
            clock += 1;
            QVERIFY(b.sync());
        }
        clock += 365 * 86'400;
        QVERIFY(b.sync());
        QTest::qWait(50);
        QCOMPARE(b.extractor.asked.size(), 1 + waits.size());
        // Opening the page asks once more, whatever happened before.
        QSignalSpy finished(&b.later(), &ReadLaterController::pageFinished);
        const auto id = b.peer.article(kOne);
        QVERIFY(b.later().fetchPage(id));
        QVERIFY(b.later().fetchPage(id));               // twice is one request
        QCOMPARE(b.extractor.held.size(), 1);
        QCOMPARE(b.extractor.byThePerson, 1);            // the others only from public addresses
        b.extractor.succeed();
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(1).toString(), QString());
        QVERIFY(b.app->hasReaderHtml(id));
        QVERIFY(!b.later().fetchPage(id));              // it has its text
    }

    // By itself Rill asks only public addresses. Whoever opens the page gets it from anywhere, also while the
    // other request is still going on, and hears only about their own.
    void openingAPageDoesNotWaitForTheRefusalOfAnother() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open() && a.peer.save(kOne) > 0);
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        QTRY_COMPARE_WITH_TIMEOUT(b.extractor.held.size(), 1, 30'000);
        QCOMPARE(b.extractor.byThePerson, 0);
        QSignalSpy finished(&b.later(), &ReadLaterController::pageFinished);
        const auto id = b.peer.article(kOne);
        QVERIFY(b.later().fetchPage(id));
        QCOMPARE(b.extractor.held.size(), 2);
        QCOMPARE(b.extractor.byThePerson, 1);
        b.extractor.fail();
        QCOMPARE(finished.count(), 0);
        b.extractor.succeed("Found behind the link");
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(1).toString(), QString());
        QVERIFY(b.app->hasReaderHtml(id));
        // What the website calls itself stays here: the link had no title, and still has none.
        QCOMPARE(b.peer.store.article(id)->title, a.peer.store.article(a.peer.article(kOne))->title);
        QCOMPARE(b.status("unsent"), 0);
        QVERIFY(converge(a, b) && !contains(server, "Found behind"));
    }

    // An old list has many dead links. However many come first, the pages after them get their turn.
    void deadLinksHoldUpNoOtherPage() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open());
        for (int i = 1; i <= 8; ++i) { Device::wall += 1000; QVERIFY(a.peer.save(page(i), "T")); }
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        for (int i = 8; i >= 1; --i) {
            QTRY_COMPARE_WITH_TIMEOUT(b.extractor.held.size(), 1, 30'000);
            QCOMPARE(b.extractor.held.first().url, page(i));
            if (i > 1) b.extractor.fail(); else b.extractor.succeed();
        }
        QVERIFY(b.sync());
        QCOMPARE(b.extractor.asked.size(), 8);
        QVERIFY(!b.text(page(1)).isEmpty());
    }

    // Which images a page names is the website's choice, so a page nobody has opened asks for none.
    void imagesWaitUntilThePageIsOpened() {
        FakeWebDav server;
        FakeHttpServer site;
        site.routeStatic("/a.gif", 200, QByteArray::fromBase64("R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw=="), {{"Content-Type", "image/gif"}});
        Device a, b;
        QVERIFY(a.open() && b.open() && a.peer.save(kOne) && a.peer.save(kTwo));
        QNetworkAccessManager nam;
        FakeLookupImageCache cache(b.peer.store, &nam, b.peer.dir.filePath("images"));
        b.settings->setOfflineImages(true);
        b.app->setOfflineImages(&cache);
        QVERIFY(cache.enabled() && cache.downloadsAllowed());
        b.extractor.more = "<img src=\"" + site.baseUrl() + "/a.gif\">";
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        QTRY_COMPARE_WITH_TIMEOUT(b.extractor.held.size(), 1, 30'000);
        const QString first = b.extractor.held.first().url, second = first == kOne ? kTwo : kOne;
        b.extractor.succeed();
        QVERIFY(b.text(first).contains("a.gif"));
        QCOMPARE(cache.pendingDownloads(), 0);
        QVERIFY(site.requests.isEmpty());
        b.app->cacheSavedPage(b.peer.article(first));   // what the article view does on opening
        QTRY_COMPARE(cache.imageCount(), 1);
        // One that is opened before its text is here has them at once.
        cache.clear();
        QVERIFY(b.later().fetchPage(b.peer.article(second)));
        while (!b.extractor.held.isEmpty()) b.extractor.succeed();
        QTRY_COMPARE(cache.imageCount(), 1);
    }

    // ---- pages that a rule saved -------------------------------------------------------------------

    void pagesARuleSavedGetTheirTextOneAfterTheOther() {
        Device a;
        QVERIFY(a.open() && a.followFeed());
        for (int i = 1; i <= 4; ++i) a.publish(page(i), QStringLiteral("Title %1").arg(i));
        a.publish(page(5), "(untitled)");                                     // what the parser calls it
        QVERIFY(a.refresh());
        QCOMPARE(a.peer.store.articles({ViewKind::ReadLater}).size(), 5);     // before any website is asked
        QVERIFY(a.extractor.asked.isEmpty());
        for (int left = 5; left > 0; --left) {
            QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);
            QCOMPARE(a.extractor.byThePerson, 0);                             // a feed names them: public addresses only
            if (left == 5) {
                // One the person opens does not wait for the others.
                const auto id = a.peer.article(a.extractor.held.first().url == page(1) ? page(2) : page(1));
                QVERIFY(a.later().fetchPage(id));
                QCOMPARE(a.extractor.held.size(), 2);
                QCOMPARE(a.extractor.byThePerson, 1);
                a.extractor.held.swapItemsAt(0, 1);
                a.extractor.succeed();
                QVERIFY(a.app->hasReaderHtml(id));
                a.extractor.byThePerson = 0;
                --left;
            }
            a.extractor.succeed();
        }
        QTest::qWait(50);                                                     // nothing more is meant to happen
        QCOMPARE(a.extractor.asked.size(), 5);
        for (int i = 1; i <= 5; ++i) QVERIFY(a.text(page(i)).contains("TEXT-OF " + page(i)));
        QCOMPARE(a.peer.store.article(a.peer.article(page(3)))->title, QStringLiteral("Title 3"));
        QCOMPARE(a.peer.store.article(a.peer.article(page(5)))->title, QStringLiteral("The website's title"));
    }

    void aPageARuleSavedWaitsForAConnectionAndForTheNextStart() {
        Device a;
        qint64 clock = 1'000'000;
        const auto tick = [&] { a.later().pages()->setClock([&clock] { return clock; }); };
        const auto silence = [](const QString&) { return QString(); };
        QVERIFY(a.open() && a.followFeed());
        for (int i = 1; i <= 5; ++i) a.publish(site(i), "T");
        QVERIFY(a.refresh());
        a.quit();                                                             // right after the refresh
        QCOMPARE(a.peer.store.articles({ViewKind::ReadLater}).size(), 5);
        a.online = false;
        QVERIFY(a.launch());
        tick();
        // Three pages are asked, and then none until something answers. Offline, no attempt counts.
        QCOMPARE(a.serve(silence).size(), 3);
        QVERIFY(a.refresh());
        QVERIFY(a.serve(silence).isEmpty());
        for (int i = 1; i <= 5; ++i) QCOMPARE(a.attempts(site(i)), 0);
        a.online = true;
        QVERIFY(a.refresh());
        QCOMPARE(a.serve([](const QString& url) { return url == site(2) ? "404" : url == site(4) ? "" : "ok"; }).size(), 5);
        QCOMPARE(a.attempts(site(2)), 1);                                     // the others got their turn
        QVERIFY(a.text(site(2)).isEmpty() && a.text(site(4)).isEmpty() && a.peer.article(site(2)));
        for (const int i : {1, 3, 5}) QVERIFY(!a.text(site(i)).isEmpty());
        clock += a.options.pages.retryS.first();
        QVERIFY(a.refresh());
        a.serve([](const QString&) { return "ok"; });
        QVERIFY(!a.text(site(2)).isEmpty() && !a.text(site(4)).isEmpty());
    }

    // A dead website comes first, and neither a refresh nor a sync tells anything.
    void aDeadWebsiteHoldsUpNoOtherAndIsGivenUp() {
        Device a;
        a.options.pages.restMs = 300;
        qint64 clock = 1'000'000;
        QVERIFY(a.open() && a.followFeed());
        for (int i = 1; i <= 4; ++i) a.publish(site(i), "T");
        QVERIFY(a.refresh());
        a.quit();
        QVERIFY(a.launch());
        a.later().pages()->setClock([&clock] { return clock; });
        QStringList silent;                                                   // the first two asked, whichever they are
        const auto answer = [&](const QString& url) {
            if (silent.size() < 2 && !silent.contains(url)) silent << url;
            return silent.contains(url) ? "" : "ok";
        };
        a.serve(answer);
        for (int i = 1; i <= 4; ++i) QCOMPARE(a.text(site(i)).isEmpty(), silent.contains(site(i)));
        // The others answered, so both were asked once more. That counts for the first of them, and tells nothing
        // about the second. The next attempt comes without a refresh.
        QCOMPARE(a.attempts(silent.at(0)), 1);
        QCOMPARE(a.attempts(silent.at(1)), 0);
        clock += a.options.pages.retryS.first();
        QVERIFY(QTest::qWaitFor([&] { return !a.extractor.held.isEmpty(); }, 5000));
        a.extractor.fail(false);
        for (int i = 0; i < 20; ++i) {
            clock += 8 * 86'400;
            QVERIFY(a.refresh());
            a.serve(answer);
        }
        QCOMPARE(a.attempts(silent.at(0)), 4);
        QCOMPARE(a.attempts(silent.at(1)), 4);
        a.extractor.asked.clear();
        QTest::qWait(700);
        QVERIFY(a.extractor.asked.isEmpty());                                 // links from now on
        // Deleted and saved again, it is a new page.
        const auto id = a.peer.article(silent.at(0));
        QVERIFY(a.peer.store.removeSavedItem(id));
        ParsedItem again; again.guid = "again"; again.url = silent.at(0); again.title = "T"; again.publishedAt = QDateTime::currentDateTimeUtc();
        a.news << again;
        QVERIFY(a.refresh());
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);
        QCOMPARE(a.extractor.held.first().url, silent.at(0));
    }

    // One attempt is all that a lost connection may cost.
    void aConnectionLostOnTheWayCostsOneAttempt() {
        Device a;
        QVERIFY(a.open() && a.followFeed());
        for (int i = 1; i <= 6; ++i) a.publish(site(i), "T");
        QVERIFY(a.refresh());
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);
        a.extractor.succeed();
        QCOMPARE(a.serve([](const QString&) { return ""; }).size(), 3);
        int counted = 0;
        for (int i = 1; i <= 6; ++i) counted += a.attempts(site(i));
        QCOMPARE(counted, 1);
    }

    // A dead website with many links, all newer than a page of another one.
    void manyLinksOfADeadWebsiteHoldUpNoOther() {
        Device a;
        QVERIFY(a.open() && a.followFeed());
        a.publish(kOne, "One");
        QVERIFY(a.refresh());
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);        // it waits here while the others arrive
        for (int i = 1; i <= 12; ++i) a.publish(QStringLiteral("https://dead.example/%1").arg(i), "T");
        a.publish(kTwo, "Two");
        QVERIFY(a.refresh());
        const auto answer = [](const QString& url) { return url.contains("dead") ? "" : "ok"; };
        const auto asked = a.serve(answer);
        QVERIFY(!a.text(kOne).isEmpty() && !a.text(kTwo).isEmpty());
        QVERIFY2(asked.size() <= 5, qPrintable(asked.join(' ')));
        // Each refresh that goes through is one more attempt for the next of them.
        QVERIFY(a.refresh());
        QCOMPARE(a.serve(answer).size(), 1);
    }

    // As few as three, they are asked again after one rest, not two.
    void aRestIsOneRest() {
        Device a;
        a.options.pages.restMs = 1500;
        QVERIFY(a.open() && a.followFeed());
        for (int i = 1; i <= 3; ++i) a.publish(site(i), "T");
        QVERIFY(a.refresh());
        QVERIFY(a.launchAgain());
        QCOMPARE(a.serve([](const QString&) { return ""; }).size(), 3);
        QElapsedTimer rest;
        rest.start();
        QVERIFY(QTest::qWaitFor([&] { return !a.extractor.held.isEmpty(); }, 10'000));
        QVERIFY2(rest.elapsed() < 2500, qPrintable(QString::number(rest.elapsed())));
    }

    // Once it is over, the wait for a later attempt at another page is not taken for it.
    void aRestThatIsOverHoldsUpNothing() {
        Device a;
        a.options.pages.restMs = 3000;
        QVERIFY(a.open() && a.followFeed());
        a.publish(kOne, "One");
        QVERIFY(a.refresh());
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);
        a.extractor.fail();
        for (int i = 1; i <= 3; ++i) a.publish(site(i), "T");
        QVERIFY(a.refresh());
        QCOMPARE(a.serve([](const QString&) { return ""; }).size(), 3);
        for (int i = 1; i <= 3; ++i) QVERIFY(a.peer.store.removeSavedItem(a.peer.article(site(i))));
        QTest::qWait(3300);
        QVERIFY(a.extractor.held.isEmpty());
        ParsedItem it; it.guid = it.url = kTwo; it.title = "Two"; it.publishedAt = QDateTime::currentDateTimeUtc();
        const auto local = a.peer.store.accountByKind("local")->id;
        QVERIFY(a.peer.store.upsertArticles(a.peer.store.feeds(local).first().id, {it}, QDateTime::currentSecsSinceEpoch()).ok);
        QVERIFY(a.peer.store.runArrivalRules(local));
        emit a.engine->accountFinished(local, {});
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 1500);
        QCOMPARE(a.extractor.held.first().url, kTwo);
    }

    // One dead link among the pages of a website must not be asked for in place of the others forever, also when
    // nothing else tells that there is a connection.
    void aDeadLinkDoesNotHoldUpItsWebsite() {
        Device a;
        a.options.pages.restMs = 100;
        QVERIFY(a.open() && a.followFeed());
        for (int i = 1; i <= 3; ++i) a.publish(page(i), "T");
        QVERIFY(a.refresh());
        QVERIFY(a.launchAgain());                                            // no refresh from here on
        QString dead;
        const auto asked = a.serve([&](const QString& url) { if (dead.isEmpty()) dead = url; return url == dead ? "" : "ok"; }, 2000);
        for (int i = 1; i <= 3; ++i) QCOMPARE(a.text(page(i)).isEmpty(), page(i) == dead);
        QCOMPARE(asked.size(), 4);                                           // the dead one once more, which counts
        QCOMPARE(a.attempts(dead), 1);
    }

    // The same with other silent websites beside it: every page gets its turn before any is asked for again.
    void silentWebsitesDoNotHideAPageThatAnswers() {
        Device a;
        a.options.pages.restMs = 50;
        QVERIFY(a.open() && a.followFeed());
        for (int i = 1; i <= 3; ++i) a.publish(page(i), "T");
        a.publish(site(1), "T");
        a.publish(site(2), "T");
        QVERIFY(a.refresh());
        QVERIFY(a.launchAgain());                                            // no refresh from here on
        QStringList silent;                                                  // the website's first two
        const auto answers = [&](const QString& url) {
            if (!url.contains("example.org")) return false;
            if (silent.size() < 2 && !silent.contains(url)) silent << url;
            return !silent.contains(url);
        };
        for (int asked = 0; asked < 12; ++asked) {
            QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 10'000);
            if (answers(a.extractor.held.first().url)) { a.extractor.succeed(); return; }
            a.extractor.fail(false);
        }
        QFAIL("the third page was never asked for");
    }

    // Nor do the dead links of another website, however many there are.
    void aPageThatDidNotCountComesBeforeMoreDeadLinks() {
        Device a;
        QVERIFY(a.open() && a.followFeed());
        a.publish(kOne, "One");
        QVERIFY(a.refresh());
        QVERIFY(a.launchAgain());                                            // before the network is up
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);
        a.extractor.fail(false);
        QCOMPARE(a.attempts(kOne), 0);
        for (int i = 1; i <= 6; ++i) a.publish(QStringLiteral("https://dead.example/%1").arg(i), "T");
        QVERIFY(a.refresh());
        const auto asked = a.serve([](const QString& url) { return url.contains("dead") ? "" : "ok"; });
        QVERIFY2(!a.text(kOne).isEmpty(), qPrintable(asked.join(' ')));
        QVERIFY2(asked.indexOf(kOne) <= 2, qPrintable(asked.join(' ')));
    }

    // The text that the background request brought is shown at once, also when the person's own request fails later.
    void aFailureDoesNotHideATextThatArrivedMeanwhile() {
        Device a;
        QVERIFY(a.open() && a.followFeed());
        a.publish(kOne, "One");
        QVERIFY(a.refresh());
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);
        QSignalSpy finished(&a.later(), &ReadLaterController::pageFinished);
        QVERIFY(a.later().fetchPage(a.peer.article(kOne)));
        a.extractor.succeed();
        QVERIFY(!a.text(kOne).isEmpty());
        QCOMPARE(finished.count(), 1);
        a.extractor.fail();
        for (const auto& f : std::as_const(finished)) QCOMPARE(f.at(1).toString(), QString());
    }

    // Another account may take long, or one refresh follow the other.
    void aSavedLinkDoesNotWaitForTheWholeRefresh() {
        struct SilentSource : FakeSource {
            using FakeSource::FakeSource;
            void fetchSubscriptions(const QList<FeedRecord>&, Callback<SubscriptionSnapshot>) override {}
        };
        Device a;
        QVERIFY(a.open() && a.followFeed());
        QVERIFY(a.launchAgain());
        QTest::qWait(50);                                                    // nothing to fetch yet
        AccountRecord server; server.kind = "freshrss"; server.name = "Server"; server.endpoint = "https://rss.example"; server.username = "me";
        QVERIFY(a.peer.store.addAccount(server));
        a.engine->setSourceFactory([&a](const AccountRecord& account, QObject* parent) -> Source* {
            if (account.kind == "freshrss") return new SilentSource(parent);
            if (account.kind != "local") return nullptr;
            auto* source = new FakeSource(parent);
            const auto feed = a.peer.store.feeds(account.id).first();
            FeedFetchResult r;
            r.feedId = feed.id; r.requestedUrl = feed.url; r.addressRevision = feed.addressRevision; r.feed.items = a.news;
            source->batch.results << r;
            return source;
        });
        a.publish(kOne, "One");
        QSignalSpy checked(a.engine.get(), &SyncEngine::connectionChecked);
        a.engine->refreshAll(true);
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 5000);
        QCOMPARE(checked.count(), 0);
        QVERIFY(a.launchAgain());
        // Nor for the next attempt at another page.
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 2, 5000);         // the first is of the app that quit
        a.extractor.held.removeFirst();
        a.extractor.fail();
        QTest::qWait(50);
        ParsedItem it; it.guid = it.url = kTwo; it.title = "Two"; it.publishedAt = QDateTime::currentDateTimeUtc();
        const auto local = a.peer.store.accountByKind("local")->id;
        QVERIFY(a.peer.store.upsertArticles(a.peer.store.feeds(local).first().id, {it}, QDateTime::currentSecsSinceEpoch()).ok);
        QVERIFY(a.peer.store.runArrivalRules(local));
        emit a.engine->accountFinished(local, {});
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 5000);
        QCOMPARE(a.extractor.held.first().url, kTwo);
    }

    // Subscribing lets the rules act on what an earlier refresh had brought.
    void subscribingFetchesWhatTheRulesSaved() {
        FakeHttpServer web;
        web.routeStatic("/new", 200, "<rss><channel><title>New</title><item><title>First</title><guid>1</guid></item></channel></rss>");
        Device a;
        QVERIFY(a.open() && a.followFeed());
        QVERIFY(a.launchAgain());
        QTest::qWait(50);                                                    // nothing to fetch yet
        ParsedItem it; it.guid = it.url = kOne; it.title = "One"; it.publishedAt = QDateTime::currentDateTimeUtc();
        QVERIFY(a.peer.store.upsertArticles(a.peer.store.feeds(a.peer.store.accountByKind("local")->id).first().id, {it}, QDateTime::currentSecsSinceEpoch()).ok);
        QSignalSpy added(a.app.get(), &AppController::feedSubscribed);
        a.app->addFeed(web.baseUrl() + "/new");
        QTRY_COMPARE(added.size(), 1);
        QVERIFY(a.peer.article(kOne) > 0);
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 5000);
    }

    // Rill quit before the rule acted. The next refresh fails, but the rule acts and the website is there.
    void aLinkSavedByARefreshThatFailsIsFetched() {
        Device a;
        QVERIFY(a.open() && a.followFeed());
        QVERIFY(a.launchAgain());
        QTest::qWait(50);                                                    // nothing to fetch yet
        ParsedItem it; it.guid = it.url = kOne; it.title = "One"; it.publishedAt = QDateTime::currentDateTimeUtc();
        QVERIFY(a.peer.store.upsertArticles(a.peer.store.feeds(a.peer.store.accountByKind("local")->id).first().id, {it}, QDateTime::currentSecsSinceEpoch()).ok);
        a.online = false;
        QVERIFY(a.refresh());
        QVERIFY(a.peer.article(kOne) > 0);
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 5000);
    }

    // Deleted while it was opened and saved again by a rule: with sync it keeps its uid.
    void aLinkSavedAgainHasItsOwnRequest() {
        FakeWebDav server;
        Device a;
        QVERIFY(a.open() && a.followFeed());
        QCOMPARE(a.connectTo(server), QString());
        a.publish(kOne, "One");
        QVERIFY(a.refresh());
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);
        a.extractor.fail();
        const auto before = a.peer.article(kOne);
        const auto uid = a.peer.store.savedItemUid(before);
        QVERIFY(a.later().fetchPage(before));
        QVERIFY(a.peer.store.removeSavedItem(before));
        auto again = a.news.first();
        again.guid = "again";
        a.news << again;
        QVERIFY(a.refresh());
        const auto after = a.peer.article(kOne);
        QVERIFY(after > 0 && after != before);
        QCOMPARE(a.peer.store.savedItemUid(after), uid);
        // What becomes of the deleted one says nothing about the new one's attempts.
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 2, 30'000);
        a.extractor.held.swapItemsAt(0, 1);
        a.extractor.fail();
        QCOMPARE(a.attempts(kOne), 1);
        QVERIFY(a.later().fetchPage(after));
        QCOMPARE(a.extractor.held.size(), 2);
        QSignalSpy finished(&a.later(), &ReadLaterController::pageFinished);
        a.extractor.succeed();
        QCOMPARE(a.attempts(kOne), 1);
        a.extractor.succeed();
        QVERIFY(a.app->hasReaderHtml(after));
        QCOMPARE(a.attempts(kOne), 0);
        QVERIFY(std::any_of(finished.cbegin(), finished.cend(), [&](const auto& f) { return f.at(0).toLongLong() == after && f.at(1).toString().isEmpty(); }));
    }

    // Two websites that never answer: neither is asked twice without a rest between.
    void silentWebsitesRestBetweenTheirTurns() {
        Device a;
        a.options.pages.restMs = 400;
        QVERIFY(a.open() && a.followFeed());
        a.publish(site(1), "T");
        a.publish(site(2), "T");
        QVERIFY(a.refresh());
        QVERIFY(a.launchAgain());                                            // no refresh from here on
        QHash<QString, qint64> last;
        QElapsedTimer clock;
        clock.start();
        for (int i = 0; i < 9; ++i) {
            QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 10'000);
            const auto url = a.extractor.held.first().url;
            if (last.contains(url)) QVERIFY2(clock.elapsed() - last[url] >= 350, qPrintable(QString::number(clock.elapsed() - last[url])));
            last[url] = clock.elapsed();
            a.extractor.fail(false);
        }
        QCOMPARE(last.size(), 2);
    }

    // Another page that is due earlier does not end the rest of a website.
    void aRetryDoesNotCutARestShort() {
        Device a;
        QVERIFY(a.open() && a.followFeed());
        a.publish(site(1), "T");
        a.publish(site(2), "T");
        QVERIFY(a.refresh());
        a.quit();
        a.extractor.held.clear();
        const auto id = a.peer.article(site(2));
        QFile notes(a.options.notesFile);
        QVERIFY(QDir().mkpath(QFileInfo(notes).path()) && notes.open(QIODevice::WriteOnly));
        notes.write(QStringLiteral(R"({"attempts":{"%1":[1, %2, %3]}})").arg(a.peer.store.savedItemUid(id).value_or(QString()))
                        .arg(QDateTime::currentSecsSinceEpoch() + 2).arg(id).toUtf8());
        notes.close();
        a.options.pages.restMs = 4000;
        QVERIFY(a.launch());                                                 // no refresh from here on
        QStringList asked;
        QElapsedTimer rest;
        for (int i = 0; i < 3; ++i) {
            QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 10'000);
            asked << a.extractor.held.first().url;
            if (i == 2) QVERIFY2(rest.elapsed() >= 3700, qPrintable(QString::number(rest.elapsed())));
            a.extractor.fail(false);
            if (i == 0) rest.start();
        }
        QCOMPARE(asked, (QStringList{site(1), site(2), site(1)}));
    }

    // Reader View brings the text of a link that still waits for it: every view and the search have it then.
    void readerViewBringsTheTextOfASavedLink() {
        Device a;
        QVERIFY(a.open() && a.followFeed());
        a.publish(kOne, "One");
        QVERIFY(a.refresh());
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);
        a.extractor.fail();
        const auto id = a.peer.article(kOne);
        QSignalSpy ready(a.app.get(), &AppController::readerReady);
        a.app->requestReader(id);
        QCOMPARE(a.extractor.held.size(), 1);
        a.extractor.succeed();
        QCOMPARE(ready.count(), 1);
        const auto article = a.peer.store.article(id);
        QVERIFY(article->readerHtml.contains("TEXT-OF") && article->contentHtml.contains("TEXT-OF"));
        QCOMPARE(article->title, QStringLiteral("One"));
    }

    // A video without a description is no text, but it has a title.
    void aPageWithoutATextStillNamesItsLink() {
        Device a;
        QVERIFY(a.open() && a.followFeed());
        a.publish(kOne, "(untitled)");
        QVERIFY(a.refresh());
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);
        a.extractor.fail(true, "The video's title");
        QCOMPARE(a.peer.store.article(a.peer.article(kOne))->title, QStringLiteral("The video's title"));
        QVERIFY(a.text(kOne).isEmpty());
        QCOMPARE(a.attempts(kOne), 1);
    }

    // Attempts belong to the article they were made for, not to another one that has its uid by now. Earlier
    // versions wrote no article down, and never tried a page that a rule saved.
    void attemptsOfAnotherArticleDoNotCount_data() {
        QTest::addColumn<QString>("entry");                                  // %1: the article
        QTest::addColumn<bool>("asked");
        QTest::newRow("its own") << "[4, 0, %1]" << false;
        QTest::newRow("another article's") << "[4, 0, 9%1]" << true;
        QTest::newRow("an earlier version's") << "[4, 0]" << true;
    }
    void attemptsOfAnotherArticleDoNotCount() {
        QFETCH(QString, entry);
        QFETCH(bool, asked);
        Device a;
        QVERIFY(a.open() && a.followFeed());
        a.publish(kOne, "One");
        QVERIFY(a.refresh());
        a.quit();
        const auto id = a.peer.article(kOne);
        QFile notes(a.options.notesFile);
        QVERIFY(QDir().mkpath(QFileInfo(notes).path()) && notes.open(QIODevice::WriteOnly));
        notes.write(QStringLiteral(R"({"attempts":{"%1":%2}})").arg(a.peer.store.savedItemUid(id).value_or(QString()),
                                                                     entry.contains("%1") ? entry.arg(id) : entry).toUtf8());
        notes.close();
        a.extractor.held.clear();
        QVERIFY(a.launch());
        QCOMPARE(QTest::qWaitFor([&] { return !a.extractor.held.isEmpty(); }, asked ? 10'000 : 500), asked);
    }

    // Opening a page takes nothing from its later attempts.
    void aPageThatWasOpenedIsStillTriedAgain() {
        Device a;
        a.options.pages.retryS = {1, 1};
        a.options.pages.restMs = 200;
        QVERIFY(a.open() && a.followFeed());
        a.publish(kOne, "One");
        QVERIFY(a.refresh());
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);
        QVERIFY(a.later().fetchPage(a.peer.article(kOne)));
        a.extractor.fail();                                                   // the background request
        QTest::qWait(50);
        a.extractor.fail();                                                   // and the person's
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 10'000);
        a.extractor.succeed();
        QVERIFY(!a.text(kOne).isEmpty());
    }

    // The title another device gives the link while its page is on the way stays.
    void aTitleThatArrivesMeanwhileStays() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open() && a.followFeed());
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        a.publish(kOne, "(untitled)");
        QVERIFY(a.refresh());
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);
        QVERIFY(b.peer.save(kOne, "Given by hand") && b.sync() && a.sync());
        QCOMPARE(a.peer.store.article(a.peer.article(kOne))->title, QStringLiteral("Given by hand"));
        a.extractor.succeed();
        QVERIFY(!a.text(kOne).isEmpty());
        QCOMPARE(a.peer.store.article(a.peer.article(kOne))->title, QStringLiteral("Given by hand"));
    }

    // A retry comes when it is due, although nothing else happens.
    void aRetryNeedsNoRefresh() {
        Device a;
        a.options.pages.retryS = {1, 1};
        QVERIFY(a.open() && a.followFeed());
        a.publish(kOne, "One");
        QVERIFY(a.refresh());
        for (int attempt = 1; attempt <= 3; ++attempt) {
            QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 10'000);
            if (attempt < 3) a.extractor.fail(); else a.extractor.succeed();
        }
        QVERIFY(!a.text(kOne).isEmpty());
    }

    // Pages that a rule saved do not depend on sync. Those of other devices end with it.
    void withoutSyncNoPageOfAnotherDeviceIsFetched() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open() && b.followFeed());
        for (int i = 1; i <= 3; ++i) { Device::wall += 1000; QVERIFY(a.peer.save(page(i), "T")); }
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        QTRY_COMPARE_WITH_TIMEOUT(b.extractor.held.size(), 1, 30'000);
        QCOMPARE(b.later().disconnectLocation(), QString());
        b.extractor.succeed();
        b.publish(kOne, "One");
        QVERIFY(b.refresh());
        QCOMPARE(b.serve([](const QString&) { return "ok"; }), QStringList{kOne});
        QVERIFY(b.launchAgain() && b.refresh());
        QVERIFY(b.serve([](const QString&) { return "ok"; }).isEmpty());
        QCOMPARE(b.connectTo(server), QString());
        QCOMPARE(b.serve([](const QString&) { return "ok"; }), (QStringList{page(2), page(1)}));
    }

    void whatARuleSavedReachesTheOtherDevice() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open() && a.followFeed());
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        a.publish(kOne, "One");
        QVERIFY(a.refresh());
        QTRY_COMPARE_WITH_TIMEOUT(a.extractor.held.size(), 1, 30'000);
        a.extractor.succeed();
        QVERIFY(converge(a, b));
        QCOMPARE(b.peer.store.article(b.peer.article(kOne))->title, QStringLiteral("One"));
        QTRY_COMPARE_WITH_TIMEOUT(b.extractor.held.size(), 1, 30'000);
        b.extractor.succeed();
        QVERIFY(!a.text(kOne).isEmpty() && !b.text(kOne).isEmpty());
        // Deleted there, it stays deleted here, although the feed still lists it.
        QVERIFY(b.peer.remove(kOne) && converge(b, a));
        QVERIFY(a.refresh());
        QCOMPARE(a.peer.article(kOne), 0);
    }

    void aDeletedPageOrOneSavedHereIsLeftAlone() {
        FakeWebDav server;
        Device a, b;
        QVERIFY(a.open() && b.open() && a.peer.save(kOne, "One"));
        QCOMPARE(a.connectTo(server), QString());
        QCOMPARE(b.connectTo(server), QString());
        QTRY_COMPARE_WITH_TIMEOUT(b.extractor.held.size(), 1, 30'000);
        QVERIFY(b.peer.save(kOne, "Saved here"));       // with its own text
        const auto text = b.text(kOne);
        QVERIFY(!text.isEmpty());
        b.extractor.succeed();
        QCOMPARE(b.text(kOne), text);
        QVERIFY(a.peer.save(kTwo, "Two") && a.sync() && b.sync());
        QTRY_COMPARE_WITH_TIMEOUT(b.extractor.held.size(), 1, 30'000);
        QVERIFY(b.peer.remove(kTwo));
        b.extractor.succeed();
        QCOMPARE(b.peer.dump().size(), 1);
        QVERIFY(b.sync() && b.status("problem").toString().isEmpty());
    }
};

QTEST_GUILESS_MAIN(tst_readlatercontroller)
#include "tst_readlatercontroller.moc"
