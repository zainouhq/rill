#include <QtTest>
#include <QTemporaryDir>
#include <QTimer>
#include <algorithm>
#include "AppController.h"
#include "Settings.h"
#include "reader/ReaderExtractor.h"
#include "sources/Source.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"
#include "../core/FakeGReaderServer.h"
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
    void extract(const QUrl&, std::function<void(ExtractResult)> done) override {
        ++calls;
        QTimer::singleShot(0, [done, r = result] { done(r); });
    }
};
}

class tst_appcontroller : public QObject {
    Q_OBJECT
    struct Env {
        QTemporaryDir dir;
        Store store;
        bool opened = store.open(":memory:");           // members initialise in order: the store is open before the models exist
        SyncEngine engine{store};
        Settings settings{dir.path() + "/rill.conf"};
        ThemeProvider theme{dir.path()};
        AppController c{store, engine, settings, theme, nullptr};
        Env() { Q_ASSERT(opened); theme.setFontResolver([](const QString&) { return "T"; }); c.ensureDefaultAccounts(); }
        qint64 local() { return store.accountByKind("local")->id; }
        qint64 addFeedWithArticles(const QString& url, int n) {
            c.addFeed(url, url);
            const auto feeds = store.feeds(local());
            const qint64 feedId = feeds.last().id;
            QList<ParsedItem> items;
            for (int i = 0; i < n; ++i) { ParsedItem it; it.guid = url + QString::number(i); it.title = "T" + QString::number(i);
                it.contentHtml = "<p>content " + QString::number(i) + "</p>"; it.publishedAt = QDateTime({2025, 9, 1 + i}, {0, 0}, QTimeZone::UTC); items << it; }
            store.upsertArticles(feedId, items, 1);
            return feedId;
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
            c.addFeed(url, url);
            const auto feeds = store.feeds(local());
            const qint64 feedId = feeds.last().id;
            QList<ParsedItem> items;
            for (int i = 0; i < n; ++i) { ParsedItem it; it.guid = url + QString::number(i); it.title = "T" + QString::number(i);
                it.url = url + "/" + QString::number(i);      // requestReader() needs a non-empty article url to invoke the extractor
                it.contentHtml = "<p>content " + QString::number(i) + "</p>"; items << it; }
            store.upsertArticles(feedId, items, 1);
            return feedId;
        }
    };
private slots:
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
    void exportsOpml() {
        Env e;
        e.c.importOpml(QStringLiteral(RILL_FIXTURES_DIR "/opml/nested.opml"));
        const QString out = e.dir.path() + "/export.opml";
        QCOMPARE(e.c.exportOpml(out), "Exported 3 feeds");
        QFile f(out); QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray xml = f.readAll();
        QVERIFY(xml.contains("https://nested.example/feed"));
        QVERIFY(xml.contains("Tech / Deep"));
        QVERIFY(e.c.exportOpml("/proc/nope/x.opml").startsWith("Error:"));
    }
    void addRenameRemoveFeed() {
        Env e;
        QVERIFY(e.c.addFeed("https://x/feed"));
        QVERIFY(!e.c.addFeed("https://x/feed"));
        const qint64 id = e.store.feeds(e.local())[0].id;
        QCOMPARE(e.c.feedDetails(id).value("title").toString(), QString());
        QVERIFY(e.c.renameFeed(id, "Renamed"));
        QCOMPARE(e.c.feedDetails(id).value("title").toString(), "Renamed");
        e.c.setFeedAlwaysReaderView(id, true);
        QVERIFY(e.c.feedDetails(id).value("alwaysReaderView").toBool());
        QVERIFY(e.c.removeFeed(id));
        QVERIFY(e.store.feeds(e.local()).isEmpty());
        QVERIFY(!e.c.removeFeed(id));
    }
    void readStarQueueOnlyForRemoteAccounts() {
        Env e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 1);
        const qint64 id = e.store.articles({ViewKind::Feed, feed})[0].id;
        e.c.setRead(id, true); e.c.setStarred(id, true);
        QVERIFY(e.store.article(id)->isRead); QVERIFY(e.store.article(id)->isStarred);
        QCOMPARE(e.store.pendingActionCount(), 0);
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = e.store.addAccount(fr);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR"; const qint64 frFeed = e.store.upsertFeed(f);
        ParsedItem it; it.guid = "g"; it.title = "g"; e.store.upsertArticles(frFeed, {it}, 1);
        const qint64 remote = e.store.articles({ViewKind::Feed, frFeed})[0].id;
        e.c.setRead(remote, true); e.c.setStarred(remote, true);
        QCOMPARE(e.store.pendingActionCount(), 2);
        QCOMPARE(e.c.pendingCount(), 2);
    }
    void markAllReadCountsAndQueues() {
        Env e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 3);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), feed), 3);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), feed), 3);
        QCOMPARE(e.c.unreadCountInView(int(ViewKind::Feed), feed), 0);
        QCOMPARE(e.store.pendingActionCount(), 0);                 // local: no queue
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = e.store.addAccount(fr);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR"; const qint64 frFeed = e.store.upsertFeed(f);
        ParsedItem it; it.guid = "g"; it.title = "g"; e.store.upsertArticles(frFeed, {it}, 1);
        QCOMPARE(e.c.markAllRead(int(ViewKind::Feed), frFeed), 1);
        const auto pending = e.store.pendingActions(acc);
        QCOMPARE(pending.size(), 1);
        QCOMPARE(pending[0].action, "mark_all_read");
        QVERIFY(pending[0].scope.startsWith("feed:" + QString::number(frFeed) + "|"));
    }
    void markAllReadStarredQueuesPerArticle() {
        Env e;
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = e.store.addAccount(fr);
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
        e.store.pendingActions(acc);           // drain nothing; star actions are allowed to queue too
        QCOMPARE(e.c.markAllRead(int(ViewKind::Starred), 0), 2);
        const auto pending = e.store.pendingActions(acc);
        const int readActions = std::count_if(pending.begin(), pending.end(), [](const PendingAction& p) { return p.action == "read"; });
        const int markAllReadActions = std::count_if(pending.begin(), pending.end(), [](const PendingAction& p) { return p.action == "mark_all_read"; });
        QCOMPARE(readActions, 2);
        QCOMPARE(markAllReadActions, 0);
        QVERIFY(!e.store.article(unstarred)->isRead);
        QVERIFY(e.store.article(starredA)->isRead);
        QVERIFY(e.store.article(starredB)->isRead);
    }
    void accountFilterScopesModels() {
        Env e;
        e.addFeedWithArticles("https://x/feed", 2);
        AccountRecord fr; fr.kind = "freshrss"; fr.name = "FR"; const qint64 acc = e.store.addAccount(fr);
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
        e.store.setReaderHtml(id, "<p>clean</p>");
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
    void requestReaderWithoutExtractorFails() {
        Env e;
        const qint64 feed = e.addFeedWithArticles("https://x/feed", 1);
        const qint64 id = e.store.articles({ViewKind::Feed, feed})[0].id;
        QSignalSpy failed(&e.c, &AppController::readerFailed);
        e.c.requestReader(id);
        QTRY_COMPARE(failed.count(), 1);
        QCOMPARE(failed[0][0].toLongLong(), id);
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
    void addReadLaterRejectsFileScheme() {
        FakeEnv e;
        QSignalSpy toast(&e.c, &AppController::toast);
        e.c.addReadLater("file:///etc/passwd");
        QCOMPARE(toast.count(), 1);
        QCOMPARE(toast[0][0].toString(), "Not a valid URL");
        QCOMPARE(e.extractor.calls, 0);
        const auto rl = e.store.accountByKind("readlater");
        QVERIFY(e.store.articles({ViewKind::Feed, e.store.feeds(rl->id)[0].id}).isEmpty());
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
        e.c.addFreshRssAccount("Bad", srv.baseUrl(), "me@example.com", "wrong");
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);
        QVERIFY(failed[0][0].toString().contains("auth"));
        QCOMPARE(e.store.accounts().size(), 3);                            // local, readlater, one freshrss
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
    void removeAccountRefusesBuiltIns() {
        Env e;
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 id = e.store.addAccount(a);
        QVERIFY(!e.c.removeAccount(e.local()));
        QVERIFY(!e.c.removeAccount(e.store.accountByKind("readlater")->id));
        QVERIFY(e.c.removeAccount(id));
        QVERIFY(!e.store.account(id).has_value());
    }
    void authErrorFromSyncRaisesBanner() {
        Env e;
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 id = e.store.addAccount(a);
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
