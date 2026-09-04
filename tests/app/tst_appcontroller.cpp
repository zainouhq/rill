#include <QtTest>
#include "AppController.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"

using namespace rill;

class tst_appcontroller : public QObject {
    Q_OBJECT
private slots:
    void ensuresDefaultAccountsOnce() {
        Store s; QVERIFY(s.open(":memory:"));
        SyncEngine e(s);
        AppController c(s, e);
        c.ensureDefaultAccounts();
        c.ensureDefaultAccounts();
        QCOMPARE(s.accounts().size(), 2);
        QVERIFY(s.accountByKind("local").has_value());
        const auto rl = s.accountByKind("readlater");
        QVERIFY(rl.has_value());
        QCOMPARE(s.feeds(rl->id).size(), 1);
        QCOMPARE(s.feeds(rl->id)[0].url, "rill:readlater");
    }
    void importsOpmlAndSkipsDuplicates() {
        Store s; QVERIFY(s.open(":memory:"));
        SyncEngine e(s);
        AppController c(s, e);
        c.ensureDefaultAccounts();
        const QString path = QStringLiteral(RILL_FIXTURES_DIR "/opml/nested.opml");
        QCOMPARE(c.importOpml(path), "Imported 3 feeds in 3 folders (0 skipped)");
        QCOMPARE(c.importOpml(path), "Imported 0 feeds in 3 folders (3 skipped)");
        const qint64 local = s.accountByKind("local")->id;
        QCOMPARE(s.feeds(local).size(), 3);
        QCOMPARE(s.folders(local).size(), 3);
        QVERIFY(c.importOpml("/nonexistent.opml").startsWith("Error:"));
    }
    void addFeedRejectsDuplicates() {
        Store s; QVERIFY(s.open(":memory:"));
        SyncEngine e(s);
        AppController c(s, e);
        c.ensureDefaultAccounts();
        QVERIFY(c.addFeed("https://x/feed", "X"));
        QVERIFY(!c.addFeed("https://x/feed"));
        QVERIFY(c.addFeed("https://y/feed"));                  // title defaults to the URL host
        const auto feeds = s.feeds(s.accountByKind("local")->id);
        QCOMPARE(feeds.size(), 2);
        QCOMPARE(feeds[0].title, "X");
        QCOMPARE(feeds[1].title, "y");
    }
    void readAndStarWriteStoreAndQueue() {
        Store s; QVERIFY(s.open(":memory:"));
        SyncEngine e(s);
        AppController c(s, e);
        c.ensureDefaultAccounts();
        c.addFeed("https://x/feed", "X");
        const auto feed = s.feeds(s.accountByKind("local")->id)[0];
        ParsedItem i; i.guid = "g"; i.title = "T"; i.contentHtml = "<p>c</p>";
        s.upsertArticles(feed.id, {i}, 1);
        const qint64 id = s.articles({ViewKind::All})[0].id;
        QSignalSpy pending(&c, &AppController::pendingCountChanged);
        c.setRead(id, true);
        c.setStarred(id, true);
        QVERIFY(s.article(id)->isRead);
        QVERIFY(s.article(id)->isStarred);
        QCOMPARE(s.pendingActionCount(), 2);
        QCOMPARE(c.pendingCount(), 2);
        QVERIFY(pending.count() >= 1);
        const auto d = c.articleDetails(id);
        QCOMPARE(d.value("title").toString(), "T");
        QCOMPARE(d.value("feedTitle").toString(), "X");
        QCOMPARE(d.value("isStarred").toBool(), true);
        QCOMPARE(d.value("contentHtml").toString(), "<p>c</p>");
        QVERIFY(c.articleDetails(9999).isEmpty());
    }
    void selectViewDrivesArticleModel() {
        Store s; QVERIFY(s.open(":memory:"));
        SyncEngine e(s);
        AppController c(s, e);
        c.ensureDefaultAccounts();
        c.addFeed("https://x/feed", "X");
        const auto feed = s.feeds(s.accountByKind("local")->id)[0];
        ParsedItem i; i.guid = "g"; i.title = "T";
        s.upsertArticles(feed.id, {i}, 1);
        c.selectView(int(ViewKind::Starred), 0);
        QCOMPARE(c.articles()->rowCount(), 0);
        c.selectView(int(ViewKind::Feed), feed.id);
        QCOMPARE(c.articles()->rowCount(), 1);
        QCOMPARE(c.sidebar()->rowCount(), 6);              // 4 smart + account header + feed
    }
};
QTEST_GUILESS_MAIN(tst_appcontroller)
#include "tst_appcontroller.moc"
