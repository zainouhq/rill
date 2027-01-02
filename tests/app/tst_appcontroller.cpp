#include "../AccountFixture.h"
#include <QElapsedTimer>
#include <QtTest>
#include "reader/ArticleDocument.h"
#include <QAbstractItemModelTester>
#include <QDesktopServices>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QTemporaryDir>
#include <QTimer>
#include <QSqlQuery>
#include <algorithm>
#include <thread>
#include "AppController.h"
#include "SingleInstance.h"
#include "cli/Service.h"
#include "Providers.h"
#include "Settings.h"
#include "reader/ReaderExtractor.h"
#include "FakeLookupImageCache.h"
#include "RecordingNotifier.h"
#include "sources/FreshRssSource.h"
#include "sources/LocalSource.h"
#include "sources/Source.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"
#include "../core/FakeGReaderServer.h"
#include "../core/FakeMinifluxServer.h"
#include "../core/FakeKeyring.h"
#include "../core/FakeHttpServer.h"
#include "../core/YouTubeAt.h"
#include "Url.h"
#include "models/FeedTitle.h"
#include "parse/Opml.h"
#include "../core/FakeSource.h"

using namespace rill;

namespace {
// A ReaderExtractor that never touches the network or WebEngine: extract() is overridden to hand
// back a caller-configured ExtractResult on the next event loop turn. Constructed with a null
// QNetworkAccessManager, which the base class must tolerate since this fake never calls the base
// extract()/extractFromHtml() (so ensureProfile()/m_nam are never reached).
class FakeExtractor : public ReaderExtractor {
public:
    FakeExtractor() : ReaderExtractor(nullptr) {}
    ExtractResult result;
    int calls = 0;
    int delayMs = 0;
    QUrl asked;
    void extract(const QUrl& url, std::function<void(ExtractResult)> done) override {
        ++calls;
        asked = url;
        QTimer::singleShot(delayMs, [done, r = result] { done(r); });
    }
};

class UrlCatcher : public QObject {
    Q_OBJECT
public:
    QList<QUrl> urls;
public slots:
    void open(const QUrl& url) { urls << url; }
};

// Two FreshRSS accounts with unread articles, for the mark-all-read queueing rules.
struct RemoteFixture { qint64 accA = 0, accB = 0, feedA = 0, feedB = 0; };
RemoteFixture addRemoteAccounts(Store& store) {
    RemoteFixture fx;
    const auto add = [&](const QString& name, int n, qint64& acc, qint64& feed) {
        AccountRecord a; a.kind = "freshrss"; a.name = name; acc = rill::AccountFixture::insert(store, a);
        FeedRecord f; f.accountId = acc; f.url = "https://" + name + "/feed"; f.title = name; feed = store.upsertFeed(f);
        QList<ParsedItem> items;
        for (int i = 0; i < n; ++i) { ParsedItem it; it.guid = name + QString::number(i); it.title = (i == 0 ? "rust " : "garden ") + name; items << it; }
        store.upsertArticles(feed, items, 1);
    };
    add("A", 3, fx.accA, fx.feedA);
    add("B", 2, fx.accB, fx.feedB);
    return fx;
}

// Articles dated by wall-clock instants, newest first in each view.
qint64 addDated(Store& store, qint64 accountId, const QString& url, const QList<QPair<QString, QDateTime>>& items) {
    FeedRecord feed; feed.accountId = accountId; feed.url = url; feed.title = url;
    const qint64 feedId = store.upsertFeed(feed);
    QList<ParsedItem> parsed;
    for (const auto& [guid, at] : items) { ParsedItem it; it.guid = guid; it.title = guid; it.publishedAt = at; parsed << it; }
    store.upsertArticles(feedId, parsed, 1);
    return feedId;
}
QStringList listed(ArticleListModel& m) {
    QStringList out;
    for (const auto& a : m.rows()) out << a.title;
    return out;
}
qint64 idOf(Store& store, const QString& guid) {
    for (const auto& a : store.articles({ViewKind::All})) if (a.guid == guid) return a.id;
    return 0;
}
}

class tst_appcontroller : public QObject {
    Q_OBJECT
    struct Env {
        QTemporaryDir dir;
        Store store;
        bool opened;           // members initialise in order: the store is open before the models exist
        SyncEngine engine{store};
        Settings settings;
        ThemeProvider theme{dir.path()};
        AppController c{store, engine, settings, theme, nullptr};
        explicit Env(const QString& path = ":memory:", const QString& config = {})
            : opened(store.open(path)), settings(config.isEmpty() ? dir.filePath("rill.conf") : config) {
            Q_ASSERT(opened);
            theme.setFontResolver([](const QString&) { return "T"; });
            engine.setProviders({{"freshrss", {FreshRssSource::providerCapabilities(), {}}}});
            c.ensureDefaultAccounts();
        }
        qint64 local() { return store.accountByKind("local")->id; }
        qint64 addFeedWithArticles(const QString& url, int n) {
            FeedRecord feed; feed.accountId = local(); feed.url = url; feed.title = url;
            const qint64 feedId = store.upsertFeed(feed);
            QList<ParsedItem> items;
            for (int i = 0; i < n; ++i) { ParsedItem it; it.guid = url + QString::number(i); it.title = "T" + QString::number(i);
                it.contentHtml = "<p>content " + QString::number(i) + "</p>"; it.publishedAt = QDateTime({2025, 9, 1 + i}, {0, 0}, QTimeZone::UTC); items << it; }
            store.upsertArticles(feedId, items, 1);
            return feedId;
        }
    };
    // From a choice in the feed's menu to the notification, refresh by refresh.
    struct News {
        Env e;
        RecordingNotifier* desktop = nullptr;
        bool active = false;
        qint64 feed = 0;
        QList<ParsedItem> items;
        explicit News(bool notifications = true) {
            if (notifications) e.c.setNotifier(std::unique_ptr<Notifier>(desktop = new RecordingNotifier), [this] { return active; });
            FeedRecord f; f.accountId = e.local(); f.url = "https://user:secret@x/feed?key=secret"; f.title = "Daily <b>News</b>";
            feed = e.store.upsertFeed(f);
            e.engine.setSourceFactory([this](const AccountRecord& account, QObject* parent) -> Source* {
                if (account.kind != "local") return nullptr;
                auto* source = new FakeSource(parent);
                for (const auto& feed : e.store.feeds(account.id)) {
                    FeedFetchResult r;
                    r.feedId = feed.id; r.requestedUrl = feed.url; r.addressRevision = feed.addressRevision;
                    r.feed.items = items;
                    source->batch.results << r;
                }
                return source;
            });
        }
        QString scope() const { return "feed:" + QString::number(feed); }
        // What the desktop was shown for these titles, arriving in one refresh.
        QList<RecordingNotifier::Shown> arrive(const QStringList& titles) {
            for (const auto& title : titles) {
                ParsedItem it; it.guid = title; it.title = title; it.url = "https://user:secret@site.example/a?key=secret"; it.publishedAt = QDateTime::currentDateTimeUtc();
                items << it;
            }
            if (desktop) desktop->shown.clear();
            QSignalSpy finished(&e.engine, &SyncEngine::finished);
            e.engine.refreshAll(true);
            if (!finished.count()) finished.wait();
            return desktop ? desktop->shown : QList<RecordingNotifier::Shown>();
        }
    };
    // One remote account whose fake server and feed site count what an import costs.
    struct RemoteImport {
        QString kind;
        Env e;
        std::shared_ptr<FakeGReaderServer> fresh;
        std::shared_ptr<FakeMinifluxServer> mini;
        FakeHttpServer ownSite;
        FakeHttpServer& site;
        QNetworkAccessManager nam;
        std::shared_ptr<FakeKeyring> keys = std::make_shared<FakeKeyring>();
        qint64 account = 0;
        QSignalSpy finished{&e.c, &AppController::opmlImportFinished};
        std::function<void(const QString& url)> beforeSubscribe;
        QString loseReplyTo, loseRequestFor, failListingsAfter;   // address endings
        bool revived = false, listingsFail = false;
        struct { int requests = 0, lists = 0, checks = 0; } stats;   // of the last run, without the refresh after it

        // With `from`, a second library connected to the same server.
        explicit RemoteImport(const QString& provider, RemoteImport* from = nullptr) : kind(provider), site(from ? from->site : ownSite) {
            QObject::connect(&e.c, &AppController::opmlImportFinished, &e.c, [this] { measure(); });
            if (from) fresh = from->fresh, mini = from->mini;
            else if (kind == "miniflux") mini = std::make_shared<FakeMinifluxServer>();
            else fresh = std::make_shared<FakeGReaderServer>();
            e.c.setMinifluxKeyring(keys);
            e.engine.setProviders(appProviders(e.store, nam, keys));
            AccountRecord a; a.kind = kind; a.name = "Work";
            if (mini) { a.endpoint = mini->endpoint(); a.username = "7"; a.authToken = "slot"; }
            else { a.endpoint = fresh->baseUrl(); a.authToken = fresh->validToken; }
            a.id = account = mini ? e.store.addAccount(a) : rill::AccountFixture::insert(e.store, a);
            if (mini) keys->write(MinifluxKeyring::slotFor(a), mini->key.toUtf8());
            if (from) return;
            site.fallback = [](const FakeHttpServer::Request& req) -> FakeHttpServer::Response {
                if (!req.path.startsWith("/f/")) return {404, {}, {}};
                return {200, "<rss><channel><title>Site</title><item><guid>1</guid><title>One</title></item></channel></rss>", {}};
            };
            if (mini) {
                mini->feeds.clear();
                mini->categories = {{2, "All"}};
                mini->refuse = [this](const auto& req) {
                    if (req.method != "POST" || !req.path.endsWith("/feeds")) return 0;
                    const auto url = QJsonDocument::fromJson(req.body).object().value("feed_url").toString();
                    if (beforeSubscribe) beforeSubscribe(url);
                    if (!loseRequestFor.isEmpty() && url.endsWith(loseRequestFor)) return 504;
                    // Miniflux answers 500, not 4xx, for a feed it cannot fetch.
                    return url.contains("/dead/") && !revived ? 500 : 0;
                };
                mini->onWrite = [this](const auto& req) {
                    const auto url = QJsonDocument::fromJson(req.body).object().value("feed_url").toString();
                    mini->statusAfterApply = !loseReplyTo.isEmpty() && url.endsWith(loseReplyTo) ? 504 : 0;
                    listingsFail = listingsFail || (!failListingsAfter.isEmpty() && url.endsWith(failListingsAfter));
                };
                mini->route("/reader/v1/feeds", [this](const auto& req) {
                    return listingsFail && req.method == "GET" ? FakeHttpServer::Response{503, {}, {}} : mini->fallback(req);
                });
            } else {
                fresh->beforeSubscribe = [this](const QString& url) {
                    if (beforeSubscribe) beforeSubscribe(url);
                    if (url.contains("/dead/") && !revived) fresh->rejectSubscribe << url;
                    if (!loseRequestFor.isEmpty() && url.endsWith(loseRequestFor)) fresh->loseSubscribe << url;
                    fresh->editStatus = !loseReplyTo.isEmpty() && url.endsWith(loseReplyTo) ? 504 : 200;
                    listingsFail = listingsFail || (!failListingsAfter.isEmpty() && url.endsWith(failListingsAfter));
                    fresh->listStatus = listingsFail ? 503 : 200;
                };
            }
        }
        QString write(const QByteArray& body) {
            const auto path = e.dir.filePath("import.opml");
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly)) return {};
            file.write("<opml><body>" + body + "</body></opml>");
            return path;
        }
        QVariantMap run(const QString& path) {
            if (fresh) fresh->listStatus = listingsFail ? 503 : 200;
            accountRequests().clear();
            site.requests.clear();
            const auto n = finished.size();
            if (!e.c.previewOpmlImport(path, account)["ok"].toBool() || !e.c.startOpmlImport()) return {};
            if (!QTest::qWaitFor([&] { return finished.size() > n; }, 300000)) return {};
            return finished.last().first().toMap();
        }
        QList<FakeHttpServer::Request>& accountRequests() { return mini ? mini->requests : fresh->requests(); }
        void measure() {
            stats = {int(accountRequests().size()), 0, int(site.requests.size())};
            for (const auto& req : std::as_const(accountRequests()))
                stats.lists += mini ? req.method == "GET" && req.path.endsWith("/feeds") : req.path.endsWith("/subscription/list");
        }
        void addOnServer(const QString& url, const QString& title) {
            if (mini) mini->feeds.append({mini->nextId++, title, url, mini->categories.firstKey()});
            else fresh->subscriptions << FakeGReaderServer::Subscription{"feed/" + url, title, url, {}, {}};
        }
        int writes() const { return mini ? int(mini->writes.size()) : fresh->subscriptionWrites; }
        QStringList urls() const {
            QStringList out;
            if (mini) for (const auto& f : mini->feeds) out << f.url;
            else for (const auto& s : fresh->subscriptions) out << s.url;
            return out;
        }
        QStringList localUrls() const {
            QStringList out;
            for (const auto& f : e.store.feeds(account)) out << f.url;
            return out;
        }
        QString titleOf(const QString& ending) const {
            if (mini) { for (const auto& f : mini->feeds) if (f.url.endsWith(ending)) return f.title; }
            else for (const auto& s : fresh->subscriptions) if (s.url.endsWith(ending)) return s.title;
            return "<missing>";
        }
        QString categoryOf(const QString& ending) const {
            if (mini) { for (const auto& f : mini->feeds) if (f.url.endsWith(ending)) return mini->categories.value(f.category); }
            else for (const auto& s : fresh->subscriptions) if (s.url.endsWith(ending)) return s.categories.value(0).second;
            return "<missing>";
        }
    };
    // Same shape as Env but wired to a FakeExtractor, for the live-extractor-path tests.
    struct FakeEnv {
        QTemporaryDir dir;
        Store store;
        bool opened = store.open(":memory:");
        SyncEngine engine{store};
        Settings settings{dir.path() + "/rill.conf"};
        ThemeProvider theme{dir.path()};
        FakeExtractor extractor;
        AppController c{store, engine, settings, theme, &extractor};
        FakeEnv() { Q_ASSERT(opened); theme.setFontResolver([](const QString&) { return "T"; }); c.ensureDefaultAccounts(); }
        qint64 local() { return store.accountByKind("local")->id; }
        qint64 addFeedWithArticles(const QString& url, int n) {
            FeedRecord feed; feed.accountId = local(); feed.url = url; feed.title = url;
            const qint64 feedId = store.upsertFeed(feed);
            QList<ParsedItem> items;
            for (int i = 0; i < n; ++i) { ParsedItem it; it.guid = url + QString::number(i); it.title = "T" + QString::number(i);
                it.url = url + "/" + QString::number(i);      // requestReader() needs a non-empty article url to invoke the extractor
                it.contentHtml = "<p>content " + QString::number(i) + "</p>"; items << it; }
            store.upsertArticles(feedId, items, 1);
            return feedId;
        }
    };
private slots:
    void welcomeAfterRestart() {
        QTemporaryDir dir;
        const auto path = dir.filePath("library.db");
        const auto config = dir.filePath("rill.conf");
        {
            Env e(path, config);
            e.c.setViewMode(int(ViewFilter::Starred));
        }
        {
            Env e(path, config);
            QCOMPARE(e.c.viewMode(), int(ViewFilter::Starred));
            QVERIFY(e.c.showWelcome());
            QVERIFY(e.c.addReadLater("https://saved.test/page"));
            QVERIFY(!e.c.showWelcome());
        }
        Env reopened(path, config);
        QCOMPARE(reopened.c.viewMode(), int(ViewFilter::Starred));
        QCOMPARE(reopened.c.articles()->count(), 0);
        QVERIFY(!reopened.c.showWelcome());
    }

    void welcomeWaitsForRefresh() {
        Env e;
        QSignalSpy changes(&e.c, &AppController::showWelcomeChanged);
        e.engine.setSourceFactory([](const AccountRecord& account, QObject* parent) -> Source* {
            return account.kind == "local" ? new FakeSource(parent) : nullptr;
        });
        e.engine.refreshAll(false);
        QVERIFY(e.c.showWelcome());
        QCOMPARE(changes.count(), 0);
        const auto feed = e.addFeedWithArticles("https://example.test/rss", 1);
        QVERIFY(!e.c.showWelcome());
        connect(&e.engine, &SyncEngine::refreshStarted, &e.c, [&](qint64) {
            QVERIFY(e.store.removeFeed(feed));
            QVERIFY(e.c.syncing());
            QVERIFY(!e.c.showWelcome());
        });
        e.engine.refreshAll(false);
        QVERIFY(!e.c.syncing());
        QVERIFY(e.c.showWelcome());
        QCOMPARE(changes.count(), 2);
    }

    void unfilteredLibraryPresence() {
        Env e;
        QCOMPARE(e.c.viewMode(), int(ViewFilter::Unread));
        QVERIFY(!e.c.hasSubscriptions());
        QVERIFY(!e.c.hasSavedItems()); // the built-in Read Later feed is not a subscription
        const auto readLater = e.store.accountByKind("readlater")->id;
        const auto saved = e.store.saveReadLater(e.store.feeds(readLater).first().id, "https://saved.test/page", 100);
        QVERIFY(saved > 0);
        e.store.setRead(saved, true);
        // Presence checks must not page through the article list on each change.
        int pages = 0;
        const auto previous = Store::setPageQueryObserver([&](const QString&, const QVariantList&) { ++pages; });
        const bool present = e.c.hasSavedItems();
        Store::setPageQueryObserver(previous);
        QVERIFY(present);
        QCOMPARE(pages, 0);
        QVERIFY(!e.c.hasSubscriptions());
        e.c.setAccountFilter(readLater);
        e.c.setViewMode(int(ViewFilter::Starred));
        const auto local = e.addFeedWithArticles("https://test.example/feed", 0);
        QVERIFY(local > 0);
        QCOMPARE(e.c.articles()->count(), 0);
        QVERIFY(e.c.hasSubscriptions());
        QVERIFY(e.store.removeFeed(local));
        QVERIFY(!e.c.hasSubscriptions());
        const auto remote = addRemoteAccounts(e.store);
        QVERIFY(e.c.hasSubscriptions());
        QVERIFY(e.store.removeAccount(remote.accA));
        QVERIFY(e.c.hasSubscriptions());
        QVERIFY(e.store.removeAccount(remote.accB));
        QVERIFY(!e.c.hasSubscriptions());
        QVERIFY(e.c.hasSavedItems());
    }

    void remoteSubscriptionFollowsSelectedAccount() {
        Env e;
        FakeHttpServer site;
        site.routeStatic("/feed", 200, "<rss><channel><title>Site</title><item><guid>42</guid><title>First</title></item></channel></rss>");
        const auto url = site.baseUrl() + "/feed";
        const auto local = e.addFeedWithArticles(url, 2);
        FakeGReaderServer first, second;
        QNetworkAccessManager nam;
        e.engine.setProviders(appProviders(e.store, nam));
        AccountRecord a; a.kind = "freshrss"; a.name = "One"; a.authToken = first.validToken;
        a.endpoint = first.baseUrl();
        const auto other = rill::AccountFixture::insert(e.store, a);
        a.name = "Two"; a.endpoint = second.baseUrl();
        const auto account = rill::AccountFixture::insert(e.store, a);
        QCOMPARE(e.c.subscriptionAccounts().size(), 3);
        QSignalSpy added(&e.c, &AppController::feedSubscribed);
        e.c.addFeed(url, "Test", false, {}, account);
        QTRY_COMPARE(added.size(), 1);
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(added.first().first().toLongLong(), account);
        QCOMPARE(e.store.feeds(account).size(), 1);
        const auto feed = e.store.feeds(account).first();
        const auto details = e.c.feedDetails(feed.id);
        QVERIFY(details["canMove"].toBool() && details["canUnsubscribe"].toBool());
        const auto before = e.c.removalCounts(feed.id);
        QVERIFY(!before.isEmpty());
        QVERIFY(!e.c.removeFeed(feed.id, before));
        QSignalSpy edited(&e.c, &AppController::feedEditFinished);
        // Esc while the edit waits behind a refresh sends nothing.
        e.engine.refreshAccount(account);
        e.c.changeRemoteFeed(feed.id, feed.remoteId, "Cancelled", {}, {});
        e.c.cancelFeedEdit();
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(second.subscriptionWrites, 1);
        QCOMPARE(e.store.feed(feed.id)->title, feed.title);
        QVERIFY(edited.isEmpty());
        e.c.changeRemoteFeed(feed.id, feed.remoteId, "Edited", "R&D + news", {});
        QTRY_COMPARE(edited.size(), 1);
        QCOMPARE(edited.takeFirst().first().toString(), "");
        QCOMPARE(e.c.feedDetails(feed.id)["category"].toString(), "R&D + news");
        // Rename the category while it is open: the folder and the selection stay.
        const auto folderId = *e.store.feed(feed.id)->folderId;
        QVERIFY(e.c.folderDetails(folderId).isEmpty());
        auto category = e.c.remoteFolderDetails(folderId);
        QVERIFY(category["canRename"].toBool() && category["canRemove"].toBool());
        QCOMPARE(category["feeds"].toInt(), 1);
        e.c.setAccountFilter(account);
        e.c.setViewMode(0);
        e.c.selectView(int(ViewKind::Folder), folderId);
        QCOMPARE(e.c.viewId(), folderId);
        e.c.changeRemoteFolder(folderId, category["stream"].toString(), "Research", false);
        QTRY_COMPARE(edited.size(), 1);
        QCOMPARE(edited.takeFirst().first().toString(), "");
        QCOMPARE(e.c.remoteFolderDetails(folderId)["title"].toString(), "Research");
        QCOMPARE(e.c.viewKind(), int(ViewKind::Folder));
        QCOMPARE(e.c.viewId(), folderId);
        // The editor passes JavaScript null when only the name changes.
        QJSEngine js;
        QJSEngine::setObjectOwnership(&e.c, QJSEngine::CppOwnership);
        js.globalObject().setProperty("app", js.newQObject(&e.c));
        js.globalObject().setProperty("feedId", double(feed.id));
        js.globalObject().setProperty("stream", feed.remoteId);
        QVERIFY(!js.evaluate("app.changeRemoteFeed(feedId, stream, 'Renamed', null, {})").isError());
        QTRY_COMPARE(edited.size(), 1);
        QCOMPARE(edited.takeFirst().first().toString(), "");
        QCOMPARE(e.store.feed(feed.id)->title, "Renamed");
        QCOMPARE(e.store.feed(feed.id)->folderId.value_or(0), folderId);
        // A null category keeps it; an empty one moves the feed to the default category.
        e.c.changeRemoteFeed(feed.id, feed.remoteId, {}, QString(""), {});
        QTRY_COMPARE(edited.size(), 1);
        QCOMPARE(edited.takeFirst().first().toString(), "");
        QCOMPARE(e.c.feedDetails(feed.id)["category"].toString(), "Uncategorized");
        QVERIFY(!e.store.folder(folderId));
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
        // Deleting the default category is refused by FreshRSS and reported.
        const auto fallback = *e.store.feed(feed.id)->folderId;
        e.c.changeRemoteFolder(fallback, e.c.remoteFolderDetails(fallback)["stream"].toString(), {}, true);
        QTRY_COMPARE(edited.size(), 1);
        QVERIFY(edited.takeFirst().first().toString().startsWith("FreshRSS kept “Uncategorized”"));
        e.c.changeRemoteFeed(feed.id, feed.remoteId, {}, {}, before);
        QCOMPARE(edited.takeFirst().first().toString(), "Subscription changed. Review before confirming.");
        QVERIFY(e.store.feed(feed.id));
        e.c.changeRemoteFeed(feed.id, feed.remoteId, {}, {}, e.c.removalCounts(feed.id));
        QTRY_COMPARE(edited.size(), 1);
        QVERIFY(!e.store.feed(feed.id));
        QCOMPARE(e.store.feedCounts(local)->articles, 2);
        QVERIFY(e.store.feeds(other).isEmpty());
        QVERIFY(first.requests().isEmpty());
    }
    void subscriptionAccountsAreDistinguishable() {
        Env e;
        AccountRecord a; a.kind = "freshrss"; a.name = "FreshRSS"; a.endpoint = "https://rss.example/sub"; a.username = "ana";
        const auto first = e.store.addAccount(a);
        a.username = "ben";
        e.store.addAccount(a);
        a.username.clear(); a.endpoint = "https://rss.example:8443/sub";
        rill::AccountFixture::insert(e.store, a);
        QStringList names;
        for (const auto& choice : e.c.subscriptionAccounts()) names << choice.toMap()["name"].toString();
        QCOMPARE(names, (QStringList{"Local", "FreshRSS · ana@rss.example/sub", "FreshRSS · ben@rss.example/sub",
                                     "FreshRSS · rss.example:8443/sub"}));
        FeedRecord f; f.accountId = first; f.remoteId = "feed/1"; f.url = "https://site/feed"; f.title = "Site";
        QCOMPARE(e.c.feedDetails(e.store.upsertFeed(f))["accountName"].toString(), names[1]);
    }
    void refreshReservesDirectDestinationBeforeAliases_data() {
        QTest::addColumn<bool>("aliasFirst");
        QTest::newRow("alias first") << true;
        QTest::newRow("direct first") << false;
    }
    void refreshReservesDirectDestinationBeforeAliases() {
        QFETCH(bool, aliasFirst);
        Env e;
        FakeHttpServer server;
        const auto base = server.baseUrl();
        const QByteArray rss = "<rss><channel><item><guid>42</guid><title>First</title><link>story</link></item></channel></rss>";
        server.routeStatic("/good", 200, rss, {{"ETag", "direct"}});
        server.routeStatic("/alias", 302, {}, {{"Location", "/good"}});
        const auto outline = [&](const QString& path) {
            return "<outline type='rss' xmlUrl='" + (base + path).toUtf8() + "'/>";
        };
        QFile file(e.dir.filePath("aliases.opml")); QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<opml><body>" + (aliasFirst ? outline("/alias") + outline("/good")
                                              : outline("/good") + outline("/alias")) + "</body></opml>");
        file.close();
        QVERIFY(e.c.importOpml(file.fileName(), false).startsWith("Imported 2"));
        QNetworkAccessManager nam;
        e.engine.setSourceFactory([&](const AccountRecord&, QObject* parent) { return new LocalSource(&nam, parent); });
        QSignalSpy finished(&e.engine, &SyncEngine::finished);
        e.engine.refreshAll(true);
        QTRY_VERIFY(!finished.isEmpty());
        QCOMPARE(e.store.feeds(e.local()).size(), 2);
        qint64 alias = 0;
        for (const auto& f : e.store.feeds(e.local())) {
            if (f.url == base + "/alias") alias = f.id;
            else QCOMPARE(e.store.feedCounts(f.id)->articles, 1);
        }
        QVERIFY(alias);
        QCOMPARE(e.store.feedCounts(alias)->articles, 0);
        QVERIFY(!e.store.feed(alias)->lastError.isEmpty());
        QVERIFY(e.store.feed(alias)->etag.isEmpty());
        QVERIFY(e.store.feed(alias)->resolvedUrlHash.isEmpty());
        server.routeStatic("/alias", 302, {}, {{"Location", "/new/rss"}});
        server.routeStatic("/new/rss", 200, rss, {{"ETag", "mine"}});
        finished.clear();
        e.c.refreshFeed(alias);
        QTRY_VERIFY(!finished.isEmpty());
        QVERIFY(e.store.feed(alias)->lastError.isEmpty());
        QCOMPARE(e.store.feedCounts(alias)->articles, 1);
        const auto saved = *e.store.feed(alias);
        QCOMPARE(saved.etag, "mine");
        server.routeStatic("/alias", 302, {}, {{"Location", "/good"}});
        finished.clear();
        e.c.refreshFeed(alias);
        QTRY_VERIFY(!finished.isEmpty());
        QVERIFY(!e.store.feed(alias)->lastError.isEmpty());
        QCOMPARE(e.store.feed(alias)->etag, saved.etag);
        QCOMPARE(e.store.feed(alias)->resolvedUrlHash, saved.resolvedUrlHash);
        QCOMPARE(e.store.articles({ViewKind::Feed, alias}).first().url, base + "/new/story");
    }
    void changedRedirectPreservesStarsAndSameDestinationPruning() {
        Env e;
        FakeHttpServer server;
        const auto base = server.baseUrl();
        const QByteArray rss = "<rss><channel><item><guid>42</guid><title>First</title><link>story</link></item></channel></rss>";
        server.routeStatic("/stable", 302, {}, {{"Location", "/one/rss"}});
        server.routeStatic("/one/rss", 200, rss, {{"ETag", "one"}});
        QSignalSpy added(&e.c, &AppController::feedSubscribed);
        e.c.addFeed(base + "/stable");
        QTRY_COMPARE(added.size(), 1);
        const auto id = e.store.feeds(e.local()).first().id;
        const auto old = e.store.articles({ViewKind::Feed, id}).first().id;
        e.store.setStarred(old, true);
        server.routeStatic("/stable", 302, {}, {{"Location", "/two/rss"}});
        server.routeStatic("/two/rss", 304, {});
        QNetworkAccessManager nam;
        e.engine.setSourceFactory([&](const AccountRecord&, QObject* parent) { return new LocalSource(&nam, parent); });
        QSignalSpy finished(&e.engine, &SyncEngine::finished);
        const auto publisher = e.store.feed(id)->resolvedUrlHash;
        QCOMPARE(e.store.feed(id)->etag, "one");
        e.c.refreshFeed(id);
        QTRY_COMPARE(finished.size(), 1);
        QVERIFY(!e.store.feed(id)->lastError.isEmpty());
        QVERIFY(e.store.feed(id)->etag.isEmpty());
        QCOMPARE(e.store.feed(id)->resolvedUrlHash, publisher);
        server.routeStatic("/two/rss", 200, rss);
        finished.clear();
        for (int i = 1; i <= 2; ++i) {
            e.c.refreshFeed(id);
            QTRY_COMPARE(finished.size(), i);
            QCOMPARE(e.store.article(old)->url, base + "/one/story");
            QVERIFY(e.store.article(old)->isStarred);
            QCOMPARE(e.store.feedCounts(id)->articles, 2);
        }
        for (const auto& item : e.store.articles({ViewKind::Feed, id})) e.store.setRead(item.id, true);
        QCOMPARE(e.store.prune(30, QDateTime::currentSecsSinceEpoch() + 32*86400), 1);
        QSignalSpy edited(&e.c, &AppController::feedEditFinished);
        e.c.editFeed(id, "Direct", base + "/two/rss", 0);
        QTRY_COMPARE(edited.size(), 1);
        QCOMPARE(edited.first().first().toString(), QString());
        QCOMPARE(e.store.feedCounts(id)->articles, 1);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, id}), 0);
    }
    void concurrentEditPreservesReaderAndValidators() {
        QTemporaryDir tmp;
        const auto path = tmp.filePath("rename.db");
        Env e(path);
        const auto id = e.addFeedWithArticles("https://x/feed", 1);
        auto stale = *e.store.feed(id);
        stale.siteUrl = "https://x/";
        QVERIFY(e.store.updateFeed(stale));
        QSemaphore ready;
        bool committed = false;
        std::thread writer([&] {
            Store other;
            auto current = stale;
            current.readingMode = ReadingMode::Website;
            current.etag = "newer";
            const bool saved = other.open(path) && other.beginBulk(true) && other.updateFeed(current);
            ready.release();
            QThread::msleep(100);
            committed = saved && other.endBulk();
        });
        ready.acquire();
        e.c.editFeed(id, "Rename", stale.url, 0);
        writer.join();
        QVERIFY(committed);
        QCOMPARE(e.store.feed(id)->title, "Rename");
        QVERIFY(e.store.feed(id)->readingMode == ReadingMode::Website);
        QCOMPARE(e.store.feed(id)->etag, "newer");
        QVERIFY(e.store.setFeedIcon(stale, "cached.ico"));
        QCOMPARE(e.store.feed(id)->etag, "newer");
        QCOMPARE(e.store.feed(id)->title, "Rename");
        stale.url = "https://x/changed";
        QVERIFY(e.store.saveValidatedFeed(stale, {}, 2));
        QVERIFY(e.store.feed(id)->readingMode == ReadingMode::Website);
        QVERIFY(!e.store.setFeedIcon(stale, "obsolete.ico"));
    }
    void removalHidesCredentialsButChecksTheFullAddress() {
        Env e;
        FeedRecord feed; feed.accountId = e.local(); feed.title = "Private";
        feed.url = "https://demo:sample@x.example/feed";
        feed.id = e.store.upsertFeed(feed);
        const auto snapshot = e.c.removalCounts(feed.id);
        QCOMPARE(snapshot.value("url").toString(), "https://x.example/feed");
        feed.url = "https://demo:changed@x.example/feed";
        QVERIFY(e.store.updateFeed(feed));
        const auto latest = e.c.removalCounts(feed.id);
        QCOMPARE(snapshot.value("url"), latest.value("url"));
        QVERIFY(!e.c.removeFeed(feed.id, snapshot));
        QVERIFY(e.c.removeFeed(feed.id, latest));
    }
    void removalNoticesSameCountChanges() {
        QTemporaryDir tmp;
        const auto path = tmp.filePath("confirm.db");
        Env e(path);
        const auto id = e.addFeedWithArticles("https://x/feed", 2);
        Store other; QVERIFY(other.open(path));
        const auto before = e.c.removalCounts(id);
        auto feed = *other.feed(id);
        feed.url = "https://x/other";
        QVERIFY(other.saveValidatedFeed(feed, {}, 2));
        const auto corrected = e.c.removalCounts(id);
        QVERIFY(before != corrected);
        QVERIFY(!e.c.removeFeed(id, before));
        feed = *other.feed(id);
        feed.title = "Renamed";
        QVERIFY(other.updateFeed(feed));
        QVERIFY(!e.c.removeFeed(id, corrected));
        const auto items = other.articles({ViewKind::Feed, id});
        other.setStarred(items[0].id, true);
        const auto starred = e.c.removalCounts(id);
        other.setStarred(items[0].id, false);
        other.setStarred(items[1].id, true);
        QVERIFY(!e.c.removeFeed(id, starred));
        QVERIFY(e.c.removeFeed(id, e.c.removalCounts(id)));
    }
    void confirmationRespectsUnreadFromAnotherConnection() {
        QTemporaryDir tmp;
        const auto path = tmp.filePath("unread.db");
        Env e(path);
        const auto id = e.addFeedWithArticles("https://x/feed", 51);
        e.c.selectView(int(ViewKind::Feed), id);
        QCOMPARE(e.c.prepareMarkAllRead(), 51);
        Store other; QVERIFY(other.open(path));
        const auto article = other.articles({ViewKind::Feed, id}).first().id;
        other.setRead(article, true);
        other.setRead(article, false);
        QCOMPARE(e.c.confirmMarkAllRead(), 50);
        QVERIFY(!other.article(article)->isRead);
    }
    void openArticleInExternallyAddedFeed_data() {
        QTest::addColumn<bool>("goToFeed");
        QTest::newRow("open article") << false;
        QTest::newRow("go to feed") << true;
    }
    void openArticleInExternallyAddedFeed() {
        QFETCH(bool, goToFeed);
        QTemporaryDir dir;
        const auto path = dir.filePath("open.db");
        Env e(path);
        e.c.setViewMode(int(ViewFilter::All));
        e.addFeedWithArticles("https://x/other", 1);
        FolderRecord folder; folder.accountId = e.local(); folder.title = "Work";
        const auto work = e.store.upsertFolder(folder);
        auto* sidebar = e.c.sidebar();
        sidebar->toggleFolder(work);

        Store other; QVERIFY(other.open(path));
        FeedRecord feed; feed.accountId = e.local(); feed.folderId = work; feed.url = "https://x/new"; feed.title = "New";
        const auto added = other.upsertFeed(feed);
        ParsedItem item; item.guid = "new"; item.title = "New article";
        QCOMPARE(other.upsertArticles(added, {item}, 1).inserted, 1);
        const auto id = idOf(other, "new");
        QVERIFY(id);
        other.setRead(id, true);   // Opening it won't trigger an article change to refresh the sidebar.
        QVERIFY(sidebar->isCollapsed(work));
        if (goToFeed) QVERIFY(e.c.showArticleFeed(id));
        else QVERIFY(e.c.openArticle(id).ok);
        QCOMPARE(e.c.viewKind(), int(ViewKind::Feed));
        QCOMPARE(e.c.viewId(), added);
        QCOMPARE(listed(*e.c.articles()), QStringList({"New article"}));
        QVERIFY(sidebar->rowForView(int(ViewKind::Feed), added) >= 0);
        QCOMPARE(sidebar->heldTitle(), "New");
    }
    // The expansion reads the removal although no store signal reports it here.
    void expandingFolderLeavesExternallyRemovedView() {
        QTemporaryDir dir;
        const auto path = dir.filePath("expand.db");
        Env e(path);
        e.c.setViewMode(int(ViewFilter::All));                        // lists the empty folder
        FolderRecord folder; folder.accountId = e.local(); folder.title = "Work";
        const auto work = e.store.upsertFolder(folder);
        const auto kept = e.addFeedWithArticles("https://x/kept", 1);
        const auto removed = e.addFeedWithArticles("https://x/removed", 1);
        auto* sidebar = e.c.sidebar();
        sidebar->toggleFolder(work);
        e.c.selectView(int(ViewKind::Feed), kept);
        sidebar->toggleFolder(work);
        QCoreApplication::processEvents();
        QCOMPARE(e.c.viewId(), kept);                                 // an ordinary expansion keeps the view
        sidebar->toggleFolder(work);
        e.c.selectView(int(ViewKind::Feed), removed);
        QCoreApplication::processEvents();                            // only the expansion may report the removal
        Store other; QVERIFY(other.open(path));
        QVERIFY(other.removeFeed(removed));
        QVERIFY(sidebar->isCollapsed(work));
        sidebar->toggleFolder(work);
        QTRY_COMPARE(e.c.viewKind(), int(ViewKind::All));
        QVERIFY(!sidebar->heldTitle().isEmpty());
    }
    void revealingFeedStopsWhenTheSidebarReadFails() {
        QTemporaryDir dir;
        Env e(dir.filePath("reveal.db"));
        FolderRecord folder; folder.accountId = e.local(); folder.title = "Work";
        const auto work = e.store.upsertFolder(folder);
        const auto feed = e.addFeedWithArticles("https://x/feed", 1);
        auto record = *e.store.feed(feed);
        record.folderId = work;
        QVERIFY(e.store.editFeedDetails(record, /*move=*/true));
        auto* sidebar = e.c.sidebar();
        sidebar->toggleFolder(work);
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().filter("rill_").first()));
        QVERIFY(q.exec("CREATE TEMP TABLE tags (id INTEGER)"));       // only the sidebar's snapshot fails
        QVERIFY(e.c.showArticleFeed(article(e.store, feed, 0)));
        QCOMPARE(e.c.viewId(), feed);
        QVERIFY(sidebar->isCollapsed(work));
        QVERIFY(q.exec("DROP TABLE temp.tags"));
        QVERIFY(e.c.showArticleFeed(article(e.store, feed, 0)));
        QVERIFY(sidebar->rowForView(int(ViewKind::Feed), feed) >= 0);
    }
    // Another connection moves the open feed, then removes the open folder, feed and tag. None of
    // that emits feedsChanged or tagsChanged here.
    void openViewFollowsExternalMoveAndRemovals() {
        QTemporaryDir tmp;
        const auto path = tmp.filePath("external.db");
        Env e(path);
        e.c.setViewMode(int(ViewFilter::Unread));
        FolderRecord work; work.accountId = e.local(); work.title = "Work";
        const qint64 workId = e.store.upsertFolder(work);
        const auto moved = e.addFeedWithArticles("https://x/moved", 3);
        const auto other = e.addFeedWithArticles("https://x/other", 2);
        e.c.selectView(int(ViewKind::Feed), moved);
        Store second; QVERIFY(second.open(path));
        auto feed = *second.feed(moved);
        feed.folderId = workId;
        QVERIFY(second.editFeedDetails(feed, /*move=*/true));
        const auto movedArticles = e.store.articles({ViewKind::Feed, moved});
        e.store.setRead(movedArticles[0].id, true);
        QCOMPARE(e.c.viewKind(), int(ViewKind::Feed));                // the move keeps the open feed
        QCOMPARE(e.c.viewId(), moved);
        const auto& rows = e.c.sidebar()->rows();
        const int row = e.c.sidebar()->rowForView(int(ViewKind::Feed), moved);
        QVERIFY(row > 0);
        QCOMPARE(rows[row - 1].itemId, workId);                       // now under Work, with its count
        QCOMPARE(rows[row - 1].unread, 2);
        QCOMPARE(rows[row].unread, 2);
        e.c.selectView(int(ViewKind::Folder), workId);
        QVERIFY(second.removeFolder(workId));                         // its feed moves up to the account
        e.store.setRead(movedArticles[1].id, true);
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
        QVERIFY(e.c.sidebar()->rowForView(int(ViewKind::Feed), moved) >= 0);
        e.c.selectView(int(ViewKind::Feed), moved);
        QCOMPARE(e.c.viewKind(), int(ViewKind::Feed));
        QVERIFY(second.removeFeed(moved));
        e.store.setRead(e.store.articles({ViewKind::Feed, other})[0].id, true);
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));                 // the removal leaves it for the top row
        QCOMPARE(e.c.viewId(), 0);
        QCOMPARE(e.c.sidebar()->rowForView(int(ViewKind::Feed), moved), -1);

        const qint64 rlFeed = e.store.feeds(e.store.accountByKind("readlater")->id)[0].id;
        const auto saved = e.store.saveReadLater(rlFeed, "https://saved.test/a", 100);
        const auto tag = e.c.tagArticle(saved, "Rust").value("id").toLongLong();
        QVERIFY(tag);
        e.c.selectView(int(ViewKind::Tag), tag);
        QCOMPARE(e.c.viewKind(), int(ViewKind::Tag));
        QVERIFY(second.removeTag(tag));
        e.store.setRead(e.store.articles({ViewKind::Feed, other})[1].id, true);
        QCOMPARE(e.c.viewKind(), int(ViewKind::ReadLater));           // as when the tag is removed here
        QCOMPARE(e.c.viewId(), 0);
    }
    void subscriptionKeepsStableAddressAcrossRefreshAndEdit() {
        Env e;
        FakeHttpServer server;
        const auto base = server.baseUrl();
        const QByteArray rss = "<rss><channel><item><title>First</title><link>story</link></item></channel></rss>";
        server.routeStatic("/stable", 302, {}, {{"Location", "/one/rss"}});
        server.routeStatic("/one/rss", 200, rss);
        QSignalSpy added(&e.c, &AppController::feedSubscribed);
        e.c.addFeed(base + "/stable");
        QTRY_COMPARE(added.size(), 1);
        const auto feed = e.store.feeds(e.local()).first();
        QCOMPARE(feed.url, base + "/stable");
        QCOMPARE(e.store.articles({ViewKind::Feed, feed.id}).first().url, base + "/one/story");
        server.routeStatic("/stable", 302, {}, {{"Location", "/two/rss"}});
        server.routeStatic("/two/rss", 200, rss);
        server.routeStatic("/one/rss", 410, {});
        QNetworkAccessManager nam;
        e.engine.setSourceFactory([&](const AccountRecord&, QObject* parent) { return new LocalSource(&nam, parent); });
        QSignalSpy finished(&e.engine, &SyncEngine::finished);
        e.c.refreshFeed(feed.id);
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(e.store.articles({ViewKind::Feed, feed.id}).first().url, base + "/two/story");
        server.routeStatic("/corrected", 302, {}, {{"Location", "/two/rss"}});
        QSignalSpy edited(&e.c, &AppController::feedEditFinished);
        QSignalSpy icons(&e.c, &AppController::feedAddressChanged);
        e.c.editFeed(feed.id, "New", base + "/corrected", 0);
        QTRY_COMPARE(edited.size(), 1);
        QCOMPARE(e.store.feed(feed.id)->url, base + "/corrected");
        QCOMPARE(icons.size(), 1);
        QCOMPARE(icons.first().first().toLongLong(), e.local());
    }
    void importAndEditUseSubscriptionIdentity() {
        Env e;
        FakeHttpServer server;
        server.routeStatic("/feed", 200, "<rss><channel/></rss>");
        const auto url = server.baseUrl() + "/feed";
        QSignalSpy added(&e.c, &AppController::feedSubscribed);
        e.c.addFeed(url);
        QTRY_COMPARE(added.size(), 1);
        const auto id = e.store.feeds(e.local()).first().id;
        QFile file(e.dir.filePath("fragments.opml")); QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<opml><body><outline type='rss' xmlUrl='" + url.toUtf8() + "#posts'/></body></opml>");
        file.close();
        QVERIFY(e.c.importOpml(file.fileName(), false).startsWith("Imported 0"));
        QCOMPARE(e.store.feeds(e.local()).size(), 1);
        const auto legacy = e.addFeedWithArticles(url + "#legacy", 1);
        e.c.editFeed(id, "New name", url, 0);
        QCOMPARE(e.store.feed(id)->title, "New name");
        e.c.editFeed(legacy, "Legacy", url + "#legacy", 0);
        QCOMPARE(e.store.feed(legacy)->title, "Legacy");
        QCOMPARE(e.store.feed(legacy)->url, url + "#legacy");
        QCOMPARE(e.store.feedCounts(legacy)->articles, 1);
    }
    void validatedWriteRollsBackOnFailure_data() {
        QTest::addColumn<bool>("commitFailure");
        QTest::newRow("insert") << false;
        QTest::newRow("commit") << true;
    }
    void validatedWriteRollsBackOnFailure() {
        QFETCH(bool, commitFailure);
        Env e;
        FakeHttpServer server;
        const auto oldId = e.addFeedWithArticles("https://old.example/feed", 1);
        server.routeStatic("/feed", 200, "<rss><channel><item><title>First</title><guid>new</guid></item></channel></rss>", {{"ETag", "new"}});
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().first()));
        if (commitFailure) {
            QVERIFY(q.exec("CREATE TABLE invalid_ref(id REFERENCES feeds(id) DEFERRABLE INITIALLY DEFERRED)"));
            QVERIFY(q.exec("CREATE TRIGGER fail AFTER INSERT ON articles BEGIN INSERT INTO invalid_ref VALUES(-1); END"));
        } else {
            QVERIFY(q.exec("CREATE TRIGGER fail BEFORE INSERT ON articles BEGIN SELECT RAISE(ABORT, 'test failure'); END"));
        }
        QSignalSpy added(&e.c, &AppController::feedSubscribed), failed(&e.c, &AppController::feedSubscriptionFailed);
        QSignalSpy edited(&e.c, &AppController::feedEditFinished), changed(&e.store, &Store::feedsChanged);
        e.c.addFeed(server.baseUrl() + "/feed");
        QTRY_COMPARE(added.size() + failed.size(), 1);
        QCOMPARE(added.size(), 0);
        QCOMPARE(e.store.feeds(e.local()).size(), 1);
        e.c.editFeed(oldId, "New", server.baseUrl() + "/feed", 0);
        QTRY_COMPARE(edited.size(), 1);
        QVERIFY(!edited.first().first().toString().isEmpty());
        QCOMPARE(changed.size(), 0);
        QCOMPARE(e.store.feed(oldId)->url, "https://old.example/feed");
        QVERIFY(e.store.feed(oldId)->etag.isEmpty());
        QCOMPARE(e.store.feedCounts(oldId)->articles, 1);
        QVERIFY(q.exec("DROP TRIGGER fail"));
        e.c.editFeed(oldId, "New", server.baseUrl() + "/feed", 0);
        QTRY_COMPARE(edited.size(), 2);
        QVERIFY(edited.last().first().toString().isEmpty());
        QCOMPARE(e.store.feedCounts(oldId)->articles, 2);
    }
    void removingMiddleFolderPromotesChildren() {
        Env e;
        FolderRecord folder;
        folder.accountId = e.local();
        folder.title = "Root";
        const auto root = e.store.upsertFolder(folder);
        folder.parentId = root;
        folder.title = "Middle";
        const auto middle = e.store.upsertFolder(folder);
        folder.parentId = middle;
        folder.title = "Leaf";
        const auto leaf = e.store.upsertFolder(folder);
        auto direct = *e.store.feed(e.addFeedWithArticles("https://direct.test/feed", 2));
        direct.folderId = middle;
        e.store.updateFeed(direct);
        auto nested = *e.store.feed(e.addFeedWithArticles("https://nested.test/feed", 1));
        nested.folderId = leaf;
        e.store.updateFeed(nested);
        e.c.selectView(int(ViewKind::Folder), middle);
        QCOMPARE(e.c.articles()->count(), 3);
        QVERIFY(e.c.removeFolder(middle));
        QCOMPARE(e.store.feed(direct.id)->folderId.value_or(0), root);
        QCOMPARE(e.store.folders(e.local()).last().parentId.value_or(0), root);
        QCOMPARE(e.store.feed(nested.id)->folderId.value_or(0), leaf);
        QCOMPARE(e.store.unreadCounts().perFolder.value(root), 3);
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
    }
    void editLocalFoldersById() {
        Env e;
        const auto parent = e.c.saveFolder(0, "One", 0);
        const auto child = e.c.saveFolder(0, "Two", parent);
        const auto other = e.c.saveFolder(0, "Two", 0);
        QVERIFY(parent && child && other && child != other);
        QVERIFY(!e.c.saveFolder(0, " One ", 0));
        QVERIFY(!e.c.saveFolder(child, "Two", 0));
        QVERIFY(!e.c.saveFolder(parent, "Cycle", child));
        QCOMPARE(e.c.folderDetails(parent)["title"], "One");
        QCOMPARE(e.c.folderDetails(child)["parentId"].toLongLong(), parent);
        QCOMPARE(e.c.saveFolder(child, " New / name ", 0), child);
        QCOMPARE(e.c.folderDetails(child)["title"], "New / name");
        QCOMPARE(e.c.folderDetails(child)["parentId"].toLongLong(), 0);
        const auto remote = addRemoteAccounts(e.store);
        FolderRecord folder;
        folder.accountId = remote.accA;
        folder.title = "Remote";
        const auto foreign = e.store.upsertFolder(folder);
        QVERIFY(!e.c.saveFolder(child, "Moved", foreign));
        QVERIFY(!e.c.saveFolder(foreign, "Local", 0));
        QVERIFY(!e.c.removeFolder(foreign));
        QVERIFY(e.c.folderDetails(foreign).isEmpty());
        QSignalSpy result(&e.c, &AppController::feedEditFinished);
        e.c.editFeed(remote.feedA, "Moved", e.store.feed(remote.feedA)->url, parent);
        QCOMPARE(result.size(), 1);
        QVERIFY(!result.takeFirst().first().toString().isEmpty());
        QVERIFY(!e.store.feed(remote.feedA)->folderId);
    }
    void canceledOrStaleCorrectionLeavesSubscriptionIntact() {
        Env e;
        FakeHttpServer server;
        const auto old = server.baseUrl() + "/old";
        const auto id = e.addFeedWithArticles(old, 1);
        const auto folder = e.c.saveFolder(0, "Destination", 0);
        const auto corrected = server.baseUrl() + "/new";
        server.routeStatic("/new", 200, "<feed xmlns='http://www.w3.org/2005/Atom'><title>Site</title></feed>");
        QSignalSpy result(&e.c, &AppController::feedEditFinished);
        e.c.editFeed(id, "Canceled", corrected, 0);
        e.c.cancelFeedEdit();
        e.c.editFeed(id, "Stale", corrected, folder);
        QVERIFY(e.c.removeFolder(folder));
        QTRY_COMPARE(result.size(), 1);
        QVERIFY(!result.first().first().toString().isEmpty());
        QCOMPARE(e.store.feed(id)->title, old);
        QCOMPARE(e.store.feed(id)->url, old);
        QCOMPARE(e.store.articles({ViewKind::Feed, id}).size(), 1);
    }
    void correctionPreservesReusedGuidAcrossRefresh() {
        Env e;
        FakeHttpServer server;
        const auto base = server.baseUrl();
        const auto id = e.addFeedWithArticles(base + "/old", 0);
        ParsedItem item;
        item.guid = "42"; item.url = "https://first.example/a"; item.title = "Original";
        QVERIFY(e.store.upsertArticles(id, {item}, 1).ok);
        const auto original = e.store.articles({ViewKind::Feed, id}).first().id;
        e.c.setStarred(original, true);
        e.c.setRead(original, true);
        QVERIFY(e.store.setReaderHtml(original, item.url, "Original cache"));
        server.routeStatic("/new", 200, "<rss><channel><item><guid>42</guid><title>New</title>"
                                        "<link>https://second.example/b</link></item></channel></rss>");
        QSignalSpy result(&e.c, &AppController::feedEditFinished);
        e.c.editFeed(id, "Change", base + "/new", 0);
        QTRY_COMPARE(result.size(), 1);
        QCOMPARE(result.first().first().toString(), QString());
        QCOMPARE(e.store.article(original)->url, item.url);
        item.url = "https://second.example/b"; item.title = "Updated";
        QVERIFY(e.store.upsertArticles(id, {item}, 2).ok);
        const auto rows = e.store.articles({ViewKind::Feed, id});
        QCOMPARE(rows.size(), 2);
        for (const auto& row : rows) {
            if (row.id == original) {
                QCOMPARE(row.title, "Original");
                QVERIFY(row.isStarred && row.isRead);
                QCOMPARE(row.readerHtml, "Original cache");
            } else {
                QCOMPARE(row.title, "Updated");
                QVERIFY(!row.isStarred && !row.isRead && row.readerHtml.isEmpty());
            }
        }
        // Returning to the original publisher must recover the same starred row.
        server.routeStatic("/old", 200, "<rss><channel><item><guid>42</guid><title>Back</title>"
                                        "<link>https://first.example/a</link></item></channel></rss>");
        e.c.editFeed(id, "Back", base + "/old", 0);
        QTRY_COMPARE(result.size(), 2);
        QCOMPARE(result.last().first().toString(), QString());
        QCOMPARE(e.store.feedCounts(id)->articles, 2);
        QCOMPARE(e.store.article(original)->title, "Back");
        QCOMPARE(e.store.article(original)->readerHtml, "Original cache");
        QVERIFY(e.store.article(original)->isStarred);
    }
    void readerResultRequiresOriginalUrl() {
        FakeEnv e;
        const QString url = "https://site.test/feed";
        const auto feed = e.addFeedWithArticles(url, 1);
        const auto id = e.store.articles({ViewKind::Feed, feed}).first().id;
        e.extractor.result = ExtractResult{true, "Title", "By", "<p>old</p>", {}};
        QSignalSpy failed(&e.c, &AppController::readerFailed);
        e.c.requestReader(id);
        ParsedItem item; item.guid = url + "0"; item.url = url + "/changed"; item.title = "Edited";
        QVERIFY(e.store.upsertArticles(feed, {item}, 1).ok);
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 1000);
        QVERIFY(e.store.article(id)->readerHtml.isEmpty());
        QVERIFY(e.store.setReaderHtml(id, item.url, "Cache"));
        item.url += "/again";
        QVERIFY(e.store.upsertArticles(feed, {item}, 2).ok);
        QVERIFY(e.store.article(id)->readerHtml.isEmpty());
    }
    void redirectsDeduplicateInBothOrders() {
        Env e;
        FakeHttpServer server;
        const auto base = server.baseUrl();
        for (const auto& path : {"/alias", "/alias2"})
            server.routeStatic(path, 302, {}, {{"Location", "/feed"}});
        server.routeStatic("/feed", 200, "<rss><channel/></rss>");
        QSignalSpy added(&e.c, &AppController::feedSubscribed);
        QSignalSpy failed(&e.c, &AppController::feedSubscriptionFailed);
        e.c.addFeed(base + "/alias");
        QTRY_COMPARE(added.size(), 1);
        QCOMPARE(e.store.feeds(e.local()).first().url, base + "/alias");
        for (const auto& path : {"/alias2", "/feed#latest"}) {
            e.c.addFeed(base + path);
            QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 1000);
            failed.clear();
        }
        QFile file(e.dir.filePath("redirect.opml")); QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<opml><body><outline type='rss' xmlUrl='" + base.toUtf8() + "/feed'/></body></opml>");
        file.close();
        QVERIFY(e.c.importOpml(file.fileName(), false).startsWith("Imported 0"));
        const auto other = e.addFeedWithArticles(base + "/other", 0);
        QSignalSpy result(&e.c, &AppController::feedEditFinished);
        e.c.editFeed(other, "Change", base + "/feed", 0);
        QTRY_COMPARE(result.size(), 1);
        QVERIFY(!result.first().first().toString().isEmpty());
        QCOMPARE(e.store.feed(other)->url, base + "/other");
        Env reverse;
        reverse.addFeedWithArticles(base + "/feed", 0);
        QSignalSpy duplicate(&reverse.c, &AppController::feedSubscriptionFailed);
        reverse.c.addFeed(base + "/alias");
        QTRY_COMPARE(duplicate.size(), 1);
        QCOMPARE(reverse.store.feeds(reverse.local()).size(), 1);
    }
    void createdFolderRevealsCollapsedPathAndRespectsAccountFilter() {
        Env e;
        const auto parent = e.c.saveFolder(0, "Parent", 0);
        const auto child = e.c.saveFolder(0, "Child", parent);
        auto* sidebar = e.c.sidebar();
        e.c.setViewMode(0);
        sidebar->toggleFolder(child);
        sidebar->toggleFolder(parent);
        e.c.setViewMode(1);
        const auto leaf = e.c.saveFolder(0, "Leaf", child);
        e.c.revealCreatedFolder(leaf);
        QCOMPARE(e.c.viewId(), leaf);
        QVERIFY(sidebar->rowForView(int(ViewKind::Folder), leaf) >= 0);
        const auto other = addRemoteAccounts(e.store).accA;
        e.c.setAccountFilter(other);
        QSignalSpy toast(&e.c, &AppController::toast);
        e.c.revealCreatedFolder(e.c.saveFolder(0, "Local only", 0));
        QCOMPARE(toast.size(), 1);
        QCOMPARE(sidebar->accountFilter(), other);
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
    }
    void concurrentMovesCannotCreateDuplicateSiblings() {
        QTemporaryDir tmp;
        const auto path = tmp.filePath("folders.db");
        Env e(path);
        const auto parent = e.c.saveFolder(0, "Parent", 0);
        const auto first = e.c.saveFolder(0, "First", 0);
        const auto second = e.c.saveFolder(0, "Second", 0);
        QSemaphore ready;
        bool committed = false;
        std::thread writer([&] {
            Store other;
            const bool moved = other.open(path) && other.beginBulk(true) && other.moveFolder(first, parent, "Renamed");
            ready.release();
            QThread::msleep(100);
            committed = moved && other.endBulk();
        });
        ready.acquire();
        const auto moved = e.c.saveFolder(second, "Renamed", parent);
        writer.join();
        QVERIFY(committed);
        QCOMPARE(moved, 0);
        QCOMPARE(e.store.subscriptions(e.local()).folders.value(parent).size(), 1);
    }
    void correctLocalAddressInPlace() {
        Env e;
        FakeHttpServer server;
        const auto base = server.baseUrl();
        const auto id = e.addFeedWithArticles(base + "/old", 2);
        const auto other = e.addFeedWithArticles(base + "/taken", 1);
        const auto folder = e.c.saveFolder(0, "News", 0);
        const auto past = e.store.articles({ViewKind::Feed, id}).first();
        e.c.setRead(past.id, true);
        e.c.setStarred(past.id, true);
        e.c.openFeedMenuAction(id, "reading:website");
        const QByteArray atom = "<feed xmlns='http://www.w3.org/2005/Atom'><title>New</title>"
                                "<entry><title>Latest</title><id>latest</id></entry></feed>";
        server.routeStatic("/new", 200, atom, {{"ETag", "new"}});
        server.routeStatic("/redirect", 302, {}, {{"Location", "/taken"}});
        server.routeStatic("/taken", 200, atom);
        server.routeStatic("/site", 200, "<link rel='alternate' type='application/rss+xml' href='/new'>");
        server.routeStatic("/metadata", 200, "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
                                            "<rdf:Description rdf:about='urn:book'/></rdf:RDF>");
        QSignalSpy result(&e.c, &AppController::feedEditFinished);
        server.routeStatic("/partial", 206, atom);
        server.routeStatic("/range", 200, atom, {{"Content-Range", "bytes 0-90/200"}});
        server.routeStatic("/json", 200, "{\"version\":\"https://jsonfeed.org/version/1.1\",\"items\":\"offline\"}");
        for (const auto& path : {"/site", "/metadata", "/taken#duplicate", "/redirect", "/partial", "/range", "/json"}) {
            e.c.editFeed(id, "Change", base + path, folder);
            QTRY_COMPARE(result.size(), 1);
            QVERIFY(!result.takeFirst().first().toString().isEmpty());
            QCOMPARE(e.store.feed(id)->url, base + "/old");
            QCOMPARE(e.store.feed(id)->title, base + "/old");
            QVERIFY(!e.store.feed(id)->folderId);
            QCOMPARE(e.store.feed(other)->title, base + "/taken");
        }
        e.c.editFeed(id, " Change ", base + "/new", folder);
        QCOMPARE(e.store.feed(id)->url, base + "/old");
        QTRY_COMPARE(result.size(), 1);
        QCOMPARE(result.takeFirst().first().toString(), QString());
        const auto feed = *e.store.feed(id);
        QCOMPARE(feed.title, "Change");
        QCOMPARE(feed.folderId.value_or(0), folder);
        QCOMPARE(feed.url, base + "/new");
        QCOMPARE(feed.etag, "new");
        QVERIFY(feed.readingMode == ReadingMode::Website);
        const auto kept = e.store.article(past.id);
        QVERIFY(kept && kept->isRead && kept->isStarred);
        QCOMPARE(kept->contentHtml, past.contentHtml);
        QCOMPARE(kept->feedId, id);
        QCOMPARE(e.c.removalCounts(id)["articles"].toInt(), 3);
        QCOMPARE(e.c.removalCounts(id)["starred"].toInt(), 1);
        const auto requests = server.requests.size();
        e.c.editFeed(id, "Moved", feed.url, 0);
        QCOMPARE(result.size(), 1);
        QVERIFY(!e.store.feed(id)->folderId);
        QCOMPARE(server.requests.size(), requests);
        QCOMPARE(e.store.unreadCounts().perFolder.value(folder), 0);
    }
    void switchingAccountsReleasesAnUnrelatedFeed() {
        Env e;
        const auto fx = addRemoteAccounts(e.store);
        e.c.selectView(int(ViewKind::Feed), fx.feedA);
        QCOMPARE(e.c.viewId(), fx.feedA);
        e.c.setAccountFilter(fx.accB);
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
        QCOMPARE(e.c.articles()->count(), 2);
    }
    void removalRechecksCountsUnderWriteLock() {
        QTemporaryDir tmp;
        const auto path = tmp.filePath("removal.db");
        Env e(path);
        const auto id = e.addFeedWithArticles("https://x/feed", 1);
        const auto counts = e.c.removalCounts(id);
        QSemaphore ready;
        bool committed = false;
        std::thread writer([&] {
            Store other;
            ParsedItem item; item.guid = "new"; item.title = "Arrived during confirmation";
            const bool inserted = other.open(path) && other.beginBulk(true) && other.upsertArticles(id, {item}, 2).ok;
            ready.release();
            QThread::msleep(100);
            committed = inserted && other.endBulk();
        });
        ready.acquire();
        const bool deleted = e.c.removeFeed(id, counts);
        writer.join();
        QVERIFY(committed);
        QVERIFY(!deleted);
        QCOMPARE(e.c.removalCounts(id)["articles"].toInt(), 2);
        QVERIFY(e.c.removeFeed(id, e.c.removalCounts(id)));
    }
    void deletingTheSelectedFeedReturnsToAll() {
        Env e;
        const auto id = e.addFeedWithArticles("https://x/feed", 1);
        e.c.selectView(int(ViewKind::Feed), id);
        QVERIFY(e.c.removeFeed(id, e.c.removalCounts(id)));
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
        QCOMPARE(e.c.viewId(), 0);
    }
    void standaloneImportDoesNotStartASync() {
        Env e;
        QSignalSpy sync(&e.engine, &SyncEngine::syncingChanged);
        QVERIFY(e.c.importOpml(QStringLiteral(RILL_FIXTURES_DIR "/opml/nested.opml"), false).startsWith("Imported 3"));
        QCOMPARE(sync.size(), 0);
    }
    void ensuresDefaultAccountsOnce() {
        Env e; e.c.ensureDefaultAccounts();
        QCOMPARE(e.store.accounts().size(), 2);
        const auto rl = e.store.accountByKind("readlater");
        QVERIFY(rl.has_value());
        QCOMPARE(e.store.feeds(rl->id)[0].url, "rill:readlater");
    }
    void importsOpmlAndSkipsDuplicates() {
        Env e;
        const QString path = QStringLiteral(RILL_FIXTURES_DIR "/opml/nested.opml");
        QCOMPARE(e.c.importOpml(path), "Imported 3 feeds in 3 folders (0 skipped)");
        QCOMPARE(e.c.importOpml(path), "Imported 0 feeds in 3 folders (3 skipped)");
        QVERIFY(e.c.importOpml("/nonexistent.opml").startsWith("Error:"));
    }
    void previewedLocalImportKeepsNestingAndRunsOnce() {
        Env e;
        const QString path = QStringLiteral(RILL_FIXTURES_DIR "/opml/nested.opml");
        const auto preview = e.c.previewOpmlImport(path);
        QVERIFY(preview["ok"].toBool());
        QVERIFY(!preview["remote"].toBool());
        QCOMPARE(preview["newFeeds"].toInt(), 3);
        QCOMPARE(preview["folders"].toInt(), 3);
        QVERIFY(preview["categories"].toList().isEmpty());
        QVERIFY(e.store.feeds(e.local()).isEmpty());
        QSignalSpy finished(&e.c, &AppController::opmlImportFinished);
        QVERIFY(e.c.startOpmlImport());
        QCOMPARE(finished.size(), 1);
        QCOMPARE(finished.first().first().toMap()["message"].toString(), "Imported 3 feeds in 3 folders (0 skipped)");
        QVERIFY(!finished.first().first().toMap()["retryable"].toBool());
        QVERIFY(!e.c.startOpmlImport());
        QVERIFY(!e.c.retryOpmlImport());
        QCOMPARE(e.store.feeds(e.local()).size(), 3);
        QCOMPARE(e.store.folders(e.local()).size(), 3);
        QVERIFY(!e.c.previewOpmlImport("/nonexistent.opml")["ok"].toBool());
        QVERIFY(!e.c.previewOpmlImport(path, e.store.accountByKind("readlater")->id)["ok"].toBool());
        QTRY_VERIFY(!e.engine.isSyncing());
    }
    void failedOpmlCommitRollsBackBeforeSignalsOrRefresh() {
        QTemporaryDir dir;
        const auto dbPath = dir.filePath("opml.db");
        Env e(dbPath);
        const auto path = QStringLiteral(RILL_FIXTURES_DIR "/opml/nested.opml");
        const auto connection = QStringLiteral("deferred_import");
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", connection);
            db.setDatabaseName(dbPath);
            QVERIFY(db.open());
            QSqlQuery q(db);
            // A deferred constraint lets every write succeed but the commit fail.
            QVERIFY(q.exec("CREATE TABLE deferred_failure (id INTEGER REFERENCES accounts(id) DEFERRABLE INITIALLY DEFERRED)"));
            QVERIFY(q.exec("CREATE TRIGGER fail_import AFTER INSERT ON feeds BEGIN INSERT INTO deferred_failure VALUES(-1); END"));
            QSignalSpy feeds(&e.store, &Store::feedsChanged);
            QSignalSpy sync(&e.engine, &SyncEngine::syncingChanged);
            QVERIFY(e.c.importOpml(path).startsWith("Error:"));
            QCOMPARE(feeds.count(), 0);
            QCOMPARE(sync.count(), 0);
            QVERIFY(e.store.feeds(e.local()).isEmpty());
            QVERIFY(e.store.folders(e.local()).isEmpty());
            QVERIFY(q.exec("DROP TRIGGER fail_import"));
        }
        QSqlDatabase::removeDatabase(connection);
        QCOMPARE(e.c.importOpml(path, false), "Imported 3 feeds in 3 folders (0 skipped)");
    }
    void reorderedSiblingsKeepTheirDescendants() {
        Env e;
        const auto path = e.dir.filePath("reordered.opml");
        const auto write = [&](const QStringList& names) {
            QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("<opml><body><outline text='Root'>");
            for (const auto& name : names) {
                file.write(QString("<outline text='Same'><outline text='Middle'><outline text='%1'>"
                                   "<outline xmlUrl='https://%1.example/feed'/></outline></outline></outline>")
                               .arg(name).toUtf8());
            }
            file.write("</outline></body></opml>");
        };
        write({"one", "two"});
        QCOMPARE(e.c.importOpml(path, false), "Imported 2 feeds in 7 folders (0 skipped)");
        write({"two", "one"});
        QCOMPARE(e.c.importOpml(path, false), "Imported 0 feeds in 7 folders (2 skipped)");
        QCOMPARE(e.store.folders(e.local()).size(), 7);
        write({"three", "two", "one"});
        QCOMPARE(e.c.importOpml(path, false), "Imported 1 feeds in 10 folders (2 skipped)");
        QCOMPARE(e.store.folders(e.local()).size(), 10);
        QCOMPARE(e.store.feeds(e.local()).size(), 3);
    }
    void reimportManyIdenticalSiblingsReusesEveryFolder() {
        Env e;
        const auto path = e.dir.filePath("many.opml");
        QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<opml><body>" + QByteArray("<outline text='Same'/>").repeated(2000) + "</body></opml>");
        file.close();
        QCOMPARE(e.c.importOpml(path, false), "Imported 0 feeds in 2000 folders (0 skipped)");
        QSignalSpy changed(&e.store, &Store::feedsChanged);
        QCOMPARE(e.c.importOpml(path, false), "Imported 0 feeds in 2000 folders (0 skipped)");
        QCOMPARE(changed.count(), 0);
        QCOMPARE(e.store.folders(e.local()).size(), 2000);
    }
    void reorderedBranchesIgnoreSkippedUrls() {
        Env e;
        const auto path = e.dir.filePath("skipped.opml");
        for (const auto& names : {QStringList{"a", "b"}, QStringList{"b", "a"}}) {
            QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("<opml><body>");
            for (const auto& name : names)
                file.write(QString("<outline text='Same'><outline xmlUrl='file:///invalid'/>"
                                   "<outline text='%1'><outline xmlUrl='https://%1.example/feed'/>"
                                   "</outline></outline>").arg(name).toUtf8());
            file.write("</body></opml>");
            file.close();
            QVERIFY(e.c.importOpml(path, false).startsWith("Imported"));
            QCOMPARE(e.store.folders(e.local()).size(), 4);
            QCOMPARE(e.store.feeds(e.local()).size(), 2);
        }
    }
    void reorderedBranchesWithDuplicateSubscriptions_data() {
        QTest::addColumn<bool>("alreadyAtRoot");
        QTest::newRow("twice-per-leaf") << false;
        QTest::newRow("already-at-root") << true;
    }
    void reorderedBranchesWithDuplicateSubscriptions() {
        QFETCH(bool, alreadyAtRoot);
        Env e;
        const auto path = e.dir.filePath("duplicates.opml");
        QHash<QString, qint64> parents;
        for (const auto& names : {QStringList{"a", "b"}, QStringList{"b", "a"}}) {
            QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("<opml><body>");
            for (const auto& name : names) {
                const auto feed = QString("<outline xmlUrl='https://%1.example/feed'/>").arg(name).toUtf8();
                if (alreadyAtRoot) file.write(feed);
                file.write("<outline text='Same'><outline text='" + name.toUtf8() + "'>");
                file.write(feed);
                if (!alreadyAtRoot) file.write(feed);
                file.write("</outline></outline>");
            }
            file.write("</body></opml>");
            file.close();
            QVERIFY(e.c.importOpml(path, false).startsWith("Imported"));
            const auto folders = e.store.folders(e.local());
            QCOMPARE(folders.size(), 4);
            for (const auto& folder : folders) {
                if (!folder.parentId) continue;
                if (!parents.contains(folder.title)) parents.insert(folder.title, *folder.parentId);
                QCOMPARE(*folder.parentId, parents.value(folder.title));
            }
            QVERIFY(parents.value("a") != parents.value("b"));
            const auto feeds = e.store.feeds(e.local());
            QCOMPARE(feeds.size(), 2);
            for (const auto& feed : feeds) QCOMPARE(!feed.folderId, alreadyAtRoot);
        }
    }
    void reorderedBranchesRetainFeedMembershipAfterEdits_data() {
        QTest::addColumn<bool>("shared");
        QTest::newRow("distinct") << false;
        QTest::newRow("also-shared") << true;
    }
    void reorderedBranchesRetainFeedMembershipAfterEdits() {
        QFETCH(bool, shared);
        Env e;
        const auto path = e.dir.filePath("edited.opml");
        QHash<QString, qint64> leaves;
        for (const auto& groups : {QStringList{"a", "b"}, QStringList{"bc", "ad"}, QStringList{"ad", "bc"}}) {
            QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("<opml><body>");
            for (const auto& group : groups) {
                file.write("<outline text='Same'><outline text='Child'>");
                if (shared) file.write("<outline xmlUrl='https://example.test/x'/>");
                for (const auto name : group)
                    file.write(QString("<outline xmlUrl='https://example.test/%1'/>").arg(name).toUtf8());
                file.write("</outline></outline>");
            }
            file.write("</body></opml>");
            file.close();
            QVERIFY(e.c.importOpml(path, false).startsWith("Imported"));
            QCOMPARE(e.store.folders(e.local()).size(), 4);
            const auto feeds = e.store.feeds(e.local());
            QCOMPARE(feeds.size(), groups.join("").size() + int(shared));
            for (const auto& feed : feeds) {
                const auto name = feed.url.right(1);
                QVERIFY(feed.folderId.has_value());
                if (leaves.contains(name)) QCOMPARE(*feed.folderId, leaves.value(name));
                leaves.insert(name, *feed.folderId);
            }
            QVERIFY(leaves.value("a") != leaves.value("b"));
            if (leaves.contains("c")) {
                QCOMPARE(leaves.value("c"), leaves.value("b"));
                QCOMPARE(leaves.value("d"), leaves.value("a"));
            }
        }
    }
    void removingDuplicateUrlKeepsDistinctChildBranches() {
        Env e;
        const auto path = e.dir.filePath("removed-duplicate.opml");
        QHash<QString, qint64> parents;
        for (const bool edited : {false, true, true}) {
            QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("<opml><body><outline text='Same'><outline text='A'>");
            if (!edited) file.write("<outline xmlUrl='https://example.test/x'/>");
            file.write("</outline></outline><outline text='Same'><outline text='B'>"
                       "<outline xmlUrl='https://example.test/x'/>");
            if (edited) file.write("<outline xmlUrl='https://example.test/y'/>");
            file.write("</outline></outline></body></opml>");
            file.close();
            QVERIFY(e.c.importOpml(path, false).startsWith("Imported"));
            const auto folders = e.store.folders(e.local());
            QCOMPARE(folders.size(), 4);
            QHash<qint64, QString> children;
            for (const auto& folder : folders) {
                if (!folder.parentId) continue;
                if (!edited) parents.insert(folder.title, *folder.parentId);
                QCOMPARE(*folder.parentId, parents.value(folder.title));
                children.insert(folder.id, folder.title);
            }
            const auto feeds = e.store.feeds(e.local());
            QCOMPARE(feeds.size(), edited ? 2 : 1);
            for (const auto& feed : feeds)
                QCOMPARE(children.value(feed.folderId.value_or(0)), feed.url.endsWith("/x") ? "A" : "B");
        }
    }
    void reorderedEmptyBranchesStayDistinct() {
        Env e;
        const auto path = e.dir.filePath("empty.opml");
        for (const auto& names : {QStringList{"a", "b"}, QStringList{"b", "a"}}) {
            QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("<opml><body>");
            for (const auto& name : names)
                file.write(QString("<outline text='Same'><outline text='%1'/></outline>").arg(name).toUtf8());
            file.write("</body></opml>");
            file.close();
            QCOMPARE(e.c.importOpml(path, false), "Imported 0 feeds in 4 folders (0 skipped)");
            QCOMPARE(e.store.folders(e.local()).size(), 4);
        }
    }
    void exportsOpml() {
        Env e;
        e.c.importOpml(QStringLiteral(RILL_FIXTURES_DIR "/opml/nested.opml"));
        const QString out = e.dir.path() + "/export.opml";
        QCOMPARE(e.c.exportOpml(out), "Exported 3 feeds");
        QFile f(out); QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray xml = f.readAll();
        QVERIFY(xml.contains("https://nested.example/feed"));
        QVERIFY(xml.contains("text=\"Deep\""));
        QVERIFY(!xml.contains("Tech / Deep"));
        QVERIFY(e.c.exportOpml("/proc/nope/x.opml").startsWith("Error:"));
        if (QFile::exists("/dev/full")) QVERIFY2(e.c.exportOpml("/dev/full").startsWith("Error:"), "a failed write must not report success");
    }
    void preservesRepeatedSiblingBranchesAcrossImportExportAndReimport() {
        Env e;
        const auto input = e.dir.filePath("branches.opml");
        QFile file(input); QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<opml><body><outline text='A / B'>"
                   "<outline text='Shared'><outline text='Leaf'><outline xmlUrl='https://one.example/feed'/></outline></outline>"
                   "<outline text='Shared'><outline text='Leaf'><outline xmlUrl='https://two.example/feed'/></outline></outline>"
                   "</outline></body></opml>");
        file.close();
        QCOMPARE(e.c.importOpml(input, false), "Imported 2 feeds in 5 folders (0 skipped)");
        const auto output = e.dir.filePath("out.opml");
        QCOMPARE(e.c.exportOpml(output), "Exported 2 feeds");
        Env copy;
        QCOMPARE(copy.c.importOpml(output, false), "Imported 2 feeds in 5 folders (0 skipped)");
        const auto feeds = copy.store.feeds(copy.local());
        QCOMPARE(feeds.size(), 2);
        QVERIFY(feeds[0].folderId != feeds[1].folderId);
        const auto tree = copy.store.subscriptions(copy.local());
        const auto roots = tree.folders.value(0);
        QCOMPARE(roots.size(), 1);
        QCOMPARE(roots.first().title, "A / B");
        const auto branches = tree.folders.value(roots.first().id);
        QCOMPARE(branches.size(), 2);
        for (int i = 0; i < 2; ++i) {
            QCOMPARE(branches[i].title, "Shared");
            const auto children = tree.folders.value(branches[i].id);
            QCOMPARE(children.size(), 1);
            QCOMPARE(children.first().title, "Leaf");
            const auto members = tree.feeds.value(children.first().id);
            QCOMPARE(members.size(), 1);
            QCOMPARE(members.first().url, i ? "https://two.example/feed" : "https://one.example/feed");
        }
        QCOMPARE(copy.c.importOpml(output, false), "Imported 0 feeds in 5 folders (2 skipped)");
        QCOMPARE(copy.store.feeds(copy.local()).size(), 2);
        QCOMPARE(copy.store.folders(copy.local()).size(), 5);
    }
    void importOpmlNormalisesSkipsInvalidAndCoalescesSignals() {
        Env e;
        QVERIFY(e.addFeedWithArticles("https://known.example:443/feed#legacy", 0));
        const QString path = e.dir.path() + "/mixed.opml";
        QFile out(path); QVERIFY(out.open(QIODevice::WriteOnly));
        QByteArray xml = "<?xml version=\"1.0\"?><opml version=\"2.0\"><head><title>t</title></head><body><outline text=\"F\">";
        for (const char* url : {"feed://a.example/rss#new", "b.example/rss", "file:///etc/passwd", "javascript:alert(1)", "not a url",
                                "HTTPS://known.example/feed", "https://a.example:443/rss#other"})
            xml += QByteArray("<outline type=\"rss\" text=\"x\" xmlUrl=\"") + url + "\"/>";
        for (int i = 0; i < 50; ++i) xml += "<outline type=\"rss\" text=\"n\" xmlUrl=\"https://bulk.example/" + QByteArray::number(i) + "\"/>";
        out.write(xml + "</outline></body></opml>"); out.close();
        e.c.setViewMode(int(ViewFilter::All));                       // new feeds are empty: only All mode lists them
        QSignalSpy sidebarChanged(e.c.sidebar(), &SidebarModel::structureChanged);
        QSignalSpy accountsReset(e.c.accounts(), &QAbstractItemModel::modelReset);
        QCOMPARE(e.c.importOpml(path), "Imported 52 feeds in 1 folders (5 skipped)");
        QCOMPARE(sidebarChanged.count(), 1);                         // one rebuild for the whole import, not one per feed
        QCOMPARE(accountsReset.count(), 0);
        QStringList urls;
        for (const auto& f : e.store.feeds(e.local())) urls << f.url;
        QVERIFY(urls.contains("https://a.example/rss"));
        QVERIFY(urls.contains("https://b.example/rss"));
        for (const QString& u : urls) QVERIFY2(u.startsWith("https://"), qPrintable(u));
    }
    void legacyRootRedirectBlocksAnotherAlias() {
        Env e;
        FakeHttpServer server;
        const auto id = e.addFeedWithArticles(server.baseUrl() + "/original", 1);
        auto feed = *e.store.feed(id);
        feed.resolvedUrlHash = QCryptographicHash::hash(server.baseUrl().toUtf8(), QCryptographicHash::Sha256);
        e.store.updateFeedState(feed);
        QVERIFY(e.store.subscribed(e.local(), QUrl(server.baseUrl() + "/")));
        server.routeStatic("/other", 302, {}, {{"Location", "/"}});
        server.routeStatic("/", 200, "<rss><channel/></rss>");
        QSignalSpy failed(&e.c, &AppController::feedSubscriptionFailed);
        e.c.addFeed(server.baseUrl() + "/other");
        QTRY_COMPARE(failed.size(), 1);
        QVERIFY(failed.first().first().toString().contains("Already subscribed"));
        QCOMPARE(e.store.feeds(e.local()).size(), 1);
        QCOMPARE(e.store.articles({ViewKind::Feed, id}).size(), 1);
    }
    void opmlMatchesLegacyRootAddress() {
        Env e;
        const auto id = e.addFeedWithArticles("https://site.test", 1);
        QFile file(e.dir.filePath("roots.opml"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<opml><body><outline xmlUrl='https://site.test:443/#news'/>"
                   "<outline xmlUrl='https://site.test/?list=1'/></body></opml>");
        file.close();
        QCOMPARE(e.c.importOpml(file.fileName(), false), "Imported 1 feeds in 0 folders (1 skipped)");
        QCOMPARE(e.store.articles({ViewKind::Feed, id}).size(), 1);
        QVERIFY(e.store.subscribed(e.local(), QUrl("https://site.test/")));
    }
    void opmlIgnoresDefaultPortsButKeepsDistinctFeeds() {
        Env e;
        const auto id = e.addFeedWithArticles("http://site.test/feed?list=1", 1);
        QVERIFY(id);
        QFile file(e.dir.filePath("ports.opml"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<opml><body>"
                   "<outline xmlUrl='http://site.test:80/feed?list=1#other'/>"
                   "<outline xmlUrl='http://site.test:8080/feed?list=1'/>"
                   "<outline xmlUrl='http://site.test:80/feed?list=2'/>"
                   "<outline xmlUrl='https://site.test:443/feed?list=1'/>"
                   "</body></opml>");
        file.close();
        QCOMPARE(e.c.importOpml(file.fileName(), false), "Imported 3 feeds in 0 folders (1 skipped)");
        QCOMPARE(e.c.importOpml(file.fileName(), false), "Imported 0 feeds in 0 folders (4 skipped)");
        QCOMPARE(e.store.feeds(e.local()).size(), 4);
        QCOMPARE(e.store.articles({ViewKind::Feed, id}).size(), 1);
        for (const auto url : {"http://site.test:8080/feed?list=1", "http://site.test/feed?list=2", "https://site.test/feed?list=1"})
            QVERIFY(e.store.subscribed(e.local(), QUrl(url)));
    }
    void addFeedNormalisesAndRejects() {
        Env e;
        QCOMPARE(normalizeWebUrl("feed://example.com/rss").toString(), "https://example.com/rss");
        QCOMPARE(normalizeWebUrl("feed:https://example.com/rss2").toString(), "https://example.com/rss2");
        QCOMPARE(normalizeWebUrl("  example.com/rss3 ").toString(), "https://example.com/rss3");
        e.addFeedWithArticles("https://example.com/rss", 0);
        QSignalSpy failed(&e.c, &AppController::feedSubscriptionFailed);
        for (const auto* url : {"not a url", "javascript:alert(1)", "file:///etc/passwd", "https://",
                                "HTTPS://EXAMPLE.COM/rss", "feed://example.com/rss#fragment"}) {
            e.c.addFeed(url);
            QCOMPARE(failed.size(), 1);
            failed.clear();
        }
        QCOMPARE(e.store.feeds(e.local()).size(), 1);
    }
    void onlyStoreSelectedValidatedFeed() {
        Env e;
        FakeHttpServer server;
        server.routeStatic("/site", 200, "<link rel='alternate' type='application/rss+xml' href='/bad'>"
                                         "<link rel='alternate' type='application/atom+xml' href='/good'>");
        server.routeStatic("/bad", 200, "<link rel='alternate' type='application/rss+xml' href='/good'>");
        server.routeStatic("/good", 200, "<feed xmlns='http://www.w3.org/2005/Atom'><title>Site</title>"
                                         "<entry><title>First</title><id>one</id></entry></feed>", {{"ETag", "one"}});
        server.routeStatic("/alias", 302, {}, {{"Location", "/good"}});
        QSignalSpy choices(&e.c, &AppController::feedChoicesReady);
        QSignalSpy failed(&e.c, &AppController::feedSubscriptionFailed);
        QSignalSpy added(&e.c, &AppController::feedSubscribed);
        e.c.addFeed(server.baseUrl() + "/site");
        QTRY_COMPARE(choices.size(), 1);
        const auto links = choices.first().first().toList();
        QCOMPARE(links.size(), 2);
        QCOMPARE(server.requests.size(), 1);
        QVERIFY(e.store.feeds(e.local()).isEmpty());
        e.c.addFeed(links[0].toMap()["url"].toString(), {}, true);
        QTRY_COMPARE(failed.size(), 1);
        QVERIFY(e.store.feeds(e.local()).isEmpty());
        e.c.addFeed(links[1].toMap()["url"].toString(), " My title ", true);
        QTRY_COMPARE(added.size(), 1);
        QCOMPARE(server.requests.size(), 3);
        const auto feeds = e.store.feeds(e.local());
        QCOMPARE(feeds.size(), 1);
        QCOMPARE(feeds.first().url, server.baseUrl() + "/good");
        QCOMPARE(feeds.first().title, "My title");
        QCOMPARE(feeds.first().etag, "one");
        QCOMPARE(e.store.articles({ViewKind::Feed, feeds.first().id}).size(), 1);
        e.c.addFeed(server.baseUrl() + "/alias");
        QTRY_COMPARE(failed.size(), 2);
        QCOMPARE(e.store.feeds(e.local()).first().title, "My title");
        QCOMPARE(added.size(), 1);
    }
    // One step, in any account: the page's address leads to the feed's, which is what gets stored and sent.
    void youtubeChannelByItsPage() {
        Env e;
        FakeHttpServer youtube;
        const QString page = "https://www.youtube.com/@name", feed = "https://www.youtube.com/feeds/videos.xml?channel_id=UCaaaaaaaaaaaaaaaaaaaaaa";
        youtube.routeStatic("/@name", 200, "<link rel='alternate' type='application/rss+xml' title='RSS' href='" + feed.toLatin1() + "'>");
        youtube.routeStatic("/feeds/videos.xml", 200, "<feed xmlns='http://www.w3.org/2005/Atom'><title>Channel</title>"
                                                      "<entry><title>Video</title><id>one</id></entry></feed>");
        YouTubeAt network(youtube);
        FakeGReaderServer server;
        e.engine.setProviders(appProviders(e.store, network));
        AccountRecord a; a.kind = "freshrss"; a.name = "One"; a.authToken = server.validToken; a.endpoint = server.baseUrl();
        const auto remote = rill::AccountFixture::insert(e.store, a);
        AppController c{e.store, e.engine, e.settings, e.theme, nullptr, &network};
        QSignalSpy choices(&c, &AppController::feedChoicesReady);
        QSignalSpy failed(&c, &AppController::feedSubscriptionFailed);
        QSignalSpy added(&c, &AppController::feedSubscribed);
        for (const auto account : {e.local(), remote}) {
            added.clear();
            failed.clear();
            c.addFeed(page, {}, false, {}, account);
            QTRY_VERIFY(added.size() + failed.size() == 1);
            QVERIFY2(failed.isEmpty(), qPrintable(failed.value(0).value(0).toString()));
            QTRY_VERIFY(!e.engine.isSyncing());
            QCOMPARE(e.store.feeds(account).size(), 1);
            QCOMPARE(e.store.feeds(account).first().url, feed);
            // Any other address of the same channel is the same subscription.
            c.addFeed("https://m.youtube.com/channel/UCaaaaaaaaaaaaaaaaaaaaaa/videos", {}, false, {}, account);
            QTRY_COMPARE(failed.size(), 1);
            QVERIFY(failed.first().first().toString().startsWith("Already subscribed"));
            QCOMPARE(e.store.feeds(account).size(), 1);
        }
        QCOMPARE(e.store.feeds(e.local()).first().title, "Channel");
        QVERIFY(choices.isEmpty());

        // An import sends a server the feed as well.
        const QString other = QString(feed).replace("UCa", "UCb");
        youtube.routeStatic("/@other", 200, "<link rel='alternate' type='application/rss+xml' title='RSS' href='" + other.toLatin1() + "'>");
        QFile opml(e.dir.filePath("youtube.opml"));
        QVERIFY(opml.open(QIODevice::WriteOnly));
        opml.write("<opml><body><outline type='rss' text='Other' xmlUrl='https://www.youtube.com/@other'/>"
                   "<outline type='rss' text='Same' xmlUrl='" + other.toUtf8() + "'/></body></opml>");
        opml.close();
        QSignalSpy imported(&c, &AppController::opmlImportFinished);
        QVERIFY(c.previewOpmlImport(opml.fileName(), remote)["ok"].toBool());
        QVERIFY(c.startOpmlImport());
        QTRY_COMPARE(imported.size(), 1);
        QCOMPARE(server.subscriptions.size(), 2);
        QCOMPARE(server.subscriptions.last().url, other);
        const auto summary = imported.first().first().toMap();
        QCOMPARE(summary["added"].toInt(), 1);
        QCOMPARE(summary["duplicates"].toInt(), 1);
        // An address with the ID stands for the feed even while YouTube does not answer.
        youtube.routeStatic("/feeds/videos.xml", 503, {});
        const QString third = QString(feed).replace("UCa", "UCc");
        QVERIFY(opml.open(QIODevice::WriteOnly));
        opml.write("<opml><body><outline type='rss' text='Third' xmlUrl='https://www.youtube.com/channel/" + third.section('=', 1).toUtf8() + "'/></body></opml>");
        opml.close();
        QVERIFY(c.previewOpmlImport(opml.fileName(), remote)["ok"].toBool());
        QVERIFY(c.startOpmlImport());
        QTRY_COMPARE(imported.size(), 2);
        QCOMPARE(server.subscriptions.size(), 3);
        QCOMPARE(server.subscriptions.last().url, third);
    }
    void partialFeedCannotCreateSubscription() {
        Env e;
        FakeHttpServer server;
        const QByteArray rss("<rss><channel/></rss>");
        server.routeStatic("/partial", 206, rss, {{"ETag", "partial"}});
        server.routeStatic("/range", 200, rss, {{"Content-Range", "bytes 0-20/4096"}});
        QSignalSpy failed(&e.c, &AppController::feedSubscriptionFailed);
        for (const auto path : {"/partial", "/range"}) {
            e.c.addFeed(server.baseUrl() + path);
            QTRY_COMPARE(failed.size(), 1);
            QVERIFY(failed.takeFirst().first().toString().contains("partial"));
            QVERIFY(e.store.feeds(e.local()).isEmpty());
        }
        server.routeStatic("/partial", 200, rss, {{"ETag", "complete"}});
        e.c.addFeed(server.baseUrl() + "/partial");
        QTRY_COMPARE(e.store.feeds(e.local()).size(), 1);
        QCOMPARE(e.store.feeds(e.local()).first().etag, "complete");
    }
    void invalidFeedStructure_data() {
        QTest::addColumn<QByteArray>("body");
        QTest::newRow("metadata") << QByteArray("<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'><rdf:Description/></rdf:RDF>");
        QTest::newRow("empty-rss-item") << QByteArray("<rss><channel><item/></channel></rss>");
        QTest::newRow("empty-atom-entry") << QByteArray("<feed xmlns='http://www.w3.org/2005/Atom'><entry/></feed>");
        QTest::newRow("mixed-rss") << QByteArray("<rss><channel><item><title>A</title></item><item><title> </title></item></channel></rss>");
        QTest::newRow("empty-rdf-item") << QByteArray("<RDF><channel/><item/></RDF>");
        QTest::newRow("missing-channel") << QByteArray("<rss/>");
        QTest::newRow("missing-items") << QByteArray("{\"version\":\"https://jsonfeed.org/version/1.1\",\"title\":\"No items\"}");
        QTest::newRow("wrong-items") << QByteArray("{\"version\":\"https://jsonfeed.org/version/1\",\"items\":{}}");
        const QByteArray json = "{\"version\":\"https://jsonfeed.org/version/1.1\",\"title\":\"Test\",\"items\":[";
        QTest::newRow("null-item") << json + "null]}";
        QTest::newRow("empty-object") << json + "{}]}";
        QTest::newRow("blank-id") << json + "{\"id\":\" \",\"content_text\":\"Body\"}]}";
        QTest::newRow("bad-content") << json + "{\"id\":\"1\",\"content_html\":false}]}";
        QTest::newRow("malformed-with-title") << json + "{\"id\":\"1\",\"title\":\"Post\",\"content_text\":{}}]}";
        QTest::newRow("mixed-items") << json + "{\"id\":\"1\",\"title\":\"Good\"},42]}";
    }
    void invalidFeedStructure() {
        QFETCH(QByteArray, body);
        Env e;
        FakeHttpServer server;
        server.routeStatic("/bad", 200, body);
        QSignalSpy failed(&e.c, &AppController::feedSubscriptionFailed);
        QSignalSpy added(&e.c, &AppController::feedSubscribed);
        e.c.addFeed(server.baseUrl() + "/bad", {}, true);
        QTRY_COMPARE(failed.size() + added.size(), 1);
        QCOMPARE(failed.size(), 1);
        QVERIFY(e.store.feeds(e.local()).isEmpty());
        QVERIFY(e.store.articles({ViewKind::All}).isEmpty());
    }
    void duplicateAfterRedirectAndReopen() {
        QTemporaryDir dir;
        const auto path = dir.filePath("alias.db");
        FakeHttpServer server;
        server.routeStatic("/alias", 302, {}, {{"Location", "/feed"}});
        server.routeStatic("/other", 301, {}, {{"Location", "/feed"}});
        server.routeStatic("/feed", 200, "<rss><channel/></rss>", {{"ETag", "old"}, {"Last-Modified", "yesterday"}});
        {
            Env e(path);
            e.c.addFeed(server.baseUrl() + "/alias");
            QTRY_COMPARE(e.store.feeds(e.local()).size(), 1);
        }
        Env e(path);
        const auto url = server.baseUrl() + "/feed";
        QFile file(dir.filePath("import.opml"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<opml><body><outline text='Test' xmlUrl='" + url.toUtf8() + "#frag'/></body></opml>");
        file.close();
        QCOMPARE(e.c.importOpml(file.fileName(), false), "Imported 0 feeds in 0 folders (1 skipped)");
        QSignalSpy failed(&e.c, &AppController::feedSubscriptionFailed);
        QSignalSpy added(&e.c, &AppController::feedSubscribed);
        e.c.addFeed(url);
        QTRY_COMPARE(failed.size() + added.size(), 1);
        e.c.addFeed(server.baseUrl() + "/other");
        QTRY_COMPARE(failed.size() + added.size(), 2);
        QCOMPARE(failed.size(), 2);
        QCOMPARE(e.store.feeds(e.local()).size(), 1);
        auto feed = e.store.feeds(e.local()).first();
        QCOMPARE(feed.resolvedUrlHash.size(), 32);
        const auto remote = addRemoteAccounts(e.store);
        QVERIFY(!e.store.subscribed(remote.accA, QUrl(url)));
        feed.title = "Renamed";
        QVERIFY(e.store.updateFeed(feed));
        QVERIFY(e.store.subscribed(e.local(), QUrl(url)));
        QCOMPARE(e.store.feed(feed.id)->etag, "old");
        QCOMPARE(e.store.feed(feed.id)->lastModified, "yesterday");
        feed.url = server.baseUrl() + "/new";
        QVERIFY(e.store.updateFeed(feed));
        QVERIFY(!e.store.subscribed(e.local(), QUrl(url)));
        QVERIFY(e.store.feed(feed.id)->etag.isEmpty());
        QVERIFY(e.store.feed(feed.id)->lastModified.isEmpty());
        QCOMPARE(e.c.importOpml(file.fileName(), false), "Imported 1 feeds in 0 folders (0 skipped)");
    }
    void jsonRefreshSkipsBadItemsWithoutLosingGoodOnes() {
        Env e;
        FakeHttpServer server;
        QNetworkAccessManager nam;
        e.engine.setSourceFactory([&](const AccountRecord&, QObject* parent) { return new LocalSource(&nam, parent); });
        const auto id = e.addFeedWithArticles(server.baseUrl() + "/json", 0);
        const QByteArray start = "{\"version\":\"https://jsonfeed.org/version/1.1\",\"title\":\"News\",\"items\":[";
        server.routeStatic("/json", 200, start + "null,{\"id\":\"a\",\"title\":\"First\"},{\"id\":\"\"},"
                                                "{\"id\":42,\"title\":null,\"content_text\":\"Second\"}]}");
        e.engine.refreshFeed(id);
        QTRY_VERIFY(!e.engine.isSyncing());
        QVERIFY(e.store.feed(id)->lastError.isEmpty());
        QCOMPARE(e.store.articles({ViewKind::Feed, id}).size(), 2);
        server.routeStatic("/json", 200, start + "{\"id\":\"42\",\"content_text\":\"Second\"}]}");
        e.engine.refreshFeed(id);
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(e.store.articles({ViewKind::Feed, id}).size(), 2);
        server.routeStatic("/json", 200, start + "null]}", {{"ETag", "bad"}});
        e.engine.refreshFeed(id);
        QTRY_VERIFY(!e.engine.isSyncing());
        QVERIFY(!e.store.feed(id)->lastError.isEmpty());
        QVERIFY(e.store.feed(id)->etag.isEmpty());
        QCOMPARE(e.store.articles({ViewKind::Feed, id}).size(), 2);
    }
    void redirectsUseValidatorsOnlyAtKnownDestination() {
        Env e;
        FakeHttpServer server;
        QNetworkAccessManager nam;
        e.engine.setSourceFactory([&](const AccountRecord&, QObject* parent) { return new LocalSource(&nam, parent); });
        const QHash<QString, QString> headers{{"ETag", "\"1\""}, {"Last-Modified", "Tue, 02 Sep 2025 00:00:00 GMT"}};
        server.routeStatic("/stable", 302, {}, {{"Location", "/hop"}});
        server.routeStatic("/hop", 301, {}, {{"Location", "feed"}});
        server.route("/feed", [headers](const auto& req) {
            if (req.headers.contains("if-none-match")) return FakeHttpServer::Response{304, {}, {}};
            return FakeHttpServer::Response{200, "<rss><channel><item><guid>first</guid></item></channel></rss>", headers};
        });
        e.c.addFeed(server.baseUrl() + "/stable");
        QTRY_COMPARE(e.store.feeds(e.local()).size(), 1);
        const auto id = e.store.feeds(e.local()).first().id;
        for (int i = 0; i < 2; ++i) {
            server.requests.clear();
            e.engine.refreshFeed(id);
            QTRY_VERIFY(!e.engine.isSyncing());
            QCOMPARE(server.requests.size(), 3);
            for (int hop = 0; hop < 2; ++hop) {
                QVERIFY(!server.requests[hop].headers.contains("if-none-match"));
                QVERIFY(!server.requests[hop].headers.contains("if-modified-since"));
            }
            QCOMPARE(server.requests.last().headers.value("if-none-match"), headers.value("ETag"));
            QCOMPARE(server.requests.last().headers.value("if-modified-since"), headers.value("Last-Modified"));
            QVERIFY(e.store.feed(id)->lastError.isEmpty());
            QCOMPARE(e.store.articles({ViewKind::Feed, id}).size(), 1);
        }
        // Even a previously known destination can itself start redirecting.
        server.routeStatic("/feed", 302, {}, {{"Location", "/new"}});
        server.routeStatic("/new", 200, "<rss><channel><item><guid>second</guid></item></channel></rss>", headers);
        e.engine.refreshFeed(id);
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(server.requests.last().path, "/new");
        QVERIFY(!server.requests.last().headers.contains("if-none-match"));
        QVERIFY(!server.requests.last().headers.contains("if-modified-since"));
        QCOMPARE(e.store.articles({ViewKind::Feed, id}).size(), 2);
    }
    void redirectRefreshAndExport() {
        Env e;
        FakeHttpServer server;
        QNetworkAccessManager nam;
        e.engine.setSourceFactory([&](const AccountRecord&, QObject* parent) { return new LocalSource(&nam, parent); });
        const auto url = server.baseUrl() + "/stable";
        server.routeStatic("/stable", 302, {}, {{"Location", "/one/rss"}});
        const QHash<QString, QString> headers{{"ETag", "\"1\""}, {"Last-Modified", "Tue, 02 Sep 2025 00:00:00 GMT"}};
        server.routeStatic("/one/rss", 200, "<rss><channel><item><guid>one</guid><link>story</link></item></channel></rss>", headers);
        e.c.addFeed(url + "#part", {}, true);
        QTRY_COMPARE(e.store.feeds(e.local()).size(), 1);
        const auto feed = e.store.feeds(e.local()).first();
        QCOMPARE(e.store.articles({ViewKind::Feed, feed.id}).first().url, server.baseUrl() + "/one/story");
        server.routeStatic("/one/rss", 404, {});
        server.routeStatic("/stable", 302, {}, {{"Location", "/two/rss"}});
        const auto conditional = [headers](const FakeHttpServer::Request& req) {
            if (req.headers.contains("if-none-match") || req.headers.contains("if-modified-since"))
                return FakeHttpServer::Response{304, {}, {}};
            return FakeHttpServer::Response{200, "<rss><channel><item><guid>" + req.path.toUtf8() + "</guid></item></channel></rss>", headers};
        };
        server.route("/two/rss", conditional);
        e.engine.refreshFeed(feed.id);
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(e.store.feed(feed.id)->lastError, QString());
        QCOMPARE(e.store.articles({ViewKind::Feed, feed.id}).size(), 2);
        QCOMPARE(feed.etag, headers.value("ETag"));
        QCOMPARE(feed.lastModified, headers.value("Last-Modified"));
        QVERIFY(!e.store.subscribed(e.local(), QUrl(server.baseUrl() + "/one/rss")));
        QVERIFY(e.store.subscribed(e.local(), QUrl(server.baseUrl() + "/two/rss")));
        server.route("/stable", conditional);
        e.engine.refreshFeed(feed.id);
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(e.store.articles({ViewKind::Feed, feed.id}).size(), 3);
        QVERIFY(!e.store.subscribed(e.local(), QUrl(server.baseUrl() + "/two/rss")));
        QCOMPARE(e.store.feed(feed.id)->etag, headers.value("ETag"));
        QCOMPARE(feed.url, url);
        QFile out(e.dir.filePath("export.opml"));
        QCOMPARE(e.c.exportOpml(out.fileName()), "Exported 1 feeds");
        QVERIFY(out.open(QIODevice::ReadOnly));
        QVERIFY(out.readAll().contains(url.toUtf8()));
    }
    void redirectBecomesDirectWithSameValidator_data() {
        QTest::addColumn<QString>("header");
        QTest::addColumn<QString>("value");
        QTest::newRow("etag-only") << QString("ETag") << QString("\"1\"");
        QTest::newRow("last-modified-only") << QString("Last-Modified") << QString("Tue, 02 Sep 2025 00:00:00 GMT");
    }
    void redirectBecomesDirectWithSameValidator() {
        QFETCH(QString, header);
        QFETCH(QString, value);
        Env e;
        FakeHttpServer server;
        QNetworkAccessManager nam;
        e.engine.setSourceFactory([&](const AccountRecord&, QObject* parent) { return new LocalSource(&nam, parent); });
        const QHash<QString, QString> headers{{header, value}};
        server.routeStatic("/stable", 302, {}, {{"Location", "/temporary"}});
        server.routeStatic("/temporary", 200, "<rss><channel><item><guid>old</guid></item></channel></rss>", headers);
        e.c.addFeed(server.baseUrl() + "/stable");
        QTRY_COMPARE(e.store.feeds(e.local()).size(), 1);
        const auto id = e.store.feeds(e.local()).first().id;
        server.route("/stable", [headers](const FakeHttpServer::Request& req) {
            if (req.headers.contains("if-none-match") || req.headers.contains("if-modified-since"))
                return FakeHttpServer::Response{304, {}, {}};
            return FakeHttpServer::Response{200, "<rss><channel><item><guid>new</guid></item></channel></rss>", headers};
        });
        e.engine.refreshFeed(id);
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(e.store.articles({ViewKind::Feed, id}).size(), 2);

        // Only the next request can use the validator from the direct response.
        e.engine.refreshFeed(id);
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(server.requests.size(), 4);
        const auto conditional = header == "ETag" ? "if-none-match" : "if-modified-since";
        QCOMPARE(server.requests.last().headers.value(conditional), value);
        QCOMPARE(e.store.articles({ViewKind::Feed, id}).size(), 2);
    }
    void failedRefreshPreservesLastSuccessfulAlias() {
        Env e;
        FakeHttpServer server;
        QNetworkAccessManager nam;
        e.engine.setSourceFactory([&](const AccountRecord&, QObject* parent) { return new LocalSource(&nam, parent); });
        const auto id = e.addFeedWithArticles(server.baseUrl() + "/alias", 0);
        QVERIFY(id);
        server.routeStatic("/alias", 302, {}, {{"Location", "/feed"}});
        server.routeStatic("/feed", 200, "<rss><channel/></rss>");
        e.engine.refreshFeed(id);
        QTRY_VERIFY(!e.engine.isSyncing());
        QVERIFY(e.store.feed(id)->lastError.isEmpty());

        server.routeStatic("/alias", 302, {}, {{"Location", "/unavailable"}});
        server.routeStatic("/unavailable", 500, {});
        e.engine.refreshFeed(id);
        QTRY_VERIFY(!e.engine.isSyncing());
        QVERIFY(!e.store.feed(id)->lastError.isEmpty());
        QVERIFY(!e.store.subscribed(e.local(), QUrl(server.baseUrl() + "/unavailable")));
        QSignalSpy failed(&e.c, &AppController::feedSubscriptionFailed);
        QSignalSpy added(&e.c, &AppController::feedSubscribed);
        e.c.addFeed(server.baseUrl() + "/feed");
        QTRY_COMPARE(failed.size() + added.size(), 1);
        QCOMPARE(failed.size(), 1);
        QCOMPARE(e.store.feeds(e.local()).size(), 1);
    }
    void importWhileRedirecting() {
        Env e;
        FakeHttpServer server;
        const auto url = server.baseUrl() + "/stable";
        QFile file(e.dir.filePath("import.opml"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<opml><body><outline text='Imported' xmlUrl='" + url.toUtf8() + "'/></body></opml>");
        file.close();
        server.routeStatic("/stable", 302, {}, {{"Location", "/destination"}});
        server.route("/destination", [&](const auto&) {
            e.c.importOpml(file.fileName(), false);
            return FakeHttpServer::Response{200, "<rss><channel/></rss>", {}};
        });
        QSignalSpy failed(&e.c, &AppController::feedSubscriptionFailed);
        QSignalSpy added(&e.c, &AppController::feedSubscribed);
        e.c.addFeed(url);
        QTRY_COMPARE(failed.size() + added.size(), 1);
        QCOMPARE(e.store.feeds(e.local()).size(), 1);
        QCOMPARE(e.store.feeds(e.local()).first().title, "Imported");
        QCOMPARE(failed.size(), 1);
    }
    void failedSubscriptionRollsBack_data() {
        QTest::addColumn<QString>("statement");
        QTest::addColumn<QString>("trigger");
        QTest::newRow("validators") << QString("INSERT ON feeds WHEN NEW.etag IS NOT NULL") << QString("SELECT RAISE(FAIL, 'state failed');");
        const QString second = "INSERT ON articles WHEN NEW.guid='two'";
        QTest::newRow("article") << second << QString("SELECT RAISE(FAIL, 'article failed');");
        QTest::newRow("commit") << second << QString("INSERT INTO deferred_check VALUES (-1);");
    }
    void failedSubscriptionRollsBack() {
        QFETCH(QString, statement);
        QFETCH(QString, trigger);
        QTemporaryDir dir;
        const auto path = dir.filePath("test.db");
        Env e(path);
        QSqlDatabase db;
        for (const auto& name : QSqlDatabase::connectionNames())
            if (QSqlDatabase::database(name).databaseName() == path) db = QSqlDatabase::database(name);
        QVERIFY(db.isOpen());
        QSqlQuery sql(db);
        QVERIFY(sql.exec("CREATE TABLE deferred_check(id INTEGER REFERENCES feeds(id) DEFERRABLE INITIALLY DEFERRED)"));
        QVERIFY(sql.exec("CREATE TRIGGER reject_write BEFORE " + statement + " BEGIN " + trigger + " END"));
        FakeHttpServer server;
        server.routeStatic("/feed", 200, "<rss><channel><item><guid>one</guid></item><item><guid>two</guid></item></channel></rss>",
                           {{"ETag", "v1"}, {"Last-Modified", "yesterday"}});
        QSignalSpy failed(&e.c, &AppController::feedSubscriptionFailed);
        QSignalSpy added(&e.c, &AppController::feedSubscribed);
        QSignalSpy changed(&e.store, &Store::feedsChanged);
        QSignalSpy articles(&e.store, &Store::articlesChanged);
        e.c.addFeed(server.baseUrl() + "/feed");
        QTRY_COMPARE(failed.size() + added.size(), 1);
        QCOMPARE(failed.size(), 1);
        QCOMPARE(changed.size(), 0);
        QCOMPARE(articles.size(), 0);
        QVERIFY(e.store.feeds(e.local()).isEmpty());
        QVERIFY(sql.exec("DROP TRIGGER reject_write"));
        Store reopened;
        QVERIFY(reopened.open(path));
        QVERIFY(reopened.feeds(e.local()).isEmpty());
        e.c.addFeed(server.baseUrl() + "/feed");
        QTRY_COMPARE(added.size(), 1);
        QCOMPARE(changed.size(), 1);
        QCOMPARE(articles.size(), 1);
        const auto feeds = reopened.feeds(e.local());
        QCOMPARE(feeds.size(), 1);
        QCOMPARE(feeds.first().etag, "v1");
        QCOMPARE(feeds.first().lastModified, "yesterday");
        QCOMPARE(reopened.articles({ViewKind::Feed, feeds.first().id}).size(), 2);
    }
    void freshRssFeedsAreNotEditable() {
        Env e;
        const qint64 localFeed = e.addFeedWithArticles("https://x/feed", 1);
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR feed"; const qint64 frFeed = e.store.upsertFeed(f);
        QVERIFY(e.c.feedDetails(localFeed).value("editable").toBool());
        QCOMPARE(e.c.feedDetails(frFeed).value("editable"), QVariant(false));
        QSignalSpy toast(&e.c, &AppController::toast);
        QVERIFY(!e.c.renameFeed(frFeed, "Mine"));
        QVERIFY(!e.c.removeFeed(frFeed, e.c.removalCounts(frFeed)));
        e.c.openFeedMenuAction(frFeed, "remove");
        e.c.openFeedMenuAction(frFeed, "rename:Mine");
        QCOMPARE(e.store.feed(frFeed)->title, "FR feed");
        QCOMPARE(toast.count(), 4);
        QSignalSpy removal(&e.c, &AppController::feedRemovalRequested);
        e.c.openFeedMenuAction(localFeed, "remove");
        QCOMPARE(removal.count(), 1);
        QVERIFY(e.store.feed(localFeed));
        QVERIFY(e.c.renameFeed(localFeed, "Local feed"));
        QCOMPARE(e.store.feed(localFeed)->title, "Local feed");
    }
    void openInBrowserOnlyOpensWebAndMailLinks() {
        Env e;
        UrlCatcher catcher;
        const QStringList schemes = {"http", "https", "mailto", "file", "javascript", "smb", "ftp"};
        for (const QString& scheme : schemes) QDesktopServices::setUrlHandler(scheme, &catcher, "open");
        QSignalSpy toast(&e.c, &AppController::toast);
        for (const char* bad : {"file:///usr/bin/xterm", "javascript:alert(1)", "smb://evil/share", "ftp://x/y", "https://", "mailto:"})
            e.c.openInBrowser(QString::fromLatin1(bad), false);
        QCOMPARE(catcher.urls.size(), 0);
        QCOMPARE(toast.count(), 6);
        QCOMPARE(toast[0][0].toString(), "Unsupported link");
        e.c.openInBrowser("https://example.com/a", false);
        e.c.openInBrowser("HTTP://Example.com/b", false);
        e.c.openInBrowser("mailto:me@example.com", false);
        for (const QString& scheme : schemes) QDesktopServices::unsetUrlHandler(scheme);
        QCOMPARE(catcher.urls.size(), 3);
        QCOMPARE(catcher.urls[0], QUrl("https://example.com/a"));
        QCOMPARE(catcher.urls[2].scheme(), "mailto");
        QCOMPARE(toast.count(), 6);
    }
    void mailtoLinksLoseAttachments() {
        // attach=/attachment= in a feed's mailto: link could make the mail client attach a local file.
        Env e;
        UrlCatcher catcher;
        QDesktopServices::setUrlHandler("mailto", &catcher, "open");
        e.c.openInBrowser("mailto:me@example.com?subject=Hi%20there&ATTACH=/home/u/.ssh/id_rsa&attachment=file:///etc/passwd&cc=x@y.z&body=a%26b#frag", false);
        QDesktopServices::unsetUrlHandler("mailto");
        QCOMPARE(catcher.urls.size(), 1);
        const QUrl sent = catcher.urls[0];
        QCOMPARE(sent.path(), "me@example.com");
        const QUrlQuery q(sent);
        QCOMPARE(q.queryItemValue("subject", QUrl::FullyDecoded), "Hi there");
        QCOMPARE(q.queryItemValue("cc"), "x@y.z");
        QCOMPARE(q.queryItemValue("body", QUrl::FullyDecoded), "a&b");
        QVERIFY(!sent.query().contains("attach", Qt::CaseInsensitive));
        QVERIFY(!sent.hasFragment());
    }
    void addRenameRemoveFeed() {
        Env e;
        FakeHttpServer server;
        server.routeStatic("/feed", 200, "<rss><channel/></rss>");
        const auto url = server.baseUrl() + "/feed";
        e.c.addFeed("feed:" + url);
        QTRY_COMPARE(e.store.feeds(e.local()).size(), 1);
        QSignalSpy failed(&e.c, &AppController::feedSubscriptionFailed);
        e.c.addFeed(url);
        QCOMPARE(failed.size(), 1);
        const qint64 id = e.store.feeds(e.local())[0].id;
        QCOMPARE(e.c.feedDetails(id).value("title").toString(), QString());
        QVERIFY(e.c.renameFeed(id, "Renamed"));
        QCOMPARE(e.c.feedDetails(id).value("title").toString(), "Renamed");
        e.c.openFeedMenuAction(id, "reading:website");
        QVERIFY(e.c.feedDetails(id).value("readingMode").toString() == "website");
        QVERIFY(e.c.removeFeed(id, e.c.removalCounts(id)));
        QVERIFY(e.store.feeds(e.local()).isEmpty());
        QVERIFY(!e.c.removeFeed(id, e.c.removalCounts(id)));
    }
    void remoteReadingPreferenceStaysLocal() {
        Env e;
        const auto fx = addRemoteAccounts(e.store);
        auto remote = *e.store.feed(fx.feedA);
        QVERIFY(!e.c.feedDetails(remote.id).value("editable").toBool());
        e.c.openFeedMenuAction(remote.id, "reading:website");
        remote.title = "Updated remotely";
        QCOMPARE(e.store.upsertFeed(remote), remote.id);
        QCOMPARE(e.store.feed(remote.id)->readingMode, ReadingMode::Website);
        QCOMPARE(e.store.feed(fx.feedB)->readingMode, ReadingMode::Feed);
        QVERIFY(!e.c.feedDetails(remote.id).value("editable").toBool());
    }
    void legacyForeignFolderDoesNotPreventEditingFeed() {
        QTemporaryDir dir;
        const auto path = dir.filePath("legacy.db");
        Env e(path);
        const auto fx = addRemoteAccounts(e.store);
        FolderRecord folder; folder.accountId = fx.accA; folder.title = "Other";
        const auto foreign = e.store.upsertFolder(folder);
        const auto feed = e.addFeedWithArticles("https://local/feed", 1);
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "legacy");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec(QString("UPDATE feeds SET folder_id=%1 WHERE id=%2").arg(foreign).arg(feed)));
            QVERIFY(e.c.renameFeed(feed, "Renamed"));
            QCOMPARE(e.store.feed(feed)->title, "Renamed");
            QVERIFY(!e.store.feed(feed)->folderId);
            e.c.openFeedMenuAction(feed, "reading:website");
            QVERIFY(e.store.feed(feed)->readingMode == ReadingMode::Website);
            QVERIFY(q.exec("CREATE TRIGGER reject_update BEFORE UPDATE ON feeds BEGIN SELECT RAISE(ABORT,'stop'); END"));
            QVERIFY(!e.c.renameFeed(feed, "Failed"));
            QCOMPARE(e.store.feed(feed)->title, "Renamed");
        }
        QSqlDatabase::removeDatabase("legacy");
    }
    void partialCapabilitiesGateLocalWritesAndQueue() {
        Env e;
        const auto fx = addRemoteAccounts(e.store);
        e.engine.setSourceFactory([&](const AccountRecord& a, QObject* parent) -> Source* {
            if (a.kind != "freshrss") return nullptr;
            auto* src = new FakeSource(parent);
            src->caps.syncRead = a.id == fx.accA;
            src->caps.syncStar = a.id == fx.accB;
            return src;
        });
        const auto a = e.store.articles({ViewKind::Feed, fx.feedA}).first().id;
        const auto b = e.store.articles({ViewKind::Feed, fx.feedB}).first().id;
        e.c.setStarred(a, true); e.c.setRead(b, true);
        QVERIFY(!e.store.article(a)->isStarred && !e.store.article(b)->isRead);
        e.c.setStarred(b, true);
        QVERIFY(e.store.article(b)->isStarred);
        QVERIFY(!e.c.articleDetails(a).value("canStar").toBool());
        QVERIFY(!e.c.accountDetails(fx.accB).value("canMarkRead").toBool());
        e.c.articles()->setSearchQuery("rust");
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::All), 0), 1);
        QVERIFY(e.c.hasReadOnlyUnread());
        e.c.articles()->setSearchQuery("rust A");
        QVERIFY(!e.c.hasReadOnlyUnread());
        e.c.articles()->setSearchQuery({});
        e.store.setAccountMarkReadOnScroll(fx.accB, true); // persisted before a capability change
        e.c.noteVisibleRows(0, 5);
        e.c.markScrolledRows(5);
        QVERIFY(!e.store.article(b)->isRead);
        QCOMPARE(e.c.prepareMarkAllRead(), 3);
        QCOMPARE(e.c.confirmMarkAllRead(), 3);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), fx.feedB), 0);
        QVERIFY(e.store.article(a)->isRead && !e.store.article(b)->isRead);
        QCOMPARE(e.store.pendingActions(fx.accB).size(), 1);
        QCOMPARE(e.store.pendingActions(fx.accA).size(), 3);
        e.engine.refreshAll(true);
        QVERIFY(e.store.article(b)->isStarred && !e.store.article(b)->isRead);
    }
    void actionDuringSubscriptionEditCountsAfterFailedDrain() {
        Env e;
        const auto fx = addRemoteAccounts(e.store);
        auto feed = *e.store.feed(fx.feedA); feed.remoteId = "stream";
        QVERIFY(e.store.updateFeed(feed));
        Callback<Unit> reply;
        bool offline = true;
        e.engine.setSourceFactory([&](const AccountRecord&, QObject* parent) {
            auto* src = new FakeSource(parent);
            src->caps.subscriptionChanges.insert(SubscriptionChange::Kind::RenameFeed);
            src->onChange = [&](const SubscriptionChange&, Callback<Unit> done) { reply = std::move(done); };
            if (offline) { src->failActions.insert("star"); src->failureMessage = "network: offline"; }
            return src;
        });
        SubscriptionChange change{SubscriptionChange::Kind::RenameFeed};
        change.accountId = fx.accA; change.feedId = fx.feedA; change.title = "New";
        e.engine.applySubscriptionChange(change, [](Result<Unit> r) { QVERIFY(r.ok); });
        QVERIFY(reply);
        e.c.setStarred(e.store.articles({ViewKind::Feed, fx.feedA}).first().id, true);
        e.engine.refreshAccount(fx.accA);
        QCOMPARE(e.c.pendingCount(), 0);
        reply(Result<Unit>::success({}));
        QCOMPARE(e.c.pendingCount(), 1);
        offline = false;
        e.engine.refreshAccount(fx.accA);
        QCOMPARE(e.c.pendingCount(), 0);
    }
    void providerWithoutStreamEditsQueuesExplicitReads() {
        Env e;
        AccountRecord a; a.kind = "fake"; a.name = "Fake"; a.id = rill::AccountFixture::insert(e.store, a);
        FeedRecord f; f.accountId = a.id; f.url = "https://fake/rss"; f.id = e.store.upsertFeed(f);
        ParsedItem item; item.guid = item.title = "item";
        e.store.upsertArticles(f.id, {item}, 1);
        const auto id = e.store.articles({ViewKind::Feed, f.id}).first().id;
        e.engine.setSourceFactory([](const AccountRecord& account, QObject* parent) -> Source* {
            if (account.kind != "fake") return nullptr;
            auto* src = new FakeSource(parent);
            src->caps.markAllRead = false;
            return src;
        });
        e.c.setStarred(id, true);
        QCOMPARE(e.store.pendingActions(a.id).size(), 1);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), f.id), 1);
        const auto pending = e.store.pendingActions(a.id);
        QCOMPARE(pending.size(), 2);
        QCOMPARE(pending.last().action, "read");
        QCOMPARE(pending.last().articleId.value_or(0), id);
    }
    void readStarQueueOnlyForRemoteAccounts() {
        Env e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 1);
        const qint64 id = e.store.articles({ViewKind::Feed, feed})[0].id;
        e.c.setRead(id, true); e.c.setStarred(id, true);
        QVERIFY(e.store.article(id)->isRead); QVERIFY(e.store.article(id)->isStarred);
        QCOMPARE(e.store.pendingActionCount(), 0);
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR"; const qint64 frFeed = e.store.upsertFeed(f);
        ParsedItem it; it.guid = "g"; it.title = "g"; e.store.upsertArticles(frFeed, {it}, 1);
        const qint64 remote = e.store.articles({ViewKind::Feed, frFeed})[0].id;
        e.c.setRead(remote, true); e.c.setStarred(remote, true);
        QCOMPARE(e.store.pendingActionCount(), 2);
        QCOMPARE(e.c.pendingCount(), 0);                             // queued, but no sync has had a go at them yet
    }
    void pendingCountShowsOnlyActionsThatSurvivedASync() {
        Env e;
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR"; const qint64 frFeed = e.store.upsertFeed(f);
        ParsedItem a; a.guid = "a"; a.title = "a"; ParsedItem b; b.guid = "b"; b.title = "b";
        e.store.upsertArticles(frFeed, {a, b}, 1);
        const auto arts = e.store.articles({ViewKind::Feed, frFeed});
        bool failPushes = true;
        e.engine.setSourceFactory([&](const AccountRecord& acc, QObject* parent) -> Source* {
            if (acc.kind != "freshrss") return nullptr;
            auto* src = new FakeSource(parent);
            if (failPushes) src->failActions = {"read", "star"};
            return src;
        });
        QSignalSpy done(&e.engine, &SyncEngine::finished);
        e.c.setRead(arts[0].id, true);
        QCOMPARE(e.c.pendingCount(), 0);
        e.engine.refreshAll(true);                                   // the push fails: the action outlived a cycle
        QTRY_COMPARE(done.count(), 1);
        QCOMPARE(e.c.pendingCount(), 1);
        e.c.setStarred(arts[1].id, true);                            // newer than that cycle: not counted yet
        QCOMPARE(e.store.pendingActionCount(), 2);
        QCOMPARE(e.c.pendingCount(), 1);
        e.engine.refreshAll(true);
        QTRY_COMPARE(done.count(), 2);
        QCOMPARE(e.c.pendingCount(), 2);
        e.c.setRead(arts[0].id, false);                              // coalesces the queued "read" away
        QCOMPARE(e.c.pendingCount(), 1);
        failPushes = false;
        e.engine.refreshAll(true);
        QTRY_COMPARE(done.count(), 3);
        QCOMPARE(e.store.pendingActionCount(), 0);
        QCOMPARE(e.c.pendingCount(), 0);
    }
    void retryUpdatesPendingCountFromBatchRemovals() {
        Env e;
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.id = rill::AccountFixture::insert(e.store, a);
        FeedRecord f; f.accountId = a.id; f.title = "F"; f.url = "https://example.test/items";
        f.id = e.store.upsertFeed(f);
        QVERIFY(e.store.beginBulk());
        for (int i = 1; i <= 1000; ++i) {
            ArticleRecord item; item.feedId = f.id; item.title = item.guid = item.remoteId = QString::number(i);
            QVERIFY(e.store.insertRemoteArticle(item));
        }
        QVERIFY(e.store.endBulk());
        struct BatchSource : FakeSource {
            using FakeSource::FakeSource;
            bool offline = true;
            int readBatchSize() const override { return 100; }
            void pushReadBatch(const QStringList&, Callback<Unit> done) override {
                done(offline ? Result<Unit>::failure("network: offline") : Result<Unit>::success({}));
            }
        };
        bool offline = true;
        e.engine.setSourceFactory([&](const AccountRecord& account, QObject* parent) -> Source* {
            if (account.id != a.id) return nullptr;
            auto* src = new BatchSource(parent);
            src->offline = offline;
            return src;
        });
        e.c.selectView(int(ViewKind::Feed), f.id);
        QCOMPARE(e.c.prepareMarkAllRead(), 1000);
        QCOMPARE(e.c.confirmMarkAllRead(), 1000);
        e.engine.refreshAll(true);
        QCOMPARE(e.c.pendingCount(), 1000);
        offline = false;
        QSignalSpy changes(&e.store, &Store::pendingActionsChanged);
        QList<int> counts;
        connect(&e.c, &AppController::pendingCountChanged, this, [&] { counts << e.c.pendingCount(); });
        e.engine.refreshAll(true);
        QCOMPARE(counts, QList<int>({900,800,700,600,500,400,300,200,100,0}));
        QCOMPARE(changes.size(), 10);
        for (const auto& change : changes) {
            // Each committed deletion identifies only the affected rows, so the
            // footer can update without reloading the remaining queue.
            QCOMPARE(change.size(), 1);
            QCOMPARE(change.first().value<QList<qint64>>().size(), 100);
        }
    }
    void pendingCountFollowsCascades() {
        Env e;
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR"; const qint64 frFeed = e.store.upsertFeed(f);
        ParsedItem it; it.guid = "g"; it.title = "g"; e.store.upsertArticles(frFeed, {it}, 1);
        e.engine.setSourceFactory([](const AccountRecord& acc, QObject* parent) -> Source* {
            if (acc.kind != "freshrss") return nullptr;
            auto* src = new FakeSource(parent); src->failActions = {"read"}; return src;
        });
        QSignalSpy done(&e.engine, &SyncEngine::finished);
        e.c.setRead(e.store.articles({ViewKind::Feed, frFeed})[0].id, true);
        e.engine.refreshAll(true);
        QTRY_COMPARE(done.count(), 1);
        QCOMPARE(e.c.pendingCount(), 1);
        QSignalSpy changed(&e.c, &AppController::pendingCountChanged);
        QVERIFY(e.c.removeAccount(acc));                             // the store cascades the queued action away
        QCOMPARE(e.c.pendingCount(), 0);
        QCOMPARE(changed.count(), 1);
    }
    // The button of Mark all as read is there only while the open view has something that it could mark.
    void canMarkAllReadFollowsTheView() {
        Env e;
        const auto fx = addRemoteAccounts(e.store);
        e.engine.setSourceFactory([&](const AccountRecord& a, QObject* parent) -> Source* {
            if (a.kind != "freshrss") return nullptr;
            auto* src = new FakeSource(parent);
            src->caps.syncRead = a.id == fx.accA;
            return src;
        });
        QSignalSpy changed(&e.c, &AppController::canMarkAllReadChanged);
        QTRY_VERIFY(e.c.canMarkAllRead());
        e.c.selectView(int(ViewKind::Feed), fx.feedB);                  // read-only
        QTRY_VERIFY(!e.c.canMarkAllRead());
        e.c.selectView(int(ViewKind::Feed), fx.feedA);
        QTRY_VERIFY(e.c.canMarkAllRead());
        e.c.articles()->setSearchQuery("nothing has these words");
        QTRY_VERIFY(!e.c.canMarkAllRead());
        e.c.articles()->setSearchQuery({});
        QTRY_VERIFY(e.c.canMarkAllRead());
        e.c.setAccountFilter(fx.accB);
        QTRY_VERIFY(!e.c.canMarkAllRead());
        e.c.setAccountFilter(0);
        QTRY_VERIFY(e.c.canMarkAllRead());
        e.c.setViewMode(int(ViewFilter::Starred));
        QTRY_VERIFY(!e.c.canMarkAllRead());
        e.c.setViewMode(int(ViewFilter::All));
        QTRY_VERIFY(e.c.canMarkAllRead());
        changed.clear();
        QCOMPARE(e.c.prepareMarkAllRead(), 3);
        QCOMPARE(e.c.confirmMarkAllRead(), 3);
        QTRY_VERIFY(!e.c.canMarkAllRead());
        QCOMPARE(e.c.undoMarkRead(), 3);
        QTRY_VERIFY(e.c.canMarkAllRead());
        QCOMPARE(changed.count(), 2);
    }
    void confirmedReadsQueueOnlyTheSnapshot() {
        Env e;
        const auto fx = addRemoteAccounts(e.store);
        e.c.selectView(int(ViewKind::Feed), fx.feedA);
        QCOMPARE(e.c.prepareMarkAllRead(), 3);
        ParsedItem late; late.guid = "late"; late.title = "Arrived while confirming";
        e.store.upsertArticles(fx.feedA, {late}, 1);
        e.c.selectView(int(ViewKind::Feed), fx.feedB);
        QCOMPARE(e.c.confirmMarkAllRead(), 3);
        QCOMPARE(e.c.confirmMarkAllRead(), 0);
        const auto pending = e.store.pendingActions(fx.accA);
        QCOMPARE(pending.size(), 3);
        for (const auto& action : pending) {
            QCOMPARE(action.action, "read");
            QVERIFY(action.articleId);
            QVERIFY(e.store.article(*action.articleId)->guid != "late");
        }
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), fx.feedA), 1);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), fx.feedB), 2);
        QCOMPARE(e.c.prepareMarkAllRead(), 2);
        e.c.cancelMarkAllRead();
        QCOMPARE(e.c.confirmMarkAllRead(), 0);
        QVERIFY(e.store.pendingActions(fx.accB).isEmpty());
    }
    void readOnlyAccountsDoNotChangeTheCountForOtherFeeds() {
        Env e;
        const auto feed = e.addFeedWithArticles("https://example.test/feed", 1);
        ParsedItem later; later.guid = "future"; later.title = "Future";
        QVERIFY(e.store.upsertArticles(feed, {later}, QDateTime::currentSecsSinceEpoch() + 3600).ok);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), feed), 2);
        AccountRecord other; other.name = "Other"; other.kind = "unsupported";
        const auto id = rill::AccountFixture::insert(e.store, other);
        QVERIFY(id);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), feed), 2);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), feed), 1); // The write still respects the cutoff.
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), feed), 1);
    }
    void undoRestoresOnlyUntouchedRows() {
        Env e;
        const auto feed = e.addFeedWithArticles("https://local/feed", 4);
        const auto removed = e.addFeedWithArticles("https://gone/feed", 1);
        const auto rows = e.store.articles({ViewKind::Feed, feed});
        e.c.setRead(rows[0].id, true);
        QCOMPARE(e.c.markAllRead(int(ViewKind::All), 0), 4);
        QCOMPARE(e.c.markAllRead(int(ViewKind::All), 0), 0);
        e.c.setRead(rows[1].id, false);
        e.c.setRead(rows[1].id, true);
        e.c.setStarred(rows[2].id, true);
        e.c.setRead(rows[3].id, false);
        QVERIFY(e.store.removeFeed(removed));
        ArticleRecord item; item.feedId = feed; item.guid = "new"; item.title = "arrival"; item.isRead = true;
        const auto arrival = e.store.insertRemoteArticle(item);
        e.c.selectView(int(ViewKind::ReadLater), 0);
        QCOMPARE(e.c.undoMarkRead(), 1);
        QCOMPARE(e.c.undoMarkRead(), 0);
        QVERIFY(e.store.article(rows[0].id)->isRead);
        QVERIFY(e.store.article(rows[1].id)->isRead);
        QVERIFY(!e.store.article(rows[2].id)->isRead);
        QVERIFY(e.store.article(rows[2].id)->isStarred);
        QVERIFY(!e.store.article(rows[3].id)->isRead);
        QVERIFY(e.store.article(arrival)->isRead);
        QCOMPARE(e.store.articles({ViewKind::All}).size(), 5);
        QCOMPARE(e.store.pendingActionCount(), 0);
    }
    // RILL-40: marking above or below the selected row covers every page of the list, ordered by date and then
    // ID, never the selected article itself, and Undo restores exactly the rows it marked.
    void markAroundCoversEveryPageWithEqualDatesAndUndoesExactly() {
        Env e;
        e.c.setViewMode(int(ViewFilter::All));
        FeedRecord feed; feed.accountId = e.local(); feed.url = "https://same/feed"; feed.title = "Same";
        const qint64 feedId = e.store.upsertFeed(feed);
        QList<ParsedItem> items;
        const auto at = QDateTime({2025, 9, 1}, {12, 0}, QTimeZone::UTC);
        for (int i = 0; i < 450; ++i) {
            ParsedItem it; it.guid = "same" + QString::number(i); it.title = "S" + QString::number(i); it.publishedAt = at; items << it;
        }
        QVERIFY(e.store.upsertArticles(feedId, items, 1).ok);
        e.c.selectView(int(ViewKind::Feed), feedId);
        const auto all = e.store.articles({ViewKind::Feed, feedId}, 1000);
        QCOMPARE(all.size(), 450);
        auto& list = *e.c.articles();
        QCOMPARE(list.count(), ArticlePage::size);                     // only the first page is loaded
        const qint64 pivot = all[ArticlePage::size - 1].id;          // the last loaded row
        QCOMPARE(list.articleIdAt(ArticlePage::size - 1), pivot);
        e.c.setRead(all[10].id, true);                                // already read on both sides: never restored
        e.c.setRead(all[300].id, true);
        const auto menu = e.c.articleMenu(pivot);
        QCOMPARE(menu["above"].toInt(), 198);
        QCOMPARE(menu["below"].toInt(), 249);
        QSignalSpy undo(&e.c, &AppController::markReadUndoChanged);
        QCOMPARE(e.c.markReadAround(pivot, false), 249);
        QCOMPARE(undo.count(), 1);
        QCOMPARE(undo.last().at(0).toInt(), 249);
        for (int i = 0; i < all.size(); ++i)
            QCOMPARE(e.store.article(all[i].id)->isRead, i > ArticlePage::size - 1 || i == 10);
        QCOMPARE(e.c.undoMarkRead(), 249);
        for (int i = 0; i < all.size(); ++i) QCOMPARE(e.store.article(all[i].id)->isRead, i == 10 || i == 300);
        // Without the menu's snapshot the action reads the list as it is now.
        QCOMPARE(e.c.markReadAround(pivot, true), 198);
        for (int i = 0; i < all.size(); ++i) QCOMPARE(e.store.article(all[i].id)->isRead, i < ArticlePage::size - 1 || i == 300);
        QCOMPARE(e.c.undoMarkRead(), 198);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, feedId}), 448);
    }
    // A sync can land, or the selection move, between opening the menu and choosing an item. The action marks the
    // rows the menu counted: an arrival stays unread and so does a row someone changed in between.
    void markAroundKeepsTheSetTheMenuCounted() {
        Env e;
        e.c.setViewMode(int(ViewFilter::All));
        const qint64 feedId = e.addFeedWithArticles("https://x/feed", 6);
        e.c.selectView(int(ViewKind::Feed), feedId);
        const auto rows = e.store.articles({ViewKind::Feed, feedId});    // T5 .. T0
        const qint64 pivot = rows[3].id;                                  // T2
        QCOMPARE(e.c.articleMenu(pivot)["above"].toInt(), 3);
        ParsedItem late; late.guid = "late"; late.title = "late"; late.publishedAt = QDateTime({2025, 10, 1}, {0, 0}, QTimeZone::UTC);
        QVERIFY(e.store.upsertArticles(feedId, {late}, QDateTime::currentSecsSinceEpoch() - 60).ok);
        e.store.setRead(rows[1].id, true);
        e.store.setRead(rows[1].id, false);
        e.c.articles()->setCurrentArticle(rows[5].id);
        QCOMPARE(e.c.markReadAround(pivot, true), 2);
        QVERIFY(e.store.article(rows[0].id)->isRead);
        QVERIFY(!e.store.article(rows[1].id)->isRead);
        QVERIFY(e.store.article(rows[2].id)->isRead);
        QVERIFY(!e.store.article(pivot)->isRead);
        QVERIFY(!e.store.article(idOf(e.store, "late"))->isRead);
        QCOMPARE(e.c.undoMarkRead(), 2);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, feedId}), 7);

        // Nor once the search has changed: the menu counted the rows of another result.
        QCOMPARE(e.c.articleMenu(pivot)["above"].toInt(), 4);               // T5, T4, T3 and the late arrival
        e.c.articles()->setSearchQuery("T5");
        QSignalSpy searched(&e.c, &AppController::toast);
        QCOMPARE(e.c.markReadAround(pivot, true), 0);
        QCOMPARE(searched.count(), 1);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, feedId}), 7);
        e.c.articles()->setSearchQuery({});

        // A menu opened on another list marks nothing: what it counted is not on screen any more.
        QCOMPARE(e.c.articleMenu(pivot)["below"].toInt(), 2);
        e.c.selectView(int(ViewKind::All), 0);
        QSignalSpy toast(&e.c, &AppController::toast);
        QCOMPARE(e.c.markReadAround(pivot, false), 0);
        QCOMPARE(toast.count(), 1);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, feedId}), 7);
    }
    // The current search, view mode, rules and account filter scope the action. A remote account gets one read per
    // article, never a stream-wide mark that would also clear what this list does not show; read-only accounts are
    // left alone.
    void markAroundFollowsTheListsFilters() {
        Env e;
        QCOMPARE(e.c.viewMode(), int(ViewFilter::Unread));
        addDated(e.store, e.local(), "https://local/feed",
                 {{"garden L0", QDateTime({2025, 9, 3}, {0, 0}, QTimeZone::UTC)},
                  {"garden secret", QDateTime({2025, 9, 2}, {0, 0}, QTimeZone::UTC)},
                  {"rust L", QDateTime({2025, 9, 1}, {0, 0}, QTimeZone::UTC)}});
        const RemoteFixture fx = addRemoteAccounts(e.store);
        AccountRecord ro; ro.kind = "unsupported"; ro.name = "RO"; const qint64 roAccount = rill::AccountFixture::insert(e.store, ro);
        FeedRecord roFeed; roFeed.accountId = roAccount; roFeed.url = "https://ro/feed"; roFeed.title = "RO";
        const qint64 roFeedId = e.store.upsertFeed(roFeed);
        ParsedItem roItem; roItem.guid = "ro"; roItem.title = "garden R"; e.store.upsertArticles(roFeedId, {roItem}, 1);
        QVERIFY(e.c.saveHideRule({{"pattern", "secret"}, {"regex", false}, {"title", true}, {"summary", true}, {"enabled", true}}).isEmpty());
        e.c.selectView(int(ViewKind::All), 0);
        e.c.articles()->setSearchQuery("garden");
        const qint64 pivot = idOf(e.store, "garden L0");
        QCOMPARE(e.c.articles()->articleIdAt(0), pivot);
        QCOMPARE(e.c.articleMenu(pivot)["below"].toInt(), 3);            // garden A ×2 and garden B
        QCOMPARE(e.c.articleMenu(pivot)["above"].toInt(), 0);
        QCOMPARE(e.c.markReadAround(pivot, false), 3);
        QVERIFY(!e.store.article(pivot)->isRead);
        ViewSelector everything; everything.includeHidden = true;
        qint64 secret = 0;
        for (const auto& a : e.store.articles(everything)) if (a.guid == "garden secret") secret = a.id;
        QVERIFY(secret > 0);
        QVERIFY(!e.store.article(secret)->isRead);
        QVERIFY(!e.store.article(idOf(e.store, "rust L"))->isRead);
        QVERIFY(!e.store.article(idOf(e.store, "ro"))->isRead);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, fx.feedA}), 1);   // rust A
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, fx.feedB}), 1);   // rust B
        for (const auto account : {fx.accA, fx.accB})
            for (const auto& action : e.store.pendingActions(account)) QCOMPARE(action.action, "read");
        QCOMPARE(e.store.pendingActions(fx.accA).size(), 2);
        QCOMPARE(e.store.pendingActions(fx.accB).size(), 1);
        QCOMPARE(e.c.undoMarkRead(), 3);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, fx.feedA}), 3);

        // Under an account filter only that account's rows are above, though B's have larger IDs on the same date.
        e.c.articles()->setSearchQuery({});
        e.c.setAccountFilter(fx.accA);
        const auto rowsA = e.store.articles({ViewKind::Feed, fx.feedA});   // garden A (A2), garden A (A1), rust A
        QCOMPARE(e.c.articleMenu(rowsA[1].id)["above"].toInt(), 1);
        QCOMPARE(e.c.markReadAround(rowsA[1].id, true), 1);
        QVERIFY(e.store.article(rowsA[0].id)->isRead);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, fx.feedB}), 2);
    }
    // In Today, a menu opened before midnight marks nothing after it: the list it counted belonged to the
    // previous day. Within the day it marks as anywhere else.
    void markAroundInTodayStopsWhenTheDayMoves_data() {
        QTest::addColumn<QString>("zone");
        QTest::newRow("UTC") << "UTC";
        QTest::newRow("Los Angeles") << "America/Los_Angeles";
        QTest::newRow("Kiritimati") << "Pacific/Kiritimati";
    }
    void markAroundInTodayStopsWhenTheDayMoves() {
        QFETCH(QString, zone);
        Env e;
        const QTimeZone tz(zone.toUtf8());
        QDateTime now({2026, 12, 19}, {23, 50}, tz);
        e.c.setClock([&now] { return now; });
        e.c.setViewMode(int(ViewFilter::All));
        addDated(e.store, e.local(), "https://today/feed", {
            {"late", QDateTime({2026, 12, 19}, {23, 0}, tz)},
            {"noon", QDateTime({2026, 12, 19}, {12, 0}, tz)},
            {"morning", QDateTime({2026, 12, 19}, {8, 0}, tz)},
            {"yesterday", QDateTime({2026, 12, 18}, {22, 0}, tz)},
        });
        e.c.selectView(int(ViewKind::Today), 0);
        QCOMPARE(listed(*e.c.articles()), QStringList({"late", "noon", "morning"}));
        const qint64 noon = idOf(e.store, "noon");
        QCOMPARE(e.c.articleMenu(noon)["below"].toInt(), 1);            // morning, not yesterday
        QCOMPARE(e.c.markReadAround(noon, false), 1);
        QVERIFY(e.store.article(idOf(e.store, "morning"))->isRead);
        QVERIFY(!e.store.article(idOf(e.store, "yesterday"))->isRead);

        // A menu opened after midnight, before the list noticed, would count the new day's unseen articles.
        addDated(e.store, e.local(), "https://today/next", {{"new day", QDateTime({2026, 12, 20}, {0, 5}, tz)}});
        now = QDateTime({2026, 12, 20}, {0, 10}, tz);
        QSignalSpy opened(&e.c, &AppController::toast);
        QVERIFY(e.c.articleMenu(noon).isEmpty());
        QCOMPARE(opened.count(), 1);
        QCOMPARE(listed(*e.c.articles()), QStringList({"new day"}));
        QVERIFY(!e.store.article(idOf(e.store, "new day"))->isRead);
        now = QDateTime({2026, 12, 19}, {23, 50}, tz);                 // back before midnight for the next case
        e.c.selectView(int(ViewKind::Today), 0);

        QCOMPARE(e.c.articleMenu(noon)["above"].toInt(), 1);
        now = QDateTime({2026, 12, 20}, {0, 10}, tz);
        QSignalSpy toast(&e.c, &AppController::toast);
        QCOMPARE(e.c.markReadAround(noon, true), 0);
        QCOMPARE(toast.count(), 1);
        QCOMPARE(toast.first().at(0).toString(), "The day changed, so nothing was marked as read.");
        QVERIFY(!e.store.article(idOf(e.store, "late"))->isRead);
    }
    // What the article menu offers: nothing an account cannot do, no address that is not a web page, and never the
    // credentials a feed address may carry.
    void articleMenuOffersOnlyWhatTheArticleSupports() {
        Env e;
        // Local refreshes; Read Later and an account no provider handles do not.
        e.engine.setSourceFactory([](const AccountRecord& account, QObject* parent) -> Source* {
            return account.kind == "local" ? new FakeSource(parent) : nullptr;
        });
        FeedRecord feed; feed.accountId = e.local(); feed.url = "https://user:secret@feed.example/a%20b/r%C3%A9ss"; feed.title = "Feed";
        feed.siteUrl = "https://site.example/";
        const qint64 feedId = e.store.upsertFeed(feed);
        ParsedItem it; it.guid = "a"; it.title = "a"; e.store.upsertArticles(feedId, {it}, 1);
        auto menu = e.c.articleMenu(idOf(e.store, "a"));
        QCOMPARE(menu["feedId"].toLongLong(), feedId);
        QVERIFY(menu["canGoToFeed"].toBool());
        QVERIFY(menu["canRefresh"].toBool());
        QVERIFY(menu["canCopySite"].toBool());
        QCOMPARE(menu["siteUrl"].toString(), "https://site.example/");
        QVERIFY(menu["canCopyFeed"].toBool());
        QCOMPARE(menu["feedUrl"].toString(), "https://feed.example/a%20b/r%C3%A9ss");   // as stored: still a working address
        QVERIFY(menu["canMarkRead"].toBool());

        FeedRecord odd; odd.accountId = e.local(); odd.url = "file:///etc/passwd"; odd.title = "Odd"; odd.siteUrl = "javascript:alert(1)";
        const qint64 oddId = e.store.upsertFeed(odd);
        ParsedItem o; o.guid = "o"; o.title = "o"; e.store.upsertArticles(oddId, {o}, 1);
        menu = e.c.articleMenu(idOf(e.store, "o"));
        QVERIFY(!menu["canCopySite"].toBool());
        QVERIFY(!menu["canCopyFeed"].toBool());
        QVERIFY(!e.c.copyFeedAddress(idOf(e.store, "o"), "site"));
        QVERIFY(!e.c.copyFeedAddress(idOf(e.store, "o"), "feed"));
        QVERIFY(e.c.copyFeedAddress(idOf(e.store, "a"), "feed"));

        const auto readLater = e.store.accountByKind("readlater");
        const qint64 saved = e.store.saveReadLater(e.store.feeds(readLater->id).first().id, "https://saved.example/page", 100);
        menu = e.c.articleMenu(saved);
        QVERIFY(menu["canGoToFeed"].toBool());
        QVERIFY(!menu["canRefresh"].toBool());
        QVERIFY(!menu["canCopySite"].toBool());
        QVERIFY(!menu["canCopyFeed"].toBool());

        AccountRecord ro; ro.kind = "unsupported"; ro.name = "RO"; const qint64 roAccount = rill::AccountFixture::insert(e.store, ro);
        FeedRecord roFeed; roFeed.accountId = roAccount; roFeed.url = "https://ro/feed"; roFeed.title = "RO";
        const qint64 roFeedId = e.store.upsertFeed(roFeed);
        ParsedItem r1; r1.guid = "r1"; r1.title = "r1"; r1.publishedAt = QDateTime({2025, 9, 2}, {0, 0}, QTimeZone::UTC);
        ParsedItem r2; r2.guid = "r2"; r2.title = "r2"; r2.publishedAt = QDateTime({2025, 9, 1}, {0, 0}, QTimeZone::UTC);
        e.store.upsertArticles(roFeedId, {r1, r2}, 1);
        e.c.selectView(int(ViewKind::Feed), roFeedId);
        menu = e.c.articleMenu(idOf(e.store, "r1"));
        QVERIFY(!menu["canMarkRead"].toBool());
        QCOMPARE(menu["below"].toInt(), 0);
        QCOMPARE(e.c.markReadAround(idOf(e.store, "r1"), false), 0);
        QVERIFY(!e.store.article(idOf(e.store, "r2"))->isRead);
        QVERIFY(e.c.articleMenu(0).isEmpty());
    }
    // Go to feed opens the article's feed in the sidebar: out of a collapsed folder and past an account filter that
    // would hide it, keeping the view mode. The article, read by opening it, stays listed in the Unread view.
    void showArticleFeedRevealsItsFeed() {
        Env e;
        FolderRecord parent; parent.accountId = e.local(); parent.title = "Outer";
        const qint64 outer = e.store.upsertFolder(parent);
        FolderRecord child; child.accountId = e.local(); child.title = "Inner"; child.parentId = outer;
        const qint64 inner = e.store.upsertFolder(child);
        FeedRecord feed; feed.accountId = e.local(); feed.folderId = inner; feed.url = "https://deep/feed"; feed.title = "Deep";
        const qint64 feedId = e.store.upsertFeed(feed);
        ParsedItem it; it.guid = "deep"; it.title = "deep"; e.store.upsertArticles(feedId, {it}, 1);
        const RemoteFixture fx = addRemoteAccounts(e.store);
        auto* sidebar = e.c.sidebar();
        sidebar->toggleFolder(inner);
        sidebar->toggleFolder(outer);
        QVERIFY(sidebar->hiddenParentRow(int(ViewKind::Feed), feedId) >= 0);
        e.c.setAccountFilter(fx.accA);
        const int mode = e.c.viewMode();
        QCOMPARE(mode, int(ViewFilter::Unread));
        const qint64 deep = idOf(e.store, "deep");
        e.c.setRead(deep, true);
        ParsedItem other; other.guid = "other"; other.title = "other"; e.store.upsertArticles(feedId, {other}, 1);
        QVERIFY(e.c.showArticleFeed(deep));
        QCOMPARE(e.c.accountFilter(), 0);
        QCOMPARE(e.c.viewKind(), int(ViewKind::Feed));
        QCOMPARE(e.c.viewId(), feedId);
        QCOMPARE(e.c.viewMode(), mode);
        QCOMPARE(sidebar->hiddenParentRow(int(ViewKind::Feed), feedId), -1);
        QVERIFY(e.store.article(deep)->isRead);                      // going there changes nothing
        QVERIFY(e.c.articles()->rowForArticle(deep) >= 0);           // listed though read, in Unread
        QVERIFY(e.c.articles()->rowForArticle(idOf(e.store, "other")) >= 0);
        QVERIFY(!e.c.showArticleFeed(0));
        // Another view lists it no more: it was held for the jump only.
        e.c.selectView(int(ViewKind::All), 0);
        QCOMPARE(e.c.articles()->rowForArticle(deep), -1);
        // A row that is not open is not held: its feed opens as the sidebar would.
        QVERIFY(e.c.showArticleFeed(deep, false));
        QCOMPARE(e.c.viewId(), feedId);
        QCOMPARE(e.c.articles()->rowForArticle(deep), -1);
    }
    // The open article may lie past the first page of its feed: the list loads the page that holds it.
    void showArticleFeedFindsTheOpenArticlePastTheFirstPage() {
        Env e;
        e.c.setViewMode(int(ViewFilter::All));
        const qint64 feedId = e.addFeedWithArticles("https://deep/feed", 1);
        QList<ParsedItem> items;
        for (int i = 0; i < 450; ++i) {
            ParsedItem it; it.guid = "p" + QString::number(i); it.title = "P" + QString::number(i);
            it.publishedAt = QDateTime({2025, 10, 1}, {0, 0}, QTimeZone::UTC).addSecs(i);
            items << it;
        }
        QVERIFY(e.store.upsertArticles(feedId, items, 1).ok);
        const qint64 oldest = e.store.articles({ViewKind::Feed, feedId}, 1000).last().id;   // T0, after all 450
        QVERIFY(e.c.showArticleFeed(oldest));
        auto& list = *e.c.articles();
        QCOMPARE(list.rowForArticle(oldest), -1);                       // not on the first page
        list.setCurrentArticle(oldest);                                 // as the list does once it goes there
        const int row = list.navigationRow(-1);
        QVERIFY(row >= 0);
        QCOMPARE(list.articleIdAt(row), oldest);
    }
    // An article ID past 2^53 reaches QML as a string (itemKey): the menu and its actions take it back exactly.
    void articleMenuKeepsLargeArticleIds() {
        Env e;
        e.c.setViewMode(int(ViewFilter::All));
        const qint64 feedId = e.addFeedWithArticles("https://big/feed", 3);    // T2, T1, T0
        const qint64 middle = e.store.articles({ViewKind::Feed, feedId})[1].id;
        const qint64 big = 9007199254740993LL;
        {
            QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().first()));
            q.prepare("UPDATE articles SET id = ? WHERE id = ?");
            q.addBindValue(big); q.addBindValue(middle);
            QVERIFY(q.exec() && q.numRowsAffected() == 1);
        }
        emit e.store.articlesChanged({});
        e.c.selectView(int(ViewKind::Feed), feedId);
        const QVariant key = itemKey(big);
        QCOMPARE(key.typeId(), QMetaType::QString);
        const auto menu = e.c.articleMenu(key);
        QCOMPARE(menu["id"], key);
        QCOMPARE(menu["above"].toInt(), 1);
        QCOMPARE(menu["below"].toInt(), 1);
        QCOMPARE(e.c.markReadAround(key, false), 1);
        QVERIFY(!e.store.article(big)->isRead);
        QCOMPARE(e.c.undoMarkRead(), 1);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, feedId}), 3);
    }
    // A remote folder refreshes as one account job, and a folder of an account no provider handles offers none.
    void refreshRemoteFolderRunsOneAccountJob() {
        Env e;
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        FolderRecord category; category.accountId = acc; category.title = "News"; category.remoteId = "user/-/label/News";
        const qint64 news = e.store.upsertFolder(category);
        for (const auto& [remote, url] : {std::pair{"feed/1", "https://a/feed"}, std::pair{"feed/2", "https://b/feed"}}) {
            FeedRecord f; f.accountId = acc; f.folderId = news; f.remoteId = remote; f.url = url; f.title = url;
            QVERIFY(e.store.upsertFeed(f));
        }
        AccountRecord odd; odd.kind = "unsupported"; odd.name = "Odd"; const qint64 oddAccount = rill::AccountFixture::insert(e.store, odd);
        FolderRecord oddFolder; oddFolder.accountId = oddAccount; oddFolder.title = "Odd"; oddFolder.remoteId = "x";
        const qint64 oddId = e.store.upsertFolder(oddFolder);
        FeedRecord oddFeed; oddFeed.accountId = oddAccount; oddFeed.folderId = oddId; oddFeed.remoteId = "odd"; oddFeed.url = "https://odd/feed";
        QVERIFY(e.store.upsertFeed(oddFeed));
        int calls = 0;
        e.engine.setSourceFactory([&](const AccountRecord& account, QObject* parent) -> Source* {
            if (account.kind != "freshrss") return nullptr;
            auto* source = new FakeSource(parent);
            source->onFetchItems = [&calls] { ++calls; };
            return source;
        });
        QVERIFY(e.c.canRefreshFolder(news));
        QVERIFY(!e.c.canRefreshFolder(oddId));
        QSignalSpy finished(&e.engine, &SyncEngine::finished);
        QCOMPARE(e.c.refreshFolder(news), 2);
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(calls, 1);
        QSignalSpy toast(&e.c, &AppController::toast);
        QCOMPARE(e.c.refreshFolder(oddId), 0);
        QCOMPARE(toast.count(), 1);
    }
    // Refreshing a folder fetches each feed under it, in subfolders too, once, and nothing else: also when it is asked
    // for twice while a sync runs and the selection moves before the refresh begins.
    void refreshFolderFetchesEachDescendantOnce() {
        Env e;
        e.c.setViewMode(int(ViewFilter::All));                         // the feeds have no articles: list them anyway
        FolderRecord parent; parent.accountId = e.local(); parent.title = "News";
        const qint64 news = e.store.upsertFolder(parent);
        FolderRecord child; child.accountId = e.local(); child.title = "Deep"; child.parentId = news;
        const qint64 deep = e.store.upsertFolder(child);
        const auto add = [&](const QString& url, qint64 folder) {
            FeedRecord f; f.accountId = e.local(); f.url = url; f.title = url; if (folder) f.folderId = folder;
            return e.store.upsertFeed(f);
        };
        const qint64 n1 = add("https://n1/feed", news), d1 = add("https://d1/feed", deep), other = add("https://o/feed", 0);
        FolderRecord empty; empty.accountId = e.local(); empty.title = "Empty";
        const qint64 emptyId = e.store.upsertFolder(empty);
        struct Recorder : FakeSource {
            using FakeSource::FakeSource;
            std::function<void(const QList<FeedRecord>&)> seen;
            void fetchItems(const QList<FeedRecord>& feeds, const SyncCursor& cursor, Callback<ItemBatch> done) override {
                if (seen) seen(feeds);
                FakeSource::fetchItems(feeds, cursor, std::move(done));
            }
        };
        QList<QList<qint64>> batches;
        e.engine.setSourceFactory([&](const AccountRecord& account, QObject* parent) -> Source* {
            if (account.kind != "local") return nullptr;
            auto* source = new Recorder(parent);
            source->seen = [&](const QList<FeedRecord>& feeds) {
                QList<qint64> ids;
                for (const auto& f : feeds) ids << f.id;
                std::sort(ids.begin(), ids.end());
                batches << ids;
                if (batches.size() != 1) return;
                QCOMPARE(e.c.refreshFolder(news), 2);
                e.c.selectView(int(ViewKind::Feed), other);
                QCOMPARE(e.c.refreshFolder(news), 2);
            };
            return source;
        });
        QSignalSpy finished(&e.engine, &SyncEngine::finished);
        e.c.refresh();
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(batches.size(), 2);
        QCOMPARE(batches[0].size(), 3);                                 // the sync that was running
        QList<qint64> expected{n1, d1};
        std::sort(expected.begin(), expected.end());
        QCOMPARE(batches[1], expected);
        QCOMPARE(e.c.viewKind(), int(ViewKind::Feed));
        QCOMPARE(e.c.viewId(), other);

        QSignalSpy toast(&e.c, &AppController::toast);
        QCOMPARE(e.c.refreshFolder(emptyId), 0);                       // nothing to fetch: no job, a toast says so
        QCOMPARE(toast.count(), 1);
        QCOMPARE(e.c.refreshFolder(0), 0);
        QCOMPARE(finished.count(), 1);
    }
    void bulkReadLeavesHiddenArticlesUnreadLocallyAndRemotely_data() {
        QTest::addColumn<bool>("confirmed");
        QTest::newRow("stream") << false;
        QTest::newRow("confirmed") << true;
    }
    void bulkReadLeavesHiddenArticlesUnreadLocallyAndRemotely() {
        QFETCH(bool, confirmed);
        Env e;
        FakeGReaderServer srv;
        QNetworkAccessManager nam;
        AccountRecord account; account.kind = "freshrss"; account.name = "FR";
        account.endpoint = srv.baseUrl(); account.authToken = srv.validToken; account.lastSyncAt = 100;
        account.id = rill::AccountFixture::insert(e.store, account);
        FeedRecord f; f.accountId = account.id; f.title = "Feed"; f.url = "https://example.test/items";
        f.remoteId = "feed/" + f.url;
        f.id = e.store.upsertFeed(f);
        QList<qint64> ids;
        for (const auto& title : {"Crypto rally", "Garden notes"}) {
            ArticleRecord item; item.feedId = f.id; item.title = title;
            item.guid = item.remoteId = "tag:google.com,2005:reader/item/000000000000000" + QString::number(ids.size() + 1);
            item.fetchedAt = item.publishedAt = 1;
            ids << e.store.insertRemoteArticle(item, account.id);
            FakeGReaderServer::Item remote; remote.longId = item.remoteId; remote.feedStreamId = f.remoteId; remote.crawled = 1;
            srv.items << remote;
        }
        QSignalSpy rulesChanged(&e.c, &AppController::hideRulesChanged);
        QVERIFY(e.c.saveHideRule({{"pattern", "crypto"}, {"regex", false}, {"title", true}, {"summary", true}, {"enabled", true}}).isEmpty());
        QCOMPARE(rulesChanged.count(), 1);
        QCOMPARE(e.c.hideRules().size(), 1);
        e.c.selectView(int(ViewKind::Feed), f.id);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), f.id), 1);
        if (confirmed) {
            QCOMPARE(e.c.prepareMarkAllRead(), 1);
            QCOMPARE(e.c.confirmMarkAllRead(), 1);
        } else QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), f.id), 1);
        QVERIFY(!e.store.article(ids[0])->isRead);
        QVERIFY(e.store.article(ids[1])->isRead);
        // A server-side mark-all for the feed would also cover the hidden article.
        const auto pending = e.store.pendingActions(account.id);
        QCOMPARE(pending.size(), 1);
        QCOMPARE(pending[0].action, "read");
        QCOMPARE(pending[0].articleId, std::optional<qint64>(ids[1]));
        FreshRssSource source(&nam, account, e.store.feeds(account.id), {});
        std::optional<ActionQueue::DrainResult> result;
        e.engine.queue().drain(source, account.id, [&](auto r) { result = r; });
        QTRY_VERIFY(result);
        QVERIFY(srv.markAllCalls.isEmpty());
        QVERIFY(!srv.items[0].read);
        QVERIFY(srv.items[1].read);
        // The next sync keeps both states.
        std::optional<Result<StateSnapshot>> state;
        source.fetchStateIds([&](auto r) { state = r; });
        QTRY_VERIFY(state);
        QVERIFY(e.store.applyRemoteState(account.id, state->value.unreadRemoteIds, state->value.starredRemoteIds).ok);
        QVERIFY(!e.store.article(ids[0])->isRead);
        // Undo restores only what the action changed.
        QCOMPARE(e.c.undoMarkRead(), 1);
        QVERIFY(!e.store.article(ids[1])->isRead);
    }
    void bulkReadUsesTheServerStreamWithoutRules() {
        Env e;
        const RemoteFixture fx = addRemoteAccounts(e.store);
        QVERIFY(e.c.saveHideRule({{"pattern", "nothing matches"}, {"enabled", false}}).isEmpty());
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), fx.feedA), 3);
        QCOMPARE(e.store.pendingActions(fx.accA).first().action, "mark_all_read");
    }
    void showHiddenSettingRevealsHiddenArticles() {
        Env e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 3);
        e.c.setViewMode(int(ViewFilter::All));
        e.c.selectView(int(ViewKind::Feed), feed);
        QCOMPARE(e.c.articles()->rowCount(), 3);
        QVERIFY(e.c.saveHideRule({{"pattern", "T1"}, {"regex", false}, {"title", true}, {"summary", false}, {"enabled", true}}).isEmpty());
        QCOMPARE(e.c.articles()->rowCount(), 2);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), feed), 2);
        const int top = e.c.sidebar()->rowForView(int(ViewKind::All), 0);
        QCOMPARE(e.c.sidebar()->data(e.c.sidebar()->index(top), SidebarModel::UnreadCountRole).toInt(), 2);
        QCOMPARE(e.c.accounts()->data(e.c.accounts()->index(0), AccountsModel::UnreadCountRole).toInt(), 2);
        e.settings.setShowHidden(true);
        QCOMPARE(e.c.articles()->rowCount(), 3);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), feed), 3);
        QCOMPARE(e.c.sidebar()->data(e.c.sidebar()->index(top), SidebarModel::UnreadCountRole).toInt(), 3);
        QCOMPARE(e.c.accounts()->data(e.c.accounts()->index(0), AccountsModel::UnreadCountRole).toInt(), 3);
        // Shown articles are part of the view, bulk read included.
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), feed), 3);
        e.settings.setShowHidden(false);
        QCOMPARE(e.c.articles()->rowCount(), 2);
        // A restart applies the saved preference before the first load.
        e.settings.setShowHidden(true);
        Settings settings(e.settings.path());
        AppController restarted(e.store, e.engine, settings, e.theme, nullptr);
        QCOMPARE(restarted.articles()->view().includeHidden, true);
    }
    void hideRulePreviewRunsOffTheUiThread_data() {
        QTest::addColumn<bool>("file");
        QTest::newRow("library file") << true;
        QTest::newRow("memory") << false;
    }
    void hideRulePreviewRunsOffTheUiThread() {
        QFETCH(bool, file);
        QTemporaryDir tmp;
        Env e(file ? tmp.filePath("preview.db") : QStringLiteral(":memory:"));
        e.addFeedWithArticles("https://x/feed", 3);
        QSignalSpy ready(&e.c, &AppController::hideRulePreviewReady);
        e.c.requestHideRulePreview({{"pattern", "t0"}, {"regex", false}, {"title", true}, {"summary", true}});
        e.c.requestHideRulePreview({{"pattern", "t1"}, {"regex", false}, {"title", true}, {"summary", true}});
        QVERIFY(ready.isEmpty());                                     // never on the caller's stack
        QTRY_COMPARE(ready.count(), 1);
        QTest::qWait(100);
        QCOMPARE(ready.count(), 1);                                   // the superseded request never reports
        auto preview = ready.takeFirst().first().toMap();
        QCOMPARE(preview.value("error").toString(), QString());
        QCOMPARE(preview.value("count").toInt(), 1);
        QCOMPARE(preview.value("titles").toStringList(), QStringList{"T1"});
        // An edit cancels the running request, so only the newer pattern reports.
        e.c.requestHideRulePreview({{"pattern", "t0"}});
        e.c.cancelHideRulePreview();                                  // what an edit in the dialog does
        e.c.requestHideRulePreview({{"pattern", "t2"}});
        QTRY_COMPARE(ready.count(), 1);
        QTest::qWait(100);
        QCOMPARE(ready.count(), 1);
        QCOMPARE(ready.takeFirst().first().toMap().value("titles").toStringList(), QStringList{"T2"});
        // A closed editor drops a pending result, even one whose scan finished at once.
        for (int i = 0; i < 20; ++i) {
            e.c.requestHideRulePreview({{"pattern", "t2"}});
            QVERIFY(ready.isEmpty());                                 // never on the caller's stack
            e.c.cancelHideRulePreview();
        }
        QTest::qWait(200);
        QVERIFY(ready.isEmpty());
        e.c.requestHideRulePreview({{"pattern", "(t"}, {"regex", true}, {"title", true}, {"summary", true}});
        QTRY_COMPARE(ready.count(), 1);
        QVERIFY(ready.first().first().toMap().value("error").toString().contains("Invalid"));
    }
    void savingARuleKeepsWhatTheEditorDoesNotShow() {
        Env e;
        const auto feed = e.addFeedWithArticles("https://x/feed", 1);
        FilterRule rule; rule.pattern = "t0"; rule.author = rule.text = rule.link = true; rule.kind = FilterRule::Kind::Act;
        rule.markRead = rule.star = rule.saveLater = rule.notify = true; rule.feedId = feed;
        rule.id = e.store.saveFilterRule(rule).id;
        QVERIFY(rule.id);
        // What today's dialog sends for an existing rule.
        const auto shown = e.c.hideRules().first().toMap();
        QVERIFY(e.c.saveHideRule({{"id", shown.value("id")}, {"pattern", "t9"}, {"regex", false}, {"title", true},
                                  {"summary", false}, {"enabled", true}}).isEmpty());
        rule.pattern = "t9"; rule.summary = false;
        QCOMPARE(e.store.filterRules(), QList<FilterRule>{rule});
        // And a complete description replaces everything.
        auto edited = shown;
        edited["acts"] = false; edited["author"] = false; edited["scope"] = "";
        QVERIFY(e.c.saveHideRule(edited).isEmpty());
        rule.pattern = "t0"; rule.summary = true; rule.author = false; rule.feedId = 0;
        rule.kind = FilterRule::Kind::Hide; rule.markRead = rule.star = rule.saveLater = rule.notify = false;
        QCOMPARE(e.store.filterRules(), QList<FilterRule>{rule});
    }
    void newArticlesAreAnnounced() {
        News n;
        auto& c = n.e.c;
        QCOMPARE(c.notifications(), "available");
        QCOMPARE(c.setAnnounces(n.scope(), true), QString());
        QCOMPARE(n.arrive({"Backlog"}).size(), 0);
        // Up to three are named one by one.
        auto shown = n.arrive({"One", "Two", "Three"});
        QCOMPARE(shown.size(), 3);
        QStringList titles;
        for (const auto& s : shown) {
            titles << s.text;
            QCOMPARE(s.title, "Daily <b>News</b>");
            QCOMPARE(n.e.store.article(s.target)->title, s.text);
        }
        titles.sort();
        QCOMPARE(titles, (QStringList{"One", "Three", "Two"}));
        shown = n.arrive({"4", "5", "6", "7"});
        QCOMPARE(shown.size(), 1);
        QCOMPARE(shown.first().title, "4 new articles");
        QCOMPARE(shown.first().text, "Daily <b>News</b>");
        QCOMPARE(shown.first().target, 0);
        QCOMPARE(n.arrive({}).size(), 0);
        // What is hidden or read already is no news, and does not count towards the three.
        FilterRule hide; hide.pattern = "secret";
        QVERIFY(n.e.store.saveFilterRule(hide).error.isEmpty());
        FilterRule read; read.pattern = "seen"; read.kind = FilterRule::Kind::Act; read.markRead = true;
        QVERIFY(n.e.store.saveFilterRule(read).error.isEmpty());
        shown = n.arrive({"A secret", "Seen", "Eight", "Nine", "Ten"});
        QCOMPARE(shown.size(), 3);
        // Unless the rule that marks it read announces it too.
        read.pattern = "both"; read.notify = true;
        QVERIFY(n.e.store.saveFilterRule(read).error.isEmpty());
        shown = n.arrive({"Both", "Seen too"});
        QCOMPARE(shown.size(), 1);
        QCOMPARE(shown.first().text, "Both");
        QVERIFY(n.e.store.article(shown.first().target)->isRead);
        // Nothing while the window is active, while paused or without a service, and nothing of it later.
        n.active = true;
        QCOMPARE(n.arrive({"Active"}).size(), 0);
        n.active = false;
        n.e.settings.setNotifications(false);
        QCOMPARE(n.arrive({"Paused"}).size(), 0);
        n.e.settings.setNotifications(true);
        QSignalSpy changed(&c, &AppController::notificationsChanged);
        n.desktop->set(Notifier::State::Unavailable);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(c.notifications(), "unavailable");
        FilterRule star; star.pattern = "nobody"; star.kind = FilterRule::Kind::Act; star.star = true;
        QVERIFY(n.e.store.saveFilterRule(star).error.isEmpty());
        QCOMPARE(n.arrive({"Nobody"}).size(), 0);
        QCOMPARE(n.e.store.articles({ViewKind::Feed, n.feed, 0, ViewFilter::Starred}).size(), 1);
        // Only the system knows whether its permission has come meanwhile.
        for (const auto state : {Notifier::State::NotAsked, Notifier::State::Refused, Notifier::State::Available}) {
            n.desktop->set(state);
            QCOMPARE(n.arrive({"Last " + QString::number(int(state))}).size(), 1);
        }
    }
    // macOS wants a permission, and asks for it once a rule needs it.
    void aRuleThatNotifiesAsksForPermission() {
        News n;
        auto& c = n.e.c;
        auto& desktop = *n.desktop;
        desktop.set(Notifier::State::NotAsked);
        QCOMPARE(c.notifications(), "unasked");
        const QVariantMap star{{"pattern", "a"}, {"title", true}, {"acts", true}, {"star", true}};
        auto notify = star, off = star, hide = star, broken = star;
        notify["notify"] = true;
        off["notify"] = true; off["enabled"] = false;
        hide["notify"] = true; hide["acts"] = false; hide["star"] = false;
        broken["notify"] = true; broken["pattern"] = "("; broken["regex"] = true;
        QSignalSpy toasts(&c, &AppController::toast);
        emit desktop.stillNotAsked();
        QCOMPARE(toasts.count(), 1);
        QVERIFY(toasts[0][0].toString().startsWith("macOS has not allowed Rill's notifications."));
        for (const auto& rule : {star, off}) QCOMPARE(c.saveHideRule(rule), "");
        c.saveHideRule(hide);
        QVERIFY(!c.saveHideRule(broken).isEmpty());
        QCOMPARE(desktop.asked, 0);
        QCOMPARE(c.saveHideRule(notify), "");
        QCOMPARE(desktop.asked, 1);
        for (const auto& rule : c.hideRules())
            if (!rule.toMap().value("enabled").toBool()) QCOMPARE(c.setHideRuleEnabled(rule.toMap().value("id"), true), "");
        QCOMPARE(desktop.asked, 2);
        // The choice in a menu: a new rule, the same one again, and one that did something else so far.
        QCOMPARE(c.setAnnounces(n.scope(), true), "");
        QCOMPARE(desktop.asked, 3);
        QCOMPARE(c.setAnnounces(n.scope(), false), "");
        QCOMPARE(desktop.asked, 3);
        QCOMPARE(c.setAnnounces(n.scope(), true), "");
        QCOMPARE(desktop.asked, 4);
        QCOMPARE(c.setAnnounces(n.scope(), false), "");
        QCOMPARE(c.saveHideRule({{"pattern", ""}, {"acts", true}, {"star", true}, {"scope", n.scope()}}), "");
        QCOMPARE(desktop.asked, 4);
        QCOMPARE(c.setAnnounces(n.scope(), true), "");
        QVERIFY(c.announces(n.scope()));
        QCOMPARE(desktop.asked, 5);
        // The button in Settings. What was refused can only be allowed in the system's own settings.
        c.allowNotifications();
        QCOMPARE(desktop.asked, 6);
        desktop.set(Notifier::State::Refused);
        QCOMPARE(c.notifications(), "refused");
        c.allowNotifications();
        QCOMPARE(desktop.asked, 6);
        QCOMPARE(desktop.opened, 1);
    }
    // Not all of many feeds, and not how many are left, as two may have the same name.
    void aSummaryNamesFourFeeds() {
        News n;
        FilterRule rule; rule.kind = FilterRule::Kind::Act; rule.notify = true; rule.pattern = "new";
        QVERIFY(n.e.store.saveFilterRule(rule).error.isEmpty());
        n.arrive({"Backlog"});
        const auto add = [&](const char* title) {
            FeedRecord f; f.accountId = n.e.local(); f.url = QStringLiteral("https://feeds.example/%1").arg(n.e.store.feeds(f.accountId).size()); f.title = title;
            QVERIFY(n.e.store.upsertFeed(f) > 0);
        };
        for (const char* title : {"A", "B", "C", "D"}) add(title);
        n.arrive({});                                                      // the backlog of these
        auto shown = n.arrive({"New"});
        QCOMPARE(shown.size(), 1);
        QCOMPARE(shown.first().title, "5 new articles");
        QCOMPARE(shown.first().text.count(", "), 3);
        QVERIFY2(shown.first().text.contains(" and "), qPrintable(shown.first().text));
        for (const char* title : {"D", "E"}) add(title);
        n.arrive({});
        shown = n.arrive({"New too"});
        QCOMPARE(shown.size(), 1);
        QCOMPARE(shown.first().title, "7 new articles");
        QVERIFY2(shown.first().text.endsWith(" and 2 more"), qPrintable(shown.first().text));
    }
    void anAnnouncementIsOnePlainLine() {
        News n;
        QCOMPARE(n.e.c.setAnnounces(n.scope(), true), QString());
        n.arrive({"Backlog"});
        const auto shown = n.arrive({QStringLiteral("<img src=x>\n\tA\u202Egnp.exe\x1b[1m\u2028B"), QString(300, 'x'), "\n"});
        QCOMPARE(shown.size(), 3);
        QStringList texts;
        for (const auto& s : shown) texts << s.text;
        QVERIFY2(texts.contains("<img src=x> Agnp.exe [1m B"), qPrintable(texts.join('|')));
        QVERIFY(texts.contains(QString(199, 'x') + u'…'));
        QVERIFY(texts.contains("site.example"));                           // never what an address may carry
        const QString smile = QString::fromUtf8("\xF0\x9F\x98\x80");
        QCOMPARE(Announcements::plainLine(QString(198, 'x') + smile + smile), QString(198, 'x') + u'…');
        // A name with an address in it, which may carry a login or a key, gives way to the host.
        for (const auto& name : {"Private x.example/rss?token=secret", "https://x.example/a.xml?b=c&key=secret#d", "Via https://user:secret@x.example/@ada",
                                 "Rust //user:secret@example.com/feed", "https://user:se cret@x.example/a", "user:secret@x.example",
                                 "https:／／x.example／rss？token=secret", "x.example／rss？token＝secret", "x.example/#key=secret",
                                 "secret@x.example/feed", "https%3A%2F%2Fuser%3Asecret%40x.example", "https%253A%252F%252Fuser%253Asecret%2540x.example",
                                 "x.example%2Frss%3Ftoken%3Dsecret", "secret@site.example", "user:sécret@x.example",
                                 "user:secret@例え.jp", "例え.jp/rss?token=secret", "user:秘密@x.example",
                                 "user:secret密@x.example/feed", "x.example/検索?secrettoken", "x.example/検索?鍵=secret", "secret@x.example/",
                                 "秘密@x.example/feed", "x.example?鍵=secret"}) {
            const auto one = n.arrive({QString::fromUtf8(name)});
            QCOMPARE(one.size(), 1);
            QCOMPARE(one.first().text, "site.example");
        }
        // One cut in the middle of a character is still looked at.
        const auto cut = n.arrive({"https://x.example/?key=secret" + QString(170, 'x') + smile + smile});
        QCOMPARE(cut.size(), 1);
        QCOMPARE(cut.first().text, "site.example");
        for (const auto& name : {"What's new? A/B=C", "owner/repo#123: Fix a = b", "Node.js 24, ask me@example.org", "Why? 10:30 and/or 1.5 @ home", "50% off: 100%25 wool", "Node.jsとは？5分でわかる入門",
                                 "iPhone/iPadの新機能は？Appleが発表", "AI/机器学习是什么？3个要点", "新製品発表会 19：00～@渋谷",
                                 "Alice (@alice@host.example)"}) {
            const auto one = n.arrive({name});
            QCOMPARE(one.size(), 1);
            QCOMPARE(one.first().text, name);
        }
        // A feed without a name of its own.
        auto feed = *n.e.store.feed(n.feed);
        feed.title.clear();
        QVERIFY(n.e.store.editFeedDetails(feed, false));
        const auto unnamed = n.arrive({"Unnamed"});
        QCOMPARE(unnamed.size(), 1);
        QCOMPARE(unnamed.first().title, "x");
        feed.title = "Mine https://user:secret@x/feed";
        QVERIFY(n.e.store.editFeedDetails(feed, false));
        const auto named = n.arrive({"Named"});
        QCOMPARE(named.size(), 1);
        QCOMPARE(named.first().title, "x");
        feed.title = "secret@x";
        QVERIFY(n.e.store.editFeedDetails(feed, false));
        const auto token = n.arrive({"Token"});
        QCOMPARE(token.size(), 1);
        QCOMPARE(token.first().title, "x");
        // Parts of an article's or its feed's address, in the name of either.
        for (const auto& [title, url, host] : {std::tuple{"secret@private.example", "https://blog.example/a", "blog.example"},
                                               std::tuple{"token@xn--bcher-kva.de", "https://token@xn--bcher-kva.de/b", "bücher.de"},
                                               std::tuple{"例子.中国/新闻?密钥=abcdef123", "https://例子.中国/新闻?密钥=abcdef123", "例子.中国"},
                                               std::tuple{"密钥？密钥=abc", "https://blog.example/c?密钥=abc", "blog.example"},
                                               std::tuple{"by token@blog.example", "https://token:x-oauth-basic@blog.example/d", "blog.example"},
                                               std::tuple{"what?a=b", "", "x"},
                                               std::tuple{"blog.example/private/abc", "https://blog.example/private/abc", "blog.example"},
                                               std::tuple{"blog.example:8443/private/key", "https://blog.example:8443/private/key", "blog.example"},
                                               std::tuple{"xn--bcher-kva.de/rss/key", "https://xn--bcher-kva.de/rss/key", "bücher.de"},
                                               std::tuple{"/r/linux weekly", "https://blog.example/r/linux", "/r/linux weekly"}}) {
            ParsedItem it; it.guid = it.title = QString::fromUtf8(title); it.url = QString::fromUtf8(url); it.publishedAt = QDateTime::currentDateTimeUtc();
            n.items << it;
            const auto one = n.arrive({});
            QCOMPARE(one.size(), 1);
            QCOMPARE(one.first().text, QString::fromUtf8(host));
        }
        feed.title = "other@private.example";
        QVERIFY(n.e.store.editFeedDetails(feed, false));
        ParsedItem it; it.guid = it.title = "Post"; it.url = "https://other@private.example/post"; it.publishedAt = QDateTime::currentDateTimeUtc();
        n.items << it;
        const auto post = n.arrive({});
        QCOMPARE(post.size(), 1);
        QCOMPARE(post.first().title, "x");
        QCOMPARE(post.first().text, "Post");
        it.guid = "Post 2"; it.url += "2";
        n.items << it;
        const auto many = n.arrive({"A", "B", "C"});
        QCOMPARE(many.size(), 1);
        QCOMPARE(many.first().text, "x");
    }
    void aNotificationOpensItsArticle() {
        News n;
        QCOMPARE(n.e.c.setAnnounces(n.scope(), true), QString());
        n.arrive({"Backlog"});
        const auto shown = n.arrive({"One", "Two"});
        QCOMPARE(shown.size(), 2);
        QSignalSpy raise(&n.e.c, &AppController::raiseRequested), opened(&n.e.c, &AppController::articleOpenRequested);
        emit n.desktop->chosen(shown.first().target);
        QCOMPARE(opened.size(), 1);
        QCOMPARE(opened.first().first().toLongLong(), shown.first().target);
        QCOMPARE(raise.size(), 1);
        emit n.desktop->chosen(0);                                         // a summary
        QCOMPARE(raise.size(), 2);
        QVERIFY(n.e.store.removeFeed(n.feed));
        emit n.desktop->chosen(shown.last().target);
        QCOMPARE(raise.size(), 3);
        QCOMPARE(opened.size(), 1);
    }
    // The menu of a feed or folder and the rules in Settings are one thing.
    void theMenuAndTheRulesAgree() {
        News n;
        auto& c = n.e.c;
        FolderRecord work; work.accountId = n.e.local(); work.title = "Work";
        const auto folder = "folder:" + QString::number(n.e.store.upsertFolder(work));
        for (const auto& scope : {n.scope(), folder}) {
            QVERIFY(!c.announces(scope));
            QCOMPARE(c.setAnnounces(scope, true), QString());
            QVERIFY(c.announces(scope));
            const auto rule = c.hideRules().last().toMap();
            QVERIFY(rule["acts"].toBool() && rule["notify"].toBool() && rule["enabled"].toBool() && rule["pattern"].toString().isEmpty());
            QCOMPARE(rule["scope"].toString(), scope);
        }
        QCOMPARE(c.hideRules().size(), 2);
        const auto rule = c.hideRules().first().toMap();
        QCOMPARE(c.setHideRuleEnabled(rule["id"], false), QString());      // in Settings
        QVERIFY(!c.announces(n.scope()) && c.announces(folder));
        QCOMPARE(c.setAnnounces(n.scope(), true), QString());              // the same rule again, not a second one
        QVERIFY(c.hideRules().first().toMap()["enabled"].toBool());
        QCOMPARE(c.setAnnounces(n.scope(), false), QString());
        QVERIFY(!c.announces(n.scope()) && !c.hideRules().first().toMap()["enabled"].toBool());
        QCOMPARE(c.hideRules().size(), 2);
        QVERIFY(c.removeHideRule(rule["id"]));

        // A rule that does more keeps the rest, and is not switched on for what else it does.
        FilterRule more; more.kind = FilterRule::Kind::Act; more.star = more.notify = true; more.feedId = n.feed;
        more.id = n.e.store.saveFilterRule(more).id;
        QVERIFY(c.announces(n.scope()));
        QCOMPARE(c.setAnnounces(n.scope(), false), QString());
        QVERIFY(!c.announces(n.scope()));
        more.notify = false;
        QVERIFY(n.e.store.filterRules().contains(more));
        more.notify = true; more.enabled = false;
        QVERIFY(n.e.store.saveFilterRule(more).error.isEmpty());
        QCOMPARE(c.setAnnounces(n.scope(), true), QString());
        QVERIFY(c.announces(n.scope()));
        QVERIFY(n.e.store.filterRules().contains(more));
        // Off and on again beside rules that act on the same articles: the one that marks them read announces them.
        QCOMPARE(c.setAnnounces(n.scope(), false), QString());
        FilterRule read; read.kind = FilterRule::Kind::Act; read.markRead = true; read.feedId = n.feed;
        read.id = n.e.store.saveFilterRule(read).id;
        const auto count = c.hideRules().size();
        n.arrive({"Backlog"});
        QCOMPARE(c.setAnnounces(n.scope(), true), QString());
        QCOMPARE(c.hideRules().size(), count);
        QCOMPARE(n.arrive({"News"}).size(), 1);
        QCOMPARE(c.setAnnounces(n.scope(), false), QString());
        QVERIFY(n.e.store.filterRules().contains(read));
        QCOMPARE(n.arrive({"More"}).size(), 0);
        QVERIFY(c.removeHideRule(read.id));
        // One with a pattern announces some articles, not the feed.
        FilterRule some; some.pattern = "rust"; some.kind = FilterRule::Kind::Act; some.notify = true; some.feedId = n.feed;
        QVERIFY(n.e.store.saveFilterRule(some).error.isEmpty());
        QVERIFY(!c.announces(n.scope()));
        // A feed that is gone.
        QVERIFY(n.e.store.removeFeed(n.feed));
        QVERIFY(!c.setAnnounces(n.scope(), true).isEmpty());
        QVERIFY(!c.announces(n.scope()));
    }
    void aCorrectedAddressAnnouncesWhatItBrings() {
        News n;
        FakeHttpServer server;
        const auto feed = [](const QByteArray& items) { return "<rss><channel>" + items + "</channel></rss>"; };
        server.routeStatic("/one", 302, {}, {{"Location", "/feed"}});
        server.routeStatic("/two", 302, {}, {{"Location", "/feed"}});
        server.routeStatic("/feed", 200, feed("<item><title>Backlog</title><guid>1</guid></item>"));
        QCOMPARE(n.e.c.setAnnounces(n.scope(), true), QString());
        QSignalSpy edited(&n.e.c, &AppController::feedEditFinished);
        n.e.c.editFeed(n.feed, "Daily", server.baseUrl() + "/one", 0);
        QTRY_COMPARE(edited.size(), 1);
        QCOMPARE(n.desktop->shown.size(), 0);                              // another publisher's first articles
        server.routeStatic("/feed", 200, feed("<item><title>Fresh</title><guid>2</guid></item><item><title>Backlog</title><guid>1</guid></item>"));
        n.e.c.editFeed(n.feed, "Daily", server.baseUrl() + "/two", 0);
        QTRY_COMPARE(edited.size(), 2);
        QCOMPARE(edited.last().first().toString(), QString());
        QCOMPARE(n.desktop->shown.size(), 1);
        QCOMPARE(n.desktop->shown.first().text, "Fresh");
        // One older than the library's limits stays while it is announced, also with a cleaning under way.
        FilterRule rule; rule.kind = FilterRule::Kind::Act; rule.notify = rule.markRead = true; rule.feedId = n.feed;
        QVERIFY(n.e.store.saveFilterRule(rule).error.isEmpty());
        const auto then = QDateTime::currentDateTimeUtc().addDays(-40).toString(Qt::RFC2822Date).toUtf8();
        server.routeStatic("/feed", 200, feed("<item><title>Old</title><guid>3</guid><pubDate>" + then + "</pubDate></item><item><title>Backlog</title><guid>1</guid></item>"));
        n.e.c.editFeed(n.feed, "Daily", server.baseUrl() + "/one", 0);
        QTRY_COMPARE(edited.size(), 3);
        QCOMPARE(n.desktop->shown.size(), 2);
        QCOMPARE(n.desktop->shown.last().text, "Old");
        const auto old = n.desktop->shown.last().target;
        n.e.engine.setRetentionDays(30);
        AccountRecord other; other.kind = "miniflux"; other.name = "Other"; other.endpoint = "https://rss.example"; other.username = "7";
        other.id = n.e.store.addAccount(other);
        QVERIFY(other.id);
        FeedRecord elsewhere; elsewhere.accountId = other.id; elsewhere.url = "https://other.example/feed";
        QSignalSpy finished(&n.e.engine, &SyncEngine::finished);
        n.e.engine.refreshFeed(n.e.store.upsertFeed(elsewhere));           // one of another account changes nothing
        QTRY_VERIFY(finished.size() > 0);
        n.arrive({});
        QVERIFY(n.e.store.article(old));
    }
    // Old for the library's limits, but new here: a click still finds it. The next cleaning takes it.
    void anOldArticleStaysWhileItIsAnnounced() {
        News n;
        n.arrive({"Backlog"});
        FilterRule rule; rule.kind = FilterRule::Kind::Act; rule.notify = rule.markRead = true; rule.feedId = n.feed;
        QVERIFY(n.e.store.saveFilterRule(rule).error.isEmpty());
        qint64 day = 2;
        n.e.engine.setClock([&day] { return QDateTime::currentSecsSinceEpoch() + day * 86400; });
        n.e.engine.setRetentionDays(30);
        ParsedItem old; old.guid = old.title = "Old"; old.publishedAt = QDateTime::currentDateTimeUtc().addDays(-40);
        n.items << old;
        const auto shown = n.arrive({});
        QCOMPARE(shown.size(), 1);
        QCOMPARE(shown.first().text, "Old");
        QSignalSpy opened(&n.e.c, &AppController::articleOpenRequested);
        emit n.desktop->chosen(shown.first().target);
        QCOMPARE(opened.size(), 1);
        day = 4;
        QCOMPARE(n.arrive({}).size(), 0);
        QVERIFY(!n.e.store.article(shown.first().target));
    }
    void withoutNotificationsRulesStillAct() {
        News n(false);                                                       // as on a system that Rill cannot notify on
        QCOMPARE(n.e.c.notifications(), QString());
        n.arrive({"Backlog"});
        FilterRule rule; rule.kind = FilterRule::Kind::Act; rule.notify = rule.star = rule.markRead = true; rule.feedId = n.feed;
        QVERIFY(n.e.store.saveFilterRule(rule).error.isEmpty());
        n.arrive({"News"});
        const auto starred = n.e.store.articles({ViewKind::Feed, n.feed, 0, ViewFilter::Starred});
        QCOMPARE(starred.size(), 1);
        QVERIFY(starred.first().title == "News" && starred.first().isRead);
    }
    void ruleScopesListAccountsFoldersAndFeedsInTheirPlaces() {
        Env e;
        FolderRecord folder; folder.accountId = e.local(); folder.title = "News";
        const auto news = e.store.upsertFolder(folder);
        folder.title = "Tech"; folder.parentId = news;
        const auto tech = e.store.upsertFolder(folder);
        FeedRecord feed; feed.accountId = e.local(); feed.url = "https://ars.example/feed"; feed.title = "Ars"; feed.folderId = tech;
        const auto ars = e.store.upsertFeed(feed);
        // Neighbors of the same name get what tells them apart.
        folder.title = "Twins"; folder.parentId = news;
        const auto twins = e.store.upsertFolder(folder);
        feed.folderId = twins; feed.title = "News"; feed.url = "https://user:secret@one.example/feed";
        const auto one = e.store.upsertFeed(feed);
        feed.url = "https://two.example/feed?tag=a";
        const auto two = e.store.upsertFeed(feed);
        feed.url = "http://one.example/feed";
        const auto plain = e.store.upsertFeed(feed);
        feed.url = "https://other:secret@one.example/feed";
        const auto other = e.store.upsertFeed(feed);
        feed.url = "https://untitled.example/feed"; feed.title.clear(); feed.folderId.reset();
        const auto untitled = e.store.upsertFeed(feed);
        AccountRecord account; account.kind = "freshrss"; account.name = "Work"; account.endpoint = "https://a.example"; account.username = "me";
        const auto first = rill::AccountFixture::insert(e.store, account);
        account.endpoint = "https://b.example";
        const auto second = rill::AccountFixture::insert(e.store, account);
        QStringList got;
        for (const auto& value : e.c.ruleScopes()) {
            const auto scope = value.toMap();
            got << QStringList{scope["key"].toString(), scope["name"].toString(), scope["kind"].toString(),
                               scope["depth"].toString(), scope["path"].toString()}.join('|');
        }
        const auto key = [](const char* kind, qint64 id) { return QString::fromLatin1(kind) + ':' + QString::number(id); };
        const auto untitledName = displayTitle(*e.store.feed(untitled));
        QCOMPARE(got, QStringList({
            "|Everywhere||0|Everywhere",
            key("account", e.local()) + "|Local|account|0|Local",
            key("folder", news) + "|News|folder|1|Local › News",
            key("folder", tech) + "|Tech|folder|2|Local › News › Tech",
            key("feed", ars) + "|Ars|feed|3|Local › News › Tech › Ars",
            key("folder", twins) + "|Twins|folder|2|Local › News › Twins",
            key("feed", one) + "|News · https://one.example/feed|feed|3|Local › News › Twins › News · https://one.example/feed",
            key("feed", two) + "|News · https://two.example/feed?tag=a|feed|3|Local › News › Twins › News · https://two.example/feed?tag=a",
            key("feed", plain) + "|News · http://one.example/feed|feed|3|Local › News › Twins › News · http://one.example/feed",
            key("feed", other) + "|News · https://one.example/feed (2)|feed|3|Local › News › Twins › News · https://one.example/feed (2)",
            key("feed", untitled) + '|' + untitledName + "|feed|1|Local › " + untitledName,
            // Two accounts of the same name are told apart by where they are. Read Later is never matched.
            key("account", first) + "|Work · me@a.example|account|0|Work · me@a.example",
            key("account", second) + "|Work · me@b.example|account|0|Work · me@b.example"}));
    }
    void numberedPlacesNeverShareAName() {
        Env e;
        FolderRecord folder; folder.accountId = e.local();
        folder.title = "Tmp";
        const auto tmp = e.store.upsertFolder(folder);
        for (const auto* title : {"News", "News (2)"}) { folder.title = title; QVERIFY(e.store.upsertFolder(folder)); }
        folder.title = "News"; folder.parentId = tmp;
        QVERIFY(e.store.upsertFolder(folder));
        QVERIFY(e.c.removeFolder(tmp));                       // its News moves next to the other one
        // Nor does a feed that is called like the label of a folder.
        FeedRecord feed; feed.accountId = e.local(); feed.url = "https://x/feed"; feed.title = "News (folder)";
        QVERIFY(e.store.upsertFeed(feed));
        feed.url = "https://y/feed"; feed.title = "News";
        QVERIFY(e.store.upsertFeed(feed));
        QStringList labels;
        for (const auto& value : e.c.ruleScopes()) {
            const auto scope = value.toMap();
            if (scope["depth"].toInt() == 1) labels << scope["name"].toString() + scope["suffix"].toString();
        }
        labels.sort();
        QCOMPARE(labels, QStringList({"News", "News (2) (folder)", "News (3) (folder)", "News (folder)", "News (folder) (feed)"}));
    }
    void placesKeepUnusualNames() {
        Env e;
        FolderRecord folder; folder.accountId = e.local(); folder.title = "Top %1";
        const auto top = e.store.upsertFolder(folder);
        FeedRecord feed; feed.accountId = e.local(); feed.url = "https://x/feed"; feed.title = "Tech"; feed.folderId = top;
        QVERIFY(e.store.upsertFeed(feed));
        feed.url = "https://y/feed"; feed.title = "Top %1 › Tech"; feed.folderId.reset();
        QVERIFY(e.store.upsertFeed(feed));
        folder.title = "Tmp";
        const auto tmp = e.store.upsertFolder(folder);
        folder.title = "Top %1"; folder.parentId = tmp;
        QVERIFY(e.store.upsertFolder(folder));
        QVERIFY(e.c.removeFolder(tmp));
        QStringList paths;
        for (const auto& scope : e.c.ruleScopes()) paths << scope.toMap()["path"].toString();
        paths.sort();
        QCOMPARE(paths, QStringList({"Everywhere", "Local", "Local › Top %1", "Local › Top %1 (2)", "Local › Top %1 › Tech",
                                     "Local › “Top %1 › Tech”"}));
    }
    void removalSaysHowManyRulesGoWithIt() {
        Env e;
        FolderRecord folder; folder.accountId = e.local(); folder.title = "News";
        const auto news = e.store.upsertFolder(folder);
        folder.title = "Tech"; folder.parentId = news;
        const auto tech = e.store.upsertFolder(folder);
        FeedRecord feed; feed.accountId = e.local(); feed.url = "https://ars.example/feed"; feed.title = "Ars"; feed.folderId = tech;
        const auto ars = e.store.upsertFeed(feed);
        AccountRecord account; account.kind = "freshrss"; account.name = "Work";
        const auto work = rill::AccountFixture::insert(e.store, account);
        const auto limited = [&](const char* to, qint64 id) {
            return e.c.saveHideRule({{"pattern", "ad"}, {"title", true}, {"scope", id ? QString::fromLatin1(to) + ':' + QString::number(id) : QString()}});
        };
        for (const auto& [to, id] : {std::pair{"feed", ars}, {"feed", ars}, {"folder", tech}, {"folder", news}, {"account", e.local()}, {"account", work}, {"feed", 0}})
            QCOMPARE(limited(to, id), QString());
        QCOMPARE(e.c.rulesLimitedTo("feed", ars), 2);
        QCOMPARE(e.c.rulesLimitedTo("folder", tech), 1);      // its feeds and subfolders move up and keep their rules
        QCOMPARE(e.c.rulesLimitedTo("folder", news), 1);
        QCOMPARE(e.c.rulesLimitedTo("account", e.local()), 5);
        QCOMPARE(e.c.rulesLimitedTo("account", work), 1);
        // A rule made after the question was shown is asked about before it goes.
        const auto shown = e.c.removalCounts(ars);
        QCOMPARE(shown["rules"].toInt(), 2);
        QCOMPARE(limited("feed", ars), QString());
        QVERIFY(!e.c.removeFeed(ars, shown));
        const auto now = e.c.removalCounts(ars);
        QCOMPARE(now["rules"].toInt(), 3);
        QVERIFY(now["token"] != shown["token"]);
        // What was announced is what goes.
        QVERIFY(e.c.removeFeed(ars, now));
        QCOMPARE(e.c.hideRules().size(), 5);
        QVERIFY(e.c.removeFolder(news));
        QCOMPARE(e.c.hideRules().size(), 4);
        const auto left = e.c.rulesLimitedTo("account", e.local());
        QCOMPARE(left, 2);
        QVERIFY(e.store.removeAccount(e.local()));
        QCOMPARE(e.c.hideRules().size(), 4 - left);
    }
    void aRuleWithoutAPatternNeedsAFeedOrFolder() {
        Env e;
        const auto feed = e.addFeedWithArticles("https://x/feed", 1);
        QVariantMap rule{{"pattern", " "}, {"title", true}, {"acts", true}, {"star", true}};
        for (const auto& scope : {QString(), "account:" + QString::number(e.local())}) {
            rule["scope"] = scope;
            QCOMPARE(e.c.saveHideRule(rule), QString("Enter a word, phrase or regular expression. Only a rule that acts on new articles in one folder or feed can go without one."));
        }
        rule["scope"] = "feed:" + QString::number(feed); rule["star"] = false;
        QCOMPARE(e.c.saveHideRule(rule), QString("Choose what the rule does with new articles."));
        rule["star"] = true;
        QCOMPARE(e.c.saveHideRule(rule), QString());
        rule["acts"] = false;
        QVERIFY(e.c.saveHideRule(rule).startsWith("Enter a word"));
        QCOMPARE(e.c.hideRules().size(), 1);
    }
    void hideRuleApiValidatesAndPreviews() {
        Env e;
        e.addFeedWithArticles("https://x/feed", 3);
        QVERIFY(e.c.saveHideRule({{"pattern", "(t"}, {"regex", true}, {"title", true}, {"summary", true}, {"enabled", true}}).contains("Invalid"));
        QVERIFY(e.c.hideRules().isEmpty());
        QVERIFY(e.c.saveHideRule({{"pattern", "t1"}, {"regex", false}, {"title", true}, {"summary", true}, {"enabled", true}}).isEmpty());
        const auto rule = e.c.hideRules().first().toMap();
        QCOMPARE(rule.value("pattern").toString(), "t1");
        QVERIFY(rule.value("enabled").toBool());
        QCOMPARE(e.c.hideRuleSummary().value("hidden").toInt(), 1);
        QVERIFY(e.c.setHideRuleEnabled(rule.value("id"), false).isEmpty());
        QVERIFY(!e.c.hideRules().first().toMap().value("enabled").toBool());
        QCOMPARE(e.c.hideRuleSummary().value("hidden").toInt(), 0);
        auto edited = rule; edited["pattern"] = "t2";
        QVERIFY(e.c.saveHideRule(edited).isEmpty());
        QCOMPARE(e.c.hideRules().size(), 1);
        QCOMPARE(e.c.hideRules().first().toMap().value("pattern").toString(), "t2");
        QVERIFY(e.c.removeHideRule(rule.value("id")));
        QVERIFY(e.c.hideRules().isEmpty());
        QVERIFY(!e.c.removeHideRule(rule.value("id")));
    }
    void todayFollowsAnOvernightResume() {
        Env e;
        const QTimeZone zone("Europe/Bratislava");
        QDateTime now({2026, 3, 28}, {23, 30}, zone);                // the night the clocks go forward
        e.c.setDayCheckInterval(10);
        e.c.setClock([&now] { return now; });
        addDated(e.store, e.local(), "https://x/feed", {
            {"saturday", QDateTime({2026, 3, 28}, {12, 0}, zone)},
            {"before midnight", QDateTime({2026, 3, 28}, {23, 59, 59}, zone)},
            {"midnight", QDateTime({2026, 3, 29}, {0, 0}, zone)},
            {"after the change", QDateTime({2026, 3, 29}, {3, 30}, zone)},
            {"later today", QDateTime({2026, 3, 29}, {20, 0}, zone)},
            {"next midnight", QDateTime({2026, 3, 30}, {0, 0}, zone)},
        });
        e.c.selectView(int(ViewKind::Today), 0);
        QCOMPARE(e.c.viewKind(), int(ViewKind::Today));
        QCOMPARE(listed(*e.c.articles()), QStringList({"before midnight", "saturday"}));
        const int row = e.c.sidebar()->rowForView(int(ViewKind::Today), 0);
        QVERIFY(row >= 0);
        const auto badge = [&] { return e.c.sidebar()->rows().at(row).unread; };
        QCOMPARE(badge(), 2);
        e.c.articles()->setSearchQuery("midnight");
        QCOMPARE(listed(*e.c.articles()), QStringList({"before midnight"}));
        e.c.articles()->setSearchQuery({});
        QSignalSpy viewChanged(&e.c, &AppController::viewChanged);

        now = QDateTime({2026, 3, 29}, {7, 0}, zone);               // the laptop wakes up after the night
        QTRY_COMPARE(listed(*e.c.articles()), QStringList({"later today", "after the change", "midnight"}));
        QCOMPARE(badge(), 3);
        QCOMPARE(e.c.viewKind(), int(ViewKind::Today));
        QCOMPARE(viewChanged.count(), 0);                            // the same view, so the reader stays open
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Today), 0), 3);
    }
    void todayRollsOverAtMidnight() {
        // A long interval leaves only the timer armed for midnight.
        Env e;
        const QTimeZone zone("Europe/Bratislava");
        const QDateTime start({2026, 10, 25}, {23, 59, 58}, zone);   // room for a slow setup
        QElapsedTimer elapsed;
        elapsed.start();
        e.c.setDayCheckInterval(3600 * 1000);
        e.c.setClock([&] { return start.addMSecs(elapsed.elapsed()); });
        addDated(e.store, e.local(), "https://x/feed", {
            {"sunday", QDateTime({2026, 10, 25}, {2, 30}, zone)},
            {"monday", QDateTime({2026, 10, 26}, {0, 0}, zone)},
        });
        e.c.selectView(int(ViewKind::Today), 0);
        QCOMPARE(listed(*e.c.articles()), QStringList({"sunday"}));
        QTRY_COMPARE(listed(*e.c.articles()), QStringList({"monday"}));
    }
    void openingTodayUsesTheCurrentDay() {
        Env e;
        const QTimeZone zone("Europe/Bratislava");
        QDateTime now({2026, 6, 15}, {22, 0}, zone);
        e.c.setDayCheckInterval(3600 * 1000);                        // the timer is still waiting after a resume
        e.c.setClock([&now] { return now; });
        addDated(e.store, e.local(), "https://x/feed", {
            {"monday", QDateTime({2026, 6, 15}, {9, 0}, zone)},
            {"tuesday", QDateTime({2026, 6, 16}, {9, 0}, zone)},
        });
        now = QDateTime({2026, 6, 16}, {10, 0}, zone);
        e.c.selectView(int(ViewKind::Today), 0);
        QCOMPARE(listed(*e.c.articles()), QStringList({"tuesday"}));
        QCOMPARE(e.c.sidebar()->rows().at(e.c.sidebar()->rowForView(int(ViewKind::Today), 0)).unread, 1);
    }
    void switchingModeOrSearchingUsesTheCurrentDay() {
        Env e;
        const QTimeZone zone("Europe/Bratislava");
        QDateTime now({2026, 6, 15}, {22, 0}, zone);
        e.c.setDayCheckInterval(3600 * 1000);                        // the timer is still waiting after a resume
        e.c.setClock([&now] { return now; });
        addDated(e.store, e.local(), "https://x/feed", {
            {"monday story", QDateTime({2026, 6, 15}, {9, 0}, zone)},
            {"tuesday story", QDateTime({2026, 6, 16}, {9, 0}, zone)},
        });
        e.store.setStarred(idOf(e.store, "monday story"), true);
        e.store.setStarred(idOf(e.store, "tuesday story"), true);
        e.c.selectView(int(ViewKind::Today), 0);
        QCOMPARE(listed(*e.c.articles()), QStringList({"monday story"}));
        now = QDateTime({2026, 6, 16}, {10, 0}, zone);
        QVERIFY(e.c.viewMode() != int(ViewFilter::Starred));
        e.c.setViewMode(int(ViewFilter::Starred));                   // the first key after waking up
        QCOMPARE(listed(*e.c.articles()), QStringList({"tuesday story"}));
        now = QDateTime({2026, 6, 17}, {10, 0}, zone);
        e.c.articles()->setSearchQuery("story");
        QCOMPARE(e.c.articles()->view().day, localDay(now));
        QVERIFY(listed(*e.c.articles()).isEmpty());
    }
    void todayFollowsATimeZoneChange() {
        Env e;
        QDateTime now({2026, 6, 15}, {23, 30}, QTimeZone("Europe/Bratislava"));   // 21:30 UTC
        e.c.setDayCheckInterval(10);
        e.c.setClock([&now] { return now; });
        const auto utc = [](int day, int hour) { return QDateTime({2026, 6, day}, {hour, 0}, QTimeZone::UTC); };
        addDated(e.store, e.local(), "https://x/feed", {{"early", utc(15, 6)}, {"noon", utc(15, 10)}, {"evening", utc(15, 22)}});
        e.c.selectView(int(ViewKind::Today), 0);
        QCOMPARE(listed(*e.c.articles()), QStringList({"noon", "early"}));
        now = now.toTimeZone(QTimeZone("America/Los_Angeles"));     // the same moment, 14:30 there
        QTRY_COMPARE(listed(*e.c.articles()), QStringList({"evening", "noon"}));
    }
    void markingTodayReadLeavesYesterdayUntouched() {
        Env e;
        const QTimeZone zone("Europe/Bratislava");
        QDateTime now({2026, 10, 25}, {12, 0}, zone);                // the night the clocks go back
        e.c.setClock([&now] { return now; });
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        const qint64 remote = addDated(e.store, acc, "https://fr/feed", {
            {"remote saturday", QDateTime({2026, 10, 24}, {23, 30}, zone)},
            {"remote midnight", QDateTime({2026, 10, 25}, {0, 0}, zone)},
            {"remote repeated hour", QDateTime({2026, 10, 25}, {2, 30}, zone)},
            {"remote monday", QDateTime({2026, 10, 26}, {0, 0}, zone)},
        });
        addDated(e.store, e.local(), "https://x/feed", {
            {"local saturday", QDateTime({2026, 10, 24}, {10, 0}, zone)},
            {"local sunday", QDateTime({2026, 10, 25}, {22, 0}, zone)},
        });
        e.c.selectView(int(ViewKind::Today), 0);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Today), 0), 3);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Today), 0), 3);
        for (const auto* guid : {"remote saturday", "remote monday", "local saturday"}) QVERIFY2(!e.store.article(idOf(e.store, guid))->isRead, guid);
        for (const auto* guid : {"remote midnight", "remote repeated hour", "local sunday"}) QVERIFY2(e.store.article(idOf(e.store, guid))->isRead, guid);
        // The server's mark-all-as-read has no lower bound: it would also clear Saturday.
        const auto pending = e.store.pendingActions(acc);
        QCOMPARE(pending.size(), 2);
        QSet<qint64> queued;
        for (const auto& p : pending) { QCOMPARE(p.action, "read"); queued << p.articleId.value_or(0); }
        QCOMPARE(queued, QSet<qint64>({idOf(e.store, "remote midnight"), idOf(e.store, "remote repeated hour")}));
        QCOMPARE(e.c.undoMarkRead(), 3);
        QCOMPARE(e.store.pendingActions(acc).size(), 0);

        // Through the confirmation, with the account filter and the Unread switch.
        e.c.setAccountFilter(acc);
        e.c.setViewMode(int(ViewFilter::Unread));
        QCOMPARE(e.c.viewKind(), int(ViewKind::Today));
        QCOMPARE(listed(*e.c.articles()), QStringList({"remote repeated hour", "remote midnight"}));
        QCOMPARE(e.c.prepareMarkAllRead(), 2);
        QCOMPARE(e.c.confirmMarkAllRead(), 2);
        QVERIFY(!e.store.article(idOf(e.store, "local sunday"))->isRead);
        QVERIFY(!e.store.article(idOf(e.store, "remote saturday"))->isRead);
        for (const auto& p : e.store.pendingActions(acc)) QCOMPARE(p.action, "read");
        QCOMPARE(e.store.articles({ViewKind::Feed, remote}).size(), 4);
    }
    void todayConfirmationExpiresAtMidnight() {
        Env e;
        const QTimeZone zone("Europe/Bratislava");
        QDateTime now({2026, 3, 28}, {23, 59}, zone);
        e.c.setDayCheckInterval(3600 * 1000);                        // no timer before the user answers
        e.c.setClock([&now] { return now; });
        addDated(e.store, e.local(), "https://x/feed", {
            {"saturday", QDateTime({2026, 3, 28}, {23, 0}, zone)},
            {"sunday", QDateTime({2026, 3, 29}, {0, 0, 30}, zone)},
        });
        e.c.selectView(int(ViewKind::Today), 0);
        QCOMPARE(e.c.prepareMarkAllRead(), 1);
        now = QDateTime({2026, 3, 29}, {0, 1}, zone);
        QSignalSpy toast(&e.c, &AppController::toast);
        QCOMPARE(e.c.confirmMarkAllRead(), 0);                       // the dialog counted yesterday
        QCOMPARE(toast.count(), 1);
        QVERIFY(toast.first().first().toString().contains("day changed"));
        QVERIFY(!e.store.article(idOf(e.store, "saturday"))->isRead);
        QVERIFY(!e.store.article(idOf(e.store, "sunday"))->isRead);
        QCOMPARE(listed(*e.c.articles()), QStringList({"sunday"}));
        // Counting and marking check the day themselves.
        now = QDateTime({2026, 3, 30}, {0, 1}, zone);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Today), 0), -1);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Today), 0), 0);
        QVERIFY(!e.store.article(idOf(e.store, "sunday"))->isRead);
        QVERIFY(listed(*e.c.articles()).isEmpty());
    }
    void todayConfirmationExpiredByTheTimerSaysSo() {
        // The usual case: the window is awake with the dialog open, and the timer moves Today first.
        Env e;
        const QTimeZone zone("Europe/Bratislava");
        QDateTime now({2026, 10, 25}, {23, 59}, zone);
        e.c.setDayCheckInterval(10);
        e.c.setClock([&now] { return now; });
        addDated(e.store, e.local(), "https://x/feed", {
            {"sunday", QDateTime({2026, 10, 25}, {23, 0}, zone)},
            {"monday", QDateTime({2026, 10, 26}, {0, 0, 30}, zone)},
        });
        e.c.selectView(int(ViewKind::Today), 0);
        QCOMPARE(e.c.prepareMarkAllRead(), 1);
        now = QDateTime({2026, 10, 26}, {0, 1}, zone);
        QTRY_COMPARE(listed(*e.c.articles()), QStringList({"monday"}));
        QSignalSpy toast(&e.c, &AppController::toast);
        QCOMPARE(e.c.confirmMarkAllRead(), 0);
        QCOMPARE(toast.count(), 1);
        QVERIFY(!e.store.article(idOf(e.store, "sunday"))->isRead);
        QVERIFY(!e.store.article(idOf(e.store, "monday"))->isRead);
        // A cancelled or answered confirmation leaves nothing behind for the next one.
        QCOMPARE(e.c.confirmMarkAllRead(), 0);
        QCOMPARE(toast.count(), 1);
        QCOMPARE(e.c.prepareMarkAllRead(), 1);
        e.c.cancelMarkAllRead();
        now = QDateTime({2026, 10, 27}, {0, 1}, zone);
        QTRY_VERIFY(listed(*e.c.articles()).isEmpty());
        QCOMPARE(e.c.confirmMarkAllRead(), 0);
        QCOMPARE(toast.count(), 1);
    }
    void markingTodayReadRightAfterAWakeMarksNothingUnseen() {
        // With few articles there is no confirmation: the count and the mark follow each other.
        Env e;
        const QTimeZone zone("Europe/Bratislava");
        QDateTime now({2026, 6, 15}, {23, 0}, zone);
        e.c.setDayCheckInterval(3600 * 1000);                        // the timer is still waiting after a resume
        e.c.setClock([&now] { return now; });
        addDated(e.store, e.local(), "https://x/feed", {
            {"monday", QDateTime({2026, 6, 15}, {9, 0}, zone)},
            {"tuesday", QDateTime({2026, 6, 16}, {6, 0}, zone)},
            {"wednesday", QDateTime({2026, 6, 17}, {7, 0}, zone)},
            {"monday again", QDateTime({2026, 6, 19}, {7, 0}, zone)},
        });
        e.c.selectView(int(ViewKind::Today), 0);
        QCOMPARE(listed(*e.c.articles()), QStringList({"monday"}));
        now = QDateTime({2026, 6, 16}, {8, 0}, zone);               // the user presses A on yesterday's list
        QSignalSpy toast(&e.c, &AppController::toast);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Today), 0), -1);   // Main.qml stops there
        QCOMPARE(toast.count(), 1);
        QVERIFY(toast.first().first().toString().contains("day changed"));
        QCOMPARE(listed(*e.c.articles()), QStringList({"tuesday"}));
        QVERIFY(!e.store.article(idOf(e.store, "tuesday"))->isRead);
        // Pressing A again now acts on the day on screen.
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Today), 0), 1);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Today), 0), 1);
        QVERIFY(e.store.article(idOf(e.store, "tuesday"))->isRead);
        QVERIFY(!e.store.article(idOf(e.store, "monday"))->isRead);
        // The same holds when the count is skipped or a search confirms at once.
        now = QDateTime({2026, 6, 17}, {8, 0}, zone);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Today), 0), 0);
        QVERIFY(!e.store.article(idOf(e.store, "wednesday"))->isRead);
        now = QDateTime({2026, 6, 18}, {8, 0}, zone);
        e.c.articles()->setSearchQuery("monday");
        now = QDateTime({2026, 6, 19}, {8, 0}, zone);
        QCOMPARE(e.c.prepareMarkAllRead(), -1);
        QCOMPARE(e.c.confirmMarkAllRead(), 0);
        QCOMPARE(toast.count(), 3);
        QVERIFY(!e.store.article(idOf(e.store, "monday"))->isRead);
        QVERIFY(!e.store.article(idOf(e.store, "monday again"))->isRead);
        // Another view is not affected by Today's day.
        e.c.articles()->setSearchQuery({});
        e.c.selectView(int(ViewKind::All), 0);
        now = QDateTime({2026, 6, 20}, {8, 0}, zone);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::All), 0), 3);
        QCOMPARE(toast.count(), 3);
    }
    void markAllReadCountsAndQueues() {
        Env e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 3);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), feed), 3);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), feed), 3);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), feed), 0);
        QCOMPARE(e.store.pendingActionCount(), 0);                 // local: no queue
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR"; const qint64 frFeed = e.store.upsertFeed(f);
        ParsedItem it; it.guid = "g"; it.title = "g"; e.store.upsertArticles(frFeed, {it}, 1);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), frFeed), 1);
        const auto pending = e.store.pendingActions(acc);
        QCOMPARE(pending.size(), 1);
        QCOMPARE(pending[0].action, "mark_all_read");
        QVERIFY(pending[0].scope.startsWith("feed:" + QString::number(frFeed) + "|"));
    }
    void markAllReadServerCutoffIsTheLastSync() {
        // Items the server crawled after our last sync were never shown here: the server-side cut must
        // stop at that sync, not at `now`, or they'd be marked read unseen.
        Env e;
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; fr.lastSyncAt = 1700000000; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR"; const qint64 frFeed = e.store.upsertFeed(f);
        ParsedItem it; it.guid = "g"; it.title = "g"; e.store.upsertArticles(frFeed, {it}, 1);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), frFeed), 1);
        const auto pending = e.store.pendingActions(acc);
        QCOMPARE(pending.size(), 1);
        QCOMPARE(pending[0].scope, "feed:" + QString::number(frFeed) + "|1700000000");
        QVERIFY(pending[0].createdAt > 1700000000);
    }
    void markAllReadUnreadQueuesOneScopedActionPerAccount() {
        Env e;
        e.addFeedWithArticles("https://x/feed", 2);                  // local: marked, never queued
        const RemoteFixture fx = addRemoteAccounts(e.store);
        const qint64 before = QDateTime::currentSecsSinceEpoch();
        QCOMPARE(e.c.viewMode(), int(ViewFilter::Unread));
        QCOMPARE(e.c.markAllRead(int(ViewKind::All), 0), 7);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::All), 0), 0);
        for (qint64 acc : {fx.accA, fx.accB}) {
            const auto pending = e.store.pendingActions(acc);
            QCOMPARE(pending.size(), 1);
            QCOMPARE(pending[0].action, "mark_all_read");
            QVERIFY(pending[0].scope.startsWith("all|"));
            const qint64 cutoff = pending[0].scope.mid(4).toLongLong();
            QVERIFY(cutoff >= before);
            QCOMPARE(cutoff, pending[0].createdAt);                  // one `now` for the local mark and the server call
        }
        QCOMPARE(e.store.pendingActionCount(), 2);
    }
    void markAllReadUnderAccountFilterQueuesThatAccountOnly() {
        Env e;
        const RemoteFixture fx = addRemoteAccounts(e.store);
        e.c.setAccountFilter(fx.accA);
        QCOMPARE(e.c.markAllRead(int(ViewKind::All), 0), 3);
        QCOMPARE(e.store.pendingActions(fx.accA).size(), 1);
        QCOMPARE(e.store.pendingActions(fx.accA)[0].scope.section('|', 0, 0), "all");
        QVERIFY(e.store.pendingActions(fx.accB).isEmpty());
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, fx.feedB}), 2);
    }
    void failedQueueWriteRollsBackConfirmedReads() {
        QTemporaryDir dir;
        const auto path = dir.filePath("reads.db");
        qint64 accountId = 0;
        {
            Env e(path);
            const auto fx = addRemoteAccounts(e.store);
            accountId = fx.accA;
            QList<ParsedItem> items;
            for (int i = 0; i < 498; ++i) {
                ParsedItem item; item.guid = QString::number(i); item.title = item.guid;
                items << item;
            }
            e.store.upsertArticles(fx.feedA, items, 1);
            e.c.selectView(int(ViewKind::Feed), fx.feedA);
            QCOMPARE(e.c.prepareMarkAllRead(), 501);
            {
                auto db = QSqlDatabase::addDatabase("QSQLITE", "queue_failure");
                db.setDatabaseName(path);
                QVERIFY(db.open());
                QSqlQuery q(db);
                QVERIFY(q.exec("CREATE TRIGGER reject_late BEFORE INSERT ON pending_actions "
                               "WHEN (SELECT COUNT(*) FROM pending_actions) >= 500 BEGIN SELECT RAISE(ABORT,'stop'); END"));
                QSignalSpy changed(&e.store, &Store::articlesChanged);
                QCOMPARE(e.c.confirmMarkAllRead(), 0);
                QCOMPARE(changed.count(), 0);
                QCOMPARE(e.store.pendingActionCount(), 0);
                QCOMPARE(e.store.unreadCount({ViewKind::Feed, fx.feedA}), 501);
                QVERIFY(q.exec("DROP TRIGGER reject_late"));
            }
            QSqlDatabase::removeDatabase("queue_failure");
            QCOMPARE(e.c.prepareMarkAllRead(), 501);
            QCOMPARE(e.c.confirmMarkAllRead(), 501);
        }
        Store reopened; QVERIFY(reopened.open(path));
        QCOMPARE(reopened.pendingActions(accountId).size(), 501);
        QCOMPARE(reopened.unreadCounts().perAccount.value(accountId), 0);
    }
    void undoRollsBackAndRetriesAfterQueueFailure() {
        QTemporaryDir tmp;
        const auto path = tmp.filePath("undo.db");
        qint64 account, starred;
        {
            Env e(path);
            const auto fx = addRemoteAccounts(e.store);
            account = fx.accA;
            const auto rows = e.store.articles({ViewKind::Feed, fx.feedA});
            starred = rows[0].id;
            e.c.setStarred(starred, true);
            QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), fx.feedA), 3);
            FakeSource src;
            e.engine.queue().drain(src, account, [](auto r) { QCOMPARE(r.pushed, 2); });
            Store other; QVERIFY(other.open(path));
            other.setRead(rows[1].id, false);
            other.setRead(rows[1].id, true);
            {
                auto db = QSqlDatabase::addDatabase("QSQLITE", "undo_failure");
                db.setDatabaseName(path);
                QVERIFY(db.open());
                QSqlQuery q(db);
                QVERIFY(q.exec("CREATE TRIGGER reject_undo BEFORE INSERT ON pending_actions "
                               "WHEN new.action='unread' BEGIN SELECT RAISE(ABORT,'stop'); END"));
                QSignalSpy changed(&e.store, &Store::articlesChanged);
                QSignalSpy failure(&e.c, &AppController::markReadUndoFailed);
                QCOMPARE(e.c.undoMarkRead(), 0);
                QCOMPARE(failure.size(), 1);
                QCOMPARE(changed.count(), 0);
                QCOMPARE(other.pendingActionCount(), 0);
                QCOMPARE(other.unreadCount({ViewKind::Feed, fx.feedA}), 0);
                QVERIFY(q.exec("DROP TRIGGER reject_undo"));
            }
            QSqlDatabase::removeDatabase("undo_failure");
            QCOMPARE(e.c.undoMarkRead(), 2);
            QVERIFY(other.article(rows[1].id)->isRead);
        }
        Store reopened; QVERIFY(reopened.open(path));
        QVERIFY(reopened.article(starred)->isStarred);
        QVERIFY(!reopened.article(starred)->isRead);
        QCOMPARE(reopened.unreadCounts().perAccount.value(account), 2);
        QCOMPARE(reopened.pendingActions(account).size(), 2);
        for (const auto& action : reopened.pendingActions(account)) QCOMPARE(action.action, "unread");
    }
    void delayedStateCannotOverwriteDeliveredUndo() {
        QTemporaryDir tmp;
        const auto path = tmp.filePath("stale.db");
        Env a(path);
        AccountRecord account; account.kind = "freshrss"; account.name = "FR";
        account.id = rill::AccountFixture::insert(a.store, account);
        FeedRecord f; f.accountId = account.id; f.title = "Feed"; f.url = "https://example.test/items";
        f.id = a.store.upsertFeed(f);
        ArticleRecord item; item.feedId = f.id; item.title = item.guid = item.remoteId = "42";
        item.fetchedAt = item.publishedAt = 1;
        const auto id = a.store.insertRemoteArticle(item);
        struct Delayed : FakeSource {
            using FakeSource::FakeSource;
            Callback<StateSnapshot> reply;
            void fetchStateIds(Callback<StateSnapshot> done) override { reply = std::move(done); }
        };
        Delayed* active = nullptr;
        a.engine.setProviders({{"freshrss", {FreshRssSource::providerCapabilities(), [&](const AccountRecord&, QObject* parent) {
            active = new Delayed(parent);
            active->caps = FreshRssSource::providerCapabilities();
            return active;
        }}}});
        QCOMPARE(a.c.markAllRead(int(ViewKind::Feed), f.id), 1);
        a.engine.refreshAccount(account.id);
        QTRY_VERIFY(active && active->reply);
        QCOMPARE(active->pushed.size(), 1);
        QCOMPARE(a.c.undoMarkRead(), 1);
        Env b(path);
        FakeSource server;
        b.engine.queue().drain(server, account.id, [](auto r) { QCOMPARE(r.pushed, 1); });
        QCOMPARE(server.pushed.first().action, "unread");
        QCOMPARE(a.store.pendingActionCount(), 0);
        StateSnapshot stale; stale.available = true;
        active->reply(Result<StateSnapshot>::success(stale));
        QVERIFY(a.store.article(id));
        QVERIFY(!a.store.article(id)->isRead);
        a.engine.refreshAccount(account.id);
        QTRY_VERIFY(active && active->reply);
        StateSnapshot fresh; fresh.available = true;
        fresh.unreadRemoteIds.insert("42");
        fresh.starredRemoteIds.insert("42");
        active->reply(Result<StateSnapshot>::success(fresh));
        QVERIFY(a.store.article(id)->isStarred);
        QVERIFY(!a.store.article(id)->isRead);
    }
    void undoRevealsUnreadFromAnotherConnection() {
        QTemporaryDir tmp;
        const auto path = tmp.filePath("hidden.db");
        Env a(path);
        const auto feed = a.addFeedWithArticles("https://x/feed", 1);
        a.c.selectView(int(ViewKind::Feed), feed);
        const auto id = a.c.articles()->articleIdAt(0);
        QCOMPARE(a.c.markAllRead(int(ViewKind::Feed), feed), 1);
        a.c.articles()->clearRead();
        QCOMPARE(a.c.articles()->count(), 0);
        Env b(path);
        b.c.setRead(id, false);
        QCOMPARE(a.c.undoMarkRead(), 0);
        QCOMPARE(a.c.articles()->count(), 1);
        QCOMPARE(a.c.articles()->articleIdAt(0), id);
        QVERIFY(!a.c.articles()->isReadAt(0));
    }
    void undoAcrossControllers_data() {
        QTest::addColumn<bool>("confirmed");
        QTest::addColumn<QString>("sequence");
        for (const auto& test : {"stream-in-flight", "later-stream", "undo-both-streams", "recovered-edits",
                                 "stream-lost-reply", "reverse-disjoint-streams"})
            QTest::newRow(test) << false << QString(test);
        for (const auto& test : {"ids-in-flight", "edit-in-flight", "ids-lost-reply"})
            QTest::newRow(test) << true << QString(test);
    }
    void undoAcrossControllers() {
        QFETCH(bool, confirmed);
        QFETCH(QString, sequence);
        QTemporaryDir tmp;
        const auto path = tmp.filePath("shared.db");
        Env a(path);
        FakeGReaderServer srv;
        QNetworkAccessManager nam;
        AccountRecord account; account.kind = "freshrss"; account.name = "FR";
        account.endpoint = srv.baseUrl(); account.authToken = srv.validToken;
        account.id = rill::AccountFixture::insert(a.store, account);
        FeedRecord f; f.accountId = account.id; f.title = "Feed"; f.url = "https://example.test/items";
        f.remoteId = "feed/" + f.url;
        f.id = a.store.upsertFeed(f);
        ArticleRecord item; item.feedId = f.id; item.title = "story";
        item.guid = item.remoteId = "tag:google.com,2005:reader/item/0000000000000001";
        item.fetchedAt = item.publishedAt = 1;
        const auto id = a.store.insertRemoteArticle(item);
        FakeGReaderServer::Item remote; remote.longId = item.remoteId; remote.feedStreamId = f.remoteId;
        srv.items << remote;
        a.c.selectView(int(ViewKind::Feed), f.id);
        if (confirmed) {
            QCOMPARE(a.c.prepareMarkAllRead(), 1);
            QCOMPARE(a.c.confirmMarkAllRead(), 1);
        } else QCOMPARE(a.c.markAllRead(int(ViewKind::Feed), f.id), 1);

        const bool disjoint = sequence == "reverse-disjoint-streams";
        qint64 secondFeed = 0, secondId = 0;
        if (disjoint) {
            FeedRecord other; other.accountId = account.id; other.title = "Other"; other.url = "https://example.test/other";
            other.remoteId = "feed/" + other.url;
            secondFeed = item.feedId = a.store.upsertFeed(other);
            item.guid = item.remoteId = "tag:google.com,2005:reader/item/0000000000000002";
            secondId = a.store.insertRemoteArticle(item);
            remote.longId = item.remoteId; remote.feedStreamId = other.remoteId;
            srv.items << remote;
        }
        Env b(path);
        FreshRssSource source(&nam, account, b.store.feeds(account.id), {});
        std::optional<ActionQueue::DrainResult> result;
        const auto drain = [&] {
            result.reset();
            b.engine.queue().drain(source, account.id, [&](auto r) { result = r; });
        };
        if (disjoint) {
            a.c.setRead(id, false);
            QCOMPARE(b.c.markAllRead(int(ViewKind::Feed), secondFeed), 1);
            a.c.setRead(id, true);
            QCOMPARE(b.c.undoMarkRead(), 1);
            QCOMPARE(a.c.undoMarkRead(), 0);
            a.c.setRead(id, false);
            a.c.setRead(id, true);
            QVERIFY(a.store.article(id)->isRead);
        } else if (sequence == "recovered-edits") {
            a.c.setRead(id, false);
            // Recreate an uncoalesced sequence left by earlier queue writers.
            PendingAction edit; edit.accountId = account.id; edit.articleId = id;
            edit.action = "read"; QVERIFY(b.store.enqueueAction(edit));
            edit.action = "unread"; QVERIFY(b.store.enqueueAction(edit));
            QCOMPARE(a.store.pendingActions(account.id).size(), 4);
            QCOMPARE(a.c.undoMarkRead(), 0);
        } else if (sequence.endsWith("lost-reply")) {
            srv.editReply = "invalid";
            drain();
            QTRY_VERIFY(result);
            QCOMPARE(result->failed, 1);
            QVERIFY(srv.items.first().read);
            srv.editReply = "OK";
            QCOMPARE(a.c.undoMarkRead(), 1);
        } else if (sequence == "later-stream" || sequence == "undo-both-streams") {
            const bool edit = sequence == "later-stream";
            b.c.setRead(id, false);
            QCOMPARE(b.c.markAllRead(int(ViewKind::Feed), f.id), 1);
            if (edit) b.c.setRead(id, false);
            QCOMPARE(a.c.undoMarkRead(), 0);
            if (!edit) QCOMPARE(b.c.undoMarkRead(), 1);
        } else {
            drain();
            QVERIFY(!result);
            const bool edit = sequence == "edit-in-flight";
            if (edit) a.c.setRead(id, false);
            QCOMPARE(a.c.undoMarkRead(), edit ? 0 : 1);
            QTRY_VERIFY(result);
            QVERIFY(srv.items.first().read);
        }
        drain();
        QTRY_VERIFY(result);
        QVERIFY(a.store.pendingActions(account.id).isEmpty());
        std::optional<Result<StateSnapshot>> state;
        source.fetchStateIds([&](auto r) { state = r; });
        QTRY_VERIFY(state);
        QVERIFY(state->ok && state->value.available);
        QVERIFY(a.store.applyRemoteState(account.id, state->value.unreadRemoteIds, state->value.starredRemoteIds).ok);
        QCOMPARE(srv.items.first().read, disjoint);
        QCOMPARE(a.store.article(id)->isRead, disjoint);
        if (disjoint) {
            QVERIFY(!srv.items.last().read);
            QVERIFY(!a.store.article(secondId)->isRead);
        }
    }
    void undoRemoteReads_data() {
        QTest::addColumn<bool>("confirmed");
        QTest::addColumn<int>("delivery");
        for (bool confirmed : {false, true}) {
            const QByteArray mode = confirmed ? "ids-" : "stream-";
            QTest::newRow(mode + "offline") << confirmed << 0;
            QTest::newRow(mode + "pushed") << confirmed << 1;
            QTest::newRow(mode + "in-flight") << confirmed << 2;
        }
    }
    void undoRemoteReads() {
        QFETCH(bool, confirmed);
        QFETCH(int, delivery);
        Env e;
        FakeGReaderServer srv;
        QNetworkAccessManager nam;
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.endpoint = srv.baseUrl(); a.authToken = srv.validToken;
        a.id = rill::AccountFixture::insert(e.store, a);
        FeedRecord f; f.accountId = a.id; f.title = "Feed"; f.url = "https://example.test/items";
        f.remoteId = "feed/" + f.url;
        f.id = e.store.upsertFeed(f);
        const auto add = [&](int i, bool read) {
            ArticleRecord item; item.feedId = f.id; item.title = QString::number(i);
            item.guid = item.remoteId = QString("tag:google.com,2005:reader/item/%1").arg(i, 16, 16, QChar('0'));
            item.fetchedAt = item.publishedAt = 1; item.isRead = read;
            FakeGReaderServer::Item remote; remote.longId = item.remoteId; remote.feedStreamId = f.remoteId;
            remote.read = read;
            srv.items << remote;
            return e.store.insertRemoteArticle(item);
        };
        QList<qint64> ids{add(1, false), add(2, false), add(3, false), add(4, true)};
        e.c.selectView(int(ViewKind::Feed), f.id);
        if (confirmed) {
            QCOMPARE(e.c.prepareMarkAllRead(), 3);
            QCOMPARE(e.c.confirmMarkAllRead(), 3);
        } else {
            QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), f.id), 3);
        }
        FreshRssSource source(&nam, *e.store.account(a.id), e.store.feeds(a.id), {});
        std::optional<ActionQueue::DrainResult> result;
        const auto drain = [&] {
            result.reset();
            e.engine.queue().drain(source, a.id, [&](auto r) { result = r; });
        };
        if (delivery) drain();
        if (delivery == 1) {
            QTRY_VERIFY(result);
            QCOMPARE(result->pushed, confirmed ? 3 : 1);
            QVERIFY(srv.items.first().read);
        }
        e.c.setRead(ids[1], false);
        e.c.setRead(ids[1], true);
        e.c.setRead(ids[2], false);
        e.c.setStarred(ids[0], true);
        if (delivery != 2) ids << add(5, false);
        QCOMPARE(e.c.undoMarkRead(), 1);
        if (delivery == 2) QTRY_VERIFY(result);
        if (!delivery) QCOMPARE(e.store.pendingActionCount(), 2); // star and the later read
        drain();
        QTRY_VERIFY(result);
        QVERIFY(e.store.pendingActions(a.id).isEmpty());
        if (!delivery) QVERIFY(srv.markAllCalls.isEmpty());
        for (int i = 0; i < ids.size(); ++i) {
            QCOMPARE(srv.items[i].read, i == 1 || i == 3);
            QCOMPARE(e.store.article(ids[i])->isRead, srv.items[i].read);
        }
        QVERIFY(srv.items[0].starred);
        QVERIFY(e.store.article(ids[0])->isStarred);
    }
    void confirmedRemoteReadsBatchOnlyCapturedItems() {
        Env e;
        FakeGReaderServer srv;
        QNetworkAccessManager nam;
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.endpoint = srv.baseUrl(); a.authToken = srv.validToken;
        a.id = rill::AccountFixture::insert(e.store, a);
        FeedRecord f; f.accountId = a.id; f.title = "Feed"; f.url = "https://example.test/items";
        f.remoteId = "feed/" + f.url;
        f.id = e.store.upsertFeed(f);
        const auto add = [&](int i) {
            ArticleRecord item; item.feedId = f.id; item.title = QString::number(i);
            item.guid = item.remoteId = QString("tag:google.com,2005:reader/item/%1").arg(i, 16, 16, QChar('0'));
            item.fetchedAt = item.publishedAt = 1;
            FakeGReaderServer::Item remote; remote.longId = item.remoteId; remote.feedStreamId = f.remoteId;
            srv.items << remote;
            return e.store.insertRemoteArticle(item);
        };
        QVERIFY(e.store.beginBulk());
        QList<qint64> ids;
        for (int i = 1; i <= 151; ++i) ids << add(i);
        QVERIFY(e.store.endBulk());
        e.c.selectView(int(ViewKind::Feed), f.id);
        QCOMPARE(e.c.prepareMarkAllRead(), 151);
        const auto arrival = add(152);
        QCOMPARE(e.c.confirmMarkAllRead(), 151);
        FreshRssSource source(&nam, *e.store.account(a.id), e.store.feeds(a.id), {});
        auto& queue = e.engine.queue();
        std::optional<ActionQueue::DrainResult> result;
        const auto drain = [&] {
            result.reset();
            queue.drain(source, a.id, [&](auto r) { result = r; });
        };
        srv.overridePath = "/reader/api/0/edit-tag"; srv.overrideStatus = 429; srv.overrideSkip = 1;
        drain();
        QTRY_VERIFY(result);
        QVERIFY(result->stoppedOn.startsWith("network:"));
        QCOMPARE(result->pushed, 100);
        QCOMPARE(e.store.pendingActions(a.id).size(), 51);
        for (const auto& action : e.store.pendingActions(a.id)) QCOMPARE(action.attempts, 0);
        drain();
        e.c.setRead(ids.last(), false); // compensate for an in-flight edit in the second batch
        QTRY_VERIFY(result);
        QCOMPARE(result->pushed, 51);
        QCOMPARE(srv.editCalls.size(), 2);
        QVERIFY(srv.markAllCalls.isEmpty());
        QCOMPARE(e.store.pendingActions(a.id).size(), 1);
        drain();
        QTRY_VERIFY(result);
        QCOMPARE(srv.editCalls.size(), 3);
        QVERIFY(e.store.pendingActions(a.id).isEmpty());
        for (int i = 0; i < srv.items.size(); ++i) QCOMPARE(srv.items[i].read, i < 150);
        QVERIFY(!e.store.article(arrival)->isRead);
    }
    void confirmMarkReadKeepsDescendantSnapshotAcrossRefresh() {
        Env e;
        FolderRecord folder; folder.accountId = e.local(); folder.title = "Root";
        const auto root = e.store.upsertFolder(folder);
        folder.title = "Child"; folder.parentId = root;
        FeedRecord feed; feed.accountId = e.local(); feed.folderId = e.store.upsertFolder(folder);
        feed.url = "https://example.org/items"; feed.title = "Items";
        const auto id = e.store.upsertFeed(feed);
        QList<ParsedItem> items;
        for (int i = 0; i < 1001; ++i) {
            ParsedItem item; item.guid = QString::number(i); item.title = item.guid;
            items << item;
        }
        e.store.upsertArticles(id, items, 1);
        e.c.selectView(int(ViewKind::Folder), root);
        QCOMPARE(e.c.prepareMarkAllRead(), 1001);
        ParsedItem arrival; arrival.guid = "new"; arrival.title = "new";
        e.store.upsertArticles(id, {arrival}, 1);
        e.c.selectView(int(ViewKind::All), 0);
        QCOMPARE(e.c.confirmMarkAllRead(), 1001);
        QCOMPARE(e.c.confirmMarkAllRead(), 0);
        QCOMPARE(e.store.unreadCount({ViewKind::Folder, root}), 1);
        QVERIFY(e.store.pendingActions(e.local()).isEmpty());
    }
    void confirmPreservesLaterUnreadIntent() {
        Env e;
        const auto feed = e.store.feeds(e.store.accountByKind("readlater")->id).first().id;
        const auto now = QDateTime::currentSecsSinceEpoch();
        QList<qint64> ids;
        for (int i = 0; i < 51; ++i)
            ids << e.store.saveReadLater(feed, "https://example.test/" + QString::number(i), now);
        e.c.selectView(int(ViewKind::ReadLater), 0);
        QCOMPARE(e.c.prepareMarkAllRead(), 51);
        QCOMPARE(e.store.saveReadLater(feed, "https://example.test/0", now), ids[0]);
        e.c.handleInstanceMessage("add https://example.test/1");
        e.c.setRead(ids[2], true);
        e.c.setRead(ids[2], false);
        QVERIFY(e.store.beginBulk());
        e.store.setRead(ids[3], false);
        QVERIFY(!e.store.endBulk(false));
        QCOMPARE(e.c.confirmMarkAllRead(), 48);
        for (int i = 0; i < 4; ++i) QCOMPARE(e.store.article(ids[i])->isRead, i == 3);
        QCOMPARE(e.c.prepareMarkAllRead(), 3);
        QCOMPARE(e.c.confirmMarkAllRead(), 3);
    }
    void confirmMarkReadSkipsReadRowsAndQueuesOnlyConfirmedSearchHits() {
        Env e;
        const auto fx = addRemoteAccounts(e.store);
        e.c.selectView(int(ViewKind::Feed), fx.feedA);
        QCOMPARE(e.c.prepareMarkAllRead(), 3);
        e.c.cancelMarkAllRead();
        QCOMPARE(e.c.confirmMarkAllRead(), 0);
        e.c.articles()->setSearchQuery("garden");
        QCOMPARE(e.c.prepareMarkAllRead(), 2);
        const auto stillUnread = e.c.articles()->articleIdAt(1);
        e.store.setRead(e.c.articles()->articleIdAt(0), true);
        e.c.articles()->setSearchQuery("");
        QCOMPARE(e.c.confirmMarkAllRead(), 1);
        const auto actions = e.store.pendingActions(fx.accA);
        QCOMPARE(actions.size(), 1);
        QCOMPARE(actions.first().action, "read");
        QCOMPARE(actions.first().articleId.value_or(0), stillUnread);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, fx.feedA}), 1);
        QVERIFY(e.store.pendingActions(fx.accB).isEmpty());
    }
    void mixedSearchAccountsBeyondTheFirstPage() {
        Env e;
        AccountRecord other; other.name = "Other"; other.kind = "unsupported";
        FeedRecord remote; remote.accountId = rill::AccountFixture::insert(e.store, other); remote.url = "https://other.test/rss";
        remote.id = e.store.upsertFeed(remote);
        ParsedItem old; old.guid = "old"; old.title = "Old content";
        old.publishedAt = QDateTime::fromSecsSinceEpoch(1);
        QCOMPARE(e.store.upsertArticles(remote.id, {old}, 1).inserted, 1);
        const auto local = e.addFeedWithArticles("https://x/feed", 401);
        e.c.selectView(int(ViewKind::All), 0);
        e.c.articles()->setSearchQuery("content");
        QCOMPARE(e.c.articles()->count(), 200);
        for (int i = 0; i < e.c.articles()->count(); ++i)
            QCOMPARE(e.c.articles()->accountIdAt(i), e.local());
        QVERIFY(e.c.hasReadOnlyUnread());
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::All), 0), 401);
        QCOMPARE(e.c.prepareMarkAllRead(), 401);
        QCOMPARE(e.c.confirmMarkAllRead(), 401);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, local}), 0);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, remote.id}), 1);
        QCOMPARE(e.store.pendingActionCount(), 0);
    }
    void searchConfirmationIncludesLaterPagesAndExcludesArrivals() {
        Env e;
        const auto feed = e.addFeedWithArticles("https://x/feed", 401);
        e.c.selectView(int(ViewKind::Feed), feed);
        e.c.articles()->setSearchQuery("content");
        QCOMPARE(e.c.articles()->count(), 200);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), feed), 401);
        QCOMPARE(e.c.prepareMarkAllRead(), 401);
        QCOMPARE(e.c.articles()->count(), 200);
        ParsedItem late; late.guid = "new"; late.title = "Content arrives";
        QCOMPARE(e.store.upsertArticles(feed, {late}, 2).inserted, 1);
        e.c.articles()->setSearchQuery("arrives");
        QCOMPARE(e.c.confirmMarkAllRead(), 401);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, feed}), 1);
        QVERIFY(!e.c.articles()->isReadAt(0));
        QCOMPARE(e.c.undoMarkRead(), 401);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, feed}), 402);
    }
    void correctedSearchKeepsConfirmedAccountAndPhrase() {
        Env e;
        const auto fx = addRemoteAccounts(e.store);
        ParsedItem hit; hit.guid = "hit"; hit.title = "Agentic gpt-4";
        ParsedItem other; other.guid = "other"; other.title = "Agentic 4 before gpt";
        QCOMPARE(e.store.upsertArticles(fx.feedA, {hit, other}, 2).inserted, 2);
        ParsedItem literal; literal.guid = "literal"; literal.title = "Agentc gpt-4";
        QCOMPARE(e.store.upsertArticles(fx.feedB, {literal}, 2).inserted, 1);
        e.c.selectView(int(ViewKind::Feed), fx.feedA);
        auto* list = e.c.articles();
        list->setSearchQuery("agentc gpt-4");
        QCOMPARE(list->count(), 1);
        const auto confirmed = list->articleIdAt(0);
        QCOMPARE(e.c.prepareMarkAllRead(), 1);
        // A sync changes which article would be selected by a fresh search.
        QCOMPARE(e.store.upsertArticles(fx.feedA, {literal}, 3).inserted, 1);
        QCOMPARE(list->count(), 1);
        const auto arrival = list->articleIdAt(0);
        QVERIFY(arrival != confirmed);
        QCOMPARE(e.c.confirmMarkAllRead(), 1);
        QVERIFY(e.store.article(confirmed)->isRead);
        QVERIFY(!e.store.article(arrival)->isRead);
        const auto pending = e.store.pendingActions(fx.accA);
        QCOMPARE(pending.size(), 1);
        QCOMPARE(pending.first().articleId.value_or(0), confirmed);
        QVERIFY(e.store.pendingActions(fx.accB).isEmpty());
    }

    void exactSearchConstrainsReadSnapshot() {
        Env e;
        const auto fx = addRemoteAccounts(e.store);
        ParsedItem item; item.guid = "new"; item.title = "Rusty";
        QCOMPARE(e.store.upsertArticles(fx.feedA, {item}, 2).inserted, 1);
        e.c.selectView(int(ViewKind::Feed), fx.feedA);
        auto* list = e.c.articles();
        list->setSearchQuery("rust");
        QCOMPARE(list->count(), 2);
        list->setExactSearch(true);
        QCOMPARE(list->count(), 1);
        const auto id = list->articleIdAt(0);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), fx.feedA), 1);
        QCOMPARE(e.c.prepareMarkAllRead(), 1);
        list->setExactSearch(false);
        QCOMPARE(e.c.confirmMarkAllRead(), 1);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), fx.feedA), 1);
        const auto pending = e.store.pendingActions(fx.accA);
        QCOMPARE(pending.size(), 1);
        QCOMPARE(pending.first().articleId.value_or(0), id);
    }
    void markAllReadDuringSearchMarksOnlyListedRows() {
        Env e;
        const RemoteFixture fx = addRemoteAccounts(e.store);
        e.c.selectView(int(ViewKind::Feed), fx.feedA);
        e.c.articles()->setSearchQuery("rust");
        QCOMPARE(e.c.articles()->rowCount(), 1);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), fx.feedA), 1);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), fx.feedB), 2);   // not the searched view
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), fx.feedA), 1);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, fx.feedA}), 2);        // the hidden "garden" rows stay unread
        const auto pending = e.store.pendingActions(fx.accA);
        QCOMPARE(pending.size(), 1);
        QCOMPARE(pending[0].action, "read");                         // a hit list has no server-side scope
        QCOMPARE(*pending[0].articleId, e.c.articles()->articleIdAt(0));
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), fx.feedA), 0);
    }
    void invalidViewsAreRejected() {
        Env e;
        e.addFeedWithArticles("https://x/feed", 2);
        e.c.selectView(int(ViewKind::All), 0);
        QSignalSpy viewChanged(&e.c, &AppController::viewChanged);
        e.c.selectView(99, 0);
        e.c.selectView(-1, 0);
        e.c.selectView(int(ViewKind::Feed), 0);
        e.c.selectView(int(ViewKind::Folder), -3);
        QCOMPARE(viewChanged.count(), 0);
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
        QCOMPARE(e.c.articles()->rowCount(), 2);
        QCOMPARE(e.c.unreadCountInView(99, 0), 0);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), 0), 0);
        QCOMPARE(e.c.markAllRead(99, 0), 0);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Folder), 0), 0);
        QCOMPARE(e.store.unreadCount({ViewKind::All}), 2);
    }
    void starredSearchMarksOnlyCurrentlyStarredHits() {
        Env e;
        const auto id = e.addFeedWithArticles("https://x/feed", 2);
        const auto articles = e.store.articles({ViewKind::Feed, id});
        for (const auto& a : articles) e.c.setStarred(a.id, true);
        e.c.setViewMode(int(ViewFilter::Starred));
        e.c.selectView(int(ViewKind::Feed), id);
        e.c.articles()->setSearchQuery("content");
        e.c.setStarred(articles.last().id, false);
        QCOMPARE(e.c.articles()->count(), 2); // sticky for navigation only
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), id), 1);
        QCOMPARE(e.c.prepareMarkAllRead(), 1);
        QCOMPARE(e.c.confirmMarkAllRead(), 1);
        e.c.setRead(articles.first().id, false);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), id), 1);
        QVERIFY(!e.store.article(articles.last().id)->isRead);
    }
    void markAllReadStarredQueuesPerArticle() {
        Env e;
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR"; const qint64 frFeed = e.store.upsertFeed(f);
        ParsedItem a; a.guid = "a"; a.title = "a";
        ParsedItem b; b.guid = "b"; b.title = "b";
        ParsedItem c; c.guid = "c"; c.title = "c";
        e.store.upsertArticles(frFeed, {a, b, c}, 1);
        const auto arts = e.store.articles({ViewKind::Feed, frFeed});
        QCOMPARE(arts.size(), 3);
        const qint64 starredA = arts[0].id, starredB = arts[1].id, unstarred = arts[2].id;
        e.c.setStarred(starredA, true);
        e.c.setStarred(starredB, true);
        e.c.setViewMode(int(ViewFilter::Starred));
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), frFeed), 2);   // what the confirmation counts
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), frFeed), 2);         // the feed has a server stream, starred-in-feed doesn't
        const auto pending = e.store.pendingActions(acc);
        const int readActions = std::count_if(pending.begin(), pending.end(), [](const PendingAction& p) { return p.action == "read"; });
        const int markAllReadActions = std::count_if(pending.begin(), pending.end(), [](const PendingAction& p) { return p.action == "mark_all_read"; });
        QCOMPARE(readActions, 2);
        QCOMPARE(markAllReadActions, 0);
        QVERIFY(!e.store.article(unstarred)->isRead);
        QVERIFY(e.store.article(starredA)->isRead);
        QVERIFY(e.store.article(starredB)->isRead);
    }
    void viewModePersistsAndFilters() {
        Env e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 3);
        const auto arts = e.store.articles({ViewKind::Feed, feed});
        e.c.setRead(arts[0].id, true);
        QCOMPARE(e.c.viewMode(), int(ViewFilter::Unread));            // the default
        QCOMPARE(e.c.sidebar()->mode(), ViewFilter::Unread);
        e.c.selectView(int(ViewKind::All), 0);
        QCOMPARE(e.c.articles()->rowCount(), 2);
        QSignalSpy modeChanged(&e.c, &AppController::viewModeChanged);
        e.c.setViewMode(int(ViewFilter::All));
        QCOMPARE(modeChanged.count(), 1);
        QCOMPARE(e.settings.viewMode(), int(ViewFilter::All));
        QCOMPARE(e.c.sidebar()->mode(), ViewFilter::All);
        QCOMPARE(e.c.articles()->rowCount(), 3);
        e.c.setStarred(arts[1].id, true);
        e.c.setViewMode(int(ViewFilter::Starred));
        QCOMPARE(e.c.articles()->rowCount(), 1);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::All), 0), 1);
        e.c.setViewMode(int(ViewFilter::Starred));                    // unchanged: no signal
        e.c.setViewMode(7);                                           // out of range: ignored
        e.c.setViewMode(-1);
        QCOMPARE(modeChanged.count(), 2);
        QCOMPARE(e.c.viewMode(), int(ViewFilter::Starred));
        Settings reopened(e.dir.path() + "/rill.conf");
        QCOMPARE(reopened.viewMode(), int(ViewFilter::Starred));
    }
    void viewModeKeepsAShownFeedElseFallsBackToTopRow() {
        Env e;
        const qint64 x = e.addFeedWithArticles("https://x/feed", 2);
        const qint64 y = e.addFeedWithArticles("https://y/feed", 2);
        for (const auto& a : e.store.articles({ViewKind::Feed, x})) e.c.setRead(a.id, true);
        e.c.setStarred(e.store.articles({ViewKind::Feed, y})[0].id, true);
        e.c.setViewMode(int(ViewFilter::All));
        e.c.selectView(int(ViewKind::Feed), x);
        QSignalSpy viewChanged(&e.c, &AppController::viewChanged);
        e.c.setViewMode(int(ViewFilter::Unread));                     // x has nothing unread: the top row
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
        QVERIFY(viewChanged.count() >= 1);
        e.c.selectView(int(ViewKind::Feed), y);
        e.c.setViewMode(int(ViewFilter::Starred));                    // y has a starred article: stays
        QCOMPARE(e.c.viewKind(), int(ViewKind::Feed));
        QCOMPARE(e.c.viewId(), y);
        QCOMPARE(e.c.articles()->rowCount(), 1);
        e.c.selectView(int(ViewKind::Feed), x);                       // hidden in Starred mode: the top row instead
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
    }
    void leavingAReadDownFeedHidesIt() {
        Env e;
        const qint64 x = e.addFeedWithArticles("https://x/feed", 2);
        const qint64 y = e.addFeedWithArticles("https://y/feed", 1);
        const SidebarModel& sb = *e.c.sidebar();
        e.c.selectView(int(ViewKind::Feed), x);
        for (const auto& a : e.store.articles({ViewKind::Feed, x})) e.c.setRead(a.id, true);
        QVERIFY(sb.rowForView(int(ViewKind::Feed), x) >= 0);               // read to zero under the cursor: stays
        e.c.selectView(int(ViewKind::Feed), x);                             // still selectable while shown
        QCOMPARE(e.c.viewKind(), int(ViewKind::Feed));
        e.c.selectView(int(ViewKind::Feed), y);                             // any other view lets it go
        QCOMPARE(sb.rowForView(int(ViewKind::Feed), x), -1);
        QVERIFY(sb.rowForView(int(ViewKind::Feed), y) >= 0);
        e.c.setRead(e.store.articles({ViewKind::Feed, y})[0].id, true);
        QVERIFY(sb.rowForView(int(ViewKind::Feed), y) >= 0);
        e.c.selectView(int(ViewKind::All), 0);
        QCOMPARE(sb.rowForView(int(ViewKind::Feed), y), -1);
        e.c.selectView(int(ViewKind::Feed), x);                             // hidden: the top row instead
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
    }
    void leavingAnUnstarredFeedHidesItInStarredMode() {
        Env e;
        const qint64 x = e.addFeedWithArticles("https://x/feed", 2);
        const qint64 y = e.addFeedWithArticles("https://y/feed", 1);
        const qint64 starX = e.store.articles({ViewKind::Feed, x})[0].id, starY = e.store.articles({ViewKind::Feed, y})[0].id;
        e.c.setStarred(starX, true);
        e.c.setStarred(starY, true);
        e.c.setViewMode(int(ViewFilter::Starred));
        const SidebarModel& sb = *e.c.sidebar();
        e.c.selectView(int(ViewKind::Feed), x);
        e.c.setStarred(starX, false);
        QVERIFY(sb.rowForView(int(ViewKind::Feed), x) >= 0);
        e.c.selectView(int(ViewKind::ReadLater), 0);
        QCOMPARE(sb.rowForView(int(ViewKind::Feed), x), -1);
        e.c.setStarred(starY, false);                                       // not open: hides at once
        QCOMPARE(sb.rowForView(int(ViewKind::Feed), y), -1);
    }
    void viewModeFlipHoldsTheViewThatStays() {
        Env e;
        const qint64 x = e.addFeedWithArticles("https://x/feed", 2);
        const qint64 y = e.addFeedWithArticles("https://y/feed", 1);
        const qint64 star = e.store.articles({ViewKind::Feed, x})[0].id;
        e.c.setStarred(star, true);
        e.c.selectView(int(ViewKind::Feed), x);
        e.c.setViewMode(int(ViewFilter::Starred));                          // x has a starred article: the view stays
        QCOMPARE(e.c.viewId(), x);
        e.c.setStarred(star, false);                                        // and is held: unstarred under the cursor, it stays
        QVERIFY(e.c.sidebar()->rowForView(int(ViewKind::Feed), x) >= 0);
        e.c.selectView(int(ViewKind::Feed), y);                             // y has nothing starred: the top row, and x goes
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
        QCOMPARE(e.c.sidebar()->rowForView(int(ViewKind::Feed), x), -1);
    }
    void accountFilterKeepsTheHold() {
        Env e;
        const qint64 x = e.addFeedWithArticles("https://x/feed", 1);
        e.c.selectView(int(ViewKind::Feed), x);
        e.c.setRead(e.store.articles({ViewKind::Feed, x})[0].id, true);
        e.c.setAccountFilter(e.local());                                    // x's account: the view and its row stay
        QCOMPARE(e.c.viewId(), x);
        QVERIFY(e.c.sidebar()->rowForView(int(ViewKind::Feed), x) >= 0);
        e.c.setAccountFilter(0);
        QVERIFY(e.c.sidebar()->rowForView(int(ViewKind::Feed), x) >= 0);
    }
    void viewModeFlipKeepsTheSearchWhenTheViewStays() {
        Env e;
        const qint64 x = e.addFeedWithArticles("https://x/feed", 3);
        e.c.setViewMode(int(ViewFilter::Unread));
        e.c.selectView(int(ViewKind::Feed), x);
        e.c.articles()->setSearchQuery("content");
        QCOMPARE(e.c.articles()->rowCount(), 3);
        e.c.setRead(e.c.articles()->articleIdAt(0), true);
        e.c.setStarred(e.c.articles()->articleIdAt(1), true);
        QSignalSpy viewChanged(&e.c, &AppController::viewChanged);
        e.c.setViewMode(int(ViewFilter::Starred));                    // x has a starred article: the view stays
        QCOMPARE(viewChanged.count(), 0);
        QCOMPARE(e.c.articles()->searchQuery(), "content");
        QCOMPARE(e.c.articles()->rowCount(), 1);                     // filtered again; the read row's stickiness ends
        e.c.setViewMode(int(ViewFilter::All));
        QCOMPARE(e.c.articles()->rowCount(), 3);
        QCOMPARE(e.c.articles()->searchQuery(), "content");
        e.c.setStarred(e.c.articles()->articleIdAt(1), false);
        e.c.setViewMode(int(ViewFilter::Starred));                    // nothing starred in x now: the top row, a new view
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
        QCOMPARE(viewChanged.count(), 1);
        QCOMPARE(e.c.articles()->searchQuery(), QString());
    }
    void retiredViewKindsAreRejected() {
        Env e;
        e.c.selectView(int(ViewKind::All), 0);
        QSignalSpy viewChanged(&e.c, &AppController::viewChanged);
        e.c.selectView(0, 0);                                         // was Unread
        e.c.selectView(1, 0);                                         // was Starred
        QCOMPARE(viewChanged.count(), 0);
        QCOMPARE(e.c.markAllRead(1, 0), 0);
    }
    void accountFilterScopesModels() {
        Env e;
        e.addFeedWithArticles("https://x/feed", 2);
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        QSignalSpy spy(&e.c, &AppController::accountFilterChanged);
        e.c.selectView(int(ViewKind::All), 0);
        QCOMPARE(e.c.articles()->rowCount(), 2);
        e.c.setAccountFilter(acc);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(e.c.sidebar()->accountFilter(), acc);
        QCOMPARE(e.c.articles()->rowCount(), 0);                     // current view re-applied under the new scope
        e.c.setAccountFilter(0);
        QCOMPARE(e.c.articles()->rowCount(), 2);
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
    }
    void scrollMarksOneBatchAndRespectsEachAccount() {
        Env e;
        const auto fx = addRemoteAccounts(e.store);
        e.c.setMarkReadOnScroll(fx.accA, true);
        QSignalSpy updates(&e.store, &Store::articlesChanged);
        e.c.markScrolledRows(-1);
        QCOMPARE(updates.size(), 0);
        e.c.noteVisibleRows(0, 100);
        e.c.markScrolledRows(100);
        QCOMPARE(updates.size(), 1);
        QCOMPARE(e.store.pendingActions(fx.accA).size(), 3);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, fx.feedB}), 2);
        e.c.noteVisibleRows(0, 100);
        e.c.markScrolledRows(100);
        QCOMPARE(updates.size(), 1);
    }
    void markReadOnScrollPerAccount() {
        Env e;
        QVERIFY(!e.c.markReadOnScroll(e.local()));
        e.c.setMarkReadOnScroll(e.local(), true);
        QVERIFY(e.c.markReadOnScroll(e.local()));
        QVERIFY(e.store.account(e.local())->markReadOnScroll);
    }
    void articleHtmlUsesReaderWhenAvailable() {
        Env e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 1);
        const qint64 id = e.store.articles({ViewKind::Feed, feed})[0].id;
        QVERIFY(!e.c.hasReaderHtml(id));
        QVERIFY(e.c.articleHtml(id, false).contains("<p>content 0</p>"));
        QVERIFY(e.c.articleHtml(id, true).contains("<p>content 0</p>"));      // falls back
        QVERIFY(e.store.setReaderHtml(id, e.store.article(id)->url, "<p>clean</p>"));
        QVERIFY(e.c.hasReaderHtml(id));
        QVERIFY(e.c.articleHtml(id, true).contains("<p>clean</p>"));
        QVERIFY(!e.c.articleHtml(id, true).contains("content 0"));
        e.settings.setBionic(true);
        QVERIFY(e.c.articleHtml(id, false).contains("<b class=\"rb\">"));
        QVERIFY(e.c.articleHtml(9999, false).isEmpty());
        const auto d = e.c.articleDetails(id);
        QCOMPARE(d.value("feedId").toLongLong(), feed);
        QCOMPARE(d.value("accountId").toLongLong(), e.local());
        QVERIFY(d.value("hasReader").toBool());
    }
    void readerViewKeepsVideoDescription() {
        FakeEnv e;
        e.extractor.result = ExtractResult{true, "T", "", videoText("From YouTube"), QString()};
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 1);
        ArticleRecord a; a.feedId = feed; a.guid = "v"; a.url = "https://www.youtube.com/watch?v=aaaaaaaaaaa"; a.title = "v"; a.contentHtml = "<p>Description</p>";
        const qint64 id = e.store.insertRemoteArticle(a);
        // An earlier version may have stored YouTube's cookie notice as Reader View.
        QVERIFY(e.store.setReaderHtml(id, a.url, "<p>Before you continue to YouTube</p>"));
        QVERIFY(e.c.hasReaderHtml(id));
        QCOMPARE(e.c.articleContent(id, true).value("body").toString(), a.contentHtml);
        QVERIFY(e.c.articleContent(id, true).value("video").toBool());
        QVERIFY(e.store.setReaderHtml(id, a.url, {}));
        QSignalSpy ready(&e.c, &AppController::readerReady);
        e.c.requestReader(id);
        QTRY_COMPARE(ready.count(), 1);
        QCOMPARE(e.extractor.calls, 0);

        // With no description of its own, the page is asked for one.
        a.guid = "bare"; a.url = "https://www.youtube.com/watch?v=bbbbbbbbbbb"; a.contentHtml.clear();
        const qint64 bare = e.store.insertRemoteArticle(a);
        QVERIFY(!e.c.hasReaderHtml(bare));
        e.c.requestReader(bare, true);          // but not by a feed that opens in Reader View by itself
        QTRY_COMPARE(ready.count(), 2);
        QCOMPARE(e.extractor.calls, 0);
        e.c.requestReader(bare);
        QTRY_COMPARE(ready.count(), 3);
        QCOMPARE(e.extractor.calls, 1);
        // Nor is a picture or a player alone a description.
        int calls = 1;
        for (const char* only : {"<p><img src=\"https://i2.ytimg.com/vi/ccccccccccc/hqdefault.jpg\"></p>",
                                 "<iframe src=\"https://www.youtube-nocookie.com/embed/ccccccccccc\"></iframe>",
                                 "<iframe src=\"https://www.youtube.com/embed/ccccccccccc\">Your browser has no <b>frames</b>.</iframe>"
                                 "<noscript><a href=\"https://youtu.be/ccccccccccc\">Watch on YouTube</a></noscript>",
                                 "<template><p>Watch here</p><textarea>https://youtu.be/ccccccccccc</textarea></template>"}) {
            a.guid = only; a.url = "https://www.youtube.com/watch?v=ccccccccccc"; a.contentHtml = only;
            const qint64 video = e.store.insertRemoteArticle(a);
            QVERIFY(!e.c.hasReaderHtml(video));
            e.c.requestReader(video);
            QTRY_COMPARE(ready.count(), 3 + calls);
            QCOMPARE(e.extractor.calls, ++calls);
            QCOMPARE(e.c.articleContent(video, true).value("body").toString(), e.extractor.result.contentHtml);
        }
        // Nor is what an earlier version kept of YouTube's page.
        a.guid = "stale"; a.url = "https://www.youtube.com/watch?v=ddddddddddd"; a.contentHtml.clear();
        const qint64 stale = e.store.insertRemoteArticle(a);
        QVERIFY(e.store.setReaderHtml(stale, a.url, "<div id=\"readability-page-1\"><p>Before you continue to YouTube</p></div>"));
        QVERIFY(!e.c.hasReaderHtml(stale));
        QVERIFY(e.c.articleContent(stale, true).value("body").toString().isEmpty());
        e.c.requestReader(stale);
        ++calls;
        QTRY_COMPARE(e.extractor.calls, calls);
        QTRY_COMPARE(e.c.articleContent(stale, true).value("body").toString(), e.extractor.result.contentHtml);
        // The command line asks for the same text.
        QVERIFY(e.store.setReaderHtml(stale, a.url, "<p>Before you continue to YouTube</p>"));
        for (int i = 0; i < 2; ++i) {          // once is enough
            bool extracted = false;
            e.c.extractArticle(stale, [&](Result<Unit> r) { extracted = r.ok; });
            QTRY_VERIFY(extracted);
        }
        QCOMPARE(e.extractor.calls, ++calls);
        QCOMPARE(e.store.article(stale)->readerHtml, e.extractor.result.contentHtml);
        // A saved link has only what its page gave.
        const qint64 saved = e.store.saveReadLater(e.store.feeds(e.store.accountByKind("readlater")->id)[0].id, a.url, 1);
        QVERIFY(!e.c.hasReaderHtml(saved));
        e.store.setReadLaterContent(saved, "Title", "", "<p>From the page</p>");
        QCOMPARE(e.c.articleContent(saved, true).value("body").toString(), "<p>From the page</p>");
    }
    void videoWithoutDescriptionKeepsWhatIsThere() {
        FakeEnv e;
        const QString link = "https://www.youtube.com/watch?v=aaaaaaaaaaa";
        const auto feed = e.store.feeds(e.store.accountByKind("readlater")->id)[0].id;
        const ExtractResult quiet{false, "Quiet", "Channel", {}, "this video has no description"};
        const ExtractResult described{true, "Described", "Channel", videoText("Description"), {}};
        const auto save = [&](const ExtractResult& result, const QString& message) {
            e.extractor.result = result;
            QSignalSpy toast(&e.c, &AppController::toast);
            QVERIFY(e.c.addReadLater(link));
            QTRY_COMPARE(toast.count(), 1);
            QCOMPARE(toast[0][0].toString(), message);
            const auto rows = e.store.articles({ViewKind::Feed, feed});
            QCOMPARE(rows.size(), 1);
            QCOMPARE(rows[0].title, result.title);
        };
        const auto text = [&] { return e.store.article(e.store.articles({ViewKind::Feed, feed})[0].id)->readerHtml; };
        save(quiet, "Saved link only: this video has no description");
        QVERIFY(text().isEmpty());
        save(described, "Saved to Read Later");
        save(quiet, "Saved to Read Later (kept the earlier copy: this video has no description)");
        QCOMPARE(text(), videoText("Description"));

        // A request that began before the description arrived does not undo it.
        const qint64 id = e.store.saveReadLater(feed, "https://youtu.be/bbbbbbbbbbb", 1);
        e.extractor.result = quiet;
        bool answered = false;
        e.c.extractArticle(id, [&](Result<Unit> r) { answered = !r.ok; });
        e.store.setReadLaterContent(id, "Described", {}, videoText("Description"));
        QTRY_VERIFY(answered);
        QCOMPARE(e.store.article(id)->readerHtml, videoText("Description"));
    }
    void articleHtmlBaseUrlOnlyForWebLinks() {
        Env e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 1);
        ArticleRecord local; local.feedId = feed; local.guid = "f"; local.url = "file:///home/me/secret"; local.title = "f"; local.contentHtml = "<p>f</p>";
        const qint64 fileId = e.store.insertRemoteArticle(local);
        ArticleRecord web = local; web.guid = "w"; web.url = "https://example.com/post";
        const qint64 webId = e.store.insertRemoteArticle(web);
        QVERIFY(!e.c.articleHtml(fileId, false).contains("<base"));
        QVERIFY(e.c.articleHtml(webId, false).contains("<base href=\"https://example.com/post\">"));
    }
    void requestReaderRefusesNonWebUrls() {
        FakeEnv e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 1);
        ArticleRecord a; a.feedId = feed; a.guid = "f"; a.url = "file:///etc/passwd"; a.title = "f";
        const qint64 id = e.store.insertRemoteArticle(a);
        e.extractor.result = ExtractResult{true, "T", "", "<p>x</p>", QString()};
        QSignalSpy failed(&e.c, &AppController::readerFailed);
        e.c.requestReader(id);
        QTRY_COMPARE(failed.count(), 1);
        QCOMPARE(e.extractor.calls, 0);
        QVERIFY(!e.c.hasReaderHtml(id));
    }
    void requestReaderWithoutExtractorFails() {
        Env e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 1);
        const qint64 id = e.store.articles({ViewKind::Feed, feed})[0].id;
        QSignalSpy failed(&e.c, &AppController::readerFailed);
        e.c.requestReader(id);
        QTRY_COMPARE(failed.count(), 1);
        QCOMPARE(failed[0][0].toLongLong(), id);
    }
    void unrelatedSettingsLeaveTimerAndThemeAlone() {
        Env e;
        e.engine.setIntervalMinutes(5);                              // stands in for "the timer as it is now"
        QSignalSpy restyled(&e.theme, &ThemeProvider::changed);
        e.settings.setBionic(true);
        e.settings.setSidebarCollapsed(!e.settings.sidebarCollapsed());
        e.settings.setListWidth(e.settings.listWidth() + 10);
        QCOMPARE(e.engine.intervalMinutes(), 5);                     // not re-applied, so the countdown wasn't restarted
        QCOMPARE(restyled.count(), 0);
        e.settings.setRefreshIntervalMinutes(60);
        QCOMPARE(e.engine.intervalMinutes(), 60);
        QCOMPARE(restyled.count(), 0);
    }
    void settingsDriveEngineAndTheme() {
        Env e;
        e.settings.setRefreshIntervalMinutes(30);
        QCOMPARE(e.engine.intervalMinutes(), 30);
        e.settings.setRetentionDays(7);
        QCOMPARE(e.engine.retentionDays(), 7);
        e.settings.setReadingFont("Literata");
        QCOMPARE(e.theme.readingFontFamily(), "Literata");
    }
    void instanceMessages() {
        Env e;
        QSignalSpy raise(&e.c, &AppController::raiseRequested);
        QSignalSpy toast(&e.c, &AppController::toast);
        e.c.handleInstanceMessage("raise");
        QCOMPARE(raise.count(), 1);
        e.c.handleInstanceMessage("add https://example.com/x");   // no extractor → toast with an error, no crash; still raises
        QTRY_VERIFY(toast.count() >= 1);
        QCOMPARE(raise.count(), 2);
        e.c.handleInstanceMessage("bogus");
        QCOMPARE(raise.count(), 2);
    }
    void instanceMessageSubscribes() {
        Env e;
        QSignalSpy raise(&e.c, &AppController::raiseRequested);
        QSignalSpy requested(&e.c, &AppController::subscriptionRequested);
        e.c.handleInstanceMessage("subscribe feed://example.com/rss");
        QCOMPARE(raise.count(), 1);
        QCOMPARE(requested.count(), 1);
        QCOMPARE(requested.first().first().toString(), "feed://example.com/rss");
        QVERIFY(e.store.feeds(e.local()).isEmpty()); // The dialog validates before saving.
    }
    void droppedActionsAreToasted() {
        Env e;
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        QSignalSpy toast(&e.c, &AppController::toast);
        emit e.engine.actionsDropped(acc, 3);
        emit e.engine.actionsDropped(acc, 1);
        QCOMPARE(toast.count(), 2);
        QCOMPARE(toast[0][0].toString(), "FR: 3 unsynced changes were dropped");
        QCOMPARE(toast[1][0].toString(), "FR: 1 unsynced change was dropped");
    }
    void statusKeepsAnotherAccountsError() {
        Env e;
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        QVERIFY(e.store.setAccountSyncResult(acc, std::nullopt, "auth: signed out"));
        emit e.engine.accountFinished(e.local(), QString());      // FR is skipped until it is signed in again
        QCOMPARE(e.c.statusMessage(), "FR: auth: signed out");
        QVERIFY(e.c.statusError());
        QVERIFY(e.store.setAccountSyncResult(acc, 1, {}));
        emit e.engine.accountFinished(acc, QString());
        QVERIFY(e.c.statusMessage().startsWith("Updated FR"));
        QVERIFY(!e.c.statusError());
    }
    void removingAnAccountTakesItsErrorAlong() {
        Env e;
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 first = rill::AccountFixture::insert(e.store, fr);
        fr.name = "Two"; fr.username = "two"; const qint64 second = rill::AccountFixture::insert(e.store, fr);
        for (const auto id : {first, second}) QVERIFY(e.store.setAccountSyncResult(id, std::nullopt, "auth: signed out"));
        emit e.engine.accountFinished(e.local(), QString());
        QCOMPARE(e.c.statusMessage(), "FR: auth: signed out");
        QVERIFY(e.c.removeAccount(first));
        QCOMPARE(e.c.statusMessage(), "Two: auth: signed out");
        QVERIFY(e.c.statusError());
        QVERIFY(e.c.removeAccount(second));
        QCOMPARE(e.c.statusMessage(), QString());
        QVERIFY(!e.c.statusError());
    }
    // A server that never synced speaks for the whole library only while nothing else is in it.
    void firstSyncIsAwaitedOnlyWithoutOtherSubscriptions() {
        Env e;
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        QVERIFY(e.store.setAccountSyncResult(acc, std::nullopt, "network: timed out"));
        QVERIFY(e.c.awaitingFirstSync());
        const auto feed = e.addFeedWithArticles("https://a.example/feed", 1);
        QVERIFY(!e.c.awaitingFirstSync());
        e.c.setAccountFilter(acc);
        QVERIFY(e.c.awaitingFirstSync());
        e.c.setAccountFilter(0);
        QVERIFY(!e.c.awaitingFirstSync());
        QVERIFY(e.store.removeFeed(feed));
        QVERIFY(e.c.awaitingFirstSync());
    }
    void feedBoundaryFromACollapsedFolder() {
        for (const bool forward : {true, false}) {
            Env e;
            FolderRecord folder; folder.accountId = e.local();
            folder.title = "A"; folder.sortOrder = 0; const auto first = e.store.upsertFolder(folder);
            folder.title = "B"; folder.sortOrder = 1; const auto second = e.store.upsertFolder(folder);
            folder.title = "C"; folder.sortOrder = 2; const auto third = e.store.upsertFolder(folder);
            const auto add = [&](const QString& url, qint64 parent) {
                const auto id = e.addFeedWithArticles(url, 1);
                auto feed = *e.store.feed(id); feed.folderId = parent;
                e.store.upsertFeed(feed);
                return id;
            };
            const auto before = add("https://a.example/feed", first);
            const auto open = add("https://b.example/feed", second);
            const auto after = add("https://c.example/feed", third);
            e.c.selectView(int(ViewKind::Feed), open);
            e.c.articles()->setCurrentArticle(e.c.articles()->articleIdAt(0));
            e.c.sidebar()->toggleFolder(second);
            QCOMPARE(e.c.sidebar()->rowForView(int(ViewKind::Feed), open), -1);
            QVERIFY(e.c.openAdjacentView(forward));
            QCOMPARE(e.c.viewId(), forward ? after : before);
            QCOMPARE(e.c.sidebar()->heldCount(), 1);
        }
    }
    // A, A/1, A/2, a feed, B (empty), C, C/1. A folder's subfolders are part of it.
    void folderBoundary() {
        Env e;
        e.c.setViewMode(int(ViewFilter::All));
        int order = 0;
        const auto folder = [&](const QString& title, qint64 parent) {
            FolderRecord f; f.accountId = e.local(); f.title = title; f.sortOrder = order++;
            const auto id = e.store.upsertFolder(f);
            if (parent) e.store.moveFolder(id, parent);
            return id;
        };
        const auto add = [&](const QString& name, qint64 parent) {
            const auto id = e.addFeedWithArticles("https://" + name + ".example/feed", 2);
            auto feed = *e.store.feed(id);
            if (parent) feed.folderId = parent;
            feed.sortOrder = order++;
            e.store.upsertFeed(feed);
        };
        const auto a = folder("A", 0), a1 = folder("A1", a), a2 = folder("A2", a);
        add("a1", a1); add("a2", a2); add("root", 0);
        const auto b = folder("B", 0), c = folder("C", 0), c1 = folder("C1", c);
        add("c1", c1);
        auto* list = e.c.articles();
        const auto step = [&](qint64 from, bool forward) -> qint64 {
            e.c.selectView(int(ViewKind::Folder), from);
            list->setCurrentArticle(list->articleIdAt(forward ? list->count() - 1 : 0));
            const bool opened = e.c.openAdjacentView(forward);
            if (list->stop() != (!opened ? 0 : forward ? 1 : -1)) return -1;
            return opened ? e.c.viewId() : 0;
        };
        QVERIFY(e.c.sidebar()->rowForView(int(ViewKind::Folder), b) >= 0);
        QCOMPARE(step(a, true), c);
        QCOMPARE(step(a1, true), a2);
        QCOMPARE(step(a2, true), c);
        QCOMPARE(step(c, true), 0);
        QCOMPARE(step(c1, true), 0);
        QCOMPARE(step(c, false), a);
        QCOMPARE(step(c1, false), a);
        QCOMPARE(step(a2, false), a1);
        QCOMPARE(step(a1, false), 0);
        QCOMPARE(step(a, false), 0);
        e.c.sidebar()->toggleFolder(a);
        QCOMPARE(step(a1, true), c);
        QCOMPARE(e.c.sidebar()->heldCount(), 2);

        // Nothing happens before the edge, and a stop leads only on or back.
        e.c.selectView(int(ViewKind::Folder), a);
        QVERIFY(!e.c.openAdjacentView(true) && !e.c.openAdjacentView(false));
        list->setCurrentArticle(list->articleIdAt(0));
        QVERIFY(!e.c.openAdjacentView(true));
        QCOMPARE(step(a, true), c);
        QVERIFY(!e.c.openAdjacentView(true));
        QCOMPARE(list->navigationRow(-1), -1);
        QVERIFY(e.c.openAdjacentView(false));
        QCOMPARE(e.c.viewId(), a);
        QCOMPARE(list->navigationRow(-1), list->count());

        // Read elsewhere while the reader is at the stop: there is still a way on.
        e.c.setViewMode(int(ViewFilter::Unread));
        QCOMPARE(list->stop(), 0);
        e.c.sidebar()->toggleFolder(a);
        QCOMPARE(step(a1, true), a2);
        for (int row = 0; row < 2; ++row) {
            QVERIFY(!e.c.openAdjacentView(true));
            e.store.setRead(list->articleIdAt(row), true);
        }
        QCOMPARE(list->navigationRow(-1), -1);
        QVERIFY(e.c.openAdjacentView(true));               // nothing left to open in A2
        QCOMPARE(e.c.viewId(), c);
        QCOMPARE(step(a, true), c);
        const auto unread = list->articleIdAt(1);
        e.store.setRead(list->articleIdAt(0), true);
        QCOMPARE(e.c.sidebar()->heldCount(), 1);
        QCOMPARE(list->count(), 2);
        QCOMPARE(list->navigationRow(-1), -1);
        QCOMPARE(list->articleIdAt(0), unread);
        QVERIFY(!e.c.openAdjacentView(true));
        e.store.setRead(unread, true);
        QCOMPARE(e.c.sidebar()->heldCount(), 0);
        QCOMPARE(list->navigationRow(-1), -1);
        QCOMPARE(list->count(), 0);
        QVERIFY(!e.c.openAdjacentView(true));              // C is the last one
        QCOMPARE(list->stop(), 1);
        QVERIFY(e.c.openAdjacentView(false));
        QCOMPARE(e.c.viewId(), a);
        // Backwards: the last one that is still unread, or on to the folder before.
        const auto last = list->articleIdAt(list->count() - 1), before = list->articleIdAt(list->count() - 2);
        e.store.setRead(last, true);
        int row = list->navigationRow(-1, false);
        QCOMPARE(row, list->count());
        QCOMPARE(list->articleIdAt(row - 1), before);
        QCOMPARE(list->stop(), -1);

        // The other views have no neighbours.
        e.c.selectView(int(ViewKind::All), 0);
        list->setCurrentArticle(list->articleIdAt(list->count() - 1));
        QVERIFY(!e.c.openAdjacentView(true));
    }
    // An edit made at the stop counts at once, also while an import keeps it from being saved.
    void editsDuringAnImportAtAStop_data() {
        QTest::addColumn<bool>("starred");
        QTest::addColumn<bool>("forward");
        QTest::newRow("starred, forward") << true << true;
        QTest::newRow("starred, back") << true << false;
        QTest::newRow("unread, forward") << false << true;
        QTest::newRow("unread, back") << false << false;
    }
    void editsDuringAnImportAtAStop() {
        QFETCH(bool, starred);
        QFETCH(bool, forward);
        QTemporaryDir dir;
        Env e(dir.filePath("library.db"));
        const auto a = e.addFeedWithArticles("https://a.example/feed", 3), b = e.addFeedWithArticles("https://b.example/feed", 3);
        for (const auto feed : {a, b})
            for (const auto& row : e.store.articles({ViewKind::Feed, feed})) e.store.setStarred(row.id, true);
        e.c.setViewMode(int(starred ? ViewFilter::Starred : ViewFilter::Unread));
        auto* list = e.c.articles();
        e.c.selectView(int(ViewKind::Feed), forward ? a : b);
        list->setCurrentArticle(list->articleIdAt(forward ? 2 : 0));
        QVERIFY(e.c.openAdjacentView(forward));
        QCOMPARE(e.c.viewId(), forward ? b : a);
        QCOMPARE(list->count(), 3);
        auto release = std::make_shared<QSemaphore>();
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [release](Store&) {
            release->tryAcquire(1, 5000);
            return QString();
        }, [&](QString) { finished = true; });
        const auto edited = list->articleIdAt(forward ? 0 : 2), next = list->articleIdAt(1);
        if (starred) e.c.setStarred(edited, false); else e.c.setRead(edited, true);
        QCOMPARE(list->count(), 3);                        // it stays on screen
        const int row = list->navigationRow(-1, forward);
        QVERIFY(!finished);
        QCOMPARE(row, forward ? -1 : 2);
        QCOMPARE(list->articleIdAt(forward ? 0 : 1), next);
        release->release();
        QTRY_VERIFY(finished);
        QCOMPARE(e.store.article(edited)->isStarred, !starred);
        QCOMPARE(e.store.article(edited)->isRead, !starred);
    }
    void clearReadAtAStop() {
        Env e;
        e.c.setViewMode(int(ViewFilter::All));
        const auto a = e.addFeedWithArticles("https://a.example/feed", 3), b = e.addFeedWithArticles("https://b.example/feed", 3);
        auto* list = e.c.articles();
        for (const bool forward : {true, false}) {
            e.c.selectView(int(ViewKind::Feed), forward ? a : b);
            list->setCurrentArticle(list->articleIdAt(forward ? 2 : 0));
            QVERIFY(e.c.openAdjacentView(forward));
            QCOMPARE(e.c.viewId(), forward ? b : a);
            const auto next = list->articleIdAt(1);
            e.store.setRead(list->articleIdAt(forward ? 0 : 2), true);
            list->clearRead();
            QCOMPARE(list->count(), 2);
            const int row = list->navigationRow(-1, forward);
            QCOMPARE(row, forward ? -1 : 2);
            QCOMPARE(list->articleIdAt(forward ? 0 : 1), next);
        }
    }
    // The view may hold articles after all, so a failed read must not lead on to the next one.
    void failedReadAtAStop() {
        Env e;
        const auto a = e.addFeedWithArticles("https://a.example/feed", 1), b = e.addFeedWithArticles("https://b.example/feed", 1);
        const auto c = e.addFeedWithArticles("https://c.example/feed", 1);
        e.c.setViewMode(int(ViewFilter::Unread));
        auto* list = e.c.articles();
        e.c.selectView(int(ViewKind::Feed), a);
        list->setCurrentArticle(list->articleIdAt(0));
        QVERIFY(e.c.openAdjacentView(true));
        QCOMPARE(e.c.viewId(), b);
        e.store.setRead(list->articleIdAt(0), true);
        list->clearRead();
        QCOMPARE(list->count(), 0);
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().filter("rill_").first()));
        QVERIFY(q.exec("CREATE TEMP TABLE articles(unavailable)"));
        QCOMPARE(list->navigationRow(-1), -1);
        QVERIFY(list->loadFailed());
        QVERIFY(q.exec("DROP TABLE temp.articles"));
        QVERIFY(!e.c.openAdjacentView(true));
        QCOMPARE(e.c.viewId(), b);
        QCOMPARE(list->stop(), 1);
        QCOMPARE(list->navigationRow(-1), -1);             // the next press tries again
        QVERIFY(!list->loadFailed());
        QVERIFY(e.c.openAdjacentView(true));
        QCOMPARE(e.c.viewId(), c);
    }
    void articlesArriveAtAStop() {
        Env e;
        e.c.setViewMode(int(ViewFilter::All));
        const auto add = [&](const QString& url, const QString& prefix, int from, int n) {
            FeedRecord feed; feed.accountId = e.local(); feed.url = url; feed.title = url;
            const auto id = e.store.upsertFeed(feed);
            QList<ParsedItem> items;
            for (int i = 0; i < n; ++i) {
                ParsedItem item; item.guid = prefix + QString::number(i); item.title = item.guid; item.contentHtml = "<p>x</p>";
                item.publishedAt = QDateTime::fromSecsSinceEpoch(from + i);
                items << item;
            }
            e.store.upsertArticles(id, items, from + n);
            return id;
        };
        const auto first = add("https://a.example/feed", "new", 1700000000, 450);
        const auto second = add("https://b.example/feed", "b", 1700000000, 450);
        auto* list = e.c.articles();
        e.c.selectView(int(ViewKind::Feed), second);
        list->setCurrentArticle(list->articleIdAt(0));
        QVERIFY(e.c.openAdjacentView(false));
        QCOMPARE(e.c.viewId(), first);
        add("https://a.example/feed", "old", 1600000000, 250);
        const auto title = [&](int row) { return e.store.article(list->articleIdAt(row))->title; };
        QVERIFY(title(list->count() - 1) != "old0");
        QCOMPARE(list->nextUnreadRow(list->count()), -1);  // Space is past the last article here
        const int row = list->navigationRow(-1, false);
        QCOMPARE(row, list->count());
        QCOMPARE(title(row - 1), "old0");
        QCOMPARE(list->stop(), -1);
        // Retrying a failed read shows this end again.
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().filter("rill_").first()));
        QVERIFY(q.exec("CREATE TEMP TABLE articles(unavailable)"));
        list->navigationRow(-1, false);
        QVERIFY(list->loadFailed());
        QVERIFY(q.exec("DROP TABLE temp.articles"));
        list->reload();
        QVERIFY(!list->loadFailed());
        QCOMPARE(title(list->count() - 1), "old0");
        QVERIFY(e.c.openAdjacentView(true));
        QCOMPARE(e.c.viewId(), second);
        // Forwards, more than a page arrives above the row at the top of the scrolled list.
        const auto arrive = [&](const QString& prefix, int from) {
            list->setScrollAnchor(10);
            add("https://b.example/feed", prefix, from, 250);
            QVERIFY(title(0) != prefix + "249");
        };
        arrive("newer", 1800000000);
        QCOMPARE(list->navigationRow(-1), -1);
        QCOMPARE(title(0), "newer249");
        QCOMPARE(list->stop(), 1);
        arrive("newest", 1900000000);
        QVERIFY(e.c.openAdjacentView(false));              // turning around still leads back
        QCOMPARE(e.c.viewId(), first);
    }
    void offlineIsToastedOncePerSpell() {
        Env e;
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = rill::AccountFixture::insert(e.store, fr);
        QSignalSpy toast(&e.c, &AppController::toast);
        emit e.engine.accountFinished(acc, "network: Connection refused");
        emit e.engine.accountFinished(acc, "network: Connection refused");   // still offline: status only
        QCOMPARE(toast.count(), 1);
        QCOMPARE(e.c.statusMessage(), "FR: network: Connection refused");
        QVERIFY(e.c.statusError());
        emit e.engine.accountFinished(acc, QString());                        // back online
        QVERIFY(!e.c.statusError());
        emit e.engine.accountFinished(acc, "network: Host not found");        // a new spell toasts again
        QCOMPARE(toast.count(), 2);
        emit e.engine.accountFinished(acc, "http 404: not found");            // non-network errors always toast
        emit e.engine.accountFinished(acc, "http 404: not found");
        QCOMPARE(toast.count(), 4);
    }
    void instanceMessageImportsOpmlIntoLocalAccount() {
        Env e;
        QSignalSpy raise(&e.c, &AppController::raiseRequested);
        QSignalSpy toast(&e.c, &AppController::toast);
        const QString path = QStringLiteral(RILL_FIXTURES_DIR "/opml/nested.opml");
        e.c.handleInstanceMessage("import " + path);
        QCOMPARE(raise.count(), 1);
        QCOMPARE(toast.count(), 1);
        QVERIFY(toast[0][0].toString().startsWith("Imported"));
        QCOMPARE(e.store.feeds(e.local()).size(), 3);
    }
    void requestReaderStoresHtmlAndSignals() {
        FakeEnv e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 1);
        const qint64 id = e.store.articles({ViewKind::Feed, feed})[0].id;
        e.extractor.result = ExtractResult{true, "Title", "By", "<p>clean</p>", QString()};
        QSignalSpy ready(&e.c, &AppController::readerReady);
        e.c.requestReader(id);
        QTRY_COMPARE(ready.count(), 1);
        QCOMPARE(ready[0][0].toLongLong(), id);
        QVERIFY(e.c.hasReaderHtml(id));
        QVERIFY(e.c.articleHtml(id, true).contains("<p>clean</p>"));
        e.c.requestReader(id);            // already has reader html: emits again without calling the fake
        QTRY_COMPARE(ready.count(), 2);
        QCOMPARE(e.extractor.calls, 1);
    }
    void requestReaderDeduplicatesInFlight() {
        FakeEnv e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 1);
        const qint64 id = e.store.articles({ViewKind::Feed, feed})[0].id;
        e.extractor.result = ExtractResult{true, "Title", "By", "<p>clean</p>", QString()};
        QSignalSpy ready(&e.c, &AppController::readerReady);
        e.c.requestReader(id);
        e.c.requestReader(id);            // still in flight: must not start a second extraction
        QTRY_COMPARE(ready.count(), 1);
        QCOMPARE(e.extractor.calls, 1);
        e.c.requestReader(id);            // now cached: emits again without a new fake call
        QTRY_COMPARE(ready.count(), 2);
        QCOMPARE(e.extractor.calls, 1);
    }
    void automaticReaderRequestBecomesManualOnT() {
        FakeEnv e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 1);
        const qint64 id = e.store.articles({ViewKind::Feed, feed})[0].id;
        e.extractor.result = ExtractResult{true, "Title", "By", "<p>clean</p>", QString()};
        QSignalSpy ready(&e.c, &AppController::readerReady);
        e.c.requestReader(id, true);      // a Reader default: a return visit in Feed mode ignores it
        QVERIFY(!e.c.manualReaderPending(id));
        e.c.requestReader(id, true);      // repeated automatic requests stay automatic
        QVERIFY(!e.c.manualReaderPending(id));
        e.c.requestReader(id);            // T while it runs: the same extraction now belongs to the user
        QVERIFY(e.c.manualReaderPending(id));
        QTRY_COMPARE(ready.count(), 1);
        QCOMPARE(e.extractor.calls, 1);
        QVERIFY(!e.c.manualReaderPending(id));
        e.c.requestReader(id, true);      // cached: no new extraction, nothing left pending
        QTRY_COMPARE(ready.count(), 2);
        QCOMPARE(e.extractor.calls, 1);
        QVERIFY(!e.c.manualReaderPending(id));
    }
    void requestReaderFailurePropagates() {
        FakeEnv e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 1);
        const qint64 id = e.store.articles({ViewKind::Feed, feed})[0].id;
        e.extractor.result = ExtractResult{false, QString(), QString(), QString(), "boom"};
        QSignalSpy failed(&e.c, &AppController::readerFailed);
        e.c.requestReader(id);
        QTRY_COMPARE(failed.count(), 1);
        QCOMPARE(failed[0][0].toLongLong(), id);
        QCOMPARE(failed[0][1].toString(), "boom");
    }
    void tagViewCombinesWithModesSearchAndActions() {
        Env e;
        const qint64 rlFeed = e.store.feeds(e.store.accountByKind("readlater")->id)[0].id;
        const auto a = e.store.saveReadLater(rlFeed, "https://saved.test/a", 100);
        const auto b = e.store.saveReadLater(rlFeed, "https://saved.test/b", 200);
        const auto other = e.store.saveReadLater(rlFeed, "https://saved.test/c", 300);
        e.store.setReadLaterContent(a, "Borrow checker", {}, "<p>ownership</p>");
        e.store.setReadLaterContent(b, "Async traits", {}, "<p>ownership</p>");
        e.store.setReadLaterContent(other, "Gardening", {}, "<p>ownership</p>");
        const auto feed = e.addFeedWithArticles("https://local.test/feed", 2);
        const auto feedArticle = e.store.articles({ViewKind::Feed, feed}).first().id;

        const auto created = e.c.tagArticle(a, " Rust ");
        QVERIFY2(created.value("error").toString().isEmpty(), qPrintable(created.value("error").toString()));
        const auto rust = created.value("id").toLongLong();
        QCOMPARE(e.c.tagArticle(b, "RUST").value("id").toLongLong(), rust);
        e.c.tagArticle(other, "Garden");
        QCOMPARE(e.c.tags().size(), 2);
        QCOMPARE(e.c.tags().first().toMap().value("label").toString(), "Garden");
        QCOMPARE(e.c.tagDetails(rust).value("items").toInt(), 2);
        QCOMPARE(e.c.articleTags(a).size(), 1);
        // Only saved articles take tags; the article pane says which can.
        QVERIFY(!e.c.tagArticle(feedArticle, "Rust").value("error").toString().isEmpty());
        QVERIFY(!e.c.articleDetails(feedArticle).value("saved").toBool());
        QVERIFY(e.c.articleDetails(a).value("saved").toBool());
        QCOMPARE(e.c.articleDetails(a).value("tags").toStringList(), QStringList{"Rust"});

        e.c.selectView(int(ViewKind::Tag), rust);
        QCOMPARE(e.c.viewKind(), int(ViewKind::Tag));
        QCOMPARE(e.c.viewId(), rust);
        QCOMPARE(e.c.sidebar()->rowForView(int(ViewKind::Tag), rust), 4);    // under Read Later, after Garden
        QTRY_COMPARE(listed(*e.c.articles()), QStringList({"Async traits", "Borrow checker"}));
        e.c.articles()->setSearchQuery("borrow");
        QTRY_COMPARE(listed(*e.c.articles()), QStringList({"Borrow checker"}));
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Tag), rust), 1);
        e.c.articles()->setSearchQuery({});
        e.c.setRead(a, true);
        e.c.setViewMode(int(ViewFilter::Unread));
        QCOMPARE(e.c.viewKind(), int(ViewKind::Tag));               // the tag still has unread: it stays open
        e.c.selectView(int(ViewKind::Tag), rust);
        QTRY_COMPARE(listed(*e.c.articles()), QStringList({"Async traits"}));
        // Mark all read in the tag leaves the rest of Read Later alone.
        QCOMPARE(e.c.markAllRead(int(ViewKind::Tag), rust), 1);
        QVERIFY(e.store.article(b)->isRead);
        QVERIFY(!e.store.article(other)->isRead);
        QVERIFY(e.store.pendingActions(e.store.accountByKind("readlater")->id).isEmpty());
        e.c.setViewMode(int(ViewFilter::All));
        // Another account's filter has no tags: the view falls back to the top row.
        e.c.selectView(int(ViewKind::Tag), rust);
        e.c.setAccountFilter(e.local());
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
        e.c.setAccountFilter(0);
        e.c.selectView(int(ViewKind::Tag), 999);
        QCOMPARE(e.c.viewKind(), int(ViewKind::All));
    }
    void renamingMergingAndRemovingTagsKeepArticles() {
        Env e;
        const qint64 rlFeed = e.store.feeds(e.store.accountByKind("readlater")->id)[0].id;
        const auto one = e.store.saveReadLater(rlFeed, "https://saved.test/1", 100);
        const auto two = e.store.saveReadLater(rlFeed, "https://saved.test/2", 200);
        const auto rust = e.c.tagArticle(one, "Rust").value("id").toLongLong();
        e.c.tagArticle(two, "Rust");
        const auto lang = e.c.tagArticle(two, "Languages").value("id").toLongLong();
        QSignalSpy details(&e.c, &AppController::articleDetailsChanged);
        QVERIFY(e.c.renameTag(rust, "rust ").value("error").toString().isEmpty());
        QVERIFY(details.count() > 0);                                // the article pane shows the new spelling
        QCOMPARE(e.c.articleDetails(one).value("tags").toStringList(), QStringList{"rust"});
        const auto conflict = e.c.renameTag(rust, "languages");
        QVERIFY(!conflict.value("error").toString().isEmpty());
        QCOMPARE(conflict.value("conflictId").toLongLong(), lang);
        QCOMPARE(conflict.value("conflictLabel").toString(), "Languages");

        // Merging the open tag shows the tag it joined; each article is listed once.
        e.c.selectView(int(ViewKind::Tag), rust);
        QCOMPARE(e.c.mergeTags(rust, lang), QString());
        QCOMPARE(e.c.viewKind(), int(ViewKind::Tag));
        QCOMPARE(e.c.viewId(), lang);
        QTRY_COMPARE(e.c.articles()->rows().size(), 2);
        QCOMPARE(e.c.tags().size(), 1);
        QCOMPARE(e.c.tagDetails(lang).value("items").toInt(), 2);
        QVERIFY(e.c.tagDetails(rust).isEmpty());
        QCOMPARE(e.c.sidebar()->data(e.c.sidebar()->index(3), SidebarModel::UnreadCountRole).toInt(), 2);
        // Removing the open tag returns to Read Later with every article kept.
        QCOMPARE(e.c.removeTag(lang), QString());
        QCOMPARE(e.c.viewKind(), int(ViewKind::ReadLater));
        QCOMPARE(e.store.articles({ViewKind::ReadLater}).size(), 2);
        QVERIFY(e.c.tags().isEmpty());
        QVERIFY(e.c.articleTags(one).isEmpty());
        QVERIFY(!e.c.removeTag(lang).isEmpty());
        // A tag created on its own lists with no articles.
        const auto empty = e.c.createTag("Someday");
        QVERIFY(empty.value("error").toString().isEmpty());
        QCOMPARE(e.c.tagDetails(empty.value("id")).value("items").toInt(), 0);
        QCOMPARE(e.c.createTag(" someday ").value("id"), empty.value("id"));
        QCOMPARE(e.c.untagArticle(one, empty.value("id")), QString());   // not on it: nothing to do
    }
    void tagWritesWaitForAnImport() {
        QTemporaryDir dir;
        Env e(dir.filePath("library.db"));
        const qint64 rlFeed = e.store.feeds(e.store.accountByKind("readlater")->id)[0].id;
        const auto saved = e.store.saveReadLater(rlFeed, "https://saved.test/1", 100);
        const auto tag = e.c.tagArticle(saved, "Rust").value("id").toLongLong();
        auto release = std::make_shared<QSemaphore>();
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [release](Store&) {
            release->tryAcquire(1, 2000);
            return QString();
        }, [&](QString) { finished = true; });
        QSignalSpy toast(&e.c, &AppController::toast);
        QElapsedTimer clock;
        clock.start();
        QVERIFY(!e.c.tagArticle(saved, "Later").value("error").toString().isEmpty());
        QVERIFY(!e.c.renameTag(tag, "Go").value("error").toString().isEmpty());
        QVERIFY(!e.c.createTag("Later").value("error").toString().isEmpty());
        QVERIFY(!e.c.removeTag(tag).isEmpty());
        QVERIFY(!e.c.untagArticle(saved, tag).isEmpty());
        QVERIFY(!e.c.mergeTags(tag, tag).isEmpty());
        QCOMPARE(e.c.articleTags(saved).size(), 1);                  // reads still answer
        QVERIFY2(clock.elapsed() < 500, "Tag changes blocked on the import writer");
        QCOMPARE(toast.count(), 0);                                   // refusals are answered, not toasted
        release->release();
        QTRY_VERIFY(finished);
        QVERIFY(e.c.tagArticle(saved, "Later").value("error").toString().isEmpty());
        Store reopened; QVERIFY(reopened.open(dir.filePath("library.db")));
        QCOMPARE(reopened.articleTags(saved)->size(), 2);
        QCOMPARE(reopened.tags()->first().label, "Later");
    }
    // ---- highlights (RILL-55) ----------------------------------------------------------
    void highlightsPlaceMoveAndStayWhenNotFound() {
        QTemporaryDir dir;
        Env e(dir.filePath("library.db"));
        const qint64 rlFeed = e.store.feeds(e.store.accountByKind("readlater")->id)[0].id;
        const auto saved = e.store.saveReadLater(rlFeed, "https://saved.test/h", 100);
        const auto feed = e.addFeedWithArticles("https://local.test/feed", 1);
        const auto feedArticle = e.store.articles({ViewKind::Feed, feed}).first().id;
        QSignalSpy changed(&e.c, &AppController::highlightsChanged);
        const QString sentence = "Same words again.";
        const QString text = "Opening. " + sentence + " Between the two. " + sentence + " Ending.";
        const int second = text.lastIndexOf(sentence);
        // The edges of a selection are trimmed; feed articles and empty selections are refused.
        QVERIFY(!e.c.addHighlight(feedArticle, text, 0, 5).value("error").toString().isEmpty());
        QVERIFY(!e.c.addHighlight(saved, text, 4, 4).value("error").toString().isEmpty());
        const auto added = e.c.addHighlight(saved, text, second - 1, second + sentence.size() + 1);
        QCOMPARE(added.value("error").toString(), QString());
        const auto id = added.value("id");
        QCOMPARE(changed.count(), 1);
        QCOMPARE(e.store.highlight(id.toLongLong())->quote, sentence);
        QVERIFY(e.c.addHighlight(saved, text, second + 2, second + 6).value("error").toString().contains("overlaps"));
        QCOMPARE(e.c.setHighlightNote(id, "  A note  ", ""), QString());
        QCOMPARE(e.store.highlight(id.toLongLong())->note, "A note");
        // Another window or sync changed the note after it was shown: nothing is written over it.
        for (const QString& stale : {QString(), QString("An older note")}) {
            QVERIFY(e.c.setHighlightNote(id, "Mine", stale).contains("changed meanwhile"));
            QVERIFY(e.c.removeHighlight(id, stale).contains("changed meanwhile"));
        }
        QCOMPARE(e.store.highlight(id.toLongLong())->note, "A note");

        auto rows = e.c.placeHighlights(saved, text).toList();
        QCOMPARE(rows.size(), 1);
        QVERIFY(rows[0].toMap().value("placed").toBool());
        QCOMPARE(rows[0].toMap().value("start").toInt(), second);

        // New text before it: placed by its context, and the new place stored.
        const QString longer = "A new lead. " + text;
        rows = e.c.placeHighlights(saved, longer).toList();
        QCOMPARE(rows[0].toMap().value("start").toInt(), longer.lastIndexOf(sentence));
        QCOMPARE(e.store.highlight(id.toLongLong())->start, longer.lastIndexOf(sentence));
        QCOMPARE(e.store.highlight(id.toLongLong())->textHash, highlightTextHash(longer));
        QCOMPARE(changed.count(), 2);                                 // the note; moving shows nothing new

        // Text that no longer tells the two apart: listed as not found, after the placed ones, kept.
        const auto intro = e.c.addHighlight(saved, longer, 0, 5).value("id");
        const QString ambiguous = "A new lead. Opening. Same words again, then: Other. " + sentence + " Other. " + sentence + " Other.";
        rows = e.c.placeHighlights(saved, ambiguous).toList();
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows[0].toMap().value("id"), intro);
        QVERIFY(rows[0].toMap().value("placed").toBool());
        QCOMPARE(rows[1].toMap().value("id"), id);
        QVERIFY(!rows[1].toMap().value("placed").toBool());
        QCOMPARE(rows[1].toMap().value("note").toString(), "A note");
        QCOMPARE(e.store.highlight(id.toLongLong())->textHash, highlightTextHash(longer));   // left as it was
        QVERIFY(e.c.highlights(saved).toList()[0].toMap().value("placed").isNull());

        // Writes wait for an import; placing still answers.
        auto release = std::make_shared<QSemaphore>();
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [release](Store&) {
            release->tryAcquire(1, 2000);
            return QString();
        }, [&](QString) { finished = true; });
        QVERIFY(!e.c.addHighlight(saved, longer, 6, 9).value("error").toString().isEmpty());
        QVERIFY(!e.c.setHighlightNote(id, "Other", "A note").isEmpty());
        QVERIFY(!e.c.removeHighlight(id, "A note").isEmpty());
        QCOMPARE(e.c.placeHighlights(saved, longer).toList().size(), 2);
        release->release();
        QTRY_VERIFY(finished);
        QCOMPARE(e.c.removeHighlight(id, "A note"), QString());
        QVERIFY(!e.c.removeHighlight(id, "A note").isEmpty());
        Store reopened; QVERIFY(reopened.open(dir.filePath("library.db")));
        QCOMPARE(reopened.highlights(saved)->size(), 1);
    }
    // Which server a story's thumbnail may be on although it is in the local network: one the person chose.
    void storyThumbnailKnowsAChosenServer() {
        FakeEnv e;
        const auto thumbnail = [&](qint64 feed, const QString& image, const QString& page = "http://elsewhere.lan/story") {
            static int n = 0;
            ArticleRecord a; a.feedId = feed; a.guid = QString::number(++n); a.title = a.guid; a.url = page;
            a.contentHtml = "<img src=\"" + image + "\">"; a.publishedAt = a.fetchedAt = 1;
            return e.c.storyThumbnail(e.store.insertRemoteArticle(a));
        };
        FeedRecord feed; feed.accountId = e.local(); feed.url = "http://me:pw@nas.lan:80/feed"; feed.title = "Home";
        const auto home = e.store.upsertFeed(feed);
        QCOMPARE(thumbnail(home, "http://nas.lan/a.png"), QVariantMap());       // off, as it is at first
        e.settings.setStoryThumbnails(true);
        QCOMPARE(thumbnail(home, ""), QVariantMap());
        QCOMPARE(thumbnail(home, "http://nas.lan/a.png"), (QVariantMap{{"url", QUrl("http://nas.lan/a.png")}, {"ownServer", true}}));
        // Not another port or scheme, nor the server of the story's own link, which the feed chooses.
        for (const char* image : {"http://nas.lan:8080/a.png", "https://nas.lan/a.png", "http://elsewhere.lan/a.png", "b.png"})
            QCOMPARE(thumbnail(home, image).value("ownServer"), QVariant(false));
        // Miniflux can pass on the images of every feed. Other services on its address get no request.
        AccountRecord account; account.kind = "miniflux"; account.name = "Mine"; account.endpoint = "https://flux.lan/app"; account.username = "1";
        feed.accountId = AccountFixture::insert(e.store, account); feed.url = "https://news.example/feed"; feed.remoteId = "1";
        const auto remote = e.store.upsertFeed(feed);
        QVERIFY(feed.accountId && remote);
        QCOMPARE(thumbnail(remote, "https://news.example/a.png").value("ownServer"), QVariant(true));
        for (const char* image : {"https://flux.lan/app/proxy/digest/address", "https://flux.lan/app/proxy/a-_9=/b-_9==", "https://flux.lan/app/proxy/a%3D/b%3D%3D"})
            QVERIFY2(thumbnail(remote, image).value("ownServer").toBool(), image);
        for (const char* image : {"https://flux.lan/proxy/a/b", "https://flux.lan/app/proxy/../logout", "https://flux.lan/router/reboot", "https://nas.lan/app/proxy/a/b",
                                  "https://flux.lan/app/proxy/..%2f..%2frouter/reboot", "https://flux.lan/app/proxy/%2e%2e%2f%2e%2e%2frouter/reboot",
                                  "https://flux.lan/app/proxy/..%5c..%5crouter/reboot", "https://flux.lan/app/proxy/..%252f..%252frouter/reboot",
                                  "https://flux.lan/app/proxy/a/b/c", "https://flux.lan/app/proxy/a/b%0A", "https://flux.lan/app/proxy/a", "https://flux.lan/apps/proxy/a/b", "https://flux.lan/api/proxy/a/b"})
            QCOMPARE(thumbnail(remote, image).value("ownServer"), QVariant(false));
        account.kind = "freshrss"; account.name = "Fresh"; account.endpoint = "https://fresh.lan";
        feed.accountId = AccountFixture::insert(e.store, account); feed.remoteId = "2";
        const auto fresh = e.store.upsertFeed(feed);
        QVERIFY(feed.accountId && fresh);
        // FreshRSS can take its feed's address from the feed.
        for (const char* image : {"https://fresh.lan/proxy/a/b", "https://news.example/a.png"}) QCOMPARE(thumbnail(fresh, image).value("ownServer"), QVariant(false));
        // A rule or another computer may have saved the page.
        const auto saved = e.store.feeds(e.store.accountByKind("readlater")->id).first().id;
        QCOMPARE(thumbnail(saved, "/a.png", "http://wiki.lan/page").value("ownServer"), QVariant(false));
    }
    void addReadLaterInsertsArticle() {
        FakeEnv e;
        e.extractor.result = ExtractResult{true, "Saved title", QString(), "<p>content</p>", QString()};
        QSignalSpy toast(&e.c, &AppController::toast);
        e.c.addReadLater("https://example.com/a");
        QTRY_COMPARE(toast.count(), 1);
        QVERIFY(toast[0][0].toString().contains("Saved to Read Later"));
        const auto rl = e.store.accountByKind("readlater");
        const auto feeds = e.store.feeds(rl->id);
        QCOMPARE(feeds.size(), 1);
        auto arts = e.store.articles({ViewKind::Feed, feeds[0].id});
        QCOMPARE(arts.size(), 1);
        QCOMPARE(arts[0].title, "Saved title");
        QVERIFY(!arts[0].readerHtml.isEmpty());

        e.extractor.result = ExtractResult{false, QString(), QString(), QString(), "network fail"};
        e.c.addReadLater("https://example.com/b");
        QTRY_COMPARE(toast.count(), 2);
        QVERIFY(toast[1][0].toString().contains("Saved link only"));
        arts = e.store.articles({ViewKind::Feed, feeds[0].id});
        QCOMPARE(arts.size(), 2);
        bool found = false;
        for (const auto& a : arts) if (a.url == "https://example.com/b") { QCOMPARE(a.title, a.url); found = true; }
        QVERIFY(found);
    }
    // Saving a page stores its images for offline reading and a re-save that drops one forgets it.
    // A saved page renders its copies, only while remote images load. Blocked, nothing is fetched.
    void savedPageImagesFollowSaves() {
        FakeEnv e;
        FakeHttpServer site;
        const QByteArray gif = QByteArray::fromBase64("R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==");
        for (const char* name : {"/a.gif", "/b.gif", "/c.gif"}) site.routeStatic(name, 200, gif + name, {{"Content-Type", "image/gif"}});
        QNetworkAccessManager nam;
        OfflineImageCache cache(e.store, &nam, e.dir.filePath("images"));
        e.settings.setOfflineImages(true);
        e.c.setOfflineImages(&cache);
        QVERIFY(cache.enabled() && cache.downloadsAllowed());
        const qint64 account = e.store.accountByKind("readlater")->id;
        QSignalSpy toast(&e.c, &AppController::toast);
        e.extractor.result = ExtractResult{true, "Page", QString(), "<p>Text</p><img src=\"/a.gif\"><img src=\"/b.gif\">", QString()};
        QVERIFY(e.c.addReadLater(site.baseUrl() + "/page"));
        QTRY_COMPARE(toast.count(), 1);
        QTRY_COMPARE(cache.imageCount(), 2);
        e.extractor.result.contentHtml = "<p>Text</p><img src=\"/a.gif\">";
        QVERIFY(e.c.addReadLater(site.baseUrl() + "/page"));
        QTRY_COMPARE(toast.count(), 2);
        QCOMPARE(cache.imageCount(), 1);
        const QUrl a(site.baseUrl() + "/a.gif");
        QVERIFY(!cache.localUrl(account, a).isEmpty());
        const qint64 id = e.store.articles({ViewKind::ReadLater, 0}).first().id;
        const QVariantMap content = e.c.articleContent(id, false);
        QVERIFY(e.c.renderArticle(content, false).contains("src=\"" + cache.localUrl(account, a).toString() + "\""));
        // Rendering the open page again (a restyle, a Clear) never fetches; opening it does.
        cache.clear();
        const auto beforeRender = site.requests.size();
        QVERIFY(!e.c.renderArticle(content, false).contains("rill-image:"));
        QTest::qWait(100);
        QCOMPARE(site.requests.size(), beforeRender);
        QCOMPARE(cache.pendingDownloads(), 0);
        e.c.articleContent(id, false);
        QTest::qWait(100);
        QCOMPARE(cache.imageCount(), 0);                         // reading the text is not opening it
        e.c.cacheSavedPage(id);
        QTRY_COMPARE(cache.imageCount(), 1);

        e.settings.setRemoteImages(false);
        QVERIFY(!e.c.renderArticle(e.c.articleContent(id, false), false).contains("rill-image:"));
        const auto requests = site.requests.size();
        e.extractor.result.contentHtml = "<p>Other</p><img src=\"/c.gif\">";
        QVERIFY(e.c.addReadLater(site.baseUrl() + "/other"));
        QTRY_COMPARE(toast.count(), 3);
        QTest::qWait(100);
        QCOMPARE(site.requests.size(), requests);
        QCOMPARE(cache.imageCount(), 1);
        // Feed articles never use the copies.
        e.settings.setRemoteImages(true);
        const qint64 feed = e.addFeedWithArticles("https://feed.test/feed", 1);
        const qint64 article = e.store.articles({ViewKind::Feed, feed}).first().id;
        QCOMPARE(e.c.articleContent(article, false).value("savedAccount").toLongLong(), 0);
    }
    void removesASavedArticle() {
        FakeEnv e;
        FakeHttpServer site;
        const QByteArray gif = QByteArray::fromBase64("R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==");
        for (const auto* name : {"/a.gif", "/b.gif"}) site.routeStatic(name, 200, gif + name, {{"Content-Type", "image/gif"}});
        QNetworkAccessManager nam;
        OfflineImageCache cache(e.store, &nam, e.dir.filePath("images"));
        e.settings.setOfflineImages(true);
        e.c.setOfflineImages(&cache);
        QSignalSpy toast(&e.c, &AppController::toast);
        const auto save = [&](const QString& page, const QString& html) {
            e.extractor.result = ExtractResult{true, page, QString(), html, QString()};
            const auto before = toast.count();
            return e.c.addReadLater(site.baseUrl() + "/" + page) && QTest::qWaitFor([&] { return toast.count() > before; });
        };
        QVERIFY(save("kept", "<p>Kept</p><img src=\"/a.gif\">"));
        QVERIFY(save("gone", "<p>Quoted words</p><img src=\"/a.gif\"><img src=\"/b.gif\">"));
        QTRY_COMPARE(cache.imageCount(), 2);
        qint64 gone = 0;
        for (const auto& a : e.store.articles({ViewKind::ReadLater})) if (a.title == "gone") gone = a.id;
        QVERIFY(e.c.tagArticle(gone, "Later").value("error").toString().isEmpty());
        QVERIFY(e.c.addHighlight(gone, "Quoted words", 0, 6).value("error").toString().isEmpty());
        const auto second = e.c.addHighlight(gone, "Quoted words", 7, 12);
        QVERIFY(e.c.setHighlightNote(second.value("id"), "Why", "").isEmpty());
        const auto details = e.c.savedArticle(gone);
        QCOMPARE(details.value("title").toString(), "gone");
        QCOMPARE(details.value("tags").toInt(), 1);
        QCOMPARE(details.value("highlights").toInt(), 2);
        QCOMPARE(details.value("notes").toInt(), 1);

        // Confirmed for what was shown: a note that arrived meanwhile keeps the article.
        const auto shown = details.value("shown").toString();
        QVERIFY(!shown.isEmpty());
        QVERIFY(e.store.setHighlightNote(second.value("id").toLongLong(), "From elsewhere", 2));
        QVERIFY(e.c.removeSavedArticle(gone, shown).contains("changed meanwhile"));
        QCOMPARE(e.store.articles({ViewKind::ReadLater}).size(), 2);
        QCOMPARE(e.c.removeSavedArticle(gone, e.c.savedArticle(gone).value("shown").toString()), QString());
        QCOMPARE(e.store.articles({ViewKind::ReadLater}).size(), 1);
        QCOMPARE(e.c.tags().first().toMap().value("items").toInt(), 0);
        QCOMPARE(cache.imageCount(), 1);                 // the image the other page shows stays
        QVERIFY(!e.c.removeSavedArticle(gone).isEmpty());
        QVERIFY(e.c.savedArticle(gone).isEmpty());

        // The same link is a new article: nothing of the deleted one comes back.
        QVERIFY(save("gone", "<p>Quoted words</p>"));
        const auto rows = e.store.articles({ViewKind::ReadLater});
        QCOMPARE(rows.size(), 2);
        QVERIFY(rows.first().id != gone);
        QVERIFY(e.store.highlights(rows.first().id)->isEmpty());
        QVERIFY(e.c.articleTags(rows.first().id).isEmpty());

        // Only saved articles can go this way.
        const qint64 feed = e.addFeedWithArticles("https://feed.test/feed", 1);
        const qint64 article = e.store.articles({ViewKind::Feed, feed}).first().id;
        QVERIFY(e.c.savedArticle(article).isEmpty());
        QVERIFY(!e.c.removeSavedArticle(article).isEmpty());
        QVERIFY(e.store.article(article));
        QCOMPARE(e.c.articleMenu(article).value("canDelete").toBool(), false);
        QCOMPARE(e.c.articleMenu(rows.first().id).value("canDelete").toBool(), true);
    }
    // A page still being fetched when its link is deleted must not bring anything back.
    void lateExtractionLeavesADeletedArticleGone() {
        FakeEnv e;
        QSignalSpy toast(&e.c, &AppController::toast);
        e.extractor.result = ExtractResult{true, "Late", QString(), "<p>Late</p>", QString()};
        e.c.addReadLater("https://example.com/late");
        const auto rows = e.store.articles({ViewKind::ReadLater});
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().title, "https://example.com/late");      // not extracted yet
        QCOMPARE(e.c.removeSavedArticle(rows.first().id), QString());
        QTRY_COMPARE(toast.count(), 1);
        QVERIFY(toast.first().first().toString().contains("deleted"));
        QVERIFY(e.store.articles({ViewKind::ReadLater}).isEmpty());
    }
    // A link saved without its page gets its images once Reader View extracts it later.
    void readerTextOfASavedPageIsCached() {
        FakeEnv e;
        FakeHttpServer site;
        site.routeStatic("/r.gif", 200, QByteArray::fromBase64("R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw=="), {{"Content-Type", "image/gif"}});
        QNetworkAccessManager nam;
        OfflineImageCache cache(e.store, &nam, e.dir.filePath("images"));
        e.settings.setOfflineImages(true);
        e.c.setOfflineImages(&cache);
        QSignalSpy toast(&e.c, &AppController::toast);
        e.extractor.result = ExtractResult{false, QString(), QString(), QString(), "offline"};
        QVERIFY(e.c.addReadLater(site.baseUrl() + "/page"));
        QTRY_COMPARE(toast.count(), 1);
        const qint64 id = e.store.articles({ViewKind::ReadLater, 0}).first().id;
        QCOMPARE(cache.imageCount(), 0);
        e.extractor.result = ExtractResult{true, "Page", QString(), "<p>Text</p><img src=\"/r.gif\">", QString()};
        QSignalSpy ready(&e.c, &AppController::readerReady);
        e.c.requestReader(id);
        QTRY_COMPARE(ready.count(), 1);
        QTRY_COMPARE(cache.imageCount(), 1);
    }
    // At startup, copies no saved page shows go before the limit applies.
    void startupRemovesOrphanedCopies() {
        FakeEnv e;
        FakeHttpServer site;
        const QByteArray gif = QByteArray::fromBase64("R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==");
        site.routeStatic("/a.gif", 200, gif, {{"Content-Type", "image/gif"}});
        site.routeStatic("/b.gif", 200, gif + "b", {{"Content-Type", "image/gif"}});
        QNetworkAccessManager nam;
        e.settings.setOfflineImages(true);
        const qint64 feed = e.store.feeds(e.store.accountByKind("readlater")->id).first().id;
        const qint64 kept = e.store.saveReadLater(feed, site.baseUrl() + "/kept", 1);
        e.store.setReadLaterContent(kept, "Kept", {}, "<img src=\"/a.gif\">");
        const qint64 gone = e.store.saveReadLater(feed, site.baseUrl() + "/gone", 2);
        e.store.setReadLaterContent(gone, "Gone", {}, "<img src=\"/b.gif\">");
        const QString dir = e.dir.filePath("images");
        {
            FakeLookupImageCache first(e.store, &nam, dir);
            first.restore(true, true, 250ll * 1024 * 1024);
            first.fillSavedPages();
            QTRY_COMPARE(first.imageCount(), 2);
        }
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().first()));
        QVERIFY(q.exec(QStringLiteral("DELETE FROM articles WHERE id = %1").arg(gone)));
        OfflineImageCache cache(e.store, &nam, dir);
        QCOMPARE(cache.imageCount(), 2);
        e.settings.setOfflineImageLimitMB(1000);
        e.c.setOfflineImages(&cache);
        QCOMPARE(cache.limit(), 1000ll * 1024 * 1024);           // in force at once: a download meanwhile evicts by it
        QCOMPARE(cache.imageCount(), 2);                         // the sweep waits for the event loop
        QTRY_COMPARE(cache.imageCount(), 1);
        QCOMPARE(cache.limit(), 1000ll * 1024 * 1024);
        QCOMPARE(cache.pendingDownloads(), 0);                   // a start fetches nothing
    }
    void addReadLaterIsStoreFirst() {
        FakeEnv e;
        e.extractor.result = ExtractResult{true, "Great Article", "Alice", "<p>full content</p>", QString()};
        QSignalSpy toast(&e.c, &AppController::toast);
        const qint64 rlFeed = e.store.feeds(e.store.accountByKind("readlater")->id)[0].id;
        QVERIFY(e.c.addReadLater("example.com/a"));
        auto arts = e.store.articles({ViewKind::Feed, rlFeed});
        QCOMPARE(arts.size(), 1);                                    // saved before the page is fetched
        QCOMPARE(arts[0].url, "https://example.com/a");
        QVERIFY(!arts[0].isRead);
        QTRY_COMPARE(toast.count(), 1);
        QCOMPARE(toast[0][0].toString(), "Saved to Read Later");
        const qint64 id = arts[0].id;
        QCOMPARE(e.store.article(id)->title, "Great Article");
        QCOMPARE(e.store.article(id)->author, "Alice");
        e.c.setRead(id, true);
        e.extractor.result = ExtractResult{false, QString(), QString(), QString(), "offline"};
        QVERIFY(e.c.addReadLater("https://example.com/a"));          // a failed re-add
        QTRY_COMPARE(toast.count(), 2);
        QVERIFY(toast[1][0].toString().contains("kept the earlier copy"));
        const auto after = *e.store.article(id);
        QCOMPARE(e.store.articles({ViewKind::Feed, rlFeed}).size(), 1);
        QCOMPARE(after.title, "Great Article");                      // not downgraded to the link-only placeholder
        QVERIFY(after.readerHtml.contains("full content"));
        QVERIFY(!after.isRead);                                      // re-adding brings it back as unread
    }
    // The link a save stores: without a section, unless the part after # may load a page of its own.
    void savesTheLinkWithoutItsSection_data() {
        QTest::addColumn<QString>("url");
        QTest::addColumn<QString>("stored");
        const auto row = [](const char* name, const char* url, const char* stored) {
            QTest::newRow(name) << QString::fromUtf8(url) << QString::fromUtf8(stored);
        };
        row("no section", "https://example.test/page?a=1", "https://example.test/page?a=1");
        row("section", "https://example.test/page?a=1#section", "https://example.test/page?a=1");
        row("empty section", "https://example.test/page#", "https://example.test/page");
        row("Unicode section", "https://example.test/čaj?q=ü#úvod", "https://example.test/čaj?q=ü");
        row("section with a query-like value", "https://example.test/page#t=30", "https://example.test/page");
        row("section with an exclamation mark", "https://example.test/page#wow!", "https://example.test/page");
        row("no scheme", "example.test/page#section", "https://example.test/page");
        row("quoted text", "https://example.test/page#:~:text=either/or", "https://example.test/page");
        row("section and quoted text", "https://example.test/page#part:~:text=a", "https://example.test/page");
        row("hash route", "https://example.test/app#/posts/1", "https://example.test/app#/posts/1");
        row("hash route with a query", "https://example.test/#/posts?id=1&b=%2F", "https://example.test/#/posts?id=1&b=%2F");
        row("hash route with quoted text", "https://example.test/#/posts/1:~:text=a", "https://example.test/#/posts/1");
        row("route with a second # and quoted text", "https://example.test/#/posts#b:~:text=a", "https://example.test/#/posts#b");
        row("a link to nowhere", "https://example.test/page#!", "https://example.test/page");
        row("the first route", "https://example.test/app/#/", "https://example.test/app/");
        row("the first hashbang route", "https://example.test/app/#!/", "https://example.test/app/");
        row("hashbang", "https://example.test/#!/posts/1", "https://example.test/#!/posts/1");
        row("hashbang without a slash", "https://example.test/#!posts", "https://example.test/#!posts");
        row("encoded hashbang", "https://example.test/#%21posts", "https://example.test/#%21posts");
        row("route without a marker", "https://example.test/mail#inbox/42", "https://example.test/mail#inbox/42");
    }
    void savesTheLinkWithoutItsSection() {
        QFETCH(QString, url);
        QFETCH(QString, stored);
        FakeEnv e;
        QSignalSpy toast(&e.c, &AppController::toast);
        QVERIFY(e.c.addReadLater(url));
        QTRY_COMPARE(toast.count(), 1);
        const auto rows = e.store.articles({ViewKind::ReadLater});
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().url, stored);
        QCOMPARE(rows.first().guid, stored);
        QVERIFY(e.c.addReadLater(stored));      // what is stored stays as it is, and finds the same article
        QTRY_COMPARE(toast.count(), 2);
        const auto again = e.store.articles({ViewKind::ReadLater});
        QCOMPARE(again.size(), 1);
        QCOMPARE(again.first().id, rows.first().id);
        QCOMPARE(again.first().url, stored);
    }
    // Every way to save a page leads to one article for it, however the link names a section.
    void everySavePathFindsTheSamePage() {
        FakeEnv e;
        ScriptService service(e.c, e.store, e.engine, nullptr);
        QSignalSpy toast(&e.c, &AppController::toast);
        QVERIFY(e.c.addReadLater("https://example.test/page#one"));                       // Save link, in the app
        QTRY_COMPARE(toast.count(), 1);
        const auto rows = e.store.articles({ViewKind::ReadLater});
        QCOMPARE(rows.size(), 1);
        const auto id = rows.first().id;
        e.c.setRead(id, true);
        const auto reply = script(service, {{"command", "save"}, {"url", "https://example.test/page#two"}});   // CLI, browser
        QCOMPARE(reply.exit, 0);
        QCOMPARE(reply.result.value("item").toObject().value("id").toString(), QString::number(id));
        QVERIFY(!e.store.article(id)->isRead);
        e.c.handleInstanceMessage("add https://example.test/page#three");                 // a launch with a link
        QTRY_COMPARE(toast.count(), 2);
        QCOMPARE(e.store.articles({ViewKind::ReadLater}).size(), 1);
        // Pages that differ only after the # stay apart.
        for (const auto* page : {"https://example.test/page#/one", "https://example.test/page#/two"}) QVERIFY(e.c.addReadLater(page));
        QTRY_COMPARE(toast.count(), 4);
        QCOMPARE(e.store.articles({ViewKind::ReadLater}).size(), 3);
    }
    // The page is asked for with the login in its address. The library keeps the address without it.
    void everySavePathLeavesTheLoginOut() {
        FakeEnv e;
        ScriptService service(e.c, e.store, e.engine, nullptr);
        QSignalSpy toast(&e.c, &AppController::toast);
        QVERIFY(e.c.addReadLater("https://me:SECRET@example.test/app"));
        QCOMPARE(e.extractor.asked, QUrl("https://me:SECRET@example.test/app"));
        QTRY_COMPARE(toast.count(), 1);
        QCOMPARE(script(service, {{"command", "save"}, {"url", "https://me:SECRET@example.test/cli"}}).exit, 0);
        QCOMPARE(e.extractor.asked, QUrl("https://me:SECRET@example.test/cli"));
        e.c.handleInstanceMessage("add https://me:SECRET@example.test/launch");
        QTRY_COMPARE(toast.count(), 2);
        // An article whose relative link inherited the login of its feed's address.
        const auto feed = e.addFeedWithArticles("https://me:SECRET@example.test/feed", 1);
        QVERIFY(e.c.addReadLater(e.c.articleDetails(e.store.articles({ViewKind::Feed, feed}).first().id).value("url").toString()));
        QTRY_COMPARE(toast.count(), 3);
        QStringList links;
        for (const auto& a : e.store.articles({ViewKind::ReadLater})) {
            links << a.url;
            QVERIFY2(!(a.guid + a.url + a.title + e.store.article(a.id)->contentHtml).contains("SECRET"), qPrintable(a.url));
        }
        links.sort();
        QCOMPARE(links, QStringList({"https://example.test/app", "https://example.test/cli", "https://example.test/feed/0", "https://example.test/launch"}));
        for (const auto& t : toast) QVERIFY(!t[0].toString().contains("SECRET"));
        // One that an earlier version stored with its login is found without it, and its page asked for with it.
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().filter("rill_").first()));
        QVERIFY(q.exec("UPDATE articles SET guid = 'https://me:SECRET@example.test/app' WHERE url = 'https://example.test/app'"));
        QVERIFY(q.exec("UPDATE articles SET url = guid WHERE guid = 'https://me:SECRET@example.test/app'"));
        QVERIFY(e.c.addReadLater("https://example.test/app"));
        QCOMPARE(e.extractor.asked, QUrl("https://me:SECRET@example.test/app"));
        QVERIFY(e.c.addReadLater("https://new:pw@example.test/app"));
        QCOMPARE(e.extractor.asked, QUrl("https://new:pw@example.test/app"));
        QCOMPARE(e.store.articles({ViewKind::ReadLater}).size(), 4);
        QTRY_COMPARE(toast.count(), 5);
        // The links in the text repeat the login used. It is stored only if the link already has it.
        const auto text = [&](const QString& url, const QString& html) {
            e.extractor.result = ExtractResult{true, "Title", QString(), html, QString()};
            const int shown = toast.count();
            if (!e.c.addReadLater(url) || !QTest::qWaitFor([&] { return toast.count() > shown; })) return QString();
            for (const auto& a : e.store.articles({ViewKind::ReadLater}))
                if (QUrl(a.url).path() == QUrl(url).path()) return e.store.article(a.id)->contentHtml + e.store.article(a.id)->readerHtml;
            return QString();
        };
        const QString used = "<img src=\"https://new:pw@example.test/i.png\">", clean = "<img src=\"https://example.test/i.png\">", old = "<img src=\"https://me:SECRET@example.test/i.png\">";
        QCOMPARE(text("https://new:pw@example.test/text", used), clean + clean);
        QCOMPARE(text("https://new:pw@example.test/app", used), clean + clean);
        QCOMPARE(text("https://example.test/app", old), old + old);
        QCOMPARE(text("https://me:SECRET@example.test/app", old), old + old);
        QCOMPARE(text("https://example.test/shown", used), used + used);       // the page's own words
    }
    // A link saved with its section by an earlier version keeps it: it may be tagged, or synced by that link.
    void savingLeavesEarlierLinksAlone() {
        FakeEnv e;
        const qint64 feed = e.store.feeds(e.store.accountByKind("readlater")->id).first().id;
        const auto earlier = e.store.saveReadLater(feed, "https://example.test/page#section", 100);
        QSignalSpy toast(&e.c, &AppController::toast);
        QVERIFY(e.c.addReadLater("https://example.test/page"));
        QTRY_COMPARE(toast.count(), 1);
        const auto kept = e.store.article(earlier);
        QVERIFY(kept);
        QCOMPARE(kept->url, "https://example.test/page#section");
        QCOMPARE(kept->guid, kept->url);
        QCOMPARE(kept->fetchedAt, 100);
        QCOMPARE(e.store.articles({ViewKind::ReadLater}).size(), 2);
    }
    // Saving that very address again finds it, as it always did, and leaves its link alone.
    void savingAnEarlierLinkAgainFindsIt() {
        FakeEnv e;
        const qint64 feed = e.store.feeds(e.store.accountByKind("readlater")->id).first().id;
        const auto earlier = e.store.saveReadLater(feed, "https://example.test/page#section", 100);
        const auto uid = e.store.savedItemUid(earlier);
        e.c.setRead(earlier, true);
        e.extractor.result = ExtractResult{true, "Page", QString(), "<p>Text</p>", QString()};
        ScriptService service(e.c, e.store, e.engine, nullptr);
        QSignalSpy toast(&e.c, &AppController::toast);
        QVERIFY(e.c.addReadLater("https://example.test/page#section"));
        QTRY_COMPARE(toast.count(), 1);
        QCOMPARE(e.store.articles({ViewKind::ReadLater}).size(), 1);
        const auto again = e.store.article(earlier);
        QVERIFY(again && !again->isRead && again->fetchedAt > 100);
        QCOMPARE(again->title, "Page");
        QCOMPARE(again->url, "https://example.test/page#section");
        QCOMPARE(again->guid, again->url);
        QCOMPARE(e.store.savedItemUid(earlier), uid);

        // Another section is not that address: the page itself is saved, once.
        const auto save = [&](const char* url) {
            return script(service, {{"command", "save"}, {"url", url}}).result.value("item").toObject().value("id").toString().toLongLong();
        };
        const auto page = save("https://example.test/page#other");
        QVERIFY(page > 0 && page != earlier);
        QCOMPARE(e.store.article(page)->url, "https://example.test/page");
        // With both stored, each address finds its own.
        QCOMPARE(save("https://example.test/page#section"), earlier);
        QCOMPARE(save("https://example.test/page"), page);
        QCOMPARE(save("https://example.test/page#third"), page);
        QCOMPARE(e.store.articles({ViewKind::ReadLater}).size(), 2);
    }
    void addReadLaterRejectsHostlessUrls() {
        FakeEnv e;
        QSignalSpy toast(&e.c, &AppController::toast);
        QVERIFY(!e.c.addReadLater("https://"));
        QVERIFY(!e.c.addReadLater("   "));
        QCOMPARE(toast.count(), 2);
        QCOMPARE(toast[0][0].toString(), "Not a valid URL");
        QCOMPARE(e.extractor.calls, 0);
    }
    void addReadLaterRejectsFileScheme() {
        FakeEnv e;
        QSignalSpy toast(&e.c, &AppController::toast);
        QVERIFY(!e.c.addReadLater("file:///etc/passwd"));
        QCOMPARE(toast.count(), 1);
        QCOMPARE(toast[0][0].toString(), "Not a valid URL");
        QCOMPARE(e.extractor.calls, 0);
        const auto rl = e.store.accountByKind("readlater");
        QVERIFY(e.store.articles({ViewKind::Feed, e.store.feeds(rl->id)[0].id}).isEmpty());
    }
    void signInFailuresDoNotSave() {
        Env e;
        FakeHttpServer server;
        QSignalSpy fresh(&e.c, &AppController::accountSetupFailed);
        QSignalSpy mini(&e.c, &AppController::minifluxSetupFinished);
        const auto count = e.store.accounts().size();
        for (int status : {400, 401, 403, 404, 500, 503, 200}) {
            server.routeStatic("/api/greader.php/accounts/ClientLogin", status, "Auth=\nprivate-value");
            server.routeStatic("/v1/me", status, R"({"error_message":"private-value"})");
            e.c.addFreshRssAccount("Work", server.baseUrl(), "reader", "private-value");
            e.c.setupMiniflux(0, "Work", server.baseUrl(), "private-value", false);
            QTRY_COMPARE(fresh.size(), 1);
            QTRY_COMPARE(mini.size(), 1);
            for (auto* spy : {&fresh, &mini}) {
                const auto failure = spy->takeFirst();
                const auto message = failure.first().toString();
                QVERIFY(!message.isEmpty() && !message.contains("private-value"));
                QCOMPARE(failure.at(1).toBool(), status != 401);
                QCOMPARE(message.contains(spy == &fresh ? "API password" : "API key"), status == 401);
                if (status == 200 && spy == &fresh) QVERIFY(message.contains("token"));
                if (status >= 500) QVERIFY(message.contains("unavailable"));
                // FreshRSS answers 503 while its API is off, and 400 to a username it does not allow.
                QCOMPARE(message.contains("Enable API access"), status == 503 && spy == &fresh);
                QCOMPARE(message.contains("username"), (status == 400 || status == 401) && spy == &fresh);
            }
            QCOMPARE(e.store.accounts().size(), count);
        }
    }
    // Setup refuses credentials in the address, but an account saved with them keeps working.
    void freshRssAddressWithCredentials() {
        Env e;
        FakeGReaderServer srv;
        auto address = srv.baseUrl();
        address.replace("://", "://proxy:p%40ss@");
        QSignalSpy failed(&e.c, &AppController::accountSetupFailed);
        QSignalSpy ok(&e.c, &AppController::accountSetupSucceeded);
        e.c.addFreshRssAccount("New", address, "me@example.com", "secret");
        QTRY_COMPARE(failed.size(), 1);
        QVERIFY(failed.first().first().toString().contains("without credentials"));
        QCOMPARE(srv.loginCalls, 0);

        AccountRecord saved; saved.kind = "freshrss"; saved.name = "FR"; saved.endpoint = address; saved.username = "me@example.com";
        const auto id = rill::AccountFixture::insert(e.store, saved);
        e.c.reloginAccount(id, "secret");
        QTRY_COMPARE(ok.size(), 1);
        QCOMPARE(e.store.account(id)->authToken, "AUTHTOKEN");

        // Adding the server again without them finds the saved account. Another user is a new one.
        QSignalSpy connected(&e.c, &AppController::accountAlreadyConnected);
        const int logins = srv.loginCalls;
        e.c.addFreshRssAccount("Again", srv.baseUrl(), "me@example.com", "secret");
        QCOMPARE(connected.size(), 1);
        QCOMPARE(connected.first().at(1).toLongLong(), id);
        QCOMPARE(srv.loginCalls, logins);
        e.c.addFreshRssAccount("Other", srv.baseUrl(), "other@example.com", "secret");
        QTRY_COMPARE(srv.loginCalls, logins + 1);
        QCOMPARE(connected.size(), 1);
    }
    void addFreshRssAccountStoresTokenNotPassword() {
        Env e;
        FakeGReaderServer srv;
        QSignalSpy ok(&e.c, &AppController::accountSetupSucceeded);
        QSignalSpy failed(&e.c, &AppController::accountSetupFailed);
        e.c.addFreshRssAccount("My FreshRSS", srv.baseUrl(), "me@example.com", "secret");
        QTRY_COMPARE_WITH_TIMEOUT(ok.count(), 1, 5000);
        const auto acc = e.store.accountByKind("freshrss");
        QVERIFY(acc.has_value());
        QCOMPARE(acc->name, "My FreshRSS"); QCOMPARE(acc->endpoint, srv.baseUrl()); QCOMPARE(acc->username, "me@example.com"); QCOMPARE(acc->authToken, "AUTHTOKEN");
        QCOMPARE(e.c.accountDetails(acc->id).value("needsLogin").toBool(), false);
        QSignalSpy duplicate(&e.c, &AppController::accountAlreadyConnected);
        e.c.addFreshRssAccount("Other", srv.baseUrl() + "/api/greader.php/", " me@example.com ", "changed");
        QCOMPARE(duplicate.size(), 1);
        QCOMPARE(duplicate.first().last().toLongLong(), acc->id);
        QCOMPARE(srv.loginCalls, 1);
        e.c.reloginAccount(acc->id, "wrong");
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);
        QVERIFY(failed[0][0].toString().contains("API password"));
        QCOMPARE(e.store.accounts().size(), 3);                            // local, readlater, one freshrss
    }
    void addFreshRssAccountStoresNormalisedEndpointAndWarnsOnHttp() {
        Env e;
        FakeGReaderServer srv;
        QVERIFY(srv.baseUrl().startsWith("http://"));
        QSignalSpy ok(&e.c, &AppController::accountSetupSucceeded);
        QSignalSpy toast(&e.c, &AppController::toast);
        e.c.addFreshRssAccount("FR", srv.baseUrl() + "/api/greader.php/", "me@example.com", "secret");
        QTRY_COMPARE_WITH_TIMEOUT(ok.count(), 1, 5000);
        QCOMPARE(e.store.account(ok[0][0].toLongLong())->endpoint, srv.baseUrl());
        QVERIFY(toast.count() >= 1);
        QVERIFY2(toast[0][0].toString().contains("unencrypted"), qPrintable(toast[0][0].toString()));
    }
    void removedAccountGetsNoUpdatedStatus() {
        Env e;
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 id = rill::AccountFixture::insert(e.store, fr);
        e.engine.setSourceFactory([&](const AccountRecord& acc, QObject* parent) -> Source* {
            if (acc.kind != "freshrss") return nullptr;
            auto* src = new FakeSource(parent);
            src->onFetchItems = [&e, id] { e.c.removeAccount(id); };   // removed while its sync is in flight
            return src;
        });
        QSignalSpy toast(&e.c, &AppController::toast);
        QSignalSpy done(&e.engine, &SyncEngine::finished);
        e.engine.refreshAll(true);
        QTRY_COMPARE(done.count(), 1);
        QVERIFY(!e.store.account(id).has_value());
        QVERIFY2(!e.c.statusMessage().contains("FR") && !e.c.statusMessage().contains(QString::number(id)), qPrintable(e.c.statusMessage()));
        QCOMPARE(toast.count(), 0);
    }
    void accountDisplayKeepsInstallationPathWithoutSecrets() {
        Env e;
        AccountRecord a;
        a.kind = "freshrss";
        a.name = "Work";
        a.username = "reader";
        a.authToken = "private-token";
        a.endpoint = "https://legacy:private-password@reader.example:8443/team/rss?key=private-query#private-fragment";
        const auto id = AccountFixture::insert(e.store, a);
        const auto details = e.c.accountDetails(id);
        QCOMPARE(details["endpoint"].toString(), "https://reader.example:8443/team/rss");
        QCOMPARE(details["username"].toString(), "reader");
        QVERIFY(!details.contains("authToken"));
        QVERIFY(!e.c.exportAccounts().last().toMap()["name"].toString().contains("private"));
    }
    void savedAccountSurvivesFirstSyncFailureAndRetry() {
        QTemporaryDir dir;
        const QString path = dir.filePath("library.db");
        FakeGReaderServer server;
        QNetworkAccessManager nam;
        qint64 id = 0;
        {
            Env e(path);
            e.engine.setProviders(appProviders(e.store, nam));
            server.overridePath = "/reader/api/0/subscription/list";
            server.overrideStatus = 503;
            QSignalSpy finished(&e.engine, &SyncEngine::finished);
            e.c.addFreshRssAccount("Work", server.baseUrl(), server.email, server.password);
            QTRY_COMPARE(finished.size(), 1);
            id = e.store.accountByKind("freshrss")->id;
            QVERIFY(!e.c.accountDetails(id)["lastError"].toString().isEmpty());
            QCOMPARE(e.store.account(id)->lastSyncAt, 0);
        }
        {
            Env e(path);
            e.engine.setProviders(appProviders(e.store, nam));
            QVERIFY(!e.c.accountDetails(id)["lastError"].toString().isEmpty());
            QSignalSpy finished(&e.engine, &SyncEngine::finished);
            e.c.refreshAccount(id);
            QVERIFY(e.c.accountDetails(id)["syncing"].toBool());
            QTRY_COMPARE(finished.size(), 1);
            QVERIFY(!e.c.accountDetails(id)["syncing"].toBool());
            QVERIFY(e.c.accountDetails(id)["lastError"].toString().isEmpty());
            QVERIFY(e.store.account(id)->lastSyncAt > 0);
            QCOMPARE(e.c.accountDetails(id)["subscriptions"].toInt(), 0);
            server.subscriptions << FakeGReaderServer::Subscription{"feed/1", "News", "https://example.test/rss", {}, {}};
            e.c.refreshAccount(id);
            QTRY_COMPARE(finished.size(), 2);
            QCOMPARE(e.c.accountDetails(id)["subscriptions"].toInt(), 1);
            QCOMPARE(server.loginCalls, 1);
        }
        Env reopened(path);
        QCOMPARE(reopened.c.accountDetails(id)["subscriptions"].toInt(), 1);
        QVERIFY(reopened.c.accountDetails(id)["lastSyncAt"].toLongLong() > 0);
    }
    void reconnectAndRemovalLeaveTheOtherServerAndLocalLibraryAlone() {
        FakeGReaderServer first, second;
        QNetworkAccessManager nam;
        Env e;
        e.engine.setProviders(appProviders(e.store, nam));
        const QString url = "https://example.test/rss";
        const QString remoteId = "tag:google.com,2005:reader/item/0000000000000001";
        const auto local = e.addFeedWithArticles(url, 1);
        const auto saved = e.store.feeds(e.store.accountByKind("readlater")->id).first();
        const auto connectServer = [&](FakeGReaderServer& server, const QString& name) {
            server.subscriptions << FakeGReaderServer::Subscription{"feed/" + url, name, url, url, {}};
            FakeGReaderServer::Item item;
            item.longId = remoteId; item.feedStreamId = "feed/" + url; item.title = name;
            item.url = "https://example.test/post"; item.published = QDateTime::currentSecsSinceEpoch();
            server.items << item;
            e.c.addFreshRssAccount(name, server.baseUrl(), server.email, server.password);
        };
        QSignalSpy connected(&e.c, &AppController::accountSetupSucceeded);
        QSignalSpy finished(&e.engine, &SyncEngine::finished);
        connectServer(first, "First");
        QTRY_COMPARE(finished.size(), 1);
        connectServer(second, "Second");
        QTRY_COMPARE(finished.size(), 2);
        QCOMPARE(connected.size(), 2);
        const auto a = connected.first().first().toLongLong(), b = connected.last().first().toLongLong();
        const auto one = e.store.articleByRemoteId(a, remoteId), two = e.store.articleByRemoteId(b, remoteId);
        QVERIFY(one && two && one->id != two->id);
        const auto requests = second.requests().size();
        e.c.setStarred(two->id, true); // pending offline edit must not drain during the other login
        e.c.setRead(one->id, true);
        e.c.setStarred(one->id, true);
        first.validToken = "replacement";
        e.c.reloginAccount(a, first.password);
        QTRY_COMPARE(finished.size(), 3);
        QVERIFY(first.items.first().read && first.items.first().starred);
        QCOMPARE(e.store.account(a)->authToken, first.validToken);
        const auto beforeRemoval = first.requests().size();
        e.c.refreshFeed(one->feedId);
        QVERIFY(e.engine.isSyncing());
        QVERIFY(e.c.removeAccount(a));
        QTRY_COMPARE(finished.size(), 4);
        QVERIFY(!e.store.article(one->id));
        QCOMPARE(first.requests().size(), beforeRemoval + 1);
        QCOMPARE(second.requests().size(), requests);
        QVERIFY(!second.items.first().read && !second.items.first().starred);
        QCOMPARE(e.store.pendingActions(b).size(), 1);
        QVERIFY(!e.store.article(two->id)->isRead && e.store.article(two->id)->isStarred);
        QCOMPARE(e.store.feeds(b).first().id, two->feedId);
        QCOMPARE(e.store.feeds(e.local()).first().id, local);
        QCOMPARE(e.store.feed(local)->url, url);
        QCOMPARE(e.store.feeds(saved.accountId).first().id, saved.id);
        e.c.refreshFeed(two->feedId);
        QTRY_COMPARE(finished.size(), 5);
        QVERIFY(second.items.first().starred && !second.items.first().read);
        QCOMPARE(e.store.pendingActionCount(), 0);
    }
    void shutdownDuringKeyringWrite() {
        struct DelayedKeyring : FakeKeyring {
            QSemaphore entered, release, removed;
            bool write(const QString& slot, const QByteArray& key) override {
                entered.release();
                if (!release.tryAcquire(1, 5000)) return false;
                return FakeKeyring::write(slot, key);
            }
            bool remove(const QString& slot) override {
                const bool ok = FakeKeyring::remove(slot);
                removed.release();
                return ok;
            }
        };
        auto keys = std::make_shared<DelayedKeyring>();
        FakeMinifluxServer server;
        {
            Env e;
            e.c.setMinifluxKeyring(keys);
            e.c.setupMiniflux(0, "Work", server.endpoint(), server.key, false);
            QTRY_VERIFY(keys->entered.available());
        }
        keys->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(keys->removed.available(), 1000);
        QVERIFY(keys->values().isEmpty());
    }
    void flagsDuringImport_data() {
        QTest::addColumn<bool>("commit");
        QTest::newRow("commit") << true;
        QTest::newRow("rollback") << false;
    }
    void flagsDuringImport() {
        QFETCH(bool, commit);
        QTemporaryDir dir;
        const auto path = dir.filePath("library.db");
        Env e(path);
        const auto localFeed = e.addFeedWithArticles("https://local.test/feed", 2);
        const auto local = e.store.articles({ViewKind::Feed, localFeed});
        const auto fx = addRemoteAccounts(e.store);
        ArticleRecord item;
        item.feedId = fx.feedA;
        item.guid = item.remoteId = "remote-1";
        item.title = "Remote";
        item.fetchedAt = item.publishedAt = 1;
        const auto remote = e.store.insertRemoteArticle(item);
        QVERIFY(remote);
        e.c.setAccountFilter(e.local());
        QSignalSpy alerts(&e.c, &AppController::toast);
        auto release = std::make_shared<QSemaphore>();
        std::optional<QString> result;
        e.store.publishImport(&e.engine, [] { return true; }, [release, commit](Store&) {
            if (!release->tryAcquire(1, 2000)) return QString("blocked");
            return commit ? QString() : QString("rollback");
        }, [&](QString error) { result = error; });

        QElapsedTimer clock;
        clock.start();
        e.c.setStarred(local.first().id, true);
        const auto row = e.c.articles()->rowForArticle(local.first().id);
        QVERIFY(row >= 0);
        QVERIFY(e.c.articles()->data(e.c.articles()->index(row), ArticleListModel::IsStarredRole).toBool());
        e.c.setStarred(local.last().id, true);
        e.c.setStarred(local.last().id, false);
        e.c.setAccountFilter(fx.accA);
        e.c.setRead(remote, true);
        e.c.setStarred(remote, true);
        const auto elapsed = clock.elapsed();
        release->release();
        QVERIFY2(elapsed < 500, "Flag changes blocked on the import writer");
        QVERIFY(e.c.articleDetails(remote).value("isRead").toBool());
        QVERIFY(!e.c.articleDetails(local.last().id).value("isStarred").toBool());
        QVERIFY(!e.store.article(remote)->isRead);
        QTRY_VERIFY(result.has_value());
        QCOMPARE(*result, commit ? "" : "rollback");
        QVERIFY(alerts.isEmpty());
        Store reopened;
        QVERIFY(reopened.open(path));
        QVERIFY(reopened.article(local.first().id)->isStarred);
        QVERIFY(!reopened.article(local.last().id)->isStarred);
        QVERIFY(reopened.article(remote)->isRead);
        QVERIFY(reopened.article(remote)->isStarred);
        QCOMPARE(reopened.pendingActionsFor(fx.accA, remote).size(), 2);
        // The next server snapshot still reflects the state before delivery.
        QVERIFY(reopened.applyRemoteState(fx.accA, {item.remoteId}, {}).ok);
        QVERIFY(reopened.article(remote)->isRead);
        QVERIFY(reopened.article(remote)->isStarred);
    }

    void bulkDuringImportUsesOriginalSelection() {
        QTemporaryDir dir;
        Env e(dir.filePath("library.db"));
        const auto feed = e.addFeedWithArticles("https://local.test/feed", 2);
        const auto local = e.store.articles({ViewKind::Feed, feed});
        const auto fx = addRemoteAccounts(e.store);
        e.c.setAccountFilter(e.local());
        QCOMPARE(e.c.prepareMarkAllRead(), 2);
        auto release = std::make_shared<QSemaphore>();
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [release](Store&) {
            release->tryAcquire(1, 2000);
            return QString();
        }, [&](QString) { finished = true; });
        QElapsedTimer clock;
        clock.start();
        e.c.confirmMarkAllRead();
        e.c.setRead(local.first().id, false);
        e.c.setAccountFilter(fx.accA);
        QVERIFY(!e.c.removeAccount(fx.accA)); // synchronous failure returns promptly
        release->release();
        QVERIFY(clock.elapsed() < 500);
        QTRY_VERIFY(finished);
        QVERIFY(!e.store.article(local.first().id)->isRead);
        QVERIFY(e.store.article(local.last().id)->isRead);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, fx.feedA}), 3);
        QVERIFY(e.c.removeAccount(fx.accA));
    }

    void scrollPreferenceDuringImport_data() {
        QTest::addColumn<bool>("on");
        QTest::newRow("enable") << true;
        QTest::newRow("disable") << false;
    }

    void scrollPreferenceDuringImport() {
        QFETCH(bool, on);
        QTemporaryDir dir;
        Env e(dir.filePath("library.db"));
        const auto fx = addRemoteAccounts(e.store);
        e.c.setAccountFilter(fx.accA);
        e.c.setMarkReadOnScroll(fx.accA, !on);
        const auto first = e.c.articles()->articleIdAt(0);
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [](Store&) { return QString(); },
                              [&](QString) { finished = true; });
        e.c.setMarkReadOnScroll(fx.accA, on);
        const bool shown = e.c.markReadOnScroll(fx.accA);
        e.c.noteVisibleRows(0, 2);
        e.c.markScrolledRows(1);
        QTRY_VERIFY(finished);
        QCOMPARE(e.store.account(fx.accA)->markReadOnScroll, on);
        QCOMPARE(e.store.article(first)->isRead, on);
        QCOMPARE(e.store.pendingActionsFor(fx.accA, first).size(), on ? 1 : 0);
        QCOMPARE(shown, on);
    }

    void bulkAfterQueuedEdits_data() {
        QTest::addColumn<bool>("starred");
        QTest::newRow("toggle") << false;
        QTest::newRow("starred") << true;
    }

    void bulkAfterQueuedEdits() {
        QFETCH(bool, starred);
        QTemporaryDir dir;
        Env e(dir.filePath("library.db"));
        const auto fx = addRemoteAccounts(e.store);
        e.c.setAccountFilter(fx.accA);
        auto rows = e.store.articles({ViewKind::Feed, fx.feedA});
        const auto first = rows.first().id, last = rows.last().id;
        if (starred) {
            e.c.setStarred(first, true);
            e.c.setViewMode(int(ViewFilter::Starred));
        } else e.c.setRead(last, true);
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [](Store&) { return QString(); },
                              [&](QString) { finished = true; });
        if (starred) {
            e.c.setStarred(first, false);
            e.c.setStarred(last, true);
        } else {
            e.c.setRead(first, true);
            e.c.setRead(first, false);
            e.c.setRead(last, false);
        }
        const int count = e.c.unreadCountInView(e.c.viewKind(), e.c.viewId());
        const int prepared = e.c.prepareMarkAllRead();
        e.c.confirmMarkAllRead();
        const int remaining = e.c.prepareMarkAllRead();
        QTRY_VERIFY(finished);
        QCOMPARE(e.store.article(first)->isRead, !starred);
        QVERIFY(e.store.article(last)->isRead);
        QCOMPARE(count, starred ? 1 : 3);
        QCOMPARE(prepared, count);
        QCOMPARE(remaining, 0);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, fx.feedB}), 2);
    }

    void correctedSearchDuringQueuedStar() {
        QTemporaryDir dir;
        Env e(dir.filePath("library.db"));
        const auto feed = e.addFeedWithArticles("https://local.test/feed", 0);
        ParsedItem hit; hit.guid = "hit"; hit.title = "Agentic";
        ParsedItem other; other.guid = "other"; other.title = "Agentc";
        QCOMPARE(e.store.upsertArticles(feed, {hit, other}, 1).inserted, 2);
        const auto hits = e.store.search({}, "agentic");
        QCOMPARE(hits.size(), 1);
        const auto id = hits.first().id;
        e.c.selectView(int(ViewKind::All), 0);
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [](Store&) { return QString(); },
                              [&](QString) { finished = true; });
        e.c.setStarred(id, true);
        e.c.setViewMode(int(ViewFilter::Starred));
        auto* list = e.c.articles();
        list->setSearchQuery("agentc");
        QCOMPARE(list->count(), 1);
        QCOMPARE(list->articleIdAt(0), id);
        // The unstarred literal must not veto correction during confirmation.
        const int count = e.c.unreadCountInView(e.c.viewKind(), e.c.viewId());
        const int prepared = e.c.prepareMarkAllRead();
        e.c.confirmMarkAllRead();
        QTRY_VERIFY(finished);
        QCOMPARE(count, 1);
        QCOMPARE(prepared, 1);
        QVERIFY(e.store.article(id)->isStarred);
        QVERIFY(e.store.article(id)->isRead);
        QCOMPARE(e.store.unreadCount({ViewKind::Feed, feed}), 1);
    }

    void switchFiltersDuringImport_data() {
        QTest::addColumn<bool>("starred");
        QTest::newRow("unread") << false;
        QTest::newRow("starred") << true;
    }

    void switchFiltersDuringImport() {
        QFETCH(bool, starred);
        QTemporaryDir dir;
        Env e(dir.filePath("library.db"));
        const auto fx = addRemoteAccounts(e.store);
        e.c.setAccountFilter(fx.accA);
        e.c.setViewMode(int(ViewFilter::All));
        auto* list = e.c.articles();
        const auto garden = list->articleIdAt(0), other = list->articleIdAt(1), rust = list->articleIdAt(2);
        e.store.setRead(rust, true);
        e.store.setStarred(garden, true);
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [](Store&) { return QString(); },
                              [&](QString) { finished = true; });
        e.c.setRead(rust, false);
        e.c.setRead(garden, true);
        e.c.setStarred(rust, true);
        e.c.setStarred(garden, false);
        e.c.setViewMode(int(starred ? ViewFilter::Starred : ViewFilter::Unread));
        QCOMPARE(list->count(), starred ? 1 : 2);
        QCOMPARE(list->rowForArticle(garden), -1);
        QCOMPARE(list->articleIdAt(list->nextUnreadRow(-1)), starred ? rust : other);
        QCOMPARE(list->articleIdAt(list->nextUnreadRow(starred ? -1 : 0)), rust);
        list->setSearchQuery("garden");
        QCOMPARE(list->rowForArticle(rust), -1);
        list->setSearchQuery("rust");
        QCOMPARE(list->count(), 1);
        QCOMPARE(list->articleIdAt(0), rust);
        QCOMPARE(e.c.prepareMarkAllRead(), 1);
        e.c.cancelMarkAllRead();
        QTRY_VERIFY(finished);
        QCOMPARE(list->count(), 1);
        QCOMPARE(list->articleIdAt(0), rust);
        QVERIFY(!e.store.article(rust)->isRead);
        QVERIFY(e.store.article(rust)->isStarred);
    }

    void clearReadAfterFilterSwitch() {
        QTemporaryDir dir;
        Env e(dir.filePath("library.db"));
        const auto fx = addRemoteAccounts(e.store);
        e.c.setAccountFilter(fx.accA);
        e.c.setViewMode(int(ViewFilter::All));
        auto* list = e.c.articles();
        const auto first = list->articleIdAt(0);
        e.store.setRead(first, true);
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [](Store&) { return QString(); },
                              [&](QString) { finished = true; });
        e.c.setRead(first, false);
        e.c.setStarred(first, true);
        e.c.setViewMode(int(ViewFilter::Starred));
        QCOMPARE(e.c.prepareMarkAllRead(), 1);
        e.c.confirmMarkAllRead();
        list->clearRead();
        QCOMPARE(list->count(), 0);
        QTRY_VERIFY(finished);
        QVERIFY(e.store.article(first)->isRead);
        QCOMPARE(list->count(), 0);
        e.c.setRead(first, false);
        QCOMPARE(list->articleIdAt(0), first);
    }

    void nextPageDuringImport() {
        QTemporaryDir dir;
        Env e(dir.filePath("library.db"));
        e.addFeedWithArticles("https://local.test/feed", ArticlePage::size + 1);
        e.c.setViewMode(int(ViewFilter::All));
        auto* list = e.c.articles();
        list->fetchMore();
        const auto last = list->articleIdAt(ArticlePage::size);
        QVERIFY(last);
        e.store.setRead(last, true);
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [](Store&) { return QString(); },
                              [&](QString) { finished = true; });
        e.c.setRead(last, false);
        e.c.setViewMode(int(ViewFilter::Unread));
        QCOMPARE(list->articleIdAt(list->nextUnreadRow(ArticlePage::size - 1)), last);
        QTRY_VERIFY(finished);
        QCOMPARE(list->rowForArticle(last), ArticlePage::size);
    }

    void previewNavigationDuringImport() {
        QTemporaryDir dir;
        Env e(dir.filePath("library.db"));
        const int count = ArticlePage::size + 5;
        e.addFeedWithArticles("https://local.test/feed", count);
        e.c.setViewMode(int(ViewFilter::All));
        auto* list = e.c.articles();
        QCOMPARE(list->count(), ArticlePage::size);
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [](Store&) { return QString(); },
                              [&](QString) { finished = true; });
        QCOMPARE(e.c.prepareMarkAllRead(), count);
        e.c.confirmMarkAllRead();
        const int next = list->nextUnreadRow(0);
        list->clearRead();
        const int visible = list->count();
        QTRY_VERIFY(finished);
        QCOMPARE(next, -1);
        QCOMPARE(visible, 5);
        QCOMPARE(list->count(), 5);
    }

    void queuedReadSurvivesFailedSidebarRefresh() {
        QTemporaryDir dir;
        Env e(dir.filePath("library.db"));
        const auto feed = e.addFeedWithArticles("https://x/feed", 1);
        const auto id = article(e.store, feed, 0);
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().filter("rill_").first()));
        QSignalSpy alerts(&e.c, &AppController::toast);
        QSignalSpy failures(&e.store, &Store::bulkWriteFailed);
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [](Store&) { return QString(); },
                              [&](QString error) { QVERIFY(error.isEmpty()); finished = true; });
        QCOMPARE(e.c.prepareMarkAllRead(), 1);
        QCOMPARE(e.c.confirmMarkAllRead(), 0);
        // Only the sidebar's snapshot on this connection fails after the write.
        QVERIFY(q.exec("CREATE TEMP TABLE tags (id INTEGER)"));
        QTRY_VERIFY(finished);
        QVERIFY(e.store.article(id)->isRead);
        QCOMPARE(failures.size(), 1);
        QCOMPARE(alerts.size(), 0);
        QVERIFY(q.exec("DROP TABLE temp.tags"));
        QCOMPARE(e.c.undoMarkRead(), 1);
        QVERIFY(!e.store.article(id)->isRead);
    }

    void pendingFlagFailureRollsBack_data() {
        QTest::addColumn<bool>("bulk");
        QTest::newRow("single") << false;
        QTest::newRow("bulk") << true;
    }

    void pendingFlagFailureRollsBack() {
        QFETCH(bool, bulk);
        QTemporaryDir dir;
        const auto path = dir.filePath("library.db");
        Env e(path);
        const auto fx = addRemoteAccounts(e.store);
        const auto remote = e.store.articles({ViewKind::Feed, fx.feedA}).first().id;
        {
            auto sql = QSqlDatabase::addDatabase("QSQLITE", path);
            sql.setDatabaseName(path);
            QVERIFY(sql.open());
            QSqlQuery q(sql);
            QVERIFY(q.exec("CREATE TRIGGER reject_action BEFORE INSERT ON pending_actions BEGIN SELECT RAISE(ABORT, 'stop'); END"));
        }
        QSqlDatabase::removeDatabase(path);
        QSignalSpy alerts(&e.c, &AppController::toast);
        bool finished = false;
        e.store.publishImport(&e.engine, [] { return true; }, [](Store&) { return QString(); },
                              [&](QString) { finished = true; });
        if (bulk) {
            QCOMPARE(e.c.prepareMarkAllRead(), 5);
            e.c.confirmMarkAllRead();
            e.c.articles()->clearRead();
            QCOMPARE(e.c.articles()->count(), 0);
        } else {
            e.c.setStarred(remote, true);
            QVERIFY(e.c.articleDetails(remote).value("isStarred").toBool());
            e.c.setViewMode(int(ViewFilter::Starred));
            QCOMPARE(e.c.articles()->articleIdAt(0), remote);
            e.c.articles()->reload();
            e.c.setStarred(remote, false);
            e.c.articles()->reload();
            QCOMPARE(e.c.articles()->articleIdAt(0), remote); // held until the queued changes settle
        }
        QTRY_VERIFY(finished);
        if (!bulk) {
            QCOMPARE(e.c.articles()->count(), 0);
            e.c.setViewMode(int(ViewFilter::Unread));
        }
        QCOMPARE(alerts.size(), 1);
        QCOMPARE(e.c.articles()->count(), 5);
        QVERIFY(!e.c.articleDetails(remote).value("isStarred").toBool());
        QVERIFY(!e.store.article(remote)->isStarred);
        QCOMPARE(e.store.pendingActionCount(), 0);
    }

    void queuedEditsSurviveShutdown() {
        QTemporaryDir dir;
        const auto path = dir.filePath("library.db");
        qint64 first, second;
        {
            Env e(path);
            e.c.setMarkReadOnScroll(e.local(), true);
            e.addFeedWithArticles("https://local.test/feed", 2);
            first = e.c.articles()->articleIdAt(0);
            second = e.c.articles()->articleIdAt(1);
            QVERIFY(first && second);
            auto release = std::make_shared<QSemaphore>();
            e.store.publishImport(&e.engine, [] { return true; }, [release](Store&) {
                release->tryAcquire(1, 2000);
                return QString();
            }, [](QString) {});
            e.c.noteVisibleRows(0, 2);
            QElapsedTimer clock;
            clock.start();
            e.c.markScrolledRows(1);
            QVERIFY(e.c.addReadLater("https://later.test/story"));
            e.c.setStarred(second, true);
            e.c.setViewMode(2);
            release->release();
            QVERIFY(clock.elapsed() < 500);
            // No processEvents() before the controller is destroyed.
        }
        Store reopened;
        QVERIFY(reopened.open(path));
        QVERIFY(reopened.article(first)->isRead);
        QVERIFY(!reopened.article(second)->isRead);
        QVERIFY(reopened.article(second)->isStarred);
        QCOMPARE(reopened.articles({ViewKind::ReadLater}).size(), 1);
    }

    void minifluxSubscriptionsFromTheApp() {
        Env e;
        FakeMinifluxServer server;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        e.engine.setProviders(appProviders(e.store, nam, keys));
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = e.store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        e.engine.refreshAccount(a.id);
        QTRY_COMPARE(synced.size(), 1);
        const auto feed = e.store.feeds(a.id).first();
        const auto choices = e.c.subscriptionAccounts();
        QVERIFY(std::any_of(choices.cbegin(), choices.cend(), [&](const QVariant& c) {
            return c.toMap().value("id") == itemKey(a.id);
        }));
        const auto details = e.c.feedDetails(feed.id);
        QVERIFY(details.value("canRename").toBool() && details.value("canMove").toBool() && details.value("canUnsubscribe").toBool());
        QCOMPARE(details.value("provider").toString(), "Miniflux");
        QVERIFY(!details.value("defaultCategory").toBool());
        const auto folder = e.c.remoteFolderDetails(*feed.folderId);
        QVERIFY(folder.value("removalDeletesFeeds").toBool());
        QCOMPARE(folder.value("feeds").toInt(), 1);
        QSignalSpy edited(&e.c, &AppController::feedEditFinished);
        // Category protection holds even if the dialog is bypassed.
        e.c.changeRemoteFolder(*feed.folderId, folder.value("stream").toString(), {}, true);
        QTRY_COMPARE(edited.size(), 1);
        QVERIFY(edited.last().first().toString().contains("Move or unsubscribe"));
        QVERIFY(server.writes.isEmpty());
        QVERIFY(e.store.feed(feed.id));
        e.c.changeRemoteFeed(feed.id, feed.remoteId, {}, QStringLiteral("Tech"), {});
        QTRY_COMPARE(edited.size(), 2);
        QVERIFY2(edited.last().first().toString().isEmpty(), qPrintable(edited.last().first().toString()));
        QCOMPARE(server.feeds.first().category, 100);
        QCOMPARE(e.store.folder(*e.store.feed(feed.id)->folderId)->title, "Tech");
        e.c.changeRemoteFeed(feed.id, feed.remoteId, {}, QString(""), {});
        QTRY_COMPARE(edited.size(), 3);
        QVERIFY(edited.last().first().toString().contains("category"));
        QCOMPARE(server.writes.size(), 2);
        // Adding a feed Miniflux already has says so, instead of a plain "Subscribed".
        FakeHttpServer site;
        site.routeStatic("/feed", 200, "<rss><channel><title>Site</title><item><guid>42</guid><title>First</title></item></channel></rss>");
        server.feeds.append({60, "Theirs", site.baseUrl() + "/feed", 2});
        QSignalSpy added(&e.c, &AppController::feedSubscribed);
        e.c.addFeed(site.baseUrl() + "/feed", "Mine", false, {}, a.id);
        QTRY_COMPARE(added.size(), 1);
        QVERIFY2(added.first().at(1).toString().contains("already on Miniflux as “Theirs”"),
                 qPrintable(added.first().at(1).toString()));
        QCOMPARE(server.writes.size(), 2);
        QTRY_VERIFY(!e.engine.isSyncing());
    }
    // RILL-45: preview, import into one remote account, retry the failure, repeat without duplicates.
    void opmlImportIntoFreshRssPreviewsRetriesAndRepeats() {
        Env e;
        FakeGReaderServer server, other;
        QNetworkAccessManager nam;
        e.engine.setProviders(appProviders(e.store, nam));
        AccountRecord a; a.kind = "freshrss"; a.name = "Work"; a.authToken = server.validToken; a.endpoint = server.baseUrl();
        const auto work = rill::AccountFixture::insert(e.store, a);
        a.name = "Home"; a.endpoint = other.baseUrl();
        const auto home = rill::AccountFixture::insert(e.store, a);
        server.subscriptions << FakeGReaderServer::Subscription{"feed/https://ars.example/feed", "Ars", "https://ars.example/feed", {},
                                                                {{"user/-/label/tech", "tech"}}};
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        e.engine.refreshAccount(work);
        QTRY_COMPARE(synced.size(), 1);
        QCOMPARE(e.store.feeds(work).size(), 1);
        const auto path = e.dir.filePath("mixed.opml");
        QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<opml><body>"
                   "<outline text='Loose' xmlUrl='https://loose.example/rss'/>"
                   "<outline text='Tech'>"
                   "<outline text='Ars' xmlUrl='https://ars.example/feed'/>"
                   "<outline text='Broken' xmlUrl='https://broken.example/feed'/>"
                   "<outline text='Deep'><outline text='Nested' xmlUrl='https://nested.example/feed'/>"
                   "<outline text='Ars again' xmlUrl='https://ars.example/feed'/></outline>"
                   "</outline>"
                   "<outline text='Private' xmlUrl='https://me:pw@private.example/feed'/>"
                   "</body></opml>");
        file.close();
        const int writesBefore = server.subscriptionWrites;

        // The preview names the destination, the duplicates and where each nested path goes. It writes nothing.
        auto preview = e.c.previewOpmlImport(path, work);
        QVERIFY2(preview["ok"].toBool(), qPrintable(preview["error"].toString()));
        QVERIFY(preview["destination"].toString().startsWith("Work"));
        QVERIFY(preview["remote"].toBool());
        QCOMPARE(preview["feeds"].toInt(), 6);
        QCOMPARE(preview["newFeeds"].toInt(), 3);
        QCOMPARE(preview["duplicates"].toInt(), 1);
        QCOMPARE(preview["repeated"].toInt(), 1);
        QCOMPARE(preview["unsupported"].toInt(), 1);
        QCOMPARE(preview["rootFeeds"].toInt(), 1);
        const auto categories = preview["categories"].toList();
        QCOMPARE(categories.size(), 2);
        QCOMPARE(categories[0].toMap()["path"].toStringList(), QStringList{"Tech"});
        // The account's own spelling, so FreshRSS files it there whether its database compares case or not.
        QCOMPARE(categories[0].toMap()["category"].toString(), "tech");
        QVERIFY(categories[0].toMap()["existing"].toBool());
        QCOMPARE(categories[0].toMap()["feeds"].toInt(), 1);
        QCOMPARE(categories[1].toMap()["category"].toString(), "Tech › Deep");
        QVERIFY(!categories[1].toMap()["existing"].toBool());
        // Local stays the default destination.
        QCOMPARE(e.c.previewOpmlImport(path)["destination"].toString(), "Local");
        QCOMPARE(e.c.previewOpmlImport(path)["newFeeds"].toInt(), 5);

        // Cancelling the preview sends nothing and leaves nothing to start.
        e.c.cancelOpmlImport();
        QVERIFY(!e.c.startOpmlImport());
        QTest::qWait(50);
        QCOMPARE(server.subscriptionWrites, writesBefore);
        QVERIFY(e.store.feeds(e.local()).isEmpty());

        // Closing right after Import sends nothing either.
        QVERIFY(e.c.previewOpmlImport(path, work)["ok"].toBool());
        QVERIFY(e.c.startOpmlImport());
        e.c.cancelOpmlImport();
        QTest::qWait(100);
        QCOMPARE(server.subscriptionWrites, writesBefore);
        QVERIFY(!e.c.retryOpmlImport());

        // One feed is rejected. The others still go in, each with one request.
        server.rejectSubscribe << "https://broken.example/feed";
        QVERIFY(e.c.previewOpmlImport(path, work)["ok"].toBool());
        QSignalSpy finished(&e.c, &AppController::opmlImportFinished);
        QSignalSpy progress(&e.c, &AppController::opmlImportProgress);
        QVERIFY(e.c.startOpmlImport());
        QVERIFY(!e.c.startOpmlImport());                         // a second start while running does nothing
        QTRY_COMPARE(finished.size(), 1);
        auto summary = finished.takeFirst().first().toMap();
        QCOMPARE(summary["added"].toInt(), 2);
        QCOMPARE(summary["duplicates"].toInt(), 2);
        QCOMPARE(summary["skipped"].toInt(), 1);
        QCOMPARE(summary["failed"].toInt(), 1);
        auto failures = summary["failures"].toList();
        QCOMPARE(failures.size(), 1);
        QCOMPARE(failures.first().toMap()["url"].toString(), "https://broken.example/feed");
        QCOMPARE(failures.first().toMap()["category"].toString(), "tech");
        QCOMPARE(summary["skippedRows"].toList().size(), 1);
        QVERIFY(summary["skippedRows"].toList().first().toMap()["error"].toString().contains("credentials"));
        QVERIFY(!summary["skippedRows"].toList().first().toMap()["url"].toString().contains("pw"));
        QVERIFY(!failures.first().toMap()["error"].toString().isEmpty());
        QVERIFY(summary["message"].toString().contains("1 failed"));
        QVERIFY(!progress.isEmpty());
        QCOMPARE(server.subscriptionWrites, writesBefore + 3);
        const auto categoryOf = [&](const QString& url) {
            for (const auto& s : server.subscriptions) if (s.url == url) return s.categories.value(0).second;
            return QStringLiteral("<missing>");
        };
        QCOMPARE(categoryOf("https://loose.example/rss"), QString());
        QCOMPARE(categoryOf("https://nested.example/feed"), "Tech › Deep");
        QCOMPARE(categoryOf("https://broken.example/feed"), "<missing>");
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(e.store.feeds(work).size(), 3);
        // No other account changed.
        QVERIFY(other.requests().isEmpty());
        QVERIFY(e.store.feeds(home).isEmpty());
        QVERIFY(e.store.feeds(e.local()).isEmpty());

        // Retry sends only the failed row.
        server.rejectSubscribe.clear();
        QVERIFY(e.c.retryOpmlImport());
        QTRY_COMPARE(finished.size(), 1);
        summary = finished.takeFirst().first().toMap();
        QCOMPARE(summary["added"].toInt(), 3);
        QCOMPARE(summary["failed"].toInt(), 0);
        QCOMPARE(server.subscriptionWrites, writesBefore + 4);
        QCOMPARE(categoryOf("https://broken.example/feed"), "tech");

        // Repeating the import finds every feed and sends nothing.
        QTRY_VERIFY(!e.engine.isSyncing());
        preview = e.c.previewOpmlImport(path, work);
        QCOMPARE(preview["newFeeds"].toInt(), 0);
        QCOMPARE(preview["duplicates"].toInt(), 4);
        QVERIFY(e.c.startOpmlImport());
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(finished.takeFirst().first().toMap()["added"].toInt(), 0);
        QCOMPARE(server.subscriptionWrites, writesBefore + 4);
        QStringList urls;
        for (const auto& s : server.subscriptions) urls << s.url;
        QCOMPARE(urls.size(), QSet<QString>(urls.cbegin(), urls.cend()).size());
        QCOMPARE(urls.size(), 4);
        QVERIFY(other.requests().isEmpty());
    }
    void opmlImportIntoMinifluxCreatesCategoriesOnceAndResumesAfterAnOutage() {
        Env e;
        FakeMinifluxServer server, other;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        e.engine.setProviders(appProviders(e.store, nam, keys));
        auto add = [&](FakeMinifluxServer& on, const QString& name) {
            AccountRecord a;
            a.kind = "miniflux"; a.name = name; a.endpoint = on.endpoint(); a.username = "7"; a.authToken = "slot-" + name;
            a.id = e.store.addAccount(a);
            keys->write(MinifluxKeyring::slotFor(a), on.key.toUtf8());
            return a.id;
        };
        const auto work = add(server, "Work"), home = add(other, "Home");
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        e.engine.refreshAll(true);
        QTRY_COMPARE(synced.size(), 1);
        const auto homeFeeds = e.store.feeds(home);
        const auto path = e.dir.filePath("mini.opml");
        QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<opml><body>"
                   "<outline text='news'><outline text='One' xmlUrl='https://one.example/feed'/></outline>"
                   "<outline text='Lab'><outline text='Two' xmlUrl='https://two.example/feed'/>"
                   "<outline text='Three' xmlUrl='https://three.example/feed'/>"
                   "<outline text='Rejected' xmlUrl='https://rejected.example/feed'/></outline>"
                   "<outline text='Daily' xmlUrl='https://example.test/rss'/>"
                   "</body></opml>");
        file.close();
        auto preview = e.c.previewOpmlImport(path, work);
        QVERIFY2(preview["ok"].toBool(), qPrintable(preview["error"].toString()));
        QCOMPARE(preview["newFeeds"].toInt(), 4);
        QCOMPARE(preview["duplicates"].toInt(), 1);
        const auto categories = preview["categories"].toList();
        QCOMPARE(categories.size(), 2);
        QVERIFY(categories[0].toMap()["existing"].toBool());
        QVERIFY(!categories[1].toMap()["existing"].toBool());

        // The server goes offline after the first feed. Two failures in a row stop the run, and the
        // rest wait for a retry instead of failing one by one.
        int sent = 0;
        server.refuse = [&](const auto& req) {
            if (req.method == "POST" && req.body.contains("rejected.example")) return 500;
            return req.method == "POST" && req.path.endsWith("/feeds") && ++sent > 1 ? 503 : 0;
        };
        QSignalSpy finished(&e.c, &AppController::opmlImportFinished);
        QVERIFY(e.c.startOpmlImport());
        QTRY_COMPARE(finished.size(), 1);
        auto summary = finished.takeFirst().first().toMap();
        QCOMPARE(summary["added"].toInt(), 1);
        QCOMPARE(summary["failed"].toInt(), 2);
        QCOMPARE(summary["notSent"].toInt(), 1);
        QCOMPARE(server.feeds.size(), 2);
        QCOMPARE(server.categories.size(), 2);                    // "Lab" was created before the outage

        // Miniflux answers 500 for a feed it cannot fetch. Retry sends the unsent row first, and that
        // one failure does not stop the others.
        server.refuse = [](const auto& req) { return req.method == "POST" && req.body.contains("rejected.example") ? 500 : 0; };
        QTRY_VERIFY(!e.engine.isSyncing());
        QVERIFY(e.c.retryOpmlImport());
        QTRY_COMPARE(finished.size(), 1);
        summary = finished.takeFirst().first().toMap();
        QCOMPARE(summary["added"].toInt(), 3);
        QCOMPARE(summary["failed"].toInt(), 1);
        QCOMPARE(summary["notSent"].toInt(), 0);
        const auto failures = summary["failures"].toList();
        QCOMPARE(failures.size(), 1);
        QCOMPARE(failures.first().toMap()["url"].toString(), "https://rejected.example/feed");
        // One category per name: "news" reused "News", "Lab" made once.
        int categoryPosts = 0;
        for (const auto& w : server.writes) categoryPosts += w.method == "POST" && w.path.endsWith("/categories");
        QCOMPARE(categoryPosts, 1);
        QCOMPARE(server.categories.size(), 2);
        QStringList urls;
        for (const auto& f : server.feeds) urls << f.url;
        QCOMPARE(urls.size(), QSet<QString>(urls.cbegin(), urls.cend()).size());
        QCOMPARE(urls.size(), 4);
        for (const auto& f : server.feeds) {
            if (f.url.contains("one.example")) QCOMPARE(server.categories.value(f.category), "News");
            if (f.url.contains("two.example") || f.url.contains("three.example")) QCOMPARE(server.categories.value(f.category), "Lab");
        }
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(e.store.feeds(work).size(), 4);
        QVERIFY(other.writes.isEmpty());
        QCOMPARE(e.store.feeds(home).size(), homeFeeds.size());
    }
    void opmlImportRecognizesFeedsFreshRssKeepsUnderTheirRedirectTarget() {
        Env e;
        FakeGReaderServer server;
        FakeHttpServer site;
        site.routeStatic("/feed", 200, "<rss><channel><title>Site</title><item><guid>1</guid><title>One</title></item></channel></rss>");
        site.routeStatic("/old", 301, {}, {{"Location", site.baseUrl() + "/feed"}});
        QNetworkAccessManager nam;
        e.engine.setProviders(appProviders(e.store, nam));
        AccountRecord a; a.kind = "freshrss"; a.name = "Work"; a.authToken = server.validToken; a.endpoint = server.baseUrl();
        const auto work = rill::AccountFixture::insert(e.store, a);
        server.subscribeStoresUrl = site.baseUrl() + "/feed";
        const auto write = [&](const QString& name, const QString& url) {
            const auto path = e.dir.filePath(name);
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly)) return QString();
            file.write("<opml><body><outline text='Moved' xmlUrl='" + url.toUtf8() + "'/></body></opml>");
            return path;
        };
        const auto moved = write("moved.opml", site.baseUrl() + "/old");
        QSignalSpy finished(&e.c, &AppController::opmlImportFinished);
        const auto run = [&] {
            const int n = finished.size();
            if (!e.c.previewOpmlImport(moved, work)["ok"].toBool() || !e.c.startOpmlImport()) return QVariantMap();
            if (!QTest::qWaitFor([&] { return finished.size() > n; }, 10000)) return QVariantMap();
            return finished.last().first().toMap();
        };
        auto summary = run();
        QCOMPARE(summary["added"].toInt(), 1);
        QCOMPARE(summary["failed"].toInt(), 0);
        QCOMPARE(server.subscriptionWrites, 1);
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(e.store.feeds(work).size(), 1);
        // Repeating the import finds the feed under its new address and sends nothing.
        summary = run();
        QCOMPARE(summary["added"].toInt(), 0);
        QCOMPARE(summary["duplicates"].toInt(), 1);
        QCOMPARE(server.subscriptionWrites, 1);
        QCOMPARE(server.subscriptions.size(), 1);
        // When Rill cannot reach the address itself, the one feed the write added is the subscription.
        QTRY_VERIFY(!e.engine.isSyncing());
        server.subscribeStoresUrl = "https://kept.example/feed";
        const auto unreachable = write("unreachable.opml", "https://unreachable.example/feed");
        QVERIFY(e.c.previewOpmlImport(unreachable, work)["ok"].toBool());
        QVERIFY(e.c.startOpmlImport());
        QTRY_COMPARE(finished.size(), 3);
        summary = finished.last().first().toMap();
        QVERIFY2(summary["failed"].toInt() == 0, qPrintable(summary["message"].toString()));
        QCOMPARE(summary["added"].toInt(), 1);
        QCOMPARE(server.subscriptionWrites, 2);
        // FreshRSS may also stop at another hop of a redirect chain than the one Rill reached.
        QTRY_VERIFY(!e.engine.isSyncing());
        site.routeStatic("/second", 200, "<rss><channel><title>Second</title><item><guid>2</guid><title>Two</title></item></channel></rss>");
        site.routeStatic("/chain", 301, {}, {{"Location", site.baseUrl() + "/second"}});
        server.subscribeStoresUrl = "https://hop.example/feed";
        const auto chain = write("chain.opml", site.baseUrl() + "/chain");
        QVERIFY(e.c.previewOpmlImport(chain, work)["ok"].toBool());
        QVERIFY(e.c.startOpmlImport());
        QTRY_COMPARE(finished.size(), 4);
        summary = finished.last().first().toMap();
        QVERIFY2(summary["failed"].toInt() == 0, qPrintable(summary["message"].toString()));
        QCOMPARE(summary["added"].toInt(), 1);
        QCOMPARE(server.subscriptionWrites, 3);
        // Without FreshRSS's OK, a new feed under another address may be another client's: not claimed.
        QTRY_VERIFY(!e.engine.isSyncing());
        server.subscribeStoresUrl = "https://someone-else.example/feed";
        server.editStatus = 503;
        const auto lost = write("lost.opml", "https://lost.example/feed");
        QVERIFY(e.c.previewOpmlImport(lost, work)["ok"].toBool());
        QVERIFY(e.c.startOpmlImport());
        QTRY_COMPARE(finished.size(), 5);
        summary = finished.last().first().toMap();
        QCOMPARE(summary["added"].toInt(), 0);
        QCOMPARE(summary["failed"].toInt(), 1);
        server.editStatus = 200;
    }
    void opmlImportStopsAndRefreshesWhenRillsCopyIsOutdated() {
        Env e;
        FakeGReaderServer server;
        QNetworkAccessManager nam;
        e.engine.setProviders(appProviders(e.store, nam));
        AccountRecord a; a.kind = "freshrss"; a.name = "Work"; a.authToken = server.validToken; a.endpoint = server.baseUrl();
        const auto work = rill::AccountFixture::insert(e.store, a);
        server.subscriptions << FakeGReaderServer::Subscription{"feed/https://kept.example/feed", "Kept", "https://kept.example/feed", {}, {}}
                             << FakeGReaderServer::Subscription{"feed/https://gone.example/feed", "Gone", "https://gone.example/feed", {}, {}};
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        e.engine.refreshAccount(work);
        QTRY_COMPARE(synced.size(), 1);
        QCOMPARE(e.store.feeds(work).size(), 2);
        server.subscriptions.removeLast();                        // unsubscribed in the FreshRSS web UI
        const auto path = e.dir.filePath("three.opml");
        QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<opml><body><outline xmlUrl='https://a.example/feed'/><outline xmlUrl='https://b.example/feed'/>"
                   "<outline xmlUrl='https://c.example/feed'/></body></opml>");
        file.close();
        QVERIFY(e.c.previewOpmlImport(path, work)["ok"].toBool());
        QSignalSpy finished(&e.c, &AppController::opmlImportFinished);
        QVERIFY(e.c.startOpmlImport());
        QTRY_COMPARE(finished.size(), 1);
        auto summary = finished.takeFirst().first().toMap();
        QCOMPARE(summary["failed"].toInt(), 1);
        QCOMPARE(summary["notSent"].toInt(), 2);
        QCOMPARE(server.subscriptionWrites, 0);
        // The run refreshed the account, so a retry goes through.
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(e.store.feeds(work).size(), 1);
        QVERIFY(e.c.retryOpmlImport());
        QTRY_COMPARE(finished.size(), 1);
        summary = finished.takeFirst().first().toMap();
        QCOMPARE(summary["added"].toInt(), 3);
        QCOMPARE(summary["failed"].toInt(), 0);
        QCOMPARE(server.subscriptionWrites, 3);
        QTRY_VERIFY(!e.engine.isSyncing());
    }
    // RILL-92: one listing before the first feed and one after the last, however many feeds there are.
    void largeOpmlImportListsTheAccountOnce_data() {
        QTest::addColumn<QString>("kind");
        QTest::newRow("freshrss") << "freshrss";
        QTest::newRow("miniflux") << "miniflux";
    }
    void largeOpmlImportListsTheAccountOnce() {
        QFETCH(QString, kind);
        // RILL_BENCH_FEEDS=300 measures a large import. The fake servers take about 45 ms per request.
        const int kFeeds = qEnvironmentVariableIsSet("RILL_BENCH_FEEDS") ? qEnvironmentVariableIntValue("RILL_BENCH_FEEDS") : 30;
        QVERIFY(kFeeds >= 30 && kFeeds % 30 == 0);
        RemoteImport r(kind);
        QByteArray body;
        for (int i = 0; i < kFeeds; ++i) {
            if (i % 10 == 0) body += QByteArray(i ? "</outline>" : "") + "<outline text='Group " + QByteArray::number(i / 10) + "'>";
            body += "<outline text='Feed " + QByteArray::number(i) + "' xmlUrl='" + r.site.baseUrl().toUtf8() + "/f/" + QByteArray::number(i) + "'/>";
        }
        const auto path = r.write(body + "</outline>");
        QElapsedTimer clock; clock.start();
        auto summary = r.run(path);
        QVERIFY2(!summary.isEmpty(), "the import did not finish");
        const auto stats = r.stats;
        qInfo("%s: %d feeds, %d account requests (%d subscription lists), %d feed checks, %lld ms", qPrintable(kind), kFeeds,
              stats.requests, stats.lists, stats.checks, static_cast<long long>(clock.elapsed()));
        QCOMPARE(summary["added"].toInt(), kFeeds);
        QCOMPARE(summary["failed"].toInt(), 0);
        QVERIFY2(summary["notices"].toStringList().isEmpty(), qPrintable(summary["notices"].toStringList().join('\n')));
        QCOMPARE(r.urls().size(), kFeeds);
        QCOMPARE(r.titleOf("/f/29"), "Feed 29");
        QCOMPARE(r.categoryOf("/f/29"), "Group 2");
        QCOMPARE(r.categoryOf("/f/0"), "Group 0");
        QVERIFY2(stats.lists <= 2, qPrintable(QString::number(stats.lists)));
        QTRY_VERIFY(!r.e.engine.isSyncing());
        QCOMPARE(r.localUrls().size(), kFeeds);

        // A library that has not seen those feeds yet repeats the import: nothing is added twice.
        RemoteImport again(kind, &r);
        const int writes = r.writes();
        summary = again.run(path);
        QVERIFY(!summary.isEmpty());
        QCOMPARE(summary["added"].toInt(), 0);
        QCOMPARE(summary["duplicates"].toInt(), kFeeds);
        QVERIFY2(summary["notices"].toStringList().isEmpty(), qPrintable(summary["notices"].toStringList().join('\n')));
        QCOMPARE(r.writes(), writes);
        QCOMPARE(r.urls().size(), kFeeds);
        QVERIFY2(again.stats.lists <= 2, qPrintable(QString::number(again.stats.lists)));
        QTRY_VERIFY(!again.e.engine.isSyncing());
        QCOMPARE(again.localUrls().size(), kFeeds);
        // Those feeds are new to this library: a refresh fetches their articles.
        QVERIFY(again.accountRequests().size() > again.stats.requests);
    }
    void opmlImportListsOnceDespiteRejectedFeeds_data() { largeOpmlImportListsTheAccountOnce_data(); }
    void opmlImportListsOnceDespiteRejectedFeeds() {
        QFETCH(QString, kind);
        RemoteImport r(kind);
        QByteArray body;
        for (int i = 0; i < 20; ++i) {
            const bool dead = i % 2;
            body += "<outline text='Feed' xmlUrl='" + r.site.baseUrl().toUtf8() + (dead ? "/dead/" : "/f/") + QByteArray::number(i) + "'/>";
        }
        const auto summary = r.run(r.write(body));
        QCOMPARE(summary["added"].toInt(), 10);
        QCOMPARE(summary["failed"].toInt(), 10);
        QCOMPARE(r.urls().size(), 10);
        QVERIFY2(r.stats.lists <= 2, qPrintable(QString::number(r.stats.lists)));
        QTRY_VERIFY(!r.e.engine.isSyncing());
    }
    void opmlImportReportsWhatTheServerAlreadyHas_data() { largeOpmlImportListsTheAccountOnce_data(); }
    void opmlImportReportsWhatTheServerAlreadyHas() {
        QFETCH(QString, kind);
        RemoteImport r(kind);
        const auto base = r.site.baseUrl();
        r.addOnServer(base + "/f/known", "Theirs");
        // Another client adds this one after Rill's listing. The server refuses Rill's request for it.
        r.beforeSubscribe = [&](const QString& url) { if (url.endsWith("/f/race")) r.addOnServer(url, "Racer"); };
        const auto outline = [&](const char* path) { return "<outline text='Mine' xmlUrl='" + base.toUtf8() + path + "'/>"; };
        const auto summary = r.run(r.write(outline("/f/known") + outline("/f/new") + outline("/f/race")));
        QCOMPARE(summary["added"].toInt(), 1);
        QCOMPARE(summary["duplicates"].toInt(), 2);
        QCOMPARE(summary["failed"].toInt(), 0);
        QVERIFY2(summary["notices"].toStringList().isEmpty(), qPrintable(summary["notices"].toStringList().join('\n')));
        QCOMPARE(r.titleOf("/f/known"), "Theirs");
        QCOMPARE(r.titleOf("/f/race"), "Racer");
        QCOMPARE(r.titleOf("/f/new"), "Mine");
        QCOMPARE(r.urls().size(), 3);
        QTRY_VERIFY(!r.e.engine.isSyncing());
        QCOMPARE(r.localUrls().size(), 3);
    }
    void opmlImportSurvivesALostReply_data() { largeOpmlImportListsTheAccountOnce_data(); }
    void opmlImportSurvivesALostReply() {
        QFETCH(QString, kind);
        RemoteImport r(kind);
        const auto base = r.site.baseUrl().toUtf8();
        // The server subscribes to the second feed, but a proxy answers for it.
        r.loseReplyTo = "/f/2";
        const auto path = r.write("<outline text='One' xmlUrl='" + base + "/f/1'/><outline text='Two' xmlUrl='" + base + "/f/2'/>"
                                  "<outline text='Three' xmlUrl='" + base + "/f/3'/>");
        auto summary = r.run(path);
        QCOMPARE(summary["added"].toInt(), 3);
        QCOMPARE(summary["failed"].toInt(), 0);
        QCOMPARE(r.urls().size(), 3);
        QCOMPARE(r.titleOf("/f/2"), "Two");
        QTRY_VERIFY(!r.e.engine.isSyncing());
        QCOMPARE(r.localUrls().size(), 3);
    }
    // The server is still working on a feed when the connection gives up, so the listing right after misses it.
    void opmlImportCountsAFeedThatArrivesLate_data() { largeOpmlImportListsTheAccountOnce_data(); }
    void opmlImportCountsAFeedThatArrivesLate() {
        QFETCH(QString, kind);
        RemoteImport r(kind);
        const auto base = r.site.baseUrl();
        r.loseRequestFor = "/f/2";
        r.beforeSubscribe = [&](const QString& url) { if (url.endsWith("/f/3")) r.addOnServer(base + "/f/2", "Site"); };
        QByteArray body;
        for (const char* path : {"/f/1", "/f/2", "/f/3"}) body += "<outline text='Mine' xmlUrl='" + base.toUtf8() + path + "'/>";
        const auto summary = r.run(r.write(body));
        QCOMPARE(summary["added"].toInt(), 3);
        QCOMPARE(summary["duplicates"].toInt(), 0);
        QCOMPARE(summary["failed"].toInt(), 0);
        // Miniflux takes the name in a second request, which was never sent.
        const auto notices = summary["notices"].toStringList();
        QCOMPARE(notices.size(), kind == "miniflux" ? 1 : 0);
        if (!notices.isEmpty()) QVERIFY2(notices.first().contains("kept the name “Site”"), qPrintable(notices.first()));
        QTRY_VERIFY(!r.e.engine.isSyncing());
    }
    // Rill refreshes between two feeds and learns of one another client added. The run goes on.
    void opmlImportContinuesAfterARefreshFindsMoreFeeds_data() { largeOpmlImportListsTheAccountOnce_data(); }
    void opmlImportContinuesAfterARefreshFindsMoreFeeds() {
        QFETCH(QString, kind);
        RemoteImport r(kind);
        const auto base = r.site.baseUrl();
        r.beforeSubscribe = [&](const QString& url) {
            if (!url.endsWith("/f/1")) return;
            r.addOnServer(base + "/f/theirs", "Theirs");
            r.e.engine.refreshAccount(r.account);
        };
        QByteArray body;
        for (const char* path : {"/f/1", "/f/2", "/f/3"}) body += "<outline text='Mine' xmlUrl='" + base.toUtf8() + path + "'/>";
        const auto summary = r.run(r.write(body));
        QCOMPARE(summary["added"].toInt(), 3);
        QCOMPARE(summary["failed"].toInt(), 0);
        QCOMPARE(summary["notSent"].toInt(), 0);
        QCOMPARE(r.urls().size(), 4);
        QTRY_VERIFY(!r.e.engine.isSyncing());
        QCOMPARE(r.localUrls().size(), 4);
    }
    void opmlImportSaysWhichNewCategoryStayedEmpty() {
        RemoteImport r("miniflux");
        const auto base = r.site.baseUrl().toUtf8();
        const auto path = r.write("<outline text='Lab'><outline text='Dead' xmlUrl='" + base + "/dead/1'/></outline>"
                                  "<outline text='Kept'><outline text='Live' xmlUrl='" + base + "/f/1'/></outline>");
        auto summary = r.run(path);
        QCOMPARE(summary["added"].toInt(), 1);
        QCOMPARE(summary["failed"].toInt(), 1);
        const auto notices = summary["notices"].toStringList();
        QCOMPARE(notices.size(), 1);
        QVERIFY2(notices.first().contains("“Lab”") && !notices.first().contains("Kept"), qPrintable(notices.first()));
        // Deleting it could take a feed another client adds meanwhile (RILL-65).
        for (const auto& w : r.mini->writes) QVERIFY(w.method != "DELETE");
        QVERIFY(r.mini->categories.values().contains("Lab"));
        QTRY_VERIFY(!r.e.engine.isSyncing());
        // The feed comes back. Retry fills the same category, and nothing is left to report.
        r.revived = true;
        const int before = r.finished.size();
        QVERIFY(r.e.c.retryOpmlImport());
        QTRY_VERIFY(r.finished.size() > before);
        summary = r.finished.last().first().toMap();
        QCOMPARE(summary["added"].toInt(), 2);
        QVERIFY2(summary["notices"].toStringList().isEmpty(), qPrintable(summary["notices"].toStringList().join('\n')));
        QCOMPARE(r.categoryOf("/dead/1"), "Lab");
        QCOMPARE(r.mini->categories.values().count("Lab"), 1);
        QTRY_VERIFY(!r.e.engine.isSyncing());
    }
    void opmlImportNamesALeftoverCategoryItCouldNotCheck() {
        RemoteImport r("miniflux");
        const auto base = r.site.baseUrl().toUtf8();
        r.beforeSubscribe = [&](const QString&) { r.listingsFail = true; };
        const auto summary = r.run(r.write("<outline text='Lab'><outline text='Dead' xmlUrl='" + base + "/dead/1'/></outline>"));
        QCOMPARE(summary["failed"].toInt(), 1);
        const auto notices = summary["notices"].toStringList();
        QVERIFY2(notices.size() == 1 && notices.first().contains("“Lab”"), qPrintable(notices.join('\n')));
        QTRY_VERIFY(!r.e.engine.isSyncing());
    }
    void cancelledOpmlImportNamesALeftoverCategory_data() {
        QTest::addColumn<bool>("early");
        QTest::newRow("before its feed is sent") << true;
        QTest::newRow("during a later feed") << false;
    }
    void cancelledOpmlImportNamesALeftoverCategory() {
        QFETCH(bool, early);
        RemoteImport r("miniflux");
        const auto base = r.site.baseUrl().toUtf8();
        if (early) r.mini->onWrite = [&](const auto& req) { if (req.path.endsWith("/categories")) r.e.c.cancelOpmlImport(); };
        else r.beforeSubscribe = [&](const QString& url) { if (url.endsWith("/f/1")) r.e.c.cancelOpmlImport(); };
        const auto path = r.write("<outline text='Lab'><outline text='Dead' xmlUrl='" + base + "/dead/1'/></outline>"
                                  "<outline text='Kept'><outline text='Live' xmlUrl='" + base + "/f/1'/>"
                                  "<outline text='Never' xmlUrl='" + base + "/f/2'/></outline>");
        QSignalSpy toasts(&r.e.c, &AppController::toast);
        QVERIFY(r.e.c.previewOpmlImport(path, r.account)["ok"].toBool());
        QVERIFY(r.e.c.startOpmlImport());
        QTRY_COMPARE(toasts.size(), 1);
        const auto said = toasts.first().first().toString();
        QVERIFY2(said.contains("“Lab”") && said.contains("Import the file again") && !said.contains("Retry"), qPrintable(said));
        QCOMPARE(r.finished.size(), 0);
        QCOMPARE(r.urls().size(), early ? 0 : 1);
        QTRY_VERIFY(!r.e.engine.isSyncing());
    }
    // Another client deletes the category between two of its feeds. Only the next one fails.
    void opmlImportListsAgainAfterItsCategoryIsDeleted() {
        RemoteImport r("miniflux");
        const auto base = r.site.baseUrl().toUtf8();
        r.beforeSubscribe = [&](const QString& url) { if (url.endsWith("/f/2")) r.mini->categories.remove(r.mini->categories.key("Lab")); };
        QByteArray body;
        for (const char* path : {"/f/1", "/f/2", "/f/3", "/f/4"})
            body += path == QByteArray("/f/1") ? "<outline text='Mine' xmlUrl='" + base + path + "'/>"
                                               : "<outline text='Lab'><outline text='Mine' xmlUrl='" + base + path + "'/></outline>";
        const auto summary = r.run(r.write(body));
        QCOMPARE(summary["added"].toInt(), 3);
        QCOMPARE(summary["failed"].toInt(), 1);
        QCOMPARE(r.categoryOf("/f/4"), "Lab");
        QTRY_VERIFY(!r.e.engine.isSyncing());
    }
    void opmlImportSurvivesTheRemovalOfItsAccount_data() { largeOpmlImportListsTheAccountOnce_data(); }
    void opmlImportSurvivesTheRemovalOfItsAccount() {
        QFETCH(QString, kind);
        RemoteImport r(kind);
        const auto base = r.site.baseUrl().toUtf8();
        r.beforeSubscribe = [&](const QString& url) { if (url.endsWith("/f/2")) r.e.store.removeAccount(r.account); };
        QByteArray body;
        for (const char* path : {"/f/1", "/f/2", "/f/3"}) body += "<outline text='Mine' xmlUrl='" + base + path + "'/>";
        const auto summary = r.run(r.write(body));
        QVERIFY(!summary.isEmpty());
        QCOMPARE(summary["notSent"].toInt() + summary["failed"].toInt() + summary["added"].toInt(), 3);
        for (const auto& notice : summary["notices"].toStringList()) QVERIFY2(!notice.contains("next refresh"), qPrintable(notice));
        QTRY_VERIFY(!r.e.engine.isSyncing());
    }
    // A permanent redirect to an address that redirects temporarily: FreshRSS keeps the first, Rill reads the last.
    void repeatedOpmlImportRecognizesAFeedKeptMidwayThroughItsRedirects() {
        RemoteImport r("freshrss");
        const auto base = r.site.baseUrl();
        r.site.routeStatic("/start", 301, {}, {{"Location", base + "/middle"}});
        r.site.routeStatic("/middle", 302, {}, {{"Location", base + "/f/end"}});
        r.fresh->subscribeStoresUrl = base + "/middle";
        const auto path = r.write("<outline text='Chain' xmlUrl='" + base.toUtf8() + "/start'/>");
        auto summary = r.run(path);
        QCOMPARE(summary["added"].toInt(), 1);
        QTRY_VERIFY(!r.e.engine.isSyncing());
        QCOMPARE(r.urls(), QStringList{base + "/middle"});
        summary = r.run(path);
        QCOMPARE(summary["added"].toInt(), 0);
        QCOMPARE(summary["failed"].toInt(), 0);
        QCOMPARE(summary["duplicates"].toInt(), 1);
        QCOMPARE(r.urls().size(), 1);
        QTRY_VERIFY(!r.e.engine.isSyncing());
    }
    // Two addresses in one file that lead to the same feed.
    void opmlImportCountsAnAliasOfAnImportedFeedAsSubscribed_data() { largeOpmlImportListsTheAccountOnce_data(); }
    void opmlImportCountsAnAliasOfAnImportedFeedAsSubscribed() {
        QFETCH(QString, kind);
        RemoteImport r(kind);
        const auto base = r.site.baseUrl();
        QByteArray body;
        for (const char* path : {"/alias/a", "/alias/b", "/alias/c", "/f/last"}) {
            if (QByteArray(path).startsWith("/alias")) {
                r.site.routeStatic(path, 301, {}, {{"Location", base + "/f/same"}});
                (r.mini ? r.mini->redirects : r.fresh->redirects).insert(base + path, base + "/f/same");
            }
            body += "<outline text='Alias' xmlUrl='" + base.toUtf8() + path + "'/>";
        }
        const auto summary = r.run(r.write(body));
        QCOMPARE(summary["added"].toInt(), 2);
        QCOMPARE(summary["duplicates"].toInt(), 2);
        QCOMPARE(summary["failed"].toInt(), 0);
        QCOMPARE(summary["notSent"].toInt(), 0);
        QCOMPARE(r.urls().size(), 2);
        QTRY_VERIFY(!r.e.engine.isSyncing());
    }
    void opmlImportKeepsItsResultWhenTheLastListingFails_data() { largeOpmlImportListsTheAccountOnce_data(); }
    void opmlImportKeepsItsResultWhenTheLastListingFails() {
        QFETCH(QString, kind);
        RemoteImport r(kind);
        r.failListingsAfter = "/f/2";
        const auto base = r.site.baseUrl().toUtf8();
        const auto path = r.write("<outline text='One' xmlUrl='" + base + "/f/1'/><outline text='Two' xmlUrl='" + base + "/f/2'/>");
        auto summary = r.run(path);
        QCOMPARE(summary["added"].toInt(), 2);
        const auto notices = summary["notices"].toStringList();
        QVERIFY2(notices.size() == 1 && notices.first().contains("could not check"), qPrintable(notices.join('\n')));
        QTRY_VERIFY(!r.e.engine.isSyncing());
        // Back online, a repeated import finds both.
        r.failListingsAfter.clear();
        r.listingsFail = false;
        const int writes = r.writes();
        summary = r.run(path);
        QCOMPARE(summary["duplicates"].toInt(), 2);
        QCOMPARE(summary["added"].toInt(), 0);
        QCOMPARE(r.writes(), writes);
        QTRY_VERIFY(!r.e.engine.isSyncing());
        QCOMPARE(r.localUrls().size(), 2);
    }
    void opmlExportCoversOnlyTheChosenAccount() {
        Env e;
        e.c.importOpml(QStringLiteral(RILL_FIXTURES_DIR "/opml/nested.opml"), false);
        AccountRecord a; a.kind = "freshrss"; a.name = "Work"; a.endpoint = "https://rss.private.example/api"; a.username = "ana";
        a.authToken = "SECRET-TOKEN";
        const auto work = e.store.addAccount(a);
        FolderRecord folder; folder.accountId = work; folder.title = "Research"; folder.remoteId = "user/-/label/Research";
        const auto folderId = e.store.upsertFolder(folder);
        FeedRecord f; f.accountId = work; f.remoteId = "feed/42"; f.title = "Remote"; f.folderId = folderId;
        f.url = "https://user:hunter2@remote.example/feed"; f.siteUrl = "https://remote.example/";
        e.store.upsertFeed(f);
        f.remoteId = "feed/43"; f.title = "Loose remote"; f.folderId.reset(); f.url = "https://loose-remote.example/rss";
        e.store.upsertFeed(f);
        const auto choices = e.c.exportAccounts();
        QCOMPARE(choices.size(), 2);
        QCOMPARE(choices.first().toMap()["name"].toString(), "Local");
        QCOMPARE(choices.last().toMap()["id"], QVariant(itemKey(work)));
        const auto out = e.dir.filePath("work.opml");
        QCOMPARE(e.c.exportOpml(out, work), "Exported 2 feeds");
        QFile file(out); QVERIFY(file.open(QIODevice::ReadOnly));
        const auto xml = file.readAll();
        file.close();   // the next export replaces this file, including on Windows
        for (const auto* secret : {"SECRET-TOKEN", "rss.private.example", "ana", "hunter2", "user:", "feed/42", "label"})
            QVERIFY2(!xml.contains(secret), secret);
        QVERIFY(!xml.contains("nested.example"));
        OpmlDocument doc;
        QVERIFY(Opml::parse(xml, doc));
        QCOMPARE(doc.rootFeeds.size(), 1);
        QCOMPARE(doc.rootFeeds.first().xmlUrl, "https://loose-remote.example/rss");
        QCOMPARE(doc.folders.size(), 1);
        QCOMPARE(doc.folders.first().title, "Research");
        QCOMPARE(doc.folders.first().feeds.first().xmlUrl, "https://remote.example/feed");
        // Local is still the default, and the export of Local leaves out the remote account.
        QCOMPARE(e.c.exportOpml(out), "Exported 3 feeds");
        QFile local(out); QVERIFY(local.open(QIODevice::ReadOnly));
        QVERIFY(!local.readAll().contains("remote.example"));
        QVERIFY(e.c.exportOpml(out, e.store.accountByKind("readlater")->id).startsWith("Error:"));
    }
    void opmlExportReportsAFailedRead_data() {
        QTest::addColumn<QString>("table");
        for (const auto* table : {"feeds", "folders", "accounts"}) QTest::newRow(table) << QString(table);
    }
    void opmlExportReportsAFailedRead() {
        QFETCH(QString, table);
        Env e;
        AccountRecord a; a.kind = "freshrss"; a.name = "Work";
        const auto work = AccountFixture::insert(e.store, a);
        FeedRecord f; f.accountId = work; f.title = "Remote"; f.url = "https://remote.example/feed";
        QVERIFY(e.store.upsertFeed(f));
        const auto backup = e.dir.filePath("backup.opml"), fresh = e.dir.filePath("fresh.opml");
        QCOMPARE(e.c.exportOpml(backup, work), "Exported 1 feeds");
        const auto read = [&] { QFile file(backup); return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray(); };
        const auto before = read();
        QVERIFY(before.contains("remote.example"));
        for (const auto& name : QSqlDatabase::connectionNames().filter("rill_")) {
            QSqlQuery q(QSqlDatabase::database(name));
            QVERIFY(q.exec("PRAGMA foreign_keys = OFF"));
            QVERIFY(q.exec("DROP TABLE " + table));
        }
        for (const auto& account : {QVariant(work), QVariant()}) {
            QCOMPARE(e.c.exportOpml(backup, account), "Error: Cannot read the library.");
            QCOMPARE(read(), before);
            QVERIFY(e.c.exportOpml(fresh, account).startsWith("Error:"));
            QVERIFY(!QFile::exists(fresh));
        }
    }
    void opmlExportRemovesLoginDetails_data() {
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("url");
        QTest::addColumn<QString>("siteUrl");
        QTest::addColumn<QString>("exportedTitle");
        QTest::addColumn<QString>("exportedUrl");   // empty: the feed is skipped
        QTest::addColumn<QString>("exportedSiteUrl");
        const QString raw = "https://user:SECRET@host.example/feed", clean = "https://host.example/feed";
        const QString site = "https://host.example/";
        // Titles.
        QTest::newRow("title is the address") << raw << raw << site << clean << clean << site;
        QTest::newRow("title is an address already clean in the feed") << raw << clean << site << clean << clean << site;
        QTest::newRow("address inside a title") << "News (" + raw + ") daily" << clean << site << "News (" + clean + ") daily" << clean << site;
        QTest::newRow("title without a scheme") << "user:SECRET@host.example/feed" << clean << site << "host.example/feed" << clean << site;
        QTest::newRow("token without a password") << "SECRET@host.example/feed" << "https://SECRET@host.example/feed" << site
            << "host.example/feed" << clean << site;
        QTest::newRow("decoded title") << "https://user:SEC RET/1@host.example/feed" << "https://user:SEC%20RET%2F1@host.example/feed" << site
            << clean << clean << site;
        QTest::newRow("unparseable title") << "https://user:SEC/RET@host.example/feed" << clean << site << clean << clean << site;
        QTest::newRow("another host's unparseable title") << "https://user:SEC/RET@other.example/feed" << clean << site << "host.example" << clean << site;
        QTest::newRow("another host's login") << "Via (user:SECRET@other.example)" << clean << site << "Via (other.example)" << clean << site;
        QTest::newRow("space in a title's password") << "https://user:SEC RET@host.example/feed" << clean << site << clean << clean << site;
        QTest::newRow("no scheme, slash in the password") << "user:SEC/RET@host.example/feed" << clean << site
            << "host.example/feed" << clean << site;
        QTest::newRow("escaped title") << "https%3A%2F%2Fuser%3ASECRET%40host.example" << clean << site
            << "https%3A%2F%2Fhost.example" << clean << site;
        QTest::newRow("login in a query, no scheme") << "proxy.example/?url=user:SECRET@other.example/feed" << clean << site
            << "proxy.example/?other.example/feed" << clean << site;
        QTest::newRow("token, bad port") << "SECRET@host.example:99999/feed" << "https://SECRET@host.example:99999/feed" << site
            << "host.example:99999/feed" << "https://host.example:99999/feed" << site;
        QTest::newRow("token, encoded host") << "SECRET@xn--bcher-kva.example/feed" << "https://SECRET@xn--bcher-kva.example/feed" << site
            << "xn--bcher-kva.example/feed" << "https://xn--bcher-kva.example/feed" << site;
        // Titles that only look similar stay.
        for (const auto* title : {"News: me@host.example", "https://host.example/@alice", "Twitter:@alice", "@alice:host.example", "50% off: a/b?c",
                                  "Podcast:Live@Home", "Show 10:30pm@venue", "mailto:me@other.example",
                                  "Re:Zero News (@rezero@host.example)", "Alice :verified::cat: (@alice@host.example)",
                                  "Posts at 10:30 by me@host.example", "https://host.example:8080/ by me@host.example"})
            QTest::newRow(title) << title << clean << site << title << clean << site;
        // Addresses.
        QTest::newRow("no title") << "" << raw << raw << "host.example" << clean << clean;
        QTest::newRow("@ in the password") << "T" << "https://user:SEC@RET@host.example/feed" << site << "T" << clean << site;
        QTest::newRow("feed scheme") << "T" << "feed:https://user:SECRET@host.example/feed" << site << "T" << "feed:https://host.example/feed" << site;
        QTest::newRow("escapes") << "T" << "https://us%20er:SE%40CRET@host.example:8443/a%20b/r%C3%A9ss%2Fx?q=%7e%41&t=a+b#%20f" << site
            << "T" << "https://host.example:8443/a%20b/r%C3%A9ss%2Fx?q=%7e%41&t=a+b#%20f" << site;
        QTest::newRow("spelling") << "T" << "HTTPS://user:SECRET@Host.Example:443/../é b" << site << "T" << "HTTPS://Host.Example:443/../é b" << site;
        QTest::newRow("@ in the path") << "T" << "https://host.example:8080/@alice/feed?u=a@b.example" << site
            << "T" << "https://host.example:8080/@alice/feed?u=a@b.example" << site;
        QTest::newRow("address in a query") << "T" << "https://proxy.example/?url=https://user:SECRET@host.example/feed&mail=a@b.example" << site
            << "T" << "https://proxy.example/?url=https://host.example/feed&mail=a@b.example" << site;
        QTest::newRow("space in a nested password") << "T" << "https://proxy.example/?url=https://user:SEC RET@host.example/feed" << site
            << "T" << "https://proxy.example/?url=https://host.example/feed" << site;
        QTest::newRow("long password") << "T" << "https://proxy.example/?url=https://user:" + QString("SECRET").repeated(1600) + "@host.example/feed" << site
            << "T" << "https://proxy.example/?url=https://host.example/feed" << site;
        QTest::newRow("empty login") << "@alice" << "https://@host.example/feed" << site << "@alice" << clean << site;
        QTest::newRow("name that ends like the login") << "Data@Work" << "https://a@host.example/feed" << site << "Data@Work" << clean << site;
        QTest::newRow("escaped address in a query") << "T" << "https://proxy.example/?url=https%3A%2F%2Fuser%3ASECRET%40host.example%2Ffeed" << site
            << "T" << "https://proxy.example/?url=https%3A%2F%2Fhost.example%2Ffeed" << site;
        QTest::newRow("twice escaped address in a query") << "T" << "https://proxy.example/?url=https%253A%252F%252Fuser%253ASECRET%2540host.example" << site
            << "T" << "https://proxy.example/?url=https%253A%252F%252Fhost.example" << site;
        // Addresses without a login stay whole.
        for (const auto* address : {"https://proxy.example/https://medium.com/feed/@alice", "https://proxy.example/?url=https%3A%2F%2Fmedium.com%2F%40alice",
                                    "https://proxy.example/?url=https://a.example:8080/feed&mail=a@b.example", "https://[::1]:8080/@alice",
                                    "https://host.example/redirect?to=https://a.example;mail=a@b.example",
                                    "https://host.example/redirect?to=https%3A%2F%2Fa.example%2Cmail%3Da%40b.example",
                                    "https://host.example/feed?resource=acct:alice@b.example", "https://host.example/tag:a/@alice",
                                    "https://host.example//@alice",
                                    "http://rsshub:1200/mastodon/acct/a@b.example/statuses", "https://lore.example/lkml/?q=f:alice@b.example&x=A",
                                    "https://bugs.example/list?quicksearch=assignee%3Aalice%40b.example&ctype=atom",
                                    "https://news.example/search?q=when:7d+alice@b.example&ceid=US:en",
                                    "https://lore.example/lkml/?q=f:alice@b.example+s:PATCH&x=A",
                                    "https://bugs.example/list?quicksearch=assignee%3Aalice%40b.example+product%3AFirefox"})
            QTest::newRow(address) << "T" << address << site << "T" << address << site;
        // Logins in another address that cannot be told apart from the rest of it.
        for (const auto* address : {"https://proxy.example/?url=https://user:SEC%2FRET@host.example/feed", "https://proxy.example/?url=https://user:SEC/RET@host.example/feed",
                                    "https://proxy.example/?url=https://user:SEC&RET@host.example/feed",
                                    "https://proxy.example/?url=https%3A%2F%2Fuser%3ASEC%2FRET%40host.example%2Ffeed",
                                    "https://proxy.example/?url=https%3A%2F%2Fuser%3ASEC%26RET%40host.example%2Ffeed",
                                    "https://proxy.example/https:/user:SECRET@host.example/feed", "https://proxy.example/?url=//user:SECRET@host.example/feed",
                                    "https://proxy.example/?url=user:SECRET@host.example/feed", "https://proxy.example/user%3ASECRET%40host.example",
                                    "https://proxy.example/?url=https://user:12%2FSECRET@host.example/feed",
                                    "https://proxy.example/?url=https%3A%2F%2Fuser%3A1%2526SECRET%40host.example%2Ffeed",
                                    "https://proxy.example/?url=https://user:%2FSECRET@host.example/feed"})
            QTest::newRow(address) << "" << address << site << "" << "" << "";
        QTest::newRow("too complex to search") << "" << "https://proxy.example/?a=//" + QString("a.").repeated(4000) + "/&url=https://user:SEC%2FRET@host.example/feed"
            << site << "" << "" << "";
        // Unparseable addresses.
        QTest::newRow("bad port") << "" << "https://user:SECRET@host.example:99999/feed" << site
            << "host.example" << "https://host.example:99999/feed" << site;
        QTest::newRow("bad host") << "T" << "https://user:SECRET@ho st.example/feed" << site << "T" << "https://ho st.example/feed" << site;
        QTest::newRow("slash in the password") << "" << "https://user:SEC/RET@host.example/feed" << site << "" << "" << "";
        QTest::newRow("hash in the password") << "https://user:SEC#RET@host.example/feed" << "https://user:SEC#RET@host.example/feed" << site
            << "" << "" << "";
        QTest::newRow("no scheme") << "" << "user:SECRET@host.example/feed" << site << "" << "" << "";
        QTest::newRow("unparseable site") << "T" << clean << "https://user:SEC/RET@host.example/" << "T" << clean << "";
    }
    void opmlExportRemovesLoginDetails() {
        QFETCH(QString, title); QFETCH(QString, url); QFETCH(QString, siteUrl);
        QFETCH(QString, exportedTitle); QFETCH(QString, exportedUrl); QFETCH(QString, exportedSiteUrl);
        Env e;
        AccountRecord a; a.kind = "miniflux"; a.name = "Work";
        const auto work = AccountFixture::insert(e.store, a);
        FolderRecord folder; folder.accountId = work; folder.title = "Via https://user:SECRET@folder.example/"; folder.remoteId = "1";
        const auto folderId = e.store.upsertFolder(folder);
        FeedRecord f; f.accountId = work; f.title = "Other"; f.url = "https://other.example/feed"; f.folderId = folderId;
        QVERIFY(e.store.upsertFeed(f));
        f.folderId.reset(); f.title = title; f.url = url; f.siteUrl = siteUrl;
        QVERIFY(e.store.upsertFeed(f));
        const auto out = e.dir.filePath("out.opml");
        QCOMPARE(e.c.exportOpml(out, work), exportedUrl.isEmpty()
            ? "Exported 1 feeds. Skipped 1 because the address may contain login details." : "Exported 2 feeds");
        QFile file(out); QVERIFY(file.open(QIODevice::ReadOnly));
        const auto xml = file.readAll();
        for (const auto* secret : {"SEC", "RET", "user"}) QVERIFY2(!xml.contains(secret), xml);
        OpmlDocument doc;
        QVERIFY(Opml::parse(xml, doc));
        QCOMPARE(doc.folders.size(), 1);
        QCOMPARE(doc.folders.first().title, "Via https://folder.example/");
        QCOMPARE(doc.folders.first().feeds.size(), 1);
        QCOMPARE(doc.rootFeeds.size(), exportedUrl.isEmpty() ? 0 : 1);
        for (const auto& feed : doc.rootFeeds) {
            QCOMPARE(feed.title, exportedTitle);
            QCOMPARE(feed.xmlUrl, exportedUrl);
            QCOMPARE(feed.htmlUrl, exportedSiteUrl);
        }
    }
    void opmlExportLeavesOutOverlongText() {
        // A pattern gives up on very long text without a match, which must not let a login through.
        Env e;
        AccountRecord a; a.kind = "miniflux"; a.name = "Work";
        const auto work = AccountFixture::insert(e.store, a);
        const QString address = "https://proxy.example/?url=https://user:" + QString("SECRET").repeated(50000) + "@host.example/";
        FeedRecord f; f.accountId = work; f.url = address; f.siteUrl = address;
        QVERIFY(e.store.upsertFeed(f));
        f.url = "https://host.example/feed"; f.title = address;
        QVERIFY(e.store.upsertFeed(f));
        const auto out = e.dir.filePath("out.opml");
        QCOMPARE(e.c.exportOpml(out, work), "Exported 1 feeds. Skipped 1 because the address may contain login details.");
        OpmlDocument doc;
        QFile file(out); QVERIFY(file.open(QIODevice::ReadOnly) && Opml::parse(file.readAll(), doc));
        QCOMPARE(doc.rootFeeds.first().title, "host.example");
        QCOMPARE(doc.rootFeeds.first().htmlUrl, "");
    }
    void opmlExportOfLocalKeepsAddresses() {
        // Local holds what the user typed: its export is their backup, so a feed behind a login stays usable.
        Env e;
        const QString url = "https://user:pw@host.example/a%20b";
        FeedRecord f; f.accountId = e.local(); f.title = "Paid"; f.url = url;
        QVERIFY(e.store.upsertFeed(f));
        const auto out = e.dir.filePath("local.opml");
        QVERIFY(e.c.exportOpml(out, "x").startsWith("Error:"));   // only no account at all means Local
        QCOMPARE(e.c.exportOpml(out), "Exported 1 feeds");
        QFile file(out); QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.readAll().contains(url.toUtf8()));
    }
    void minifluxBulkUndoAcrossReconnect_data() {
        QTest::addColumn<bool>("delivered");
        QTest::newRow("reads still queued") << false;
        QTest::newRow("reads delivered") << true;
    }
    void minifluxBulkUndoAcrossReconnect() {
        QFETCH(bool, delivered);
        Env e;
        FakeMinifluxServer server, other;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        e.engine.setProviders(appProviders(e.store, nam, keys));
        auto add = [&](FakeMinifluxServer& on, const QString& name) {
            AccountRecord a;
            a.kind = "miniflux"; a.name = name; a.endpoint = on.endpoint(); a.username = "7"; a.authToken = "slot-" + name;
            a.id = e.store.addAccount(a);
            keys->write(MinifluxKeyring::slotFor(a), on.key.toUtf8());
            return a.id;
        };
        const auto work = add(server, "Work"), home = add(other, "Home");
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        auto refresh = [&] {
            const auto n = synced.size();
            e.engine.refreshAll(true);
            QTRY_COMPARE(synced.size(), n + 1);
        };
        refresh();
        const auto feed = e.store.feeds(work).first();
        const auto first = e.store.articleByRemoteId(work, "21")->id, second = e.store.articleByRemoteId(work, "22")->id;
        // Mark all read sends the IDs the user saw, never Miniflux's cutoff-less stream call.
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), feed.id), 2);
        QVERIFY(e.store.article(first)->isRead && e.store.article(second)->isRead);
        if (!delivered) server.rejectWrites = 503;
        refresh();
        QCOMPARE(server.unread.isEmpty(), delivered);
        QVERIFY(e.store.account(work)->lastError.startsWith("network:") != delivered);
        QCOMPARE(e.c.undoMarkRead(), 2);
        QVERIFY(!e.store.article(first)->isRead && !e.store.article(second)->isRead);
        // Offline: a refresh neither delivers the undo nor reverts it locally.
        server.rejectWrites = 503;
        refresh();
        QVERIFY(!e.store.article(first)->isRead && !e.store.article(second)->isRead);
        QVERIFY(e.store.pendingActionCount() > 0);
        server.rejectWrites = 0;
        refresh();
        QCOMPARE(e.store.pendingActionCount(), 0);
        QCOMPARE(server.unread, (QSet<qint64>{21, 22}));
        QVERIFY(!e.store.article(first)->isRead && !e.store.article(second)->isRead);
        // The undo's corrections travel together, like the reads they reverse.
        QCOMPARE(QString::fromUtf8(server.writes.last().body), R"({"entry_ids":[21,22],"status":"unread"})");
        for (const auto& w : server.writes) QVERIFY(!w.path.contains("mark-all-as-read"));
        QVERIFY(other.writes.isEmpty());
        QVERIFY(!e.store.articleByRemoteId(home, "21")->isRead);
    }
    void minifluxReaderPrefersServerFullText_data() {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("reply");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("stored");
        QTest::addColumn<bool>("crawler");
        const QByteArray full = R"({"content":"<article><p>Full story from the server.</p></article>"})";
        const QString article = "<p>Article</p>";
        const QString local = "<p>Local copy</p>";
        QTest::newRow("server text") << 200 << full << "<article><p>Full story from the server.</p></article>" << article << false;
        QTest::newRow("scraper failed") << 500 << QByteArray(R"({"error_message":"scraper: timeout"})") << local << article << false;
        // Miniflux answers with the stored entry when its scraper finds nothing.
        QTest::newRow("stored copy") << 200 << QByteArray(R"({"content":"<p>Article</p>"})") << local << article << false;
        // Refreshes skip content edits, so the server's copy can be newer than Rill's.
        QTest::newRow("newer stored copy") << 200 << QByteArray(R"({"content":"<p>Article, edited later.</p>"})")
                                           << local << "<p>Article, edited later.</p>" << false;
        QTest::newRow("empty") << 200 << QByteArray(R"({"content":""})") << local << article << false;
        QTest::newRow("garbled") << 200 << QByteArray("<html>proxy</html>") << local << article << false;
        // With the feed's crawler on, the stored copy may be the crawled article or a failed crawl's
        // summary. Rill's extractor goes first; the copy is only a fallback (see the next test).
        const QByteArray crawled = R"({"content":"<article><p>Crawled full story.</p></article>"})";
        QTest::newRow("crawled feed") << 200 << crawled << local
                                      << "<article><p>Crawled full story.</p></article>" << true;
        // A crawl can fail, or predate the setting: then the store holds only the excerpt.
        QTest::newRow("crawler excerpt") << 200 << crawled << "<article><p>Crawled full story.</p></article>"
                                         << "<p>Excerpt.</p>" << true;
        QTest::newRow("crawler scrape failed") << 500 << QByteArray("{}") << local << "<p>Excerpt.</p>" << true;
        // A crawler feed whose stored copy is still the feed's summary, returned unchanged by the scraper.
        QTest::newRow("crawler summary") << 200 << QByteArray(R"({"content":"<p>Article</p>"})") << local << article << true;
    }
    void minifluxReaderPrefersServerFullText() {
        QFETCH(int, status);
        QFETCH(QByteArray, reply);
        QFETCH(QString, expected);
        QFETCH(QString, stored);
        QFETCH(bool, crawler);
        FakeEnv e;
        FakeMinifluxServer server;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        e.engine.setProviders(appProviders(e.store, nam, keys));
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = e.store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        e.engine.refreshAccount(a.id);
        QTRY_COMPARE(synced.size(), 1);
        const auto id = e.store.articleByRemoteId(a.id, "21")->id;
        server.fullTextStatus = status;
        server.fullText = reply;
        server.stored = stored;
        server.crawler = crawler;
        e.extractor.result.ok = true;
        e.extractor.result.contentHtml = "<p>Local copy</p>";
        QSignalSpy ready(&e.c, &AppController::readerReady), failed(&e.c, &AppController::readerFailed);
        e.c.requestReader(itemKey(id));
        QTRY_COMPARE(ready.size() + failed.size(), 1);
        QCOMPARE(ready.size(), 1);
        QCOMPARE(e.store.article(id)->readerHtml, expected);
        QCOMPARE(e.extractor.calls, expected == "<p>Local copy</p>" ? 1 : 0);
        const auto fetched = std::count_if(server.requests.cbegin(), server.requests.cend(), [](const auto& r) {
            return r.path == "/reader/v1/entries/21/fetch-content";
        });
        QCOMPARE(fetched, 1);
        QVERIFY(server.writes.isEmpty());
        // Not for a video: the server would keep whatever its page says, even a cookie notice.
        ArticleRecord video;
        video.feedId = e.store.article(id)->feedId; video.remoteId = video.guid = "99"; video.title = "v"; video.url = "https://www.youtube.com/watch?v=aaaaaaaaaaa";
        const auto videoId = e.store.insertRemoteArticle(video);
        const auto sent = server.requests.size();
        const int extracted = e.extractor.calls;
        const auto usual = std::exchange(e.extractor.result.contentHtml, videoText("From YouTube"));
        e.c.requestReader(itemKey(videoId));
        QTRY_COMPARE(ready.size(), 2);
        QCOMPARE(e.store.article(videoId)->readerHtml, videoText("From YouTube"));
        e.extractor.result.contentHtml = usual;
        QCOMPARE(e.extractor.calls, extracted + 1);
        QCOMPARE(server.requests.size(), sent);
        // When both fail, the local extractor's reason is shown.
        const auto other = e.store.articleByRemoteId(a.id, "22")->id;
        server.fullTextStatus = 500;
        server.crawler = false;
        e.extractor.result = {};
        e.extractor.result.error = "HTTP 404";
        e.c.requestReader(itemKey(other));
        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(failed.last().at(1).toString(), "HTTP 404");
        QVERIFY(e.store.article(other)->readerHtml.isEmpty());
        // A scraper error is about one article: the next one still asks the server.
        const auto count = [&] {
            return std::count_if(server.requests.cbegin(), server.requests.cend(),
                                 [](const auto& r) { return r.path.endsWith("/fetch-content"); });
        };
        const auto asked = count();
        e.c.requestReader(itemKey(e.store.articleByRemoteId(a.id, "1")->id));
        QTRY_COMPARE(failed.size(), 2);
        QCOMPARE(count(), asked + 1);
    }
    void minifluxReaderShowsServerCopyWhenLocalFails_data() {
        QTest::addColumn<bool>("crawler");
        QTest::addColumn<QByteArray>("reply");
        QTest::addColumn<int>("entryStatus");
        QTest::addColumn<QString>("expected");
        // A crawler feed's stored copy, identical to what Rill imported.
        QTest::newRow("crawled copy") << true << QByteArray(R"({"content":"<p>Article</p>"})") << 200 << "<p>Article</p>";
        // Without the crawler, the stored copy is only the feed's own text.
        QTest::newRow("feed text") << false << QByteArray(R"({"content":"<p>Article</p>"})") << 200 << "";
        // A new scrape whose stored entry could not be read to compare.
        QTest::newRow("unchecked scrape") << false << QByteArray(R"({"content":"<p>Scraped story.</p>"})") << 500
                                          << "<p>Scraped story.</p>";
    }
    void minifluxReaderShowsServerCopyWhenLocalFails() {
        QFETCH(bool, crawler);
        QFETCH(QByteArray, reply);
        QFETCH(int, entryStatus);
        QFETCH(QString, expected);
        FakeEnv e;
        FakeMinifluxServer server;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        e.engine.setProviders(appProviders(e.store, nam, keys));
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = e.store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        e.engine.refreshAccount(a.id);
        QTRY_COMPARE(synced.size(), 1);
        server.crawler = crawler;
        server.fullText = reply;
        if (entryStatus != 200)
            server.route("/reader/v1/entries/21", [](const auto&) { return FakeHttpServer::Response{500, "{}", {}}; });
        e.extractor.result = {};
        e.extractor.result.error = "HTTP 403";
        const auto id = e.store.articleByRemoteId(a.id, "21")->id;
        QSignalSpy ready(&e.c, &AppController::readerReady), failed(&e.c, &AppController::readerFailed);
        e.c.requestReader(itemKey(id));
        QTRY_COMPARE(ready.size() + failed.size(), 1);
        QCOMPARE(e.extractor.calls, 1);
        QCOMPARE(e.store.article(id)->readerHtml, expected);
        if (expected.isEmpty()) QCOMPARE(failed.first().at(1).toString(), "HTTP 403");
        // When the local extractor works, its result wins over the unverified copy.
        const auto other = e.store.articleByRemoteId(a.id, "22")->id;
        e.extractor.result.ok = true;
        e.extractor.result.contentHtml = "<p>Local copy</p>";
        if (entryStatus != 200)
            server.route("/reader/v1/entries/22", [](const auto&) { return FakeHttpServer::Response{500, "{}", {}}; });
        e.c.requestReader(itemKey(other));
        QTRY_COMPARE(ready.size() + failed.size(), 2);
        QCOMPARE(e.store.article(other)->readerHtml, "<p>Local copy</p>");
    }
    void minifluxReaderDoesNotWaitForASlowServer() {
        FakeEnv e;
        FakeMinifluxServer server;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        auto providers = appProviders(e.store, nam, keys);
        providers["miniflux"].create = [&](const AccountRecord& account, QObject* parent) {
            auto* source = new MinifluxSource(e.store, account, keys, parent);
            source->setDeadline(700);
            return source;
        };
        e.engine.setProviders(providers);
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = e.store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        e.engine.refreshAccount(a.id);
        QTRY_COMPARE(synced.size(), 1);
        // The server stops answering before any refresh has noticed.
        server.fallback = [&, handle = server.fallback](const FakeHttpServer::Request& req) {
            if (!req.path.endsWith("/fetch-content")) return handle(req);
            return FakeHttpServer::Response{200, " ", {}, 100};
        };
        e.c.setReaderHeadStart(100);
        e.extractor.result.ok = true;
        e.extractor.result.contentHtml = "<p>Local copy</p>";
        QSignalSpy ready(&e.c, &AppController::readerReady), failed(&e.c, &AppController::readerFailed);
        const auto id = e.store.articleByRemoteId(a.id, "21")->id;
        QElapsedTimer clock;
        clock.start();
        e.c.requestReader(itemKey(id));
        QTRY_COMPARE(ready.size(), 1);
        QVERIFY2(clock.elapsed() < 600, "the local extractor waited for the server deadline");
        QCOMPARE(e.store.article(id)->readerHtml, "<p>Local copy</p>");
        QCOMPARE(e.extractor.calls, 1);
        // The server's late failure changes nothing.
        QTest::qWait(900);
        QCOMPARE(ready.size(), 1);
        QCOMPARE(failed.size(), 0);
        QVERIFY(!e.c.manualReaderPending(itemKey(id)));
        // After that failure, Reader View leaves the server alone for a while.
        const auto fetches = [&] {
            return std::count_if(server.requests.cbegin(), server.requests.cend(),
                                 [](const auto& r) { return r.path.endsWith("/fetch-content"); });
        };
        const auto before = fetches();
        const auto next = e.store.articleByRemoteId(a.id, "22")->id;
        e.c.requestReader(itemKey(next));
        QTRY_COMPARE(ready.size(), 2);
        QCOMPARE(fetches(), before);
        QCOMPARE(e.extractor.calls, 2);
    }
    void minifluxReaderHeadStartCountsFromTheRequest() {
        FakeEnv e;
        FakeMinifluxServer server;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        auto providers = appProviders(e.store, nam, keys);
        providers["miniflux"].create = [&](const AccountRecord& account, QObject* parent) {
            auto* source = new MinifluxSource(e.store, account, keys, parent);
            source->setDeadline(900);
            return source;
        };
        e.engine.setProviders(providers);
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = e.store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        e.engine.refreshAccount(a.id);
        QTRY_COMPARE(synced.size(), 1);
        server.fallback = [&, handle = server.fallback](const FakeHttpServer::Request& req) {
            if (!req.path.endsWith("/fetch-content")) return handle(req);
            return FakeHttpServer::Response{200, " ", {}, 100};
        };
        e.c.setReaderHeadStart(100);
        e.extractor.result.ok = true;
        e.extractor.result.contentHtml = "<p>Local copy</p>";
        QSignalSpy ready(&e.c, &AppController::readerReady);
        // Two requests reach the server; the third waits in the queue and gets no head start yet.
        for (const auto* remote : {"21", "22", "1"})
            e.c.requestReader(itemKey(e.store.articleByRemoteId(a.id, remote)->id));
        QTRY_COMPARE(e.extractor.calls, 2);
        QTest::qWait(300);
        QCOMPARE(e.extractor.calls, 2);
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 3, 5000);
        QCOMPARE(e.extractor.calls, 3);
    }
    void minifluxReaderQueueWaitIsBounded() {
        FakeEnv e;
        FakeMinifluxServer server;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        auto providers = appProviders(e.store, nam, keys);
        providers["miniflux"].create = [&](const AccountRecord& account, QObject* parent) {
            auto* source = new MinifluxSource(e.store, account, keys, parent);
            source->setDeadline(3000);
            return source;
        };
        e.engine.setProviders(providers);
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = e.store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        e.engine.refreshAccount(a.id);
        QTRY_COMPARE(synced.size(), 1);
        bool hung = true;
        server.fallback = [&, handle = server.fallback](const FakeHttpServer::Request& req) {
            if (!req.path.endsWith("/fetch-content") || !hung) return handle(req);
            return FakeHttpServer::Response{200, " ", {}, 100};
        };
        e.c.setReaderHeadStart(2000, 300);
        e.extractor.result.ok = true;
        e.extractor.result.contentHtml = "<p>Local copy</p>";
        QSignalSpy ready(&e.c, &AppController::readerReady);
        // A hung server holds both slots; the article on screen waits behind them.
        for (const auto* remote : {"21", "22", "1"})
            e.c.requestReader(itemKey(e.store.articleByRemoteId(a.id, remote)->id));
        QTRY_VERIFY_WITH_TIMEOUT(e.store.article(e.store.articleByRemoteId(a.id, "1")->id)->readerHtml == "<p>Local copy</p>", 1500);
        // Once the deadline marks the server offline, a successful refresh lets Reader View ask it again.
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 3, 8000);
        hung = false;
        const auto fetches = [&] {
            return std::count_if(server.requests.cbegin(), server.requests.cend(),
                                 [](const auto& r) { return r.path.endsWith("/fetch-content"); });
        };
        // Past the deadline the hung requests fail and mark the server unreachable. The request
        // that waited behind them is then not sent at all.
        QTest::qWait(3500);
        QCOMPARE(fetches(), 2);
        // While paused, a new article skips the server.
        ArticleRecord extra;
        extra.feedId = e.store.feeds(a.id).first().id; extra.guid = extra.remoteId = "23";
        extra.url = "https://example.test/23"; extra.title = "Extra"; extra.fetchedAt = 1;
        QVERIFY(e.store.insertRemoteArticle(extra, a.id, true));
        e.c.requestReader(itemKey(e.store.articleByRemoteId(a.id, "23")->id));
        QTRY_COMPARE(ready.size(), 4);
        QCOMPARE(fetches(), 2);
        const auto before = fetches();
        e.engine.refreshAccount(a.id);
        QTRY_COMPARE(synced.size(), 2);
        e.c.requestReader(itemKey(e.store.articleByRemoteId(a.id, "9007199254740993")->id));
        QTRY_COMPARE(ready.size(), 5);
        QCOMPARE(fetches(), before + 1);
    }
    void readerRaceKeepsOneResult_data() {
        QTest::addColumn<int>("serverMs");
        QTest::addColumn<bool>("serverOk");
        QTest::addColumn<int>("localMs");
        QTest::addColumn<bool>("localOk");
        QTest::addColumn<QString>("expected");
        // Local fails first; the server still answers and wins.
        QTest::newRow("local fails, server succeeds") << 300 << true << 0 << false << "<p>Server</p>";
        // The server answers while local extraction runs; its later result is dropped.
        QTest::newRow("server first") << 150 << true << 400 << true << "<p>Server</p>";
        QTest::newRow("local first") << 600 << true << 0 << true << "<p>Local</p>";
        QTest::newRow("both fail") << 300 << false << 0 << false << "";
        // Local fails at once; a slow server outlasts the queue bound, which must not extract again.
        QTest::newRow("slow server after local failure") << 700 << true << 0 << false << "<p>Server</p>";
    }
    void readerRaceKeepsOneResult() {
        QFETCH(int, serverMs);
        QFETCH(bool, serverOk);
        QFETCH(int, localMs);
        QFETCH(bool, localOk);
        QFETCH(QString, expected);
        FakeEnv e;
        struct TextSource : FakeSource {
            using FakeSource::FakeSource;
            int delay = 0;
            bool ok = true;
            void fetchFullText(const ArticleRecord&, Callback<QString> done) override {
                QTimer::singleShot(delay, this, [this, done] {
                    done(ok ? Result<QString>::success("<p>Server</p>") : Result<QString>::failure("scraper failed"));
                });
            }
        };
        e.engine.setSourceFactory([&](const AccountRecord& account, QObject* parent) -> Source* {
            if (account.kind != "fake") return nullptr;
            auto* source = new TextSource(parent);
            source->caps.fullText = true;
            source->delay = serverMs;
            source->ok = serverOk;
            return source;
        });
        AccountRecord a; a.kind = "fake"; a.name = "Remote";
        a.id = rill::AccountFixture::insert(e.store, a);
        FeedRecord f; f.accountId = a.id; f.title = "Feed"; f.url = "https://example.test/feed"; f.remoteId = "feed/1";
        f.id = e.store.upsertFeed(f);
        ArticleRecord item; item.feedId = f.id; item.title = "Item"; item.guid = item.remoteId = "item/1";
        item.url = "https://example.test/item"; item.fetchedAt = item.publishedAt = 1;
        const auto id = e.store.insertRemoteArticle(item);
        e.c.setReaderHeadStart(50, 200);
        e.extractor.delayMs = localMs;
        e.extractor.result.ok = localOk;
        e.extractor.result.contentHtml = "<p>Local</p>";
        e.extractor.result.error = "HTTP 404";
        QSignalSpy ready(&e.c, &AppController::readerReady), failed(&e.c, &AppController::readerFailed);
        e.c.requestReader(itemKey(id));
        QTRY_COMPARE(ready.size() + failed.size(), 1);
        QTest::qWait(qMax(serverMs, localMs + 50) + 200);
        QCOMPARE(ready.size() + failed.size(), 1);
        QCOMPARE(e.store.article(id)->readerHtml, expected);
        if (expected.isEmpty()) QCOMPARE(failed.first().at(1).toString(), "HTTP 404");
        QCOMPARE(e.extractor.calls, 1);
    }
    void minifluxFullTextRunsTwoAtATimeNewestFirst() {
        FakeEnv e;
        FakeMinifluxServer server;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        auto providers = appProviders(e.store, nam, keys);
        providers["miniflux"].create = [&](const AccountRecord& account, QObject* parent) {
            auto* source = new MinifluxSource(e.store, account, keys, parent);
            source->setDeadline(500);
            return source;
        };
        e.engine.setProviders(providers);
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = e.store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        e.engine.refreshAccount(a.id);
        QTRY_COMPARE(synced.size(), 1);
        const QString newest = "9007199254740993";
        QVERIFY(e.store.articleByRemoteId(a.id, newest));
        QStringList fetched;
        server.fallback = [&, handle = server.fallback](const FakeHttpServer::Request& req) {
            if (!req.path.endsWith("/fetch-content")) return handle(req);
            fetched << req.path.section('/', 4, 4);
            // Only entry 22 answers; the scraper never answers for the others.
            if (fetched.last() == "22") return FakeHttpServer::Response{200, server.fullText, {}};
            return FakeHttpServer::Response{200, " ", {}, 100};
        };
        e.extractor.result.ok = true;
        e.extractor.result.contentHtml = "<p>Local copy</p>";
        QSignalSpy ready(&e.c, &AppController::readerReady);
        for (const auto& remote : {QStringLiteral("21"), QStringLiteral("22"), QStringLiteral("1"), newest})
            e.c.requestReader(itemKey(e.store.articleByRemoteId(a.id, remote)->id));
        // Two run at once. When one ends, the newest request goes next, like local extraction.
        QTRY_COMPARE(fetched.size(), 3);
        QCOMPARE(QStringList(fetched.mid(0, 2)).join(',') == "21,22" || fetched.mid(0, 2).join(',') == "22,21", true);
        QCOMPARE(fetched[2], newest);
        QTest::qWait(200);
        QCOMPARE(fetched.size(), 3);
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 4, 5000);
        // The stalled requests marked the server unreachable, so the one still queued is not sent.
        QCOMPARE(fetched.size(), 3);
        QCOMPARE(e.extractor.calls, 3);
        // A signed-out account goes straight to the local extractor.
        QVERIFY(e.store.setAccountSyncResult(a.id, std::nullopt, "auth: Miniflux rejected the API key."));
        FeedRecord feed = e.store.feeds(a.id).first();
        ArticleRecord extra;
        extra.feedId = feed.id; extra.guid = extra.remoteId = "23"; extra.url = "https://example.test/23"; extra.title = "Extra";
        extra.fetchedAt = 1;
        QVERIFY(e.store.insertRemoteArticle(extra, a.id, true));
        e.c.requestReader(itemKey(e.store.articleByRemoteId(a.id, "23")->id));
        QTRY_COMPARE(ready.size(), 5);
        QCOMPARE(fetched.size(), 3);
        QCOMPARE(e.extractor.calls, 4);
        // So does an account whose server could not be reached: never wait for its deadline.
        QVERIFY(e.store.setAccountSyncResult(a.id, std::nullopt, "network: Miniflux request failed."));
        extra.guid = extra.remoteId = "24"; extra.url = "https://example.test/24";
        QVERIFY(e.store.insertRemoteArticle(extra, a.id, true));
        e.c.requestReader(itemKey(e.store.articleByRemoteId(a.id, "24")->id));
        QTRY_COMPARE(ready.size(), 6);
        QCOMPARE(fetched.size(), 3);
        QCOMPARE(e.extractor.calls, 5);
    }
    void rotateDuringMinifluxRefresh() {
        Env e;
        FakeMinifluxServer server;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        e.engine.setProviders(appProviders(e.store, nam, keys));
        AccountRecord a;
        a.kind = "miniflux"; a.name = "Work"; a.endpoint = server.endpoint(); a.username = "7"; a.authToken = "slot";
        a.id = e.store.addAccount(a);
        keys->write(MinifluxKeyring::slotFor(a), server.key.toUtf8());
        QSignalSpy toasts(&e.c, &AppController::toast);
        bool rotated = false;
        server.route("/reader/v1/entries", [&](const auto&) {
            if (rotated) return FakeHttpServer::Response{200, R"({"total":0,"entries":[]})", {}};
            rotated = true;
            server.key = "replacement";
            e.c.setupMiniflux(a.id, a.name, a.endpoint, server.key, false);
            return FakeHttpServer::Response{200, " ", {}, 100};
        });
        e.engine.refreshAccount(a.id);
        QTRY_VERIFY(e.store.account(a.id)->lastSyncAt > 0);
        QVERIFY(e.store.account(a.id)->authToken != a.authToken);
        QVERIFY(toasts.isEmpty());
    }
    void removalKeepsFilterOnFailure() {
        QTemporaryDir dir;
        const auto path = dir.filePath("selection.db");
        Env e(path);
        AccountRecord a; a.kind = "freshrss"; a.name = "Other"; a.id = rill::AccountFixture::insert(e.store, a);
        e.c.setAccountFilter(a.id);
        QSignalSpy filters(&e.c, &AppController::accountFilterChanged);
        {
            auto sql = QSqlDatabase::addDatabase("QSQLITE", path);
            sql.setDatabaseName(path);
            QVERIFY(sql.open());
            QSqlQuery q(sql);
            QVERIFY(q.exec("CREATE TRIGGER reject_removal BEFORE DELETE ON accounts BEGIN SELECT RAISE(ABORT, 'stop'); END"));
            QVERIFY(!e.c.removeAccount(a.id));
            QVERIFY(filters.isEmpty());
            QCOMPARE(e.c.accountFilter(), a.id);
            QCOMPARE(e.c.sidebar()->accountFilter(), a.id);
            QVERIFY(q.exec("DROP TRIGGER reject_removal"));
        }
        QSqlDatabase::removeDatabase(path);
        QVERIFY(e.c.removeAccount(a.id));
        QCOMPARE(filters.size(), 1);
        QCOMPARE(e.c.accountFilter(), 0);
        QCOMPARE(e.c.sidebar()->accountFilter(), 0);
    }
    void minifluxAccountLifecycle() {
        Env e;
        FakeMinifluxServer server;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        e.engine.setProviders(appProviders(e.store, nam, keys));
        QSignalSpy result(&e.c, &AppController::minifluxSetupFinished);
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        FakeGReaderServer fresh;
        const QString url = "https://example.test/rss";
        fresh.subscriptions << FakeGReaderServer::Subscription{"feed/" + url, "Other", url, url, {}};
        e.c.addFreshRssAccount("Other", fresh.baseUrl(), fresh.email, fresh.password);
        QTRY_COMPARE(synced.size(), 1);
        synced.clear();
        const auto freshAccount = e.store.accountByKind("freshrss");
        QVERIFY(freshAccount && freshAccount->lastSyncAt);
        const auto otherFeed = e.store.feeds(freshAccount->id).first();
        const auto requests = fresh.requests().size();
        auto submit = [&](qint64 id, bool testOnly = false) {
            result.clear();
            e.c.setupMiniflux(id, "Work", server.endpoint(), server.key, testOnly);
            QTRY_COMPARE(result.size(), 1);
            QVERIFY(!result.first().first().toString().contains(server.key));
        };
        submit(0, true);
        QVERIFY(result.first().first().toString().isEmpty());
        QVERIFY(!e.store.accountByKind("miniflux"));
        QVERIFY(keys->values().isEmpty());
        keys->available = false;
        submit(0);
        QVERIFY(result.first().first().toString().contains("keyring"));
        QVERIFY(!e.store.accountByKind("miniflux"));
        keys->available = true;
        e.c.setupMiniflux(0, "Work", server.endpoint(), server.key, false);
        e.c.cancelMinifluxSetup();
        submit(0);
        QTRY_COMPARE(synced.size(), 1);
        const auto acc = e.store.accountByKind("miniflux");
        QVERIFY(acc && acc->lastSyncAt);
        QCOMPARE(e.store.accounts().size(), 4);
        QVERIFY(!acc->authToken.contains(server.key));
        QCOMPARE(keys->values().size(), 1);
        const auto old = MinifluxKeyring::slotFor(*acc);
        QVERIFY(keys->values().contains(old));
        const auto item = e.store.articleByRemoteId(acc->id, "21");
        QVERIFY(item);
        // Stars and read state sync now. An edit made while the key is rejected waits for sign-in.
        e.c.setStarred(item->id, false);
        QVERIFY(!e.store.article(item->id)->isStarred);
        QCOMPARE(e.store.pendingActionCount(), 1);
        server.key = "rotated";
        e.engine.refreshAccount(acc->id);
        QTRY_COMPARE(synced.size(), 2);
        QVERIFY(e.c.accountDetails(acc->id).value("needsLogin").toBool());
        QCOMPARE(e.store.pendingActionCount(), 1);
        QVERIFY(server.starred.contains(21));
        server.user = 8;
        submit(acc->id);
        QVERIFY(!result.first().first().toString().isEmpty());
        QCOMPARE(e.store.account(acc->id)->authToken, acc->authToken);
        server.user = 7;
        submit(acc->id);
        QTRY_COMPARE(synced.size(), 3);
        QVERIFY(!e.c.accountDetails(acc->id).value("needsLogin").toBool());
        QCOMPARE(e.store.articleByRemoteId(acc->id,"21")->id, item->id);
        QCOMPARE(e.store.pendingActionCount(), 0);
        QVERIFY(!server.starred.contains(21));
        QCOMPARE(server.toggles, 1);
        QVERIFY(!e.store.article(item->id)->isStarred);
        QTRY_VERIFY(!keys->values().contains(old));
        e.c.setAccountFilter(acc->id);
        QVERIFY(e.c.removeAccount(acc->id));
        QCOMPARE(e.c.accountFilter(), 0);
        QVERIFY(!e.store.account(acc->id));
        QTRY_VERIFY(keys->values().isEmpty());
        QCOMPARE(fresh.requests().size(), requests);
        QCOMPARE(e.store.feed(otherFeed.id)->accountId, freshAccount->id);
        QVERIFY(e.local());
    }
    void duplicateSetupAndCancellation() {
        Env e;
        FakeGReaderServer fresh;
        FakeMinifluxServer mini;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        e.engine.setProviders(appProviders(e.store, nam, keys));
        QSignalSpy duplicate(&e.c, &AppController::accountAlreadyConnected);
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        for (int i = 0; i < 2; ++i) {
            e.c.ensureDefaultAccounts();
            e.c.addFreshRssAccount("Work", fresh.baseUrl(), fresh.email, fresh.password);
        }
        QTRY_COMPARE(synced.size(), 1);
        const auto first = e.store.accountByKind("freshrss");
        QVERIFY(first);
        fresh.validToken = "replacement";
        e.c.reloginAccount(first->id, fresh.password);
        e.c.cancelFreshRssSetup();
        QTRY_COMPARE(fresh.loginCalls, 3);
        for (int i = 0; i < 2; ++i)
            e.c.setupMiniflux(0, "Work", mini.endpoint(), mini.key, false);
        QTRY_COMPARE(synced.size(), 2);
        const auto second = e.store.accountByKind("miniflux");
        QVERIFY(second);
        const auto saved = keys->values();
        QCOMPARE(saved.size(), 1);
        mini.key = "another-key";
        e.c.setupMiniflux(0, "Home", mini.endpoint() + "/", mini.key, false);
        QTRY_COMPARE(duplicate.size(), 1);
        QCOMPARE(duplicate.first().last().toLongLong(), second->id);
        QCOMPARE(keys->values(), saved);
        QCOMPARE(keys->writes.load(), 1);
        // Cancel an explicit rotation after authentication while its slot is being written.
        QMutexLocker lock(&keys->mutex);
        e.c.setupMiniflux(second->id, "Work", mini.endpoint(), mini.key, false);
        QTRY_COMPARE(keys->writes.load(), 2);
        e.c.cancelMinifluxSetup();
        lock.unlock();
        QTRY_COMPARE(keys->removals.load(), 1);
        QCOMPARE(keys->values(), saved);
        QCOMPARE(e.store.account(first->id)->authToken, first->authToken);
        QCOMPARE(e.store.account(second->id)->authToken, second->authToken);
        QCOMPARE(e.store.accounts().size(), 4);
        QCOMPARE(synced.size(), 2);
    }
    void rotatingLegacyDuplicateKeepsSharedKey() {
        Env e;
        FakeMinifluxServer server;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        AccountRecord a; a.kind = "miniflux"; a.name = "Work"; a.username = "7";
        a.endpoint = server.endpoint() + "/"; a.authToken = "shared";
        const auto first = e.store.addAccount(a);
        const auto second = AccountFixture::insert(e.store, a);
        const auto old = MinifluxKeyring::slotFor(a);
        QVERIFY(keys->write(old, "old"));
        QSignalSpy result(&e.c, &AppController::minifluxSetupFinished);
        e.c.setupMiniflux(first, a.name, a.endpoint, server.key, false);
        QTRY_COMPARE(result.size(), 1);
        QVERIFY(result.first().first().toString().isEmpty());
        QCOMPARE(keys->read(MinifluxKeyring::slotFor(*e.store.account(first))), server.key.toUtf8());
        QCOMPARE(e.store.account(second)->authToken, a.authToken);
        QCOMPARE(keys->read(old), "old");
        QVERIFY(e.c.removeAccount(second));
        QTRY_VERIFY(!keys->values().contains(old));
    }
    void setupLosesCommitRace() {
        Env e;
        FakeGReaderServer fresh;
        FakeMinifluxServer mini;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        QSignalSpy duplicate(&e.c, &AppController::accountAlreadyConnected);
        QSignalSpy synced(&e.engine, &SyncEngine::finished);
        AccountRecord a; a.kind = "freshrss"; a.name = "Winner"; a.endpoint = fresh.baseUrl();
        a.username = fresh.email; a.authToken = "original";
        e.c.addFreshRssAccount("Late", fresh.baseUrl(), fresh.email, fresh.password);
        const auto first = e.store.addAccount(a);
        QTRY_COMPARE(duplicate.size(), 1);
        QCOMPARE(duplicate.last().last().toLongLong(), first);

        // Hold the worker between /me and commit while another writer wins.
        QMutexLocker lock(&keys->mutex);
        e.c.setupMiniflux(0, "Late", mini.endpoint(), mini.key, false);
        QTRY_VERIFY(!mini.requests.isEmpty());
        QTRY_COMPARE(keys->writes.load(), 1);
        a.kind = "miniflux"; a.endpoint = mini.endpoint(); a.username = QString::number(mini.user);
        const auto second = e.store.addAccount(a);
        lock.unlock();
        QTRY_COMPARE(duplicate.size(), 2);
        QCOMPARE(duplicate.last().last().toLongLong(), second);
        QTRY_VERIFY(keys->values().isEmpty());
        QCOMPARE(e.store.accounts().size(), 4);
        QCOMPARE(synced.size(), 0);
    }
    void reloginReplacesToken() {
        Env e;
        FakeGReaderServer srv;
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.endpoint = srv.baseUrl(); a.username = "me@example.com"; a.authToken = "STALE"; a.lastError = "auth: expired";
        const qint64 id = e.store.addAccount(a);
        QVERIFY(e.c.accountDetails(id).value("needsLogin").toBool());
        QSignalSpy ok(&e.c, &AppController::accountSetupSucceeded);
        e.c.reloginAccount(id, "secret");
        QTRY_COMPARE_WITH_TIMEOUT(ok.count(), 1, 5000);
        QCOMPARE(e.store.account(id)->authToken, "AUTHTOKEN");
        QCOMPARE(e.store.account(id)->lastError, QString());
    }
    // Command-line write requests (RILL-47): the window's services, reported to the caller instead of the UI.
    static ScriptReply script(ScriptService& service, const QJsonObject& request, int timeoutMs = 15000) {
        std::optional<ScriptReply> reply;
        int replies = 0;
        service.run(request, [&](const ScriptReply& r) { ++replies; reply = r; });
        (void)QTest::qWaitFor([&] { return reply.has_value(); }, timeoutMs);
        if (replies > 1) return {-2, {}, "answered twice", {}};
        return reply.value_or(ScriptReply{-1, {}, "no reply", {}});
    }
    static QJsonArray idList(std::initializer_list<qint64> ids) {
        QJsonArray list;
        for (const auto id : ids) list << QString::number(id);
        return list;
    }
    static qint64 article(Store& store, qint64 feedId, int index) {
        ViewSelector v; v.kind = ViewKind::Feed; v.id = feedId;
        auto rows = store.articles(v);
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        return rows.value(index).id;
    }
    void scriptFlagBatchIsAtomic() {
        Env e;
        QNetworkAccessManager nam;
        ScriptService service(e.c, e.store, e.engine, &nam);
        // A Miniflux-like account that syncs read state but not stars.
        e.engine.setProviders({{"freshrss", {FreshRssSource::providerCapabilities(), {}}},
                               {"miniflux", {SourceCapabilities{.syncRead = true}, {}}}});
        const auto feed = e.addFeedWithArticles("https://example.test/feed", 3);
        const qint64 a1 = article(e.store, feed, 0), a2 = article(e.store, feed, 1);
        AccountRecord acc; acc.kind = "miniflux"; acc.name = "M";
        const auto remote = rill::AccountFixture::insert(e.store, acc);
        FeedRecord rf; rf.accountId = remote; rf.url = "https://remote.test/feed"; rf.title = "R";
        const auto remoteFeed = e.store.upsertFeed(rf);
        ParsedItem item; item.guid = "r1"; item.title = "Remote";
        e.store.upsertArticles(remoteFeed, {item}, 1);
        const qint64 r1 = article(e.store, remoteFeed, 0);
        QSignalSpy raise(&e.c, &AppController::raiseRequested), toast(&e.c, &AppController::toast);

        auto reply = script(service, {{"command", "star"}, {"ids", idList({a1, a2, 999999})}});
        QCOMPARE(reply.exit, 1);
        QVERIFY2(reply.error.contains("999999"), qPrintable(reply.error));
        reply = script(service, {{"command", "star"}, {"ids", idList({a1, r1})}});
        QCOMPARE(reply.exit, 1);
        QVERIFY2(reply.error.contains(QString::number(r1)), qPrintable(reply.error));
        reply = script(service, {{"command", "read"}, {"ids", idList({a1, r1})}, {"account", QString::number(remote)}});
        QCOMPARE(reply.exit, 1);
        QCOMPARE(script(service, {{"command", "star"}, {"ids", QJsonArray{"1", "x"}}}).exit, 2);
        QCOMPARE(script(service, {{"command", "star"}, {"ids", QJsonArray{}}}).exit, 2);
        for (const auto id : {a1, a2, r1}) {
            QVERIFY(!e.store.article(id)->isStarred);
            QVERIFY(!e.store.article(id)->isRead);
        }
        QVERIFY(e.store.pendingActions(remote).isEmpty());

        reply = script(service, {{"command", "star"}, {"ids", idList({a1, a2, a2})}});
        QCOMPARE(reply.exit, 0);
        QCOMPARE(reply.result.value("changed").toInt(), 2);
        QCOMPARE(script(service, {{"command", "star"}, {"ids", idList({a1, a2})}}).result.value("changed").toInt(), 0);
        reply = script(service, {{"command", "read"}, {"ids", idList({a1, r1})}, {"account", "0"}});
        QCOMPARE(reply.exit, 2);   // account IDs are positive
        reply = script(service, {{"command", "read"}, {"ids", idList({a1, r1})}});
        QCOMPARE(reply.exit, 0);
        QCOMPARE(reply.result.value("changed").toInt(), 2);
        QVERIFY(e.store.article(a1)->isRead && e.store.article(r1)->isRead);
        QCOMPARE(e.store.pendingActions(remote).size(), 1);
        QCOMPARE(script(service, {{"command", "unread"}, {"ids", idList({r1})}, {"account", QString::number(remote)}}).exit, 0);
        QVERIFY(!e.store.article(r1)->isRead);
        QVERIFY(e.store.pendingActions(remote).isEmpty());   // the unsent pair cancels out
        QCOMPARE(raise.size(), 0);
        QCOMPARE(toast.size(), 0);
    }
    // rill open (RILL-48): the window shows the article, read, in its feed, and comes forward.
    void scriptOpenShowsTheArticleInTheWindow() {
        Env e;
        QNetworkAccessManager nam;
        ScriptService service(e.c, e.store, e.engine, &nam);
        service.setHasWindow(true);
        const auto feed = e.addFeedWithArticles("https://example.test/feed", 2);
        const auto other = e.addFeedWithArticles("https://example.test/other", 1);
        const qint64 id = article(e.store, feed, 1);
        const auto readLater = e.store.accountByKind("readlater")->id;
        e.c.selectView(int(ViewKind::Feed), other);
        QSignalSpy raise(&e.c, &AppController::raiseRequested), opened(&e.c, &AppController::articleOpenRequested);

        // Nothing happens for an unknown article, one in another account or a malformed ID.
        QCOMPARE(script(service, {{"command", "open"}, {"article", "999999"}}).exit, 1);
        QCOMPARE(script(service, {{"command", "open"}, {"article", QString::number(id)}, {"account", QString::number(readLater)}}).exit, 1);
        QCOMPARE(script(service, {{"command", "open"}, {"article", "x"}}).exit, 2);
        QCOMPARE(script(service, {{"command", "open"}}).exit, 2);
        QCOMPARE(opened.size(), 0);
        QCOMPARE(raise.size(), 0);
        QCOMPARE(e.c.viewId(), other);
        QVERIFY(!e.store.article(id)->isRead);

        // An account filter that hides the article is lifted.
        e.c.setAccountFilter(readLater);
        const auto reply = script(service, {{"command", "open"}, {"article", QString::number(id)}, {"account", QString::number(e.local())}});
        QCOMPARE(reply.exit, 0);
        QCOMPARE(reply.result.value("item").toObject().value("id").toString(), QString::number(id));
        QCOMPARE(reply.result.value("window").toObject().value("pid").toInteger(), QCoreApplication::applicationPid());
        QCOMPARE(e.c.accountFilter(), 0);
        QCOMPARE(e.c.viewKind(), int(ViewKind::Feed));
        QCOMPARE(e.c.viewId(), feed);
        QVERIFY(e.store.article(id)->isRead);
        QCOMPARE(opened.size(), 1);
        QCOMPARE(opened.first().first().toLongLong(), id);
        QCOMPARE(raise.size(), 1);

        // A saved link opens in Read Later, which has no feed row of its own.
        const auto saved = e.store.saveReadLater(e.store.feeds(readLater).first().id, "https://example.test/saved", 1700000000);
        QVERIFY(saved > 0);
        QCOMPARE(script(service, {{"command", "open"}, {"article", QString::number(saved)}}).exit, 0);
        QCOMPARE(e.c.viewKind(), int(ViewKind::ReadLater));
        QCOMPARE(opened.size(), 2);
        QCOMPARE(opened.last().first().toLongLong(), saved);
    }
    // A view mode that would not list the article gives way for this window only; one that lists it stays.
    void scriptOpenKeepsTheSavedViewMode() {
        Env e;
        QNetworkAccessManager nam;
        ScriptService service(e.c, e.store, e.engine, &nam);
        service.setHasWindow(true);
        const auto feed = e.addFeedWithArticles("https://example.test/feed", 3);
        const qint64 unread = article(e.store, feed, 0), starred = article(e.store, feed, 1), read = article(e.store, feed, 2);
        e.c.setStarred(starred, true);
        e.c.setRead(read, true);
        const auto open = [&](qint64 id) { return script(service, {{"command", "open"}, {"article", QString::number(id)}}).exit; };

        e.c.setViewMode(int(ViewFilter::Starred));
        QCOMPARE(open(starred), 0);
        QCOMPARE(e.c.viewMode(), int(ViewFilter::Starred));
        QCOMPARE(open(unread), 0);
        QCOMPARE(e.c.viewMode(), int(ViewFilter::Unread));
        QCOMPARE(e.settings.viewMode(), int(ViewFilter::Starred));   // the saved mode is the user's own

        e.c.setViewMode(int(ViewFilter::Unread));
        QCOMPARE(open(read), 0);
        QCOMPARE(e.c.viewMode(), int(ViewFilter::All));
        QCOMPARE(e.settings.viewMode(), int(ViewFilter::Unread));
        QCOMPARE(e.c.viewId(), feed);
    }
    void scriptOpenWithoutAWindowAsksAgain() {
        Env e;
        QNetworkAccessManager nam;
        ScriptService service(e.c, e.store, e.engine, &nam);   // a command-line process: no window to show it in
        const auto feed = e.addFeedWithArticles("https://example.test/feed", 1);
        const qint64 id = article(e.store, feed, 0);
        QSignalSpy raise(&e.c, &AppController::raiseRequested), opened(&e.c, &AppController::articleOpenRequested);
        const auto reply = script(service, {{"command", "open"}, {"article", QString::number(id)}});
        QCOMPARE(reply.exit, 1);
        QVERIFY(reply.retry);
        QCOMPARE(opened.size(), 0);
        QCOMPARE(raise.size(), 0);
        QVERIFY(!e.store.article(id)->isRead);
    }
    void scriptOfflineWritesQueueOnceAndUpdateTheWindow() {
        Env e;
        QNetworkAccessManager nam;
        ScriptService service(e.c, e.store, e.engine, &nam);
        const auto fx = addRemoteAccounts(e.store);
        const auto id = article(e.store, fx.feedA, 0);
        e.c.selectView(int(ViewKind::Feed), fx.feedA);
        QSignalSpy raise(&e.c, &AppController::raiseRequested), view(&e.c, &AppController::viewChanged);
        QVERIFY(!e.c.articleDetails(id)["isStarred"].toBool());
        QCOMPARE(script(service, {{"command", "star"}, {"ids", idList({id})}}).exit, 0);
        QVERIFY(e.c.articleDetails(id)["isStarred"].toBool());
        QCOMPARE(e.store.pendingActions(fx.accA).size(), 1);
        // The server is unreachable: the queued star stays, once, through a failed sync and a repeat.
        e.engine.setSourceFactory([](const AccountRecord& acc, QObject* parent) -> Source* {
            if (acc.kind != "freshrss") return nullptr;
            auto* src = new FakeSource(parent);
            src->failActions = {"star"};
            src->failureMessage = "network: offline";
            return src;
        });
        const auto reply = script(service, {{"command", "sync"}, {"account", QString::number(fx.accA)}});
        QCOMPARE(reply.exit, 1);
        QCOMPARE(reply.result.value("pending").toInt(), 1);
        QCOMPARE(reply.result.value("accounts").toArray().first().toObject().value("ok").toBool(), false);
        QCOMPARE(script(service, {{"command", "star"}, {"ids", idList({id})}}).result.value("changed").toInt(), 0);
        const auto pending = e.store.pendingActions(fx.accA);
        QCOMPARE(pending.size(), 1);
        QCOMPARE(pending.first().action, "star");
        QCOMPARE(pending.first().articleId, id);
        QCOMPARE(raise.size(), 0);
        QCOMPARE(view.size(), 0);   // the open feed stays selected
        QCOMPARE(e.c.viewId(), fx.feedA);
    }
    void scriptSaveKeepsTheLinkWhenExtractionFails() {
        FakeEnv e;
        QNetworkAccessManager nam;
        ScriptService service(e.c, e.store, e.engine, &nam);
        QSignalSpy raise(&e.c, &AppController::raiseRequested), toast(&e.c, &AppController::toast);
        e.extractor.result.ok = false;
        e.extractor.result.error = "HTTP 500";
        auto reply = script(service, {{"command", "save"}, {"url", "https://example.test/post"}});
        QCOMPARE(reply.exit, 0);
        auto item = reply.result.value("item").toObject();
        const auto id = item.value("id").toString().toLongLong();
        QVERIFY(id > 0);
        QCOMPARE(item.value("extracted").toBool(), false);
        QVERIFY(reply.warnings.join(' ').contains("HTTP 500"));
        QCOMPARE(e.store.article(id)->url, "https://example.test/post");
        QVERIFY(e.store.article(id)->readerHtml.isEmpty());

        e.extractor.result = {true, "Real title", "Ann", "<p>Body</p>", {}};
        reply = script(service, {{"command", "save"}, {"url", "https://example.test/post"}});
        QCOMPARE(reply.exit, 0);
        QCOMPARE(reply.result.value("item").toObject().value("id").toString().toLongLong(), id);
        QCOMPARE(reply.result.value("item").toObject().value("extracted").toBool(), true);
        QVERIFY(reply.warnings.isEmpty());
        QCOMPARE(e.store.article(id)->title, "Real title");

        e.extractor.result = {false, {}, {}, {}, "timed out"};
        reply = script(service, {{"command", "save"}, {"url", "https://example.test/post"}});
        QCOMPARE(reply.exit, 0);
        QCOMPARE(reply.result.value("item").toObject().value("extracted").toBool(), true);   // the earlier copy stays
        QVERIFY(reply.warnings.join(' ').contains("timed out"));
        QCOMPARE(e.store.article(id)->readerHtml, "<p>Body</p>");
        QCOMPARE(script(service, {{"command", "save"}, {"url", "mailto:me@example.test"}}).exit, 1);
        QCOMPARE(raise.size(), 0);
        QCOMPARE(toast.size(), 0);
    }
    void scriptFullArticleRetrievalKeepsStoredContentOnFailure() {
        FakeEnv e;
        QNetworkAccessManager nam;
        ScriptService service(e.c, e.store, e.engine, &nam);
        const auto feed = e.addFeedWithArticles("https://example.test/feed", 2);
        const auto id = article(e.store, feed, 0);
        e.extractor.result.ok = false;
        e.extractor.result.error = "HTTP 404";
        auto reply = script(service, {{"command", "extract"}, {"article", QString::number(id)}});
        QCOMPARE(reply.exit, 1);
        QVERIFY(reply.error.contains("HTTP 404"));
        QVERIFY(e.store.article(id)->readerHtml.isEmpty());
        QCOMPARE(e.store.article(id)->contentHtml, "<p>content 0</p>");
        e.extractor.result = {true, "T", {}, "<p>Full text</p>", {}};
        QCOMPARE(script(service, {{"command", "extract"}, {"article", QString::number(id)}}).exit, 0);
        QCOMPARE(e.store.article(id)->readerHtml, "<p>Full text</p>");
        const int calls = e.extractor.calls;
        e.extractor.result = {false, {}, {}, {}, "HTTP 500"};
        QCOMPARE(script(service, {{"command", "extract"}, {"article", QString::number(id)}}).exit, 0);   // already stored
        QCOMPARE(e.extractor.calls, calls);
        QCOMPARE(script(service, {{"command", "extract"}, {"article", "999999"}}).exit, 1);
        QCOMPARE(script(service, {{"command", "extract"}, {"article", "-1"}}).exit, 2);
        // A Read Later link takes the page's title and text when extracted later.
        const auto rl = e.store.feeds(e.store.accountByKind("readlater")->id).first().id;
        const auto saved = e.store.saveReadLater(rl, "https://example.test/later", 1);
        e.extractor.result = {true, "Later", "Bo", "<p>Later text</p>", {}};
        QCOMPARE(script(service, {{"command", "extract"}, {"article", QString::number(saved)}}).exit, 0);
        QCOMPARE(e.store.article(saved)->title, "Later");
        QCOMPARE(e.store.article(saved)->bodyText, "Later text");
    }
    void scriptSubscribeCannotDuplicateLocalFeeds() {
        Env e;
        QNetworkAccessManager nam;
        e.engine.setProviders(appProviders(e.store, nam));
        ScriptService service(e.c, e.store, e.engine, &nam);
        FakeHttpServer site;
        const QByteArray rss = "<rss><channel><title>Site</title><item><guid>1</guid><title>First</title></item></channel></rss>";
        site.routeStatic("/feed", 200, rss);
        site.routeStatic("/other", 200, rss);
        site.routeStatic("/page", 200, "<html><head><link rel=alternate type=application/rss+xml href=/feed></head></html>");
        QSignalSpy subscribed(&e.c, &AppController::feedSubscribed), failed(&e.c, &AppController::feedSubscriptionFailed);
        // A retry after a timeout arrives while the first request is still running.
        std::optional<ScriptReply> first, second;
        service.run({{"command", "subscribe"}, {"url", site.baseUrl() + "/feed"}}, [&](const ScriptReply& r) { first = r; });
        service.run({{"command", "subscribe"}, {"url", site.baseUrl() + "/feed"}}, [&](const ScriptReply& r) { second = r; });
        QTRY_VERIFY(first && second);
        QCOMPARE(first->exit + second->exit, 1);
        const auto& won = first->exit == 0 ? *first : *second;
        const auto& lost = first->exit == 0 ? *second : *first;
        QVERIFY2(lost.error.contains("Already subscribed"), qPrintable(lost.error));
        const auto feeds = e.store.feeds(e.local());
        QCOMPARE(feeds.size(), 1);
        QCOMPARE(won.result.value("item").toObject().value("id").toString().toLongLong(), feeds.first().id);
        QCOMPARE(won.result.value("item").toObject().value("accountId").toString().toLongLong(), e.local());
        QCOMPARE(feeds.first().title, "Site");
        // A client that gives up before the feed is saved leaves nothing behind.
        std::optional<ScriptReply> cancelled;
        auto cancel = service.run({{"command", "subscribe"}, {"url", site.baseUrl() + "/other"}},
                                  [&](const ScriptReply& r) { cancelled = r; });
        cancel();
        QTRY_VERIFY(cancelled.has_value());
        QCOMPARE(cancelled->exit, 1);
        QTest::qWait(300);
        QCOMPARE(e.store.feeds(e.local()).size(), 1);
        QTRY_VERIFY(service.isIdle());
        // A website is not a feed. The caller discovers its feeds first.
        auto reply = script(service, {{"command", "subscribe"}, {"url", site.baseUrl() + "/page"}});
        QCOMPARE(reply.exit, 1);
        QVERIFY2(reply.error.contains("discover"), qPrintable(reply.error));
        reply = script(service, {{"command", "subscribe"}, {"url", site.baseUrl() + "/other"}, {"title", "Mine"}});
        QCOMPARE(reply.exit, 0);
        QCOMPARE(e.store.feed(reply.result.value("item").toObject().value("id").toString().toLongLong())->title, "Mine");
        QCOMPARE(script(service, {{"command", "subscribe"}, {"url", site.baseUrl() + "/feed"}, {"account", "999"}}).exit, 1);
        QCOMPARE(script(service, {{"command", "subscribe"}, {"url", site.baseUrl() + "/feed"},
                                  {"account", QString::number(e.store.accountByKind("readlater")->id)}}).exit, 1);
        QCOMPARE(subscribed.size(), 0);   // the Add Feed dialog never hears about these
        QCOMPARE(failed.size(), 0);
    }
    void scriptSubscribeCannotDuplicateRemoteFeeds() {
        Env e;
        FakeHttpServer site;
        site.routeStatic("/feed", 200, "<rss><channel><title>Site</title><item><guid>42</guid><title>First</title></item></channel></rss>");
        FakeGReaderServer server;
        QNetworkAccessManager nam;
        e.engine.setProviders(appProviders(e.store, nam));
        ScriptService service(e.c, e.store, e.engine, &nam);
        AccountRecord a; a.kind = "freshrss"; a.name = "One"; a.authToken = server.validToken; a.endpoint = server.baseUrl();
        const auto account = rill::AccountFixture::insert(e.store, a);
        const QJsonObject request{{"command", "subscribe"}, {"url", site.baseUrl() + "/feed"}, {"account", QString::number(account)}};
        std::optional<ScriptReply> first, second;
        service.run(request, [&](const ScriptReply& r) { first = r; });
        service.run(request, [&](const ScriptReply& r) { second = r; });
        QTRY_VERIFY_WITH_TIMEOUT(first && second, 15000);
        // Either request can finish discovering the feed first.
        const auto& won = first->exit == 0 ? *first : *second;
        const auto& lost = first->exit == 0 ? *second : *first;
        QCOMPARE(won.exit, 0);
        QCOMPARE(lost.exit, 1);
        QVERIFY2(lost.error.contains("Already subscribed"), qPrintable(lost.error));
        QTRY_VERIFY(!e.engine.isSyncing());
        QCOMPARE(server.subscriptionWrites, 1);
        QCOMPARE(e.store.feeds(account).size(), 1);
        QCOMPARE(won.result.value("item").toObject().value("id").toString().toLongLong(), e.store.feeds(account).first().id);
        QCOMPARE(script(service, request).exit, 1);
        QCOMPARE(server.subscriptionWrites, 1);
        // FreshRSS keeps the address a feed redirects to. The answer still names the feed it saved.
        site.routeStatic("/moved", 301, {}, {{"Location", site.baseUrl() + "/target"}});
        site.routeStatic("/target", 200, "<rss><channel><title>Moved</title><item><guid>7</guid><title>Here</title></item></channel></rss>");
        server.subscribeStoresUrl = site.baseUrl() + "/target";
        const auto moved = script(service, {{"command", "subscribe"}, {"url", site.baseUrl() + "/moved"}, {"account", QString::number(account)}});
        QCOMPARE(moved.exit, 0);
        const auto movedId = moved.result.value("item").toObject().value("id");
        QVERIFY2(movedId.isString(), qPrintable(QJsonDocument(moved.result).toJson()));
        QCOMPARE(e.store.feed(movedId.toString().toLongLong())->url, site.baseUrl() + "/target");
        QTRY_VERIFY(!e.engine.isSyncing());
        server.subscribeStoresUrl.clear();
        QCOMPARE(script(service, {{"command", "unsubscribe"}, {"feed", movedId.toString()}, {"yes", true}}).exit, 0);
        QTRY_VERIFY(!e.engine.isSyncing());
        // Unsubscribing a remote feed goes through the server.
        const auto feed = e.store.feeds(account).first().id;
        QCOMPARE(script(service, {{"command", "unsubscribe"}, {"feed", QString::number(feed)}}).exit, 2);
        const auto reply = script(service, {{"command", "unsubscribe"}, {"feed", QString::number(feed)}, {"yes", true}});
        QCOMPARE(reply.exit, 0);
        QTRY_VERIFY(!e.engine.isSyncing());
        QVERIFY(server.subscriptions.isEmpty());
        QVERIFY(!e.store.feed(feed));
    }
    void scriptSyncReportsAnAtomicImport() {
        // Miniflux publishes its sync as one import, which ends without the usual account finish path.
        Env e;
        FakeMinifluxServer server;
        QNetworkAccessManager nam;
        auto keys = std::make_shared<FakeKeyring>();
        e.c.setMinifluxKeyring(keys);
        e.engine.setProviders(appProviders(e.store, nam, keys));
        ScriptService service(e.c, e.store, e.engine, &nam);
        QSignalSpy setup(&e.c, &AppController::minifluxSetupFinished);
        e.c.setupMiniflux(0, "Work", server.endpoint(), server.key, false);
        QTRY_COMPARE(setup.size(), 1);
        QTRY_VERIFY(!e.engine.isSyncing());
        const auto account = e.store.accountByKind("miniflux");
        QVERIFY(account && account->lastSyncAt);
        for (int i = 0; i < 2; ++i) {
            const auto reply = script(service, {{"command", "sync"}, {"account", QString::number(account->id)}});
            QCOMPARE(reply.exit, 0);
            QCOMPARE(reply.result.value("accounts").toArray(),
                     (QJsonArray{QJsonObject{{"id", QString::number(account->id)}, {"ok", true}}}));
        }
        // The next job's outcome is its own: a failing account after the import reports the failure.
        AccountRecord broken; broken.kind = "freshrss"; broken.name = "Down"; broken.endpoint = "http://127.0.0.1:1";
        broken.authToken = "x";
        const auto down = rill::AccountFixture::insert(e.store, broken);
        const auto reply = script(service, {{"command", "sync"}});
        QCOMPARE(reply.exit, 1);
        const auto accounts = reply.result.value("accounts").toArray();
        QCOMPARE(accounts.size(), 2);
        for (const auto& row : accounts) {
            const auto object = row.toObject();
            QCOMPARE(object.value("ok").toBool(), object.value("id").toString() != QString::number(down));
        }
    }
    void scriptRequestForAnotherLibraryIsRefused() {
        // A request reaches whichever primary its socket names. It runs only where its library is open.
        QTemporaryDir dir;
        Env e(dir.path() + "/feeds.db");
        QNetworkAccessManager nam;
        ScriptService service(e.c, e.store, e.engine, &nam);
        SingleInstance instance(dir.path() + "/rill.sock");
        QCOMPARE(instance.tryListen(), SingleInstance::Primary);
        service.serve(instance);
        const auto feed = e.addFeedWithArticles("https://example.test/feed", 1);
        const auto id = QString::number(article(e.store, feed, 0));
        const auto send = [&](const QString& library) -> QJsonObject {
            SingleInstance::Response response;
            std::unique_ptr<QThread> client(QThread::create([&] {
                response = SingleInstance::request(dir.path() + "/rill.sock",
                                                   {{"command", "star"}, {"ids", QJsonArray{id}}, {"library", library}}, 5000);
            }));
            client->start();
            if (!QTest::qWaitFor([&] { return client->isFinished(); }, 10000)) return {};
            return response.body;
        };
        const auto refused = send(SingleInstance::libraryIdentity(dir.path() + "/other.db"));
        QCOMPARE(refused.value("exit").toInt(), 1);
        QVERIFY(refused.value("error").toString().contains("another library"));
        QVERIFY(!e.store.article(id.toLongLong())->isStarred);
        QCOMPARE(send(SingleInstance::libraryIdentity(dir.path() + "/./feeds.db")).value("exit").toInt(), 0);
        QVERIFY(e.store.article(id.toLongLong())->isStarred);
    }
    void scriptSubscribeReportsTheServersNotice() {
        // A server can subscribe but do something differently, such as keep its own title. The command
        // succeeds and says so on standard error, as the window's toast does.
        Env e;
        FakeHttpServer site;
        site.routeStatic("/feed", 200, "<rss><channel><title>Site</title><item><guid>1</guid><title>First</title></item></channel></rss>");
        QNetworkAccessManager nam;
        AccountRecord a; a.kind = "freshrss"; a.name = "Remote";
        const auto account = rill::AccountFixture::insert(e.store, a);
        e.engine.setSourceFactory([](const AccountRecord& acc, QObject* parent) -> Source* {
            if (acc.kind != "freshrss") return nullptr;
            auto* src = new FakeSource(parent);
            src->caps.subscriptionChanges = {SubscriptionChange::Kind::Subscribe};
            src->onChange = [](const SubscriptionChange&, Callback<Unit> done) {
                done(Result<Unit>::success({}, "The server kept its own title."));
            };
            return src;
        });
        ScriptService service(e.c, e.store, e.engine, &nam);
        const auto reply = script(service, {{"command", "subscribe"}, {"url", site.baseUrl() + "/feed"},
                                            {"account", QString::number(account)}, {"title", "Mine"}});
        QCOMPARE(reply.exit, 0);
        QCOMPARE(reply.warnings, QStringList{"The server kept its own title."});
        QTRY_VERIFY(!e.engine.isSyncing());
    }
    void scriptUnsubscribeNeedsConfirmation() {
        Env e;
        QNetworkAccessManager nam;
        ScriptService service(e.c, e.store, e.engine, &nam);
        const auto feed = e.addFeedWithArticles("https://example.test/feed", 3);
        e.store.setStarred(article(e.store, feed, 0), true);
        QCOMPARE(script(service, {{"command", "unsubscribe"}, {"feed", QString::number(feed)}}).exit, 2);
        QCOMPARE(script(service, {{"command", "unsubscribe"}, {"feed", QString::number(feed)}, {"yes", false}}).exit, 2);
        QVERIFY(e.store.feed(feed));
        const auto reply = script(service, {{"command", "unsubscribe"}, {"feed", QString::number(feed)}, {"yes", true}});
        QCOMPARE(reply.exit, 0);
        const auto item = reply.result.value("item").toObject();
        QCOMPARE(item.value("id").toString().toLongLong(), feed);
        QCOMPARE(item.value("articles").toInt(), 3);
        QCOMPARE(item.value("starred").toInt(), 1);
        QVERIFY(!e.store.feed(feed));
        QCOMPARE(script(service, {{"command", "unsubscribe"}, {"feed", QString::number(feed)}, {"yes", true}}).exit, 1);
        const auto rl = e.store.feeds(e.store.accountByKind("readlater")->id).first().id;
        QCOMPARE(script(service, {{"command", "unsubscribe"}, {"feed", QString::number(rl)}, {"yes", true}}).exit, 1);
        QVERIFY(e.store.feed(rl));
    }
    void scriptImportReportsCountsWithoutFetching() {
        Env e;
        QNetworkAccessManager nam;
        ScriptService service(e.c, e.store, e.engine, &nam);
        QSignalSpy sync(&e.engine, &SyncEngine::syncingChanged), raise(&e.c, &AppController::raiseRequested);
        const QString path = QStringLiteral(RILL_FIXTURES_DIR "/opml/nested.opml");
        auto reply = script(service, {{"command", "import"}, {"path", path}});
        QCOMPARE(reply.exit, 0);
        QCOMPARE(reply.result, (QJsonObject{{"imported", 3}, {"folders", 3}, {"skipped", 0}}));
        reply = script(service, {{"command", "import"}, {"path", path}});
        QCOMPARE(reply.result.value("skipped").toInt(), 3);
        QCOMPARE(script(service, {{"command", "import"}, {"path", "/nonexistent.opml"}}).exit, 1);
        QCOMPARE(script(service, {{"command", "import"}, {"path", "relative.opml"}}).exit, 2);
        QCOMPARE(sync.size(), 0);
        QCOMPARE(raise.size(), 0);
        QCOMPARE(script(service, {{"command", "bogus"}}).exit, 2);
    }
    void scriptRefreshWaitsForTheFetch() {
        Env e;
        QNetworkAccessManager nam;
        e.engine.setProviders(appProviders(e.store, nam));
        ScriptService service(e.c, e.store, e.engine, &nam);
        FakeHttpServer site;
        site.routeStatic("/ok", 200, "<rss><channel><title>Ok</title><item><guid>n1</guid><title>New</title></item></channel></rss>");
        site.routeStatic("/bad", 500, "down");
        FeedRecord f; f.accountId = e.local(); f.url = site.baseUrl() + "/ok"; f.title = "Ok";
        const auto ok = e.store.upsertFeed(f);
        f.url = site.baseUrl() + "/bad"; f.title = "Bad";
        const auto bad = e.store.upsertFeed(f);
        auto reply = script(service, {{"command", "refresh"}});
        QCOMPARE(reply.exit, 0);
        QCOMPARE(reply.result.value("accounts").toArray(),
                 (QJsonArray{QJsonObject{{"id", QString::number(e.local())}, {"ok", true}}}));
        QCOMPARE(e.store.articles(ViewSelector{ViewKind::Feed, ok}).size(), 1);
        QVERIFY(!e.engine.isSyncing());
        reply = script(service, {{"command", "refresh"}, {"feed", QString::number(bad)}});
        QCOMPARE(reply.exit, 1);
        QVERIFY2(reply.error.contains(QString::number(bad)), qPrintable(reply.error));
        QCOMPARE(script(service, {{"command", "refresh"}, {"feed", QString::number(ok)}}).exit, 0);
        QCOMPARE(script(service, {{"command", "refresh"}, {"account", QString::number(e.local())}}).exit, 0);
        QCOMPARE(script(service, {{"command", "refresh"}, {"account", "999"}}).exit, 1);
        QCOMPARE(script(service, {{"command", "refresh"}, {"account", "1"}, {"feed", "1"}}).exit, 2);
        // The answer follows this request's own job, not a slower one queued after it.
        site.route("/endless", [](const FakeHttpServer::Request&) {
            FakeHttpServer::Response r; r.body = "<rss><channel>"; r.streamIntervalMs = 50; return r;
        });
        f.url = site.baseUrl() + "/endless"; f.title = "Endless";
        const auto endless = e.store.upsertFeed(f);
        std::optional<ScriptReply> own;
        service.run({{"command", "refresh"}, {"feed", QString::number(ok)}}, [&](const ScriptReply& r) { own = r; });
        e.engine.refreshFeed(endless);
        QTRY_VERIFY_WITH_TIMEOUT(own.has_value(), 5000);
        QCOMPARE(own->exit, 0);
        QVERIFY(e.engine.isSyncing());   // the endless feed is still being read
        // Without remote accounts there is nothing to sync, and Local cannot be synced.
        reply = script(service, {{"command", "sync"}});
        QCOMPARE(reply.exit, 0);
        QCOMPARE(reply.result, (QJsonObject{{"accounts", QJsonArray{}}, {"pending", 0}}));
        QCOMPARE(script(service, {{"command", "sync"}, {"account", QString::number(e.local())}}).exit, 1);
    }
    void removeAccountRefusesBuiltIns() {
        Env e;
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 id = rill::AccountFixture::insert(e.store, a);
        QVERIFY(!e.c.removeAccount(e.local()));
        QVERIFY(!e.c.removeAccount(e.store.accountByKind("readlater")->id));
        QVERIFY(e.c.removeAccount(id));
        QVERIFY(!e.store.account(id).has_value());
    }
    void authErrorFromSyncRaisesBanner() {
        Env e;
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 id = rill::AccountFixture::insert(e.store, a);
        e.engine.setSourceFactory([](const AccountRecord& acc, QObject* parent) -> Source* {
            if (acc.kind != "freshrss") return nullptr;
            auto* src = new FakeSource(parent);
            src->itemsError = "auth: token expired";
            return src;
        });
        QSignalSpy auth(&e.c, &AppController::authRequired);
        QSignalSpy done(&e.engine, &SyncEngine::finished);
        e.engine.refreshAll(true);
        QTRY_VERIFY(done.count() == 1);
        QCOMPARE(auth.count(), 1);
        QCOMPARE(auth[0][0].toLongLong(), id);
        QCOMPARE(auth[0][1].toString(), "FR");
        QVERIFY(e.c.accountDetails(id).value("needsLogin").toBool());
    }
};
QTEST_GUILESS_MAIN(tst_appcontroller)
#include "tst_appcontroller.moc"
