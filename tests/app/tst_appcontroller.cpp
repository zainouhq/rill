#include <QtTest>
#include <QTemporaryDir>
#include "AppController.h"
#include "Settings.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"

using namespace rill;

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
};
QTEST_GUILESS_MAIN(tst_appcontroller)
#include "tst_appcontroller.moc"
