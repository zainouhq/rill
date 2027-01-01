#include "../AccountFixture.h"
#include <QtTest>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <thread>
#include <limits>
#include <QAbstractItemModelTester>
#include <QRegularExpression>
#include <QSqlQuery>
#include "store/Store.h"
#include "models/SidebarModel.h"
#include "models/ArticleListModel.h"
#include "models/AccountsModel.h"

using namespace rill;

class tst_models : public QObject {
    Q_OBJECT
    struct Fx { qint64 acc, folder, feedA, feedB; };
    static Fx seed(Store& s) {
        Fx f;
        AccountRecord a; a.kind = "local"; a.name = "Local"; f.acc = s.addAccount(a);
        AccountRecord rl; rl.kind = "readlater"; rl.name = "Read Later"; const qint64 rlAcc = s.addAccount(rl);
        FeedRecord rf; rf.accountId = rlAcc; rf.url = "rill:readlater"; rf.title = "Read Later"; s.upsertFeed(rf);
        FolderRecord fo; fo.accountId = f.acc; fo.title = "Tech"; f.folder = s.upsertFolder(fo);
        FeedRecord fa; fa.accountId = f.acc; fa.url = "https://a/feed"; fa.title = "Alpha"; fa.folderId = f.folder; f.feedA = s.upsertFeed(fa);
        FeedRecord fb; fb.accountId = f.acc; fb.url = "https://b/feed"; fb.title = "Beta"; f.feedB = s.upsertFeed(fb);
        auto item = [](const QString& g, const QString& t, int day) {
            ParsedItem i; i.guid = g; i.title = t; i.summary = t; i.contentHtml = "<p>" + t + "</p>";
            i.publishedAt = QDateTime({2025, 9, day}, {12, 0}, QTimeZone::UTC); return i;
        };
        s.upsertArticles(f.feedA, {item("a1", "Rust one", 1), item("a2", "Rust two", 2)}, 100);
        s.upsertArticles(f.feedB, {item("b1", "Gardening", 3)}, 100);
        return f;
    }
    static QVariant role(const QAbstractListModel& m, int row, const char* name) {
        const auto names = m.roleNames();
        for (auto it = names.cbegin(); it != names.cend(); ++it)
            if (it.value() == name) return m.data(m.index(row, 0), it.key());
        return {};
    }
private slots:
    void pageThroughLibrary() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        FeedRecord feed; feed.accountId = f.acc; feed.url = "https://bulk/feed";
        const auto id = s.upsertFeed(feed);
        QList<ParsedItem> items;
        for (int i = 0; i < 2501; ++i) {
            ParsedItem item; item.guid = QString::number(i);
            item.title = i ? "Story " + item.guid : "Story needle";
            item.contentHtml = "<p>Body</p>";
            item.publishedAt = QDateTime::fromSecsSinceEpoch(1700000000 + i / 37, QTimeZone::UTC);
            items << item;
        }
        QCOMPARE(s.upsertArticles(id, items, 100).inserted, 2501);
        const ViewSelector view{ViewKind::Feed, id};
        const auto expected = s.articles(view, -1);
        QCOMPARE(expected.size(), 2501);
        ArticleListModel model(s);
        model.setView(view);
        for (const auto& query : {QString(), QString("story"), QString("stories"), QString("stoty")}) {
            model.setSearchQuery(query);
            QCOMPARE(model.count(), 200);
            QVERIFY(!model.canFetchMore(model.index(0)));
            for (int page = 1; page <= 12; ++page) {
                QVERIFY(model.canFetchMore({}));
                model.fetchMore({});
                QCOMPARE(model.count(), std::min(2501, (page + 1) * 200));
            }
            QVERIFY(!model.canFetchMore({}));
            for (int i = 0; i < expected.size(); ++i) {
                QCOMPARE(model.articleIdAt(i), expected[i].id);
                QVERIFY(model.rows()[i].contentHtml.isEmpty());
            }
            QCOMPARE(model.rows().last().title, "Story needle");
        }

        model.setSearchQuery("");
        model.fetchMore({});
        const auto tail = model.articleIdAt(399);
        const auto firstHits = s.articlePage(view, "story");
        QVERIFY(firstHits.next);
        ParsedItem arrival; arrival.title = "Story arrival"; arrival.guid = "new";
        QCOMPARE(s.upsertArticles(id, {arrival}, 1900000000).inserted, 1);
        const auto moreHits = s.articlePage(view, "story", firstHits.next);
        QCOMPARE(moreHits.rows.first().id, expected[200].id);
        QCOMPARE(moreHits.rows.last().id, tail);
        QCOMPARE(model.rowForArticle(tail), 400);
        model.fetchMore({});
        QCOMPARE(model.articleIdAt(401), expected[400].id);
        model.setSearchQuery("story");
        connect(&model, &QAbstractItemModel::rowsInserted, &model, [&] {
            model.setSearchQuery("needle");
        }, Qt::SingleShotConnection);
        model.fetchMore({});
        QCOMPARE(model.searchQuery(), "needle");
        model.fetchMore({});
        QCOMPARE(model.count(), 1);
        QCOMPARE(model.articleIdAt(0), expected.last().id);
        QCOMPARE(s.unreadCount(view), 2502);
        model.setSearchQuery("");
        QCOMPARE(model.nextUnreadRow(199), 200);
        QCOMPARE(model.articleIdAt(200), expected[199].id);
    }

    void nextUnreadDoesNotLoadAnAlreadyReadSearch() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        QList<ParsedItem> items;
        for (int i = 0; i < 601; ++i) {
            ParsedItem item; item.guid = QString::number(i); item.title = "Story";
            items << item;
        }
        QCOMPARE(s.upsertArticles(f.feedA, items, 100).inserted, 601);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        QCOMPARE(s.markAllRead(view, 100).changed, 603);
        const auto hits = s.search(view, "story", -1);
        s.setRead(hits.first().id, false);
        ArticleListModel model(s);
        model.setView(view);
        model.setSearchQuery("story");
        QCOMPARE(model.nextUnreadRow(0), -1);
        QCOMPARE(model.count(), 200);
        QVERIFY(model.canFetchMore());
        s.setRead(hits.last().id, false);
        const int row = model.nextUnreadRow(0);
        QVERIFY(row >= 0);
        QCOMPARE(model.articleIdAt(row), hits.last().id);
        QVERIFY(model.count() <= 400);
    }

    void largeRefreshAndFailedContinuation() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        ArticleListModel model(s);
        model.setView({ViewKind::Feed, f.feedA});
        const auto old = model.articleIdAt(0);
        ArticleListModel reading(s);
        reading.setView({ViewKind::Feed, f.feedA});
        reading.setCurrentArticle(old);
        QList<ParsedItem> items;
        for (int i = 0; i < 1000; ++i) {
            ParsedItem item; item.guid = QString::number(i); item.title = "Rust";
            items << item;
        }
        QCOMPARE(s.upsertArticles(f.feedA, items, 1900000000).inserted, 1000);
        QCOMPARE(model.count(), 200);
        QVERIFY(model.canFetchMore());
        QCOMPARE(reading.count(), 202);
        QCOMPARE(reading.articleIdAt(200), old);
        for (int i = 0; i < 4; ++i) QCOMPARE(reading.fetchNewer(), 200);
        QCOMPARE(reading.fetchNewer(), 0);
        const auto expected = s.articles({ViewKind::Feed, f.feedA}, -1);
        QCOMPARE(reading.count(), expected.size());
        for (int i = 0; i < expected.size(); ++i) QCOMPARE(reading.articleIdAt(i), expected[i].id);
        model.setSearchQuery("rust");
        ArticleListModel restore(s);
        restore.setView({ViewKind::Feed, f.feedA});
        restore.setSearchQuery("rust");
        restore.setCurrentArticle(old);
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().filter("rill_").first()));
        QVERIFY(q.exec("ALTER TABLE articles_fts RENAME TO offline"));
        model.reload();
        QCOMPARE(model.count(), 200);
        QCOMPARE(model.articleIdAt(0), expected.first().id);
        model.fetchMore();
        QCOMPARE(model.count(), 200);
        QVERIFY(model.canFetchMore());
        ArticleListModel retry(s);
        retry.setView({ViewKind::Feed, f.feedA});
        retry.setSearchQuery("rust");
        QCOMPARE(retry.count(), 0);
        QVERIFY(retry.loadFailed());
        restore.setFilter(ViewFilter::Unread);
        QVERIFY(restore.loadFailed());
        QVERIFY(q.exec("ALTER TABLE offline RENAME TO articles_fts"));
        restore.reload();
        QVERIFY(restore.rowForArticle(old) >= 0);
        retry.setSearchQuery("rust");
        QCOMPARE(retry.count(), 200);
        QVERIFY(!retry.loadFailed());
        while (model.canFetchMore()) model.fetchMore();
        QCOMPARE(model.count(), 1002);
        QCOMPARE(model.articleIdAt(1000), old);
    }

    void refreshKeepsReadingPositionAcrossBackfillAndPruning() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        auto add = [&](int n, int ts, int step, const QString& prefix) {
            QList<ParsedItem> items;
            for (int i = 0; i < n; ++i) {
                ParsedItem item; item.guid = prefix + QString::number(i); item.title = "Story";
                item.publishedAt = QDateTime::fromSecsSinceEpoch(ts + i * step, QTimeZone::UTC);
                items << item;
            }
            return s.upsertArticles(f.feedB, items, 100).inserted;
        };
        QCOMPARE(add(601, 1700000000, 2, "seed"), 601);
        ArticleListModel model(s);
        model.setView({ViewKind::Feed, f.feedB});
        model.fetchMore();
        const auto selected = model.articleIdAt(20);
        model.setCurrentArticle(selected);
        QCOMPARE(add(500, 1700000999, 0, "backfill"), 500);
        QVERIFY(model.rowForArticle(selected) >= 0);
        const auto rows = s.articles({ViewKind::Feed, f.feedB}, -1);
        const auto oldest = rows.last().id;
        model.setSearchQuery("story");
        model.setCurrentArticle(oldest);
        model.setSearchQuery("");
        QVERIFY(model.rowForArticle(oldest) >= 0);
        s.setRead(rows[rows.size() - 2].id, true);
        QCOMPARE(s.prune(1, 1800000000), 1);
        QVERIFY(model.rowForArticle(oldest) >= 0);
    }

    void selectionSeparatedFromViewportByBackfill() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        QList<ParsedItem> items;
        for (int i = 0; i < 601; ++i) {
            ParsedItem a; a.guid = QString::number(i); a.title = "Story";
            a.publishedAt = QDateTime::fromSecsSinceEpoch(1800000000 + 2 * i, QTimeZone::UTC);
            items << a;
        }
        QCOMPARE(s.upsertArticles(f.feedA, items, 100).inserted, 601);
        ArticleListModel model(s);
        model.setView({ViewKind::Feed, f.feedA});
        model.fetchMore();
        const auto anchor = model.articleIdAt(100);
        const auto selected = model.articleIdAt(102);
        const auto next = model.articleIdAt(103);
        model.setScrollAnchor(100);
        model.setCurrentArticle(selected);
        items.clear();
        for (int i = 0; i < 500; ++i) {
            ParsedItem a; a.guid = "new" + QString::number(i); a.title = "Story";
            a.publishedAt = QDateTime::fromSecsSinceEpoch(1800000999, QTimeZone::UTC);
            items << a;
        }
        QCOMPARE(s.upsertArticles(f.feedA, items, 200).inserted, 500);
        QCOMPARE(model.articleIdAt(100), anchor);
        QVERIFY(model.count() <= 600);
        const auto row = model.navigationRow(-1);
        QCOMPARE(model.articleIdAt(row), selected);
        model.ensureRow(row + 1);
        QCOMPARE(model.articleIdAt(row + 1), next);
    }

    void navigateFromReSavedDeepLink() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        const auto feed = s.feeds(s.accountByKind("readlater")->id).first();
        for (int i = 0; i < 601; ++i)
            QVERIFY(s.saveReadLater(feed.id, "https://example.test/" + QString::number(i), i + 1));
        ArticleListModel model(s);
        model.setView({ViewKind::ReadLater});
        const auto newest = model.articleIdAt(0);
        model.setSearchQuery("example");
        model.fetchMore();
        model.fetchMore();
        const auto selected = model.articleIdAt(500);
        model.setCurrentArticle(selected);
        model.setSearchQuery("");
        QCOMPARE(model.rowForArticle(selected), 199);
        QCOMPARE(s.saveReadLater(feed.id, "https://example.test/100", 1000), selected);
        QCOMPARE(model.navigationRow(-1), 0);
        QCOMPARE(model.articleIdAt(0), selected);
        QCOMPARE(model.fetchNewer(), 0);
        QCOMPARE(model.articleIdAt(1), newest);
    }

    void externalContentChangeBeforeLocalStar() {
        QTemporaryDir dir;
        const auto path = dir.filePath("db");
        Store s; QVERIFY(s.open(path)); seed(s);
        const auto feed = s.feeds(s.accountByKind("readlater")->id).first();
        const auto id = s.saveReadLater(feed.id, "https://example.test", 100);
        s.setReadLaterContent(id, "Story", {}, "<p>needle</p>");
        ArticleListModel model(s);
        model.setView({ViewKind::ReadLater});
        model.setSearchQuery("needle");
        QCOMPARE(model.articleIdAt(0), id);
        Store other; QVERIFY(other.open(path));
        other.setReadLaterContent(id, "Story", {}, "<p>different</p>");
        s.setStarred(id, true);
        QCOMPARE(model.count(), 0);
        model.setSearchQuery("different");
        QCOMPARE(model.articleIdAt(0), id);
        QVERIFY(model.rows().first().isStarred);
    }

    void mixedBulkRefreshesRowsAsWellAsFlags() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        ArticleListModel model(s);
        model.setView({ViewKind::Feed, f.feedA, f.acc, ViewFilter::Unread});
        const auto old = model.articleIdAt(0);
        QVERIFY(s.beginBulk());
        s.setRead(old, true);
        ParsedItem item; item.guid = "new"; item.title = "New arrival";
        QCOMPARE(s.upsertArticles(f.feedA, {item}, 1900000000).inserted, 1);
        s.setStarred(old, true);
        QVERIFY(s.endBulk());
        QCOMPARE(model.count(), 3);
        QCOMPARE(model.rows().first().title, "New arrival");
        QCOMPARE(model.articleIdAt(1), old);
        QVERIFY(model.isReadAt(1));
        QVERIFY(model.rows()[1].isStarred);
        QVERIFY(s.beginBulk());
        s.setRead(old, false);
        QVERIFY(!s.endBulk(false));
        s.setStarred(old, false);
        QVERIFY(model.isReadAt(1));
        QVERIFY(!model.rows()[1].isStarred);
    }

    void hiddenFirstPageLoadsNextVisibleArticle() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        FeedRecord feed; feed.accountId = f.acc; feed.url = "https://ads/feed"; feed.title = "Ads";
        const auto ads = s.upsertFeed(feed);
        QList<ParsedItem> items;
        for (int i = 0; i < ArticlePage::size * 2 + 7; ++i) {
            ParsedItem item; item.guid = QString::number(i); item.title = QString("Sponsored %1").arg(i);
            item.publishedAt = QDateTime::fromSecsSinceEpoch(1900000000 + i, QTimeZone::UTC);   // newer than the seed
            items << item;
        }
        QVERIFY(s.upsertArticles(ads, items, 100).ok);
        ArticleListModel model(s);
        QAbstractItemModelTester tester(&model);
        model.setView({ViewKind::All});
        QCOMPARE(model.rowCount(), ArticlePage::size);
        QVERIFY(role(model, 0, "title").toString().startsWith("Sponsored"));
        FilterRule rule; rule.pattern = "sponsored";
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        // The open list reloads: the next visible article is the first row.
        QCOMPARE(model.rowCount(), 3);
        QCOMPARE(role(model, 0, "title").toString(), "Gardening");
        QVERIFY(!model.canFetchMore({}));
        QCOMPARE(model.nextUnreadRow(-1), 0);
        QVERIFY(!role(model, 0, "hiddenByRule").toBool());
        // The same from a fresh model, paging from a cursor in the middle of hidden rows.
        ArticleListModel fresh(s);
        fresh.setView({ViewKind::All});
        QCOMPARE(fresh.rowCount(), 3);

        model.setIncludeHidden(true);
        QCOMPARE(model.view().includeHidden, true);
        QCOMPARE(model.rowCount(), ArticlePage::size);
        QVERIFY(model.canFetchMore({}));
        QVERIFY(role(model, 0, "hiddenByRule").toBool());
        const auto starred = model.articleIdAt(0);
        s.setStarred(starred, true);
        QVERIFY(!role(model, 0, "hiddenByRule").toBool());
        model.setIncludeHidden(false);
        QCOMPARE(model.rowCount(), 4);                                // starring protects it
        QCOMPARE(model.articleIdAt(0), starred);
        model.setView(int(ViewKind::Feed), ads);                     // only the starred advert
        QCOMPARE(model.rowCount(), 1);
        model.setIncludeHidden(true);
        model.setView(int(ViewKind::Feed), ads);                     // the choice outlives a view change
        QCOMPARE(model.view().includeHidden, true);
        QCOMPARE(model.rowCount(), ArticlePage::size);
    }
    void unstarringHidesAgainAndRuleChangesRemark() {
        Store s; QVERIFY(s.open(":memory:"));
        seed(s);
        ArticleListModel model(s);
        QAbstractItemModelTester tester(&model);
        model.setView({ViewKind::All});
        const auto titles = [&] { QStringList out; for (int i = 0; i < model.rowCount(); ++i) out << role(model, i, "title").toString(); return out; };
        const auto rowOf = [&](const QString& title) { return titles().indexOf(title); };
        FilterRule rule; rule.pattern = "rust";
        const auto ruleId = s.saveFilterRule(rule).id;
        QCOMPARE(titles(), QStringList({"Gardening"}));
        // Starring through the shown list protects the article; unstarring hides it again.
        model.setIncludeHidden(true);
        const auto rust = model.articleIdAt(rowOf("Rust two"));
        QVERIFY(role(model, rowOf("Rust two"), "hiddenByRule").toBool());
        s.setStarred(rust, true);
        model.setIncludeHidden(false);
        QCOMPARE(titles(), QStringList({"Gardening", "Rust two"}));
        s.setStarred(rust, false);
        QCOMPARE(titles(), QStringList({"Gardening"}));
        for (int i = 0; i < model.rowCount(); ++i) QVERIFY(!role(model, i, "hiddenByRule").toBool());
        // The open article stays in place when unstarred, so J and K continue from it.
        s.setStarred(rust, true);
        QCOMPARE(titles(), QStringList({"Gardening", "Rust two"}));
        model.setCurrentArticle(rust);
        s.setStarred(rust, false);
        QCOMPARE(titles(), QStringList({"Gardening", "Rust two"}));
        QCOMPARE(model.navigationRow(rowOf("Rust two")), rowOf("Rust two"));
        QVERIFY(role(model, rowOf("Rust two"), "hiddenByRule").toBool());
        // A refresh before the reader moves on drops the row. J and K continue from where it was.
        model.reload();
        QCOMPARE(titles(), QStringList({"Gardening"}));
        QCOMPARE(model.navigationRow(-1), 0);                         // J: the row after it, none here
        QCOMPARE(model.navigationRow(-1, false), 1);                  // K: Gardening, the row before it
        model.setCurrentArticle(model.articleIdAt(rowOf("Gardening")));
        // While an import holds the writer, an unstar is a preview. It hides the row the same way.
        s.setStarred(rust, true);
        QCOMPARE(titles(), QStringList({"Gardening", "Rust two"}));
        model.previewFlag(rust, false, false);
        QCOMPARE(titles(), QStringList({"Gardening"}));
        model.clearFlagPreviews();                                    // the queued edit failed: the star stands
        QCOMPARE(titles(), QStringList({"Gardening", "Rust two"}));
        model.setCurrentArticle(rust);
        model.previewFlag(rust, false, false);                        // the open article stays
        QCOMPARE(titles(), QStringList({"Gardening", "Rust two"}));
        model.setCurrentArticle(model.articleIdAt(rowOf("Gardening")));
        model.reload();                                               // and goes once the reader moved on
        QCOMPARE(titles(), QStringList({"Gardening"}));
        model.clearFlagPreviews();
        QCOMPARE(titles(), QStringList({"Gardening", "Rust two"}));
        model.setCurrentArticle(model.articleIdAt(rowOf("Gardening")));
        model.previewFlag(rust, false, false);
        model.previewFlag(rust, false, true);                         // starred again before the import ends
        QCOMPARE(titles(), QStringList({"Gardening", "Rust two"}));
        model.clearFlagPreviews();
        // An unstar previewed while hidden articles are shown applies once they are hidden again.
        model.setIncludeHidden(true);
        model.previewFlag(rust, false, false);
        QVERIFY(role(model, rowOf("Rust two"), "hiddenByRule").toBool());
        model.setIncludeHidden(false);
        QCOMPARE(titles(), QStringList({"Gardening"}));
        model.clearFlagPreviews();
        QCOMPARE(titles(), QStringList({"Gardening", "Rust two"}));
        // While hidden articles are shown, a rule change re-marks rows that stay in place.
        model.setIncludeHidden(true);
        QCOMPARE(titles(), QStringList({"Gardening", "Rust two", "Rust one"}));
        QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
        rule.id = ruleId; rule.pattern = "gardening";
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        QCOMPARE(titles(), QStringList({"Gardening", "Rust two", "Rust one"}));
        QVERIFY(changed.count() > 0);
        QVERIFY(role(model, rowOf("Gardening"), "hiddenByRule").toBool());
        QVERIFY(!role(model, rowOf("Rust two"), "hiddenByRule").toBool());
        QVERIFY(s.setFilterRuleEnabled(ruleId, false).isEmpty());
        QVERIFY(!role(model, rowOf("Gardening"), "hiddenByRule").toBool());
    }
    void countsAndSidebarIgnoreHiddenArticles() {
        Store s; QVERIFY(s.open(":memory:"));
        seed(s);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        AccountsModel accounts(s);
        m.setMode(ViewFilter::Unread);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Alpha", "Beta"}));
        FilterRule rule; rule.pattern = "rust";
        QVERIFY(s.saveFilterRule(rule).error.isEmpty());
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Beta"}));
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 1);
        QCOMPARE(role(accounts, 0, "unreadCount").toInt(), 1);
        QCOMPARE(role(accounts, 1, "unreadCount").toInt(), 1);
        m.setIncludeHidden(true);
        accounts.setIncludeHidden(true);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Alpha", "Beta"}));
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 3);
        QCOMPARE(role(accounts, 0, "unreadCount").toInt(), 3);
    }
    void clearingFullPageRevealsOlderUnread() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        QList<ParsedItem> items;
        for (int i = 0; i < 1000; ++i) {
            ParsedItem item; item.guid = QString::number(i); item.title = "Recent";
            items << item;
        }
        s.upsertArticles(f.feedA, items, 1900000000);
        s.beginBulk();
        for (const auto& a : s.articles({ViewKind::Folder, f.folder}, 1000)) s.setRead(a.id, true);
        s.endBulk();
        ArticleListModel model(s);
        model.setView({ViewKind::Folder, f.folder});
        while (model.canFetchMore({})) model.fetchMore({});
        QCOMPARE(model.rowCount(), 1002);
        model.clearRead();
        QCOMPARE(model.rowCount(), 2);
        QVERIFY(!model.isReadAt(0));
        s.setStarred(model.articleIdAt(0), true);
        QCOMPARE(model.rowCount(), 2);
    }
    void listAndSearchLeaveArticleBodiesInTheDatabase() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ArticleListModel model(s);
        const auto id = model.articleIdAt(0);
        QVERIFY(!s.article(id)->contentHtml.isEmpty());
        QVERIFY(model.rows().first().contentHtml.isEmpty());
        model.setSearchQuery("garden");
        QCOMPARE(model.articleIdAt(0), id);
        QVERIFY(model.rows().first().bodyText.isEmpty());
    }
    void resavingTopLinkRefreshesTimestamp() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        const auto feed = s.feeds(s.accountByKind("readlater")->id).first();
        s.saveReadLater(feed.id, "https://example.test", 100);
        ArticleListModel model(s);
        model.setView({ViewKind::ReadLater});
        s.saveReadLater(feed.id, "https://example.test", 200);
        QCOMPARE(role(model, 0, "publishedAt").toLongLong(), 200);
    }
    void initTestCase() {
        // QAbstractItemModelTester probes Qt::DecorationRole (expects a QPixmap), which isn't
        // registered in this guiless test binary and prints a benign "invalid type" QWARN the
        // first time any tester runs. Qt only logs it once per process, so trigger and consume
        // it here rather than in each slot that constructs a tester.
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("invalid type, type id: 4097"));
        Store s; QVERIFY(s.open(":memory:"));
        SidebarModel dummy(s);
        QAbstractItemModelTester tester(&dummy);
    }
    void sidebarRestoresMixedSiblingOrder() {
        QTemporaryDir dir;
        const auto path = dir.filePath("library.db");
        {
            Store s; QVERIFY(s.open(path));
            const auto f = seed(s);
            auto beta = *s.feed(f.feedB);
            beta.sortOrder = -1;
            s.updateFeed(beta);
        }
        Store reopened; QVERIFY(reopened.open(path));
        SidebarModel m(reopened);
        QCOMPARE(titles(m).mid(4), QStringList({"Beta", "Tech", "Alpha"}));
    }

    void sidebarMovesWholeBranchesAcrossFilteredLists() {
        QTemporaryDir dir;
        const auto path = dir.filePath("library.db");
        Fx f;
        {
            Store s; QVERIFY(s.open(path));
            f = seed(s);
            FolderRecord folder; folder.accountId = f.acc; folder.title = "Other";
            const auto other = s.upsertFolder(folder);
            FeedRecord hidden; hidden.accountId = f.acc; hidden.folderId = f.folder;
            hidden.url = "https://hidden/1"; hidden.title = "Aardvark";
            s.upsertFeed(hidden);
            hidden.url = "https://hidden/2"; hidden.title = "Zebra";
            s.upsertFeed(hidden);
            SidebarModel m(s);
            QAbstractItemModelTester tester(&m);
            QSignalSpy changes(&s, &Store::feedsChanged);
            const auto move = [&](QString source, QString target, QString where) {
                const auto rows = titles(m);
                return m.reorder(rows.indexOf(source), rows.indexOf(target), where);
            };
            QVERIFY(move("Beta", "Tech", "before"));
            QCOMPARE(titles(m).mid(4), QStringList({"Beta", "Tech", "Aardvark", "Alpha", "Zebra", "Other"}));
            QVERIFY(move("Other", "Tech", "inside"));
            QVERIFY(move("Beta", "Other", "inside"));
            QCOMPARE(s.feed(f.feedB)->folderId.value(), other);
            m.setMode(ViewFilter::Unread);
            QCOMPARE(titles(m).mid(4), QStringList({"Tech", "Alpha", "Other", "Beta"}));
            QVERIFY(move("Other", "Alpha", "before"));
            QVERIFY(move("Beta", "Alpha", "after"));
            m.setMode(ViewFilter::All);
            QCOMPARE(titles(m).mid(4), QStringList({"Tech", "Aardvark", "Other", "Alpha", "Beta", "Zebra"}));
            QVERIFY(move("Other", "Beta", "after"));
            QVERIFY(move("Other", "Local", "root"));
            QVERIFY(move("Alpha", "Other", "before"));
            QVERIFY(move("Beta", "Aardvark", "before"));
            QCOMPARE(changes.size(), 9);
        }
        Store s; QVERIFY(s.open(path));
        SidebarModel m(s);
        QCOMPARE(titles(m).mid(4), QStringList({"Tech", "Beta", "Aardvark", "Zebra", "Alpha", "Other"}));
        QCOMPARE(s.feed(f.feedB)->folderId.value(), f.folder);
        const auto feeds = s.subscriptions(f.acc).feeds.value(f.folder);
        for (int i = 1; i < feeds.size(); ++i) QVERIFY(feeds[i-1].sortOrder < feeds[i].sortOrder);
    }

    void sidebarRejectsInvalidDrops() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        FolderRecord folder; folder.accountId = f.acc; folder.title = "Child"; folder.parentId = f.folder;
        s.upsertFolder(folder);
        AccountRecord other; other.kind = "freshrss"; other.name = "Server";
        folder.accountId = rill::AccountFixture::insert(s, other); folder.parentId.reset(); folder.title = "Remote";
        s.upsertFolder(folder);
        SidebarModel m(s);
        const auto rows = titles(m);
        QSignalSpy changes(&s, &Store::feedsChanged);
        for (const auto& where : {"before", "inside", "after"}) {
            QVERIFY(!m.canDrop(rows.indexOf("Tech"), rows.indexOf("Child"), where));
            QVERIFY(!m.reorder(rows.indexOf("Tech"), rows.indexOf("Alpha"), where));
            QVERIFY(!m.reorder(rows.indexOf("Beta"), rows.indexOf("Remote"), where));
            QVERIFY(!m.reorder(rows.indexOf("Alpha"), rows.indexOf("Alpha"), where));
        }
        QVERIFY(!m.reorder(rows.indexOf("Remote"), rows.indexOf("Server"), "root"));
        QVERIFY(!m.reorder(rows.indexOf("Tech"), rows.indexOf("Server"), "root"));
        QVERIFY(!m.reorder(rows.indexOf("Tech"), rows.indexOf("Beta"), "inside"));
        QVERIFY(!m.reorder(0, 2, "root"));
        QCOMPARE(changes.size(), 0);
        QCOMPARE(titles(m), rows);
    }

    void manualOrderBelongsToOneParent() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        SidebarModel m(s);
        QVERIFY(m.reorder(titles(m).indexOf("Beta"), titles(m).indexOf("Tech"), "before"));
        auto beta = *s.feed(f.feedB);
        beta.title = "Renamed";
        QVERIFY(s.editFeedDetails(beta, false));
        QCOMPARE(titles(m).mid(4), QStringList({"Renamed", "Tech", "Alpha"}));
        beta.folderId = f.folder;
        QVERIFY(s.editFeedDetails(beta, true));
        QCOMPARE(titles(m).mid(4), QStringList({"Tech", "Alpha", "Renamed"}));
    }

    void staleAddressEdit() {
        QTemporaryDir tmp;
        auto path = tmp.filePath("db");
        Store editor, writer;
        QVERIFY(editor.open(path));
        const auto f = seed(editor);
        QVERIFY(writer.open(path));
        auto correction = *editor.feed(f.feedB);
        correction.url = "https://new-site.test/feed";
        QVERIFY(writer.reorderSubscription({f.acc, {ViewKind::Feed, f.feedB}, f.folder, {}, false}));
        const auto current = *writer.feed(f.feedB);
        QCOMPARE(current.folderId.value_or(0), f.folder);
        QVERIFY(current.sortOrder < 0);
        QVERIFY(editor.saveValidatedFeed(correction, {}, 990));
        Store reopened; QVERIFY(reopened.open(path));
        const auto after = *reopened.feed(f.feedB);
        QCOMPARE(after.url, correction.url);
        QCOMPARE(after.folderId.value_or(0), f.folder);
        QCOMPARE(after.sortOrder, current.sortOrder);
    }

    void concurrentSidebarSnapshot() {
        QTemporaryDir tmp;
        const auto path = tmp.filePath("db");
        Store s; QVERIFY(s.open(path));
        const auto f = seed(s);
        FolderRecord folder; folder.accountId = f.acc; folder.title = "Work";
        const auto other = s.upsertFolder(folder);
        SidebarModel m(s, ViewFilter::Unread);

        // Either parent may win a read, but only that parent should be visible with both unread items.
        QSemaphore ready;
        int moves = 0;
        std::thread writer([&] {
            Store db;
            const bool opened = db.open(path);
            ready.release();
            if (!opened) return;
            for (; moves < 60; ++moves) {
                const auto parent = moves % 2 ? f.folder : other;
                if (!db.reorderSubscription({f.acc, {ViewKind::Feed, f.feedA}, parent, {}, false})) return;
            }
        });
        const auto join = qScopeGuard([&] { if (writer.joinable()) writer.join(); });
        ready.acquire();
        for (int i = 0; i < 60; ++i) {
            m.rebuild();
            const auto feed = m.rowForView(int(ViewKind::Feed), f.feedA);
            QVERIFY(feed > 0);
            const auto parent = m.rows().at(feed - 1);
            QCOMPARE(parent.kind, "folder");
            QCOMPARE(parent.unread, 2);
            QVERIFY(m.rowForView(int(ViewKind::Folder), parent.itemId == f.folder ? other : f.folder) < 0);
        }
        writer.join();
        QCOMPARE(moves, 60);
    }

    void failedSidebarReadKeepsMembership() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        SidebarModel m(s);
        const auto before = titles(m);
        // Shadow the table for one read. No rows or lookup sets should be published.
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().filter("rill_").first()));
        QVERIFY(q.exec("CREATE TEMP TABLE folders (id INTEGER)"));
        m.rebuild();
        QCOMPARE(titles(m), before);
        QVERIFY(m.contains(ViewKind::Folder, f.folder));
        m.toggleFolder(f.folder);
        m.toggleFolder(f.folder);   // failed expansion keeps both the row and its lookup state collapsed
        QVERIFY(m.isCollapsed(f.folder));
        QVERIFY(!m.rows()[m.rowForView(int(ViewKind::Folder), f.folder)].expanded);
        QVERIFY(q.exec("DROP TABLE temp.folders"));
        m.toggleFolder(f.folder);
        QCOMPARE(titles(m), before);
        m.rebuild();
        QVERIFY(m.reorder(before.indexOf("Beta"), before.indexOf("Tech"), "inside"));
        QCOMPARE(s.feed(f.feedB)->folderId.value_or(0), f.folder);
    }

    void staleDropAnchor() {
        QTemporaryDir dir;
        Store s, other;
        const auto path = dir.filePath("db");
        QVERIFY(s.open(path));
        const auto f = seed(s);
        SidebarModel model(s);
        const auto a = model.rowForView(int(ViewKind::Feed), f.feedA);
        const auto b = model.rowForView(int(ViewKind::Feed), f.feedB);
        const auto folder = model.rowForView(int(ViewKind::Folder), f.folder);
        QVERIFY(model.canDrop(a, b, "before"));
        QVERIFY(model.canDrop(a, folder, "after"));
        QVERIFY(other.open(path));
        auto moved = *other.feed(f.feedB);
        moved.folderId = f.folder;
        QVERIFY(other.updateFeed(moved));
        QVERIFY(!model.canDrop(a, b, "before"));
        QVERIFY(!model.canDrop(a, b, "after"));
        QVERIFY(!model.reorder(a, b, "before"));
        QVERIFY(model.canDrop(a, folder, "after"));
        QVERIFY(other.removeFolder(f.folder));
        QVERIFY(!model.canDrop(a, folder, "after"));
        QVERIFY(!model.reorder(a, folder, "after"));
        QVERIFY(model.canDrop(a, b, "before"));
        QVERIFY(model.reorder(a, b, "before"));
    }

    void sidebarRollsBackFailedSiblingWrite() {
        QTemporaryDir dir;
        const auto path = dir.filePath("library.db");
        Store s; QVERIFY(s.open(path));
        const auto f = seed(s);
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "stop-reorder");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("CREATE TRIGGER stop_reorder BEFORE UPDATE OF sort_order ON feeds "
                           "WHEN NEW.title = 'Beta' BEGIN SELECT RAISE(ABORT, 'stop'); END"));
        }
        QSqlDatabase::removeDatabase("stop-reorder");
        SidebarModel m(s);
        QSignalSpy changes(&s, &Store::feedsChanged);
        QVERIFY(!m.reorder(titles(m).indexOf("Beta"), titles(m).indexOf("Tech"), "inside"));
        QCOMPARE(changes.size(), 0);
        QCOMPARE(s.feed(f.feedA)->sortOrder, 0);
        QCOMPARE(s.folder(f.folder)->sortOrder, 0);
        QVERIFY(!s.feed(f.feedB)->folderId);
    }

    void nestedSidebarRetainsAncestorsAndCollapsedChildren() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        FolderRecord folder; folder.accountId = f.acc; folder.title = "Top";
        const auto top = s.upsertFolder(folder);
        folder.title = "Middle"; folder.parentId = top;
        const auto middle = s.upsertFolder(folder);
        QVERIFY(s.moveFolder(f.folder, middle));  // parent inserted after its child
        SidebarModel m(s, ViewFilter::Unread);
        QAbstractItemModelTester tester(&m);
        QCOMPARE(m.rows()[4].itemId, top);
        QCOMPARE(m.rows()[4].unread, 2);
        QCOMPARE(m.rows()[6].depth, 3);
        QCOMPARE(m.rows()[7].depth, 4);
        m.toggleFolder(middle);
        m.toggleFolder(top);
        QCOMPARE(m.rowCount(), 6);
        QCOMPARE(m.rows()[5].title, "Beta");
        m.rebuild();
        m.toggleFolder(top);
        QCOMPARE(m.rowCount(), 7);
        QVERIFY(!m.rows()[5].expanded);
        m.toggleFolder(middle);
        QCOMPARE(m.rows()[7].title, "Alpha");
        const auto id = s.articles({ViewKind::Feed, f.feedA}).first().id;
        s.setStarred(id, true);
        m.setMode(ViewFilter::Starred);
        QCOMPARE(m.rows()[4].unread, 1);
        m.setHeld(ViewKind::Folder, f.folder);
        s.setStarred(id, false);
        QCOMPARE(m.rowCount(), 7);
        QCOMPARE(m.rows().last().itemId, f.folder);
        m.setHeld(ViewKind::All, 0);
        QCOMPARE(m.rowCount(), 3);
    }
    void movedBranchLeavesFilteredSearch() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        FolderRecord folder; folder.accountId = f.acc; folder.title = "Top";
        const auto top = s.upsertFolder(folder);
        QVERIFY(s.moveFolder(f.folder, top));
        ArticleListModel list(s);
        list.setView({ViewKind::Folder, top, f.acc, ViewFilter::Unread});
        list.setSearchQuery("rust");
        QCOMPARE(list.count(), 2);
        QVERIFY(s.moveFolder(f.folder, std::nullopt));
        QCOMPARE(list.count(), 0);
    }
    void sidebarStructureAndCounts() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        QCOMPARE(m.rowCount(), 7);
        const QStringList titles = {"All Articles", "Today", "Read Later", "Local", "Tech", "Alpha", "Beta"};
        for (int i = 0; i < titles.size(); ++i) QCOMPARE(role(m, i, "title").toString(), titles[i]);
        QCOMPARE(role(m, 0, "viewKind").toInt(), int(ViewKind::All));
        QCOMPARE(role(m, 2, "viewKind").toInt(), int(ViewKind::ReadLater));
        QCOMPARE(role(m, 3, "kind").toString(), "account");
        QCOMPARE(role(m, 3, "viewKind").toInt(), -1);
        QCOMPARE(role(m, 4, "viewKind").toInt(), int(ViewKind::Folder));
        QCOMPARE(role(m, 4, "itemId").toLongLong(), f.folder);
        QCOMPARE(role(m, 5, "depth").toInt(), 2);
        QCOMPARE(role(m, 5, "viewKind").toInt(), int(ViewKind::Feed));
        QCOMPARE(role(m, 5, "itemId").toLongLong(), f.feedA);
        QCOMPARE(role(m, 6, "depth").toInt(), 1);
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 3);
        QCOMPARE(role(m, 3, "unreadCount").toInt(), 3);
        QCOMPARE(role(m, 4, "unreadCount").toInt(), 2);
        QCOMPARE(role(m, 5, "unreadCount").toInt(), 2);
        QCOMPARE(role(m, 6, "unreadCount").toInt(), 1);
        QCOMPARE(m.rowForView(int(ViewKind::Feed), f.feedB), 6);
        QCOMPARE(m.rowForView(int(ViewKind::Feed), 999), -1);
    }
    void emptyTitledFeedFallsBackToHostInSidebar() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto fx = seed(s);
        FeedRecord f; f.accountId = fx.acc; f.folderId = fx.folder; f.url = "https://example.com/feed.xml";   // no title
        const qint64 feedId = s.upsertFeed(f);
        SidebarModel m(s);
        const int row = m.rowForView(int(ViewKind::Feed), feedId);
        QVERIFY(row >= 0);
        QCOMPARE(role(m, row, "title").toString(), "example.com");
        m.toggleFolder(fx.folder);
        QCOMPARE(m.rowForView(int(ViewKind::Feed), feedId), -1);
        m.setHeld(ViewKind::Feed, feedId);
        QCOMPARE(m.heldTitle(), "example.com");
        QSignalSpy changed(&m, &SidebarModel::heldTitleChanged);
        m.rebuild();
        QCOMPARE(changed.count(), 0);
        m.setAccountFilter(s.accountByKind("readlater")->id);
        QVERIFY(m.heldTitle().isEmpty());
        m.setAccountFilter(0);
        QCOMPARE(m.heldTitle(), "example.com");
        QCOMPARE(changed.count(), 2);
    }
    void sidebarCountsChangeInPlace() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        QSignalSpy changed(&m, &QAbstractItemModel::dataChanged);
        const auto rows = s.articles({ViewKind::Feed, f.feedB});
        s.setRead(rows[0].id, true);
        QCOMPARE(reset.count(), 0);
        QVERIFY(changed.count() >= 1);
        QCOMPARE(role(m, 6, "unreadCount").toInt(), 0);
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 2);
        s.setStarred(rows[0].id, true);
        QCOMPARE(role(m, 6, "unreadCount").toInt(), 0);              // All mode badges count unread only
        QCOMPARE(reset.count(), 0);
    }
    void sidebarSmartBadgesFollowAccountFilter() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        s.setStarred(s.articles({ViewKind::Feed, f.feedA})[0].id, true);
        const qint64 rlAcc = s.accountByKind("readlater")->id;
        ArticleRecord saved; saved.feedId = s.feeds(rlAcc)[0].id; saved.guid = saved.url = "https://saved"; saved.title = "Saved";
        s.insertRemoteArticle(saved);
        AccountRecord b; b.kind = "freshrss"; b.name = "FR"; const qint64 accB = rill::AccountFixture::insert(s, b);
        SidebarModel m(s);
        m.setMode(ViewFilter::Starred);
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 1);              // All Starred
        QCOMPARE(role(m, 2, "unreadCount").toInt(), 0);              // Read Later: nothing starred there
        m.setMode(ViewFilter::Unread);
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 4);
        QCOMPARE(role(m, 2, "unreadCount").toInt(), 1);
        m.setAccountFilter(accB);
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 0);
        QCOMPARE(role(m, 2, "unreadCount").toInt(), 0);
        m.setAccountFilter(f.acc);
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 3);
        QCOMPARE(role(m, 2, "unreadCount").toInt(), 0);
        m.setMode(ViewFilter::Starred);
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 1);
        m.setAccountFilter(rlAcc);
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 0);
        m.setMode(ViewFilter::Unread);
        QCOMPARE(role(m, 2, "unreadCount").toInt(), 1);
    }
    void sidebarTodayRowCountsTheLocalDay() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        const auto day = [](int d) { return localDay(QDateTime({2025, 9, d}, {8, 0}, QTimeZone::UTC)); };
        AccountRecord b; b.kind = "freshrss"; b.name = "FR"; const qint64 accB = rill::AccountFixture::insert(s, b);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        QCOMPARE(role(m, 1, "title").toString(), "Today");
        QCOMPARE(role(m, 1, "viewKind").toInt(), int(ViewKind::Today));
        QCOMPARE(role(m, 1, "kind").toString(), "smart");
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 0);              // no day yet
        QCOMPARE(m.rowForView(int(ViewKind::Today), 0), 1);
        QVERIFY(m.contains(ViewKind::Today, 0));
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        m.setToday(day(2));
        QCOMPARE(m.today(), day(2));
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 1);              // Rust two
        m.setToday(day(3));
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 1);              // Gardening
        QCOMPARE(reset.count(), 0);                                  // a new day keeps the rows and the selection
        const auto two = s.articles({ViewKind::Feed, f.feedA})[0];
        m.setToday(day(2));
        s.setStarred(two.id, true);
        s.setRead(two.id, true);
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 0);
        m.setMode(ViewFilter::Starred);
        QVERIFY(m.shows(ViewKind::Today, 0));
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 1);              // starred today, read or not
        m.setToday(day(1));
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 0);
        m.setMode(ViewFilter::Unread);
        QCOMPARE(role(m, 1, "title").toString(), "Today");
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 1);
        m.setAccountFilter(accB);
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 0);
        m.setAccountFilter(f.acc);
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 1);
    }
    void articleModelTodayFollowsTheDay() {
        Store s; QVERIFY(s.open(":memory:"));
        seed(s);
        const auto day = [](int d) { return localDay(QDateTime({2025, 9, d}, {8, 0}, QTimeZone::UTC)); };
        ArticleListModel m(s);
        QAbstractItemModelTester tester(&m);
        ViewSelector today; today.kind = ViewKind::Today; today.day = day(1);
        m.setView(today);
        QCOMPARE(m.rowCount(), 1);
        QCOMPARE(role(m, 0, "title").toString(), "Rust one");
        m.setSearchQuery("rust");
        QSignalSpy view(&m, &ArticleListModel::viewChanged);
        m.setDay(day(2));
        QCOMPARE(m.view().day, day(2));
        QCOMPARE(m.searchQuery(), "rust");                           // midnight keeps the search
        QCOMPARE(m.rowCount(), 1);
        QCOMPARE(role(m, 0, "title").toString(), "Rust two");
        m.setDay(day(3));
        QCOMPARE(m.rowCount(), 0);
        m.setSearchQuery("");
        QCOMPARE(m.rowCount(), 1);
        QCOMPARE(role(m, 0, "title").toString(), "Gardening");
        QCOMPARE(view.count(), 0);                                   // still the same view
        m.setDay(day(4));
        QCOMPARE(m.rowCount(), 0);
    }
    void articleModelTodayStartsTheNewDayAtItsNewestArticle() {
        // Overnight, more articles arrive than the open window holds. The list must start at the newest.
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        const auto day = [](int d) { return localDay(QDateTime({2025, 10, d}, {8, 0}, QTimeZone::UTC)); };
        QList<ParsedItem> items;
        for (int i = 0; i < 3; ++i) {
            ParsedItem it; it.guid = "yesterday" + QString::number(i); it.title = it.guid;
            it.publishedAt = QDateTime({2025, 10, 1}, {20, i}, QTimeZone::UTC); items << it;
        }
        for (int i = 0; i < 500; ++i) {
            ParsedItem it; it.guid = "today" + QString::number(i); it.title = it.guid;
            it.publishedAt = QDateTime({2025, 10, 2}, {0, 0}, QTimeZone::UTC).addSecs(60 * i); items << it;
        }
        s.upsertArticles(f.feedB, items, 100);
        ArticleListModel m(s);
        QAbstractItemModelTester tester(&m);
        ViewSelector today; today.kind = ViewKind::Today; today.day = day(1);
        m.setView(today);
        QCOMPARE(m.rowCount(), 3);
        m.setCurrentArticle(m.articleIdAt(QVariant(1)));            // reading yesterday's middle article
        m.setScrollAnchor(1);
        m.setDay(day(2));
        QCOMPARE(role(m, 0, "title").toString(), "today499");
        QVERIFY(!m.fetchNewer());                                    // nothing newer above the first row
        QCOMPARE(m.rowCount(), ArticlePage::size);
    }
    void articleModelTodayNavigatesTheNewDayFromTheTop() {
        // Yesterday's open article is below every row of the new day. J and K must not continue from it.
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        const auto utc = [](int day, int hour) { return QDateTime({2025, 10, day}, {hour, 0}, QTimeZone::UTC); };
        QList<ParsedItem> items;
        for (const auto& [guid, at] : QList<QPair<QString, QDateTime>>{{"yesterday", utc(1, 20)}, {"early", utc(2, 1)},
                                                                       {"noon", utc(2, 12)}, {"late", utc(2, 22)}}) {
            ParsedItem it; it.guid = guid; it.title = guid; it.publishedAt = at; items << it;
        }
        s.upsertArticles(f.feedB, items, 100);
        ArticleListModel m(s);
        ViewSelector today; today.kind = ViewKind::Today;
        today.day = localDay(utc(1, 8));
        m.setView(today);
        QCOMPARE(role(m, 0, "title").toString(), "yesterday");
        m.setCurrentArticle(m.articleIdAt(QVariant(0)));
        m.setDay(localDay(utc(2, 8)));
        QCOMPARE(m.rowCount(), 3);
        QCOMPARE(m.navigationRow(-1), -1);                           // J opens row 0, the newest
        QCOMPARE(m.navigationRow(-1, false), -1);
        // An open article that belongs to the new day stays the place to continue from.
        const auto noon = m.articleIdAt(QVariant(1));
        m.setCurrentArticle(noon);
        ViewSelector shifted = today;
        shifted.day = {localDay(utc(2, 8)).start - 3600, localDay(utc(2, 8)).end - 3600};
        m.setDay(shifted.day);
        QCOMPARE(m.navigationRow(-1), m.rowForArticle(noon));
        // Still in the day but not listed (here a search it does not match): J and K continue
        // from its place, as for any article that left the list.
        m.setSearchQuery("late");
        QCOMPARE(m.rowCount(), 1);
        m.setDay(localDay(utc(2, 8)));
        QCOMPARE(m.rowCount(), 1);
        QCOMPARE(m.navigationRow(-1), 0);                            // after "late", where noon was
        QCOMPARE(m.navigationRow(-1, false), 1);
    }
    void sidebarUnchangedStructureUpdatesInPlace() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        QSignalSpy changed(&m, &QAbstractItemModel::dataChanged);
        s.setAccountSyncResult(f.acc, 123, QString());               // every sync end
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.takeFirst()[0].toModelIndex().row(), 3);
        QCOMPARE(role(m, 3, "lastSyncAt").toLongLong(), 123);
        s.setAccountSyncResult(f.acc, 123, QString());  // identical timestamp needs no repaint
        s.setAccountMarkReadOnScroll(f.acc, true);
        auto beta = *s.feed(f.feedB); beta.title = "Beta 2"; s.updateFeed(beta);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed[0][0].toModelIndex().row(), 6);
        QCOMPARE(role(m, 6, "title").toString(), "Beta 2");
        auto acc = *s.account(f.acc); acc.name = "Mine"; s.updateAccount(acc);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(role(m, 3, "title").toString(), "Mine");
    }
    // RILL-138: a reset scrolls the sidebar to the top, so rows only come, go and move.
    void sidebarRowsComeAndGoWithoutAReset() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        AccountRecord remote; remote.kind = "freshrss"; remote.name = "FR";
        const qint64 other = rill::AccountFixture::insert(s, remote);
        QList<qint64> folders{0, f.folder}, feeds{f.feedA, f.feedB};
        for (int i = 0; i < 3; ++i) {
            FolderRecord d; d.accountId = f.acc; d.title = QString("Folder %1").arg(i); d.parentId = i == 2 ? folders.last() : 0;
            folders << s.upsertFolder(d);
        }
        const auto add = [&](int i) {
            FeedRecord d; d.accountId = i % 5 ? f.acc : other; d.url = QString("https://x/%1").arg(i); d.title = QString("Feed %1").arg(i);
            if (i % 5 && folders[i % folders.size()]) d.folderId = folders[i % folders.size()];
            feeds << s.upsertFeed(d);
            ParsedItem it; it.guid = QString::number(i); it.title = "x"; it.publishedAt = QDateTime({2025, 9, 1}, {0, 0}, QTimeZone::UTC);
            s.upsertArticles(feeds.last(), {it}, 100);
        };
        for (int i = 0; i < 12; ++i) add(i);

        SidebarModel m(s, ViewFilter::Unread);
        QAbstractItemModelTester tester(&m);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset), removed(&m, &QAbstractItemModel::rowsRemoved), inserted(&m, &QAbstractItemModel::rowsInserted);
        const auto name = [&](int row) { const auto& r = m.rows()[row]; return QString("%1%2 %3 %4 %5").arg(r.kind).arg(r.viewKind).arg(r.itemId).arg(r.accountId).arg(r.depth); };
        const auto names = [&] { QStringList all; for (int i = 0; i < m.rowCount(); ++i) all << name(i); return all; };
        QStringList view = names();                                  // what a list that only hears the signals shows
        bool settled = true;
        connect(&m, &QAbstractItemModel::rowsRemoved, &m, [&](const QModelIndex&, int a, int b) { view.remove(a, b - a + 1); settled = false; });
        connect(&m, &QAbstractItemModel::rowsInserted, &m, [&](const QModelIndex&, int a, int b) { for (int i = a; i <= b; ++i) view.insert(i, name(i)); settled = false; });
        connect(&m, &SidebarModel::structureChanged, &m, [&] { settled = true; });

        // Read to the end while open, then left: its row goes, and nothing else moves.
        m.setHeld(ViewKind::Feed, f.feedB);
        s.markAllRead({ViewKind::Feed, f.feedB}, 1000);
        const int row = m.rowForView(int(ViewKind::Feed), f.feedB);
        QVERIFY(row > 0);
        QCOMPARE(removed.count(), 0);
        m.setHeld(ViewKind::Feed, f.feedA);
        QCOMPARE(removed.count(), 1);
        QCOMPARE(removed[0][1].toInt(), row); QCOMPARE(removed[0][2].toInt(), row);
        QCOMPARE(inserted.count(), 0);

        QRandomGenerator random(138);
        int moves = 0;
        for (int step = 0; step < 400; ++step) {
            const auto feed = feeds[random.bounded(feeds.size())];
            switch (random.bounded(8)) {
            case 0: m.setHeld(ViewKind::Feed, feed); break;
            case 1: s.markAllRead({ViewKind::Feed, feed}, 1000); break;
            case 2: s.setRead(s.articles({ViewKind::Feed, feed})[0].id, false); break;
            case 3: m.setMode(ViewFilter(random.bounded(3))); break;
            case 4: m.setAccountFilter(random.bounded(3) ? 0 : random.bounded(2) ? other : f.acc); break;
            case 5: m.toggleFolder(folders[1 + random.bounded(folders.size() - 1)]); break;
            case 6: if (feeds.size() < 30) add(20 + step); break;
            case 7:
                for (int i = 0, rows = m.rowCount(); i < 10; ++i)
                    moves += m.reorder(random.bounded(rows), random.bounded(rows), QStringList{"before", "after", "inside"}[random.bounded(3)]);
                break;
            }
            QCOMPARE(view, names());
            QCOMPARE(QSet<QString>(view.cbegin(), view.cend()).size(), view.size());
            QVERIFY(settled);
        }
        QVERIFY(moves > 5);
        QCOMPARE(reset.count(), 0);
        // And the rows are the ones a new sidebar builds.
        for (int i = 1; i < folders.size(); ++i) if (m.isCollapsed(folders[i])) m.toggleFolder(folders[i]);
        m.setAccountFilter(0);
        m.setMode(ViewFilter::Unread);
        SidebarModel fresh(s, ViewFilter::Unread);
        QVERIFY(m.rows() == fresh.rows());
    }
    void sidebarRebuildsWhenFeedsChange() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        FeedRecord fc; fc.accountId = f.acc; fc.url = "https://c/feed"; fc.title = "Gamma"; fc.lastError = "boom";
        const qint64 id = s.upsertFeed(fc);
        auto rec = *s.feed(id); rec.lastError = "boom"; s.updateFeed(rec);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(m.rowCount(), 8);
        QCOMPARE(role(m, 7, "hasError").toBool(), true);
        QCOMPARE(role(m, 7, "errorText").toString(), "boom");
    }
    void articleModelViews() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        ArticleListModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setView(int(ViewKind::Feed), f.feedA);
        QCOMPARE(m.rowCount(), 2);
        QCOMPARE(role(m, 0, "title").toString(), "Rust two");
        QCOMPARE(role(m, 0, "feedTitle").toString(), "Alpha");
        QCOMPARE(role(m, 0, "isRead").toBool(), false);
        QCOMPARE(m.viewKind(), int(ViewKind::Feed));
        QCOMPARE(m.viewId(), f.feedA);
        m.setView(int(ViewKind::All), 0);
        QCOMPARE(m.rowCount(), 3);
        QCOMPARE(m.rowForArticle(m.articleIdAt(2)), 2);
        QCOMPARE(m.articleIdAt(99), 0);
    }
    void unreadViewKeepsReadRowsUntilReselected() {
        Store s; QVERIFY(s.open(":memory:"));
        seed(s);
        ArticleListModel m(s);
        m.setView(ViewSelector{ViewKind::All, 0, 0, ViewFilter::Unread});
        QCOMPARE(m.rowCount(), 3);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        QSignalSpy changed(&m, &QAbstractItemModel::dataChanged);
        s.setRead(m.articleIdAt(0), true);
        QCOMPARE(m.rowCount(), 3);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(role(m, 0, "isRead").toBool(), true);
        QCOMPARE(m.nextUnreadRow(0), 1);
        QCOMPARE(m.nextUnreadRow(2), -1);
        m.setView(ViewSelector{ViewKind::All, 0, 0, ViewFilter::Unread});
        QCOMPARE(m.rowCount(), 2);
    }
    void unreadViewKeepsManyRowsAfterMarkAllRead() {
        // More sticky rows than one store query fetches at a time (500) all stay, in order.
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        QList<ParsedItem> items;
        for (int i = 0; i < 600; ++i) {
            ParsedItem it; it.guid = QStringLiteral("m%1").arg(i); it.title = QStringLiteral("Many %1").arg(i);
            it.publishedAt = QDateTime({2025, 8, 1}, {0, 0}, QTimeZone::UTC).addSecs(i * 60);
            items << it;
        }
        s.upsertArticles(f.feedA, items, 100);
        ArticleListModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setView(ViewSelector{ViewKind::All, 0, 0, ViewFilter::Unread});
        while (m.canFetchMore()) m.fetchMore();
        QCOMPARE(m.rowCount(), 603);
        QList<qint64> before;
        for (int i = 0; i < m.rowCount(); ++i) before << m.articleIdAt(i);
        QCOMPARE(s.markAllRead(ViewSelector{ViewKind::All, 0, 0, ViewFilter::Unread}, 100).changed, 603);
        QCOMPARE(m.rowCount(), 603);
        QList<qint64> after;
        for (int i = 0; i < m.rowCount(); ++i) after << m.articleIdAt(i);
        QCOMPARE(after, before);
        for (int i = 0; i < m.rowCount(); ++i) QVERIFY(role(m, i, "isRead").toBool());
    }
    void backgroundChangesInsertAndRemoveRows() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        ArticleListModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setView(int(ViewKind::All), 0);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        QSignalSpy inserted(&m, &QAbstractItemModel::rowsInserted);
        QSignalSpy removed(&m, &QAbstractItemModel::rowsRemoved);
        QSignalSpy count(&m, &ArticleListModel::countChanged);
        const auto day = [](int d) { return QDateTime({2025, 9, d}, {0, 0}, QTimeZone::UTC); };
        ParsedItem top; top.guid = "b2"; top.title = "New"; top.publishedAt = day(9);
        ParsedItem mid; mid.guid = "b3"; mid.title = "Middle"; mid.publishedAt = day(2).addSecs(13 * 3600);   // seed rows publish at noon
        s.upsertArticles(f.feedB, {top, mid}, 200);                  // a sync: new rows on top and in between
        QCOMPARE(reset.count(), 0);
        QCOMPARE(inserted.count(), 2);
        QCOMPARE(m.rowCount(), 5);
        QCOMPARE(count.count(), 1);
        const QStringList order = {"New", "Gardening", "Middle", "Rust two", "Rust one"};
        for (int i = 0; i < order.size(); ++i) QCOMPARE(role(m, i, "title").toString(), order[i]);
        s.setRead(m.articleIdAt(1), true); s.setRead(m.articleIdAt(4), true);
        QVERIFY(s.prune(1, QDateTime::currentSecsSinceEpoch()) == 2);   // retention drops two non-adjacent rows
        QCOMPARE(reset.count(), 0);
        QCOMPARE(removed.count(), 2);
        const QStringList left = {"New", "Middle", "Rust two"};
        QCOMPARE(m.rowCount(), 3);
        for (int i = 0; i < left.size(); ++i) QCOMPARE(role(m, i, "title").toString(), left[i]);
    }
    void reorderedRowsStillReset() {
        Store s; QVERIFY(s.open(":memory:"));
        seed(s);
        const qint64 rlFeed = s.feeds(s.accountByKind("readlater")->id)[0].id;
        s.saveReadLater(rlFeed, "https://old", 1);
        ArticleListModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setView(int(ViewKind::All), 0);
        QCOMPARE(role(m, 3, "url").toString(), "https://old");
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        s.saveReadLater(rlFeed, "https://old", QDateTime::currentSecsSinceEpoch());   // a re-add moves it to the top
        QCOMPARE(reset.count(), 1);
        QCOMPARE(role(m, 0, "url").toString(), "https://old");
    }
    void searchFiltersWithinView() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        ArticleListModel m(s);
        m.setView(int(ViewKind::All), 0);
        m.setSearchQuery("rust");
        QCOMPARE(m.rowCount(), 2);
        m.setView(int(ViewKind::Feed), f.feedB);
        QCOMPARE(m.searchQuery(), QString());
        QCOMPARE(m.rowCount(), 1);
        m.setSearchQuery("rust");
        QCOMPARE(m.rowCount(), 0);
        m.setSearchQuery("");
        QCOMPARE(m.rowCount(), 1);
    }
    void searchHighlightsActualTokens() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        ParsedItem item; item.guid = "hit"; item.title = "<Agentic> story & Café alphabet malpha";
        s.upsertArticles(f.feedA, {item}, 100);
        ArticleListModel model(s);
        model.setSearchQuery("agentc stories cafe alph");
        QCOMPARE(model.count(), 1);
        QCOMPARE(role(model, 0, "highlightedTitle").toString(),
                 "&lt;<b>Agentic</b>&gt; <b>story</b> &amp; <b>Café</b> <b>alphabet</b> malpha");
    }

    void publisherHighlightDelimitersStayEscaped() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        ParsedItem item; item.guid = "guard"; item.title = "<Guard>\001title\002";
        s.upsertArticles(f.feedA, {item}, 100);
        ArticleListModel model(s);
        model.setSearchQuery("guard");
        QCOMPARE(model.count(), 1);
        QCOMPARE(role(model, 0, "highlightedTitle").toString(), item.title.toHtmlEscaped());
    }

    void correctionReplacesClearedSelection() {
        for (auto filter : {ViewFilter::All, ViewFilter::Unread}) {
            Store s; QVERIFY(s.open(":memory:"));
            const auto f = seed(s);
            const ViewSelector view{ViewKind::Feed, f.feedA, f.acc, filter};
            QList<ParsedItem> articles;
            for (int i = 0; i <= 500; ++i) {
                ParsedItem item; item.guid = QString::number(i);
                item.title = i ? "Agentic " + item.guid : "Agentc";
                item.publishedAt = QDateTime::fromSecsSinceEpoch(1700000000 + i);
                articles << item;
            }
            QCOMPARE(s.upsertArticles(f.feedA, articles, 100).inserted, 501);
            ArticleListModel model(s);
            model.setView(view);
            model.setSearchQuery("agentc");
            QCOMPARE(model.count(), 1);
            const auto literal = model.articleIdAt(0);
            model.setCurrentArticle(literal);
            s.setRead(literal, true);
            model.clearRead();
            const auto row = model.navigationRow(model.rowForArticle(literal)) + 1;
            model.ensureRow(row);
            QCOMPARE(model.count(), 200);
            QCOMPARE(model.rows().at(row).title, "Agentic 500");
            while (model.canFetchMore()) model.fetchMore();
            QCOMPARE(model.count(), 500);
            for (int i = 0; i < 500; ++i)
                QCOMPARE(model.rows()[i].title, "Agentic " + QString::number(500 - i));
        }
    }

    void changedCorrectionPreservesSurvivingAnchor() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        ParsedItem item; item.guid = "plural"; item.title = "Agentcs report";
        s.upsertArticles(f.feedA, {item}, 100);
        item.guid = "literal"; item.title = "Agentc";
        s.upsertArticles(f.feedB, {item}, 101);
        QList<ParsedItem> articles;
        for (int i = 0; i < 500; ++i) {
            item.guid = QString::number(i);
            item.title = "Agentic report " + item.guid;
            articles << item;
        }
        QCOMPARE(s.upsertArticles(f.feedA, articles, 102).inserted, 500);
        ArticleListModel model(s);
        model.setSearchQuery("agentc report");
        QCOMPARE(model.count(), 1);
        const auto anchor = model.articleIdAt(0);
        model.setScrollAnchor(0);
        s.removeFeed(f.feedB);
        QCOMPARE(model.count(), ArticlePage::size);
        QCOMPARE(model.rowForArticle(anchor), ArticlePage::size - 1);
        while (model.fetchNewer()) {}
        QCOMPARE(model.count(), 501);
        QCOMPARE(model.rows().first().title, "Agentic report 499");
    }

    void externalUnreadRevivesClearedSearchHit() {
        QTemporaryDir dir;
        const auto path = dir.filePath("hidden.db");
        Store s; QVERIFY(s.open(path));
        const auto f = seed(s);
        Store other; QVERIFY(other.open(path));
        ParsedItem item; item.guid = "hit"; item.title = "Agentic";
        s.upsertArticles(f.feedA, {item}, 100);
        const ViewSelector view{ViewKind::Feed, f.feedA};
        ArticleListModel model(s);
        model.setView(view);
        model.setSearchQuery("agentc");
        QCOMPARE(model.count(), 1);
        const auto id = model.articleIdAt(0);
        s.setRead(id, true);
        model.clearRead();
        QCOMPARE(model.count(), 0);
        other.setRead(id, false);
        model.reload();
        QCOMPARE(model.count(), 1);
        QCOMPARE(model.articleIdAt(0), id);
        QCOMPARE(s.unreadSnapshot(view, 100, model.search()).keys(), QList<qint64>{id});
        s.setRead(id, true);
        model.clearRead();
        other.setRead(id, false);
        model.setSearchQuery("agentic");
        QCOMPARE(model.count(), 1);
    }

    void correctedHitStaysVisibleAfterActivation() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        ParsedItem item; item.guid = "hit"; item.title = "Agentic";
        s.upsertArticles(f.feedA, {item}, 100);
        const ViewSelector view{ViewKind::Feed, f.feedA, f.acc, ViewFilter::Unread};
        ArticleListModel model(s);
        model.setView(view);
        model.setSearchQuery("agentc");
        QCOMPARE(model.count(), 1);
        const auto id = model.articleIdAt(0);
        s.setRead(id, true);
        QCOMPARE(model.count(), 1);
        item.guid = "outside"; item.title = "Agentc";
        s.upsertArticles(f.feedB, {item}, 101);
        QCOMPARE(model.count(), 1);
        QCOMPARE(model.articleIdAt(0), id);
        QCOMPARE(role(model, 0, "highlightedTitle").toString(), "<b>Agentic</b>");
        QVERIFY(s.unreadSnapshot(view, 101, model.search()).isEmpty());
        model.clearRead();
        QCOMPARE(model.count(), 0);
    }

    void filteredVocabularyFollowsFlagChanges() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        ParsedItem item; item.guid = "1"; item.title = "Agentic";
        s.upsertArticles(f.feedA, {item}, 100);
        item.guid = "2"; item.title = "Agentc";
        s.upsertArticles(f.feedA, {item}, 101);
        const ViewSelector view{ViewKind::Feed, f.feedA, f.acc, ViewFilter::Unread};
        ArticleListModel model(s);
        model.setView(view);
        model.setSearchQuery("agentc");
        QCOMPARE(model.count(), 1);
        const auto exact = model.articleIdAt(0);
        s.setRead(exact, true);
        QCOMPARE(model.count(), 1); // The visible exact word still wins until cleared.
        QCOMPARE(model.articleIdAt(0), exact);
        QVERIFY(s.unreadSnapshot(view, 101, model.search()).isEmpty());
        model.clearRead();
        QCOMPARE(model.count(), 1);
        QCOMPARE(s.unreadSnapshot(view, 101, model.search()).size(), 1);
        QVERIFY(model.articleIdAt(0) != exact);
        s.setRead(exact, false);
        QCOMPARE(model.count(), 1);
        QCOMPARE(model.articleIdAt(0), exact);
        QCOMPARE(s.unreadSnapshot(view, 101, model.search()).keys(), QList<qint64>{exact});
    }

    void failedVocabularyReadKeepsWindowAndRetries() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        ParsedItem item; item.guid = "hit"; item.title = "Agentic";
        s.upsertArticles(f.feedA, {item}, 100);
        ArticleListModel model(s);
        model.setSearchQuery("agentc");
        QCOMPARE(model.count(), 1);
        ArticleListModel empty(s);
        empty.setSearchQuery("absent");
        QCOMPARE(empty.count(), 0);
        QVERIFY(!empty.loadFailed());
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().filter("rill_").first()));
        QVERIFY(q.exec("ALTER TABLE temp.search_terms RENAME TO offline"));
        QVERIFY(q.exec("CREATE TEMP TABLE search_terms(unavailable)"));
        empty.reload();
        QVERIFY(empty.loadFailed());
        model.reload();
        QVERIFY(model.loadFailed());
        QCOMPARE(model.count(), 1);
        QCOMPARE(s.unreadCount(model.view(), model.search()), 1);
        ArticleListModel retry(s);
        retry.setSearchQuery("agentc");
        QVERIFY(retry.loadFailed());
        QCOMPARE(retry.count(), 0);
        QVERIFY(q.exec("DROP TABLE temp.search_terms"));
        QVERIFY(q.exec("ALTER TABLE temp.offline RENAME TO search_terms"));
        empty.reload();
        QVERIFY(!empty.loadFailed());
        QCOMPARE(empty.count(), 0);
        model.reload();
        QVERIFY(!model.loadFailed());
        retry.reload();
        QVERIFY(!retry.loadFailed());
        QCOMPARE(retry.count(), 1);
        QCOMPARE(retry.articleIdAt(0), model.articleIdAt(0));
    }

    void searchUsesOneVocabularyUntilRefresh() {
        QTemporaryDir dir;
        const auto path = dir.filePath("pages.db");
        Store s; QVERIFY(s.open(path));
        const auto f = seed(s);
        Store other; QVERIFY(other.open(path));
        const ViewSelector view{ViewKind::All};
        QList<ParsedItem> items;
        for (int i = 0; i < 401; ++i) {
            ParsedItem item; item.guid = QString::number(i); item.title = "Agentic report";
            items << item;
        }
        QCOMPARE(s.upsertArticles(f.feedA, items, 100).inserted, 401);
        ArticleListModel model(s);
        model.setView(view);
        model.setSearchQuery("agentc report");
        QCOMPARE(model.count(), 200);
        const auto first = model.articleIdAt(0);
        ParsedItem exact; exact.guid = "new"; exact.title = "Agentc";
        QCOMPARE(other.upsertArticles(f.feedB, {exact}, 101).inserted, 1);
        model.fetchMore();
        QCOMPARE(model.count(), 400);
        QCOMPARE(model.articleIdAt(0), first);
        QCOMPARE(s.unreadCount(view, model.search()), 401);
        QCOMPARE(s.unreadSnapshot(view, 101, model.search()).size(), 401);
        QCOMPARE(model.nextUnreadRow(399), 400);
        model.reload();
        QCOMPARE(model.count(), 0);
        QCOMPARE(s.unreadCount(view, model.search()), 0);
        other.removeFeed(f.feedB);
        QCOMPARE(s.unreadSnapshot(view, 101, model.search()).size(), 0);
        model.reload();
        QCOMPARE(model.count(), 200);
        QCOMPARE(model.articleIdAt(0), first);
        QCOMPARE(s.unreadCount(view, model.search()), 401);
    }

    void refreshReevaluatesTitleWhenOnlyVocabularyChanges() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        ParsedItem item; item.guid = "hit"; item.title = "Agentic"; item.contentHtml = "Agentcs report";
        s.upsertArticles(f.feedA, {item}, 100);
        ArticleListModel model(s);
        model.setView({ViewKind::All});
        model.setSearchQuery("agentc report");
        QCOMPARE(role(model, 0, "highlightedTitle").toString(), "<b>Agentic</b>");
        // An exact token disables the correction. The body still matches the plural.
        item.guid = "exact"; item.title = "Agentc"; item.contentHtml.clear();
        s.upsertArticles(f.feedB, {item}, 100);
        QCOMPARE(model.count(), 1);
        QCOMPARE(role(model, 0, "highlightedTitle").toString(), "Agentic");
        model.setExactSearch(true);
        QCOMPARE(model.count(), 0);
        s.removeFeed(f.feedB);
        QCOMPARE(model.count(), 0);
        model.setExactSearch(false);
        QCOMPARE(role(model, 0, "highlightedTitle").toString(), "<b>Agentic</b>");
    }

    void searchHighlightsTitle() {
        Store s; QVERIFY(s.open(":memory:"));
        seed(s);
        ArticleListModel m(s);
        m.setView(int(ViewKind::All), 0);
        // No active search: highlightedTitle is just the (escaped) title, no <b>.
        QCOMPARE(role(m, 0, "highlightedTitle").toString(), role(m, 0, "title").toString());
        QVERIFY(!role(m, 0, "highlightedTitle").toString().contains("<b>"));
        m.setSearchQuery("rust");
        QCOMPARE(m.rowCount(), 2);
        QVERIFY2(role(m, 0, "highlightedTitle").toString().contains("<b>Rust</b>"), qPrintable(role(m, 0, "highlightedTitle").toString()));
        QVERIFY2(role(m, 1, "highlightedTitle").toString().contains("<b>Rust</b>"), qPrintable(role(m, 1, "highlightedTitle").toString()));
    }
    void searchHighlightEscapesEachPiece() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "L"; const qint64 acc = s.addAccount(a);
        FeedRecord fd; fd.accountId = acc; fd.url = "https://x"; fd.title = "X"; const qint64 feed = s.upsertFeed(fd);
        ParsedItem i; i.guid = "g"; i.title = "Say \"hi\" & <bye>"; i.contentHtml = "<p>the text</p>"; s.upsertArticles(feed, {i}, 1);
        ArticleListModel m(s);
        m.setView(int(ViewKind::All), 0);
        m.setSearchQuery("t");                                       // matches the body only; must not split &quot;
        QCOMPARE(m.rowCount(), 1);
        QCOMPARE(role(m, 0, "highlightedTitle").toString(), "Say &quot;hi&quot; &amp; &lt;bye&gt;");
        m.setSearchQuery("bye");
        QCOMPARE(role(m, 0, "highlightedTitle").toString(), "Say &quot;hi&quot; &amp; &lt;<b>bye</b>&gt;");
        m.setSearchQuery("hi say");
        QCOMPARE(role(m, 0, "highlightedTitle").toString(), "<b>Say</b> &quot;<b>hi</b>&quot; &amp; &lt;bye&gt;");
    }
    void starredListKeepsUnstarredRowsSticky() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        const auto rows = s.articles({ViewKind::Feed, f.feedA});
        s.setStarred(rows[0].id, true); s.setStarred(rows[1].id, true);
        s.setRead(rows[1].id, true);                                 // read but starred: listed
        ArticleListModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setView(ViewSelector{ViewKind::All, 0, 0, ViewFilter::Starred});
        QCOMPARE(m.rowCount(), 2);
        QSignalSpy removed(&m, &QAbstractItemModel::rowsRemoved);
        s.setStarred(rows[0].id, false);                             // unstarring keeps the row until the view changes
        QCOMPARE(m.rowCount(), 2);
        QCOMPARE(removed.count(), 0);
        QCOMPARE(role(m, 0, "isStarred").toBool(), false);
        m.setSearchQuery("rust");                                    // a search in the same view keeps it too
        QCOMPARE(m.rowCount(), 2);
        m.setSearchQuery("");
        m.setView(ViewSelector{ViewKind::All, 0, 0, ViewFilter::Starred});
        QCOMPARE(m.rowCount(), 1);
        m.setView(int(ViewKind::Feed), f.feedB);                    // the int overload keeps the filter
        QCOMPARE(m.view().filter, ViewFilter::Starred);
        QCOMPARE(m.rowCount(), 0);
    }
    void filteredSearchFindsOldHitsBehindNewerOnes() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        QList<ParsedItem> items;
        for (int i = 0; i < ArticlePage::size + 10; ++i) {
            ParsedItem it; it.guid = "n" + QString::number(i); it.title = "Rust news " + QString::number(i);
            it.publishedAt = QDateTime({2026, 1, 1}, {0, 0}, QTimeZone::UTC).addSecs(i);
            items << it;
        }
        s.upsertArticles(f.feedB, items, 200);                       // far more newer matches than the list holds
        const qint64 old = s.articles({ViewKind::Feed, f.feedA}).last().id;   // "Rust one", the oldest
        s.setStarred(old, true);
        ArticleListModel m(s);
        m.setView(ViewSelector{ViewKind::All, 0, 0, ViewFilter::Starred});
        m.setSearchQuery("rust");
        QCOMPARE(m.rowCount(), 1);
        QCOMPARE(m.articleIdAt(0), old);
        s.setStarred(old, false);                                    // sticky, also when it is that old
        QCOMPARE(m.rowCount(), 1);
        m.setSearchQuery("");
        m.setSearchQuery("rust");
        QCOMPARE(m.rowCount(), 1);
    }
    void unreadSearchKeepsReadRowsSticky() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        s.setRead(s.articles({ViewKind::Feed, f.feedB})[0].id, true);   // read before the view opened: not sticky
        ArticleListModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setView(ViewSelector{ViewKind::All, 0, 0, ViewFilter::Unread});
        m.setSearchQuery("gardening");
        QCOMPARE(m.rowCount(), 0);
        m.setSearchQuery("rust");
        QCOMPARE(m.rowCount(), 2);
        const qint64 first = m.articleIdAt(0), second = m.articleIdAt(1);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        QSignalSpy removed(&m, &QAbstractItemModel::rowsRemoved);
        s.setRead(first, true);                                      // activating a result
        QCOMPARE(m.rowCount(), 2);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(removed.count(), 0);
        QCOMPARE(m.articleIdAt(0), first);
        QCOMPARE(m.articleIdAt(1), second);
        QCOMPARE(role(m, 0, "isRead").toBool(), true);
        m.setSearchQuery("");                                        // the read result stays until the view is reselected
        QCOMPARE(m.rowCount(), 2);
        QCOMPARE(m.articleIdAt(0), first);
        m.setView(ViewSelector{ViewKind::All, 0, 0, ViewFilter::Unread});
        QCOMPARE(m.rowCount(), 1);
    }
    void renamedFeedRepaintsArticleRows() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        ArticleListModel m(s);
        m.setView(int(ViewKind::All), 0);
        QCOMPARE(role(m, 0, "feedTitle").toString(), "Beta");
        QSignalSpy changed(&m, &QAbstractItemModel::dataChanged);
        auto beta = *s.feed(f.feedB); beta.title = "Beta 2"; s.updateFeed(beta);
        QCOMPARE(role(m, 0, "feedTitle").toString(), "Beta 2");
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed[0][0].toModelIndex().row(), 0);
        QVERIFY(changed[0][2].value<QList<int>>().contains(ArticleListModel::FeedTitleRole));
    }
    // An icon downloads after its articles are listed. Rows, order and selection stay in place.
    void savedFeedIconRepaintsArticleRows() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        auto beta = *s.feed(f.feedB); beta.siteUrl = "https://b/"; s.updateFeed(beta);
        ArticleListModel m(s);
        m.setView(int(ViewKind::All), 0);
        const int rows = m.rowCount();
        QVERIFY(rows > 1);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        QSignalSpy changed(&m, &QAbstractItemModel::dataChanged);
        QVERIFY(s.setFeedIcon(*s.feed(f.feedB), "/icons/beta.ico"));
        for (int i = 0; i < rows; ++i) {
            const bool beta = role(m, i, "feedId").toLongLong() == f.feedB;
            QCOMPARE(role(m, i, "iconPath").toString(), beta ? QString("/icons/beta.ico") : QString());
        }
        QCOMPARE(reset.count(), 0);
        QVERIFY(!changed.isEmpty());
        for (const auto& c : changed) {
            QCOMPARE(role(m, c[0].toModelIndex().row(), "feedId").toLongLong(), f.feedB);
            QCOMPARE(c[2].value<QList<int>>(), QList<int>{ArticleListModel::IconPathRole});
        }
        // A refresh that leaves the icon alone repaints nothing.
        changed.clear();
        beta = *s.feed(f.feedB); beta.etag = "next"; s.updateFeedState(beta);
        QCOMPARE(changed.count(), 0);
        // An address edit clears the icon with the rest of the feed.
        beta.iconPath.clear(); s.updateFeed(beta);
        QCOMPARE(role(m, 0, "iconPath").toString(), QString());
        QCOMPARE(changed.count(), 1);
        // A list opened later starts with the stored icon.
        QVERIFY(s.setFeedIcon(*s.feed(f.feedB), "/icons/new.ico"));
        ArticleListModel later(s);
        later.setView(int(ViewKind::Feed), f.feedB);
        QCOMPARE(role(later, 0, "iconPath").toString(), "/icons/new.ico");
    }
    static QStringList titles(const SidebarModel& m) {
        QStringList out;
        for (int i = 0; i < m.rowCount(); ++i) out << role(m, i, "title").toString();
        return out;
    }
    void sidebarTopRowFollowsMode() {
        Store s; QVERIFY(s.open(":memory:"));
        seed(s);
        SidebarModel m(s);
        QCOMPARE(m.mode(), ViewFilter::All);
        QCOMPARE(role(m, 0, "title").toString(), "All Articles");
        m.setMode(ViewFilter::Unread);
        QCOMPARE(m.mode(), ViewFilter::Unread);
        QCOMPARE(role(m, 0, "title").toString(), "All Unread");
        QCOMPARE(role(m, 0, "viewKind").toInt(), int(ViewKind::All));
        m.setMode(ViewFilter::Starred);
        QCOMPARE(role(m, 0, "title").toString(), "All Starred");
        QCOMPARE(m.rowForView(int(ViewKind::All), 0), 0);
        QCOMPARE(m.rowForView(int(ViewKind::Today), 0), 1);
        QCOMPARE(m.rowForView(int(ViewKind::ReadLater), 0), 2);
    }
    void sidebarListsTagsUnderReadLater() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        const auto rl = *s.accountByKind("readlater");
        const auto rlFeed = s.feeds(rl.id).first().id;
        const auto unread = s.saveReadLater(rlFeed, "https://saved.example/1", 100);
        const auto read = s.saveReadLater(rlFeed, "https://saved.example/2", 200);
        s.setRead(read, true);
        const auto zeta = s.tagArticle(unread, "Zeta").id;
        QCOMPARE(s.tagArticle(read, "zeta").id, zeta);
        const auto alpha = s.tagArticle(read, "alpha").id;
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        QCOMPARE(titles(m), QStringList({"All Articles", "Today", "Read Later", "alpha", "Zeta", "Local", "Tech", "Alpha", "Beta"}));
        const int tagRow = m.rowForView(int(ViewKind::Tag), zeta);
        QCOMPARE(tagRow, 4);
        QCOMPARE(role(m, tagRow, "kind").toString(), "tag");
        QCOMPARE(role(m, tagRow, "depth").toInt(), 1);
        QCOMPARE(role(m, tagRow, "itemId").toLongLong(), zeta);
        QCOMPARE(role(m, tagRow, "unreadCount").toInt(), 1);
        QCOMPARE(role(m, 3, "unreadCount").toInt(), 0);
        QCOMPARE(role(m, 2, "unreadCount").toInt(), 1);              // Read Later counts each article once
        QVERIFY(m.contains(ViewKind::Tag, zeta));
        QVERIFY(!m.contains(ViewKind::Tag, 999));
        QVERIFY(m.shows(ViewKind::Tag, alpha));
        QCOMPARE(m.nextSelectableRow(2, 1), 3);
        QVERIFY(!m.canDrag(tagRow));

        // Unread and Starred leave out a tag with nothing to show, unless it is held.
        m.setMode(ViewFilter::Unread);
        QCOMPARE(titles(m).mid(0, 5), QStringList({"All Unread", "Today", "Read Later", "Zeta", "Local"}));
        QVERIFY(!m.shows(ViewKind::Tag, alpha));
        QVERIFY(m.contains(ViewKind::Tag, alpha));
        m.setHeld(ViewKind::Tag, alpha);
        QCOMPARE(m.rowForView(int(ViewKind::Tag), alpha), 3);
        QCOMPARE(m.heldTitle(), "alpha");
        m.setHeld(ViewKind::Tag, zeta);
        s.setRead(unread, true);                                     // read to zero under the cursor: stays
        QCOMPARE(m.heldTitle(), "Zeta");
        QCOMPARE(m.rowForView(int(ViewKind::Tag), zeta), 3);
        QCOMPARE(role(m, 3, "unreadCount").toInt(), 0);
        QCOMPARE(m.rowForView(int(ViewKind::Tag), alpha), -1);
        m.setMode(ViewFilter::Starred);
        QCOMPARE(m.rowForView(int(ViewKind::Tag), zeta), -1);
        s.setStarred(read, true);
        QCOMPARE(m.rowForView(int(ViewKind::Tag), zeta), 4);
        QCOMPARE(role(m, 4, "unreadCount").toInt(), 1);
        m.setMode(ViewFilter::All);

        // Another account's filter leaves no tag rows; Read Later's keeps them.
        m.setAccountFilter(f.acc);
        QCOMPARE(m.rowForView(int(ViewKind::Tag), zeta), -1);
        QVERIFY(!m.contains(ViewKind::Tag, zeta));
        m.setAccountFilter(rl.id);
        QCOMPARE(m.rowForView(int(ViewKind::Tag), zeta), 4);
        m.setAccountFilter(0);

        // Renames, merges and removals rebuild the rows, which stay sorted by name.
        QVERIFY(s.renameTag(alpha, "Omega").ok());
        QCOMPARE(titles(m).mid(3, 2), QStringList({"Omega", "Zeta"}));
        QVERIFY(s.mergeTags(alpha, zeta));
        QCOMPARE(titles(m).mid(2, 3), QStringList({"Read Later", "Zeta", "Local"}));
        QCOMPARE(role(m, 3, "unreadCount").toInt(), 0);
        QVERIFY(!m.contains(ViewKind::Tag, alpha));
        QVERIFY(s.removeTag(zeta));
        QCOMPARE(titles(m).mid(2, 2), QStringList({"Read Later", "Local"}));
        QCOMPARE(s.articles({ViewKind::ReadLater}).size(), 2);
    }
    void sidebarUnreadModeHidesEmptyFeeds() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        s.setRead(s.articles({ViewKind::Feed, f.feedB})[0].id, true);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setMode(ViewFilter::Unread);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Alpha"}));
        QVERIFY(m.shows(ViewKind::Feed, f.feedA));
        QVERIFY(!m.shows(ViewKind::Feed, f.feedB));
        QVERIFY(m.shows(ViewKind::Folder, f.folder));
        QVERIFY(m.shows(ViewKind::ReadLater, 0));
        for (const auto& a : s.articles({ViewKind::Feed, f.feedA})) s.setRead(a.id, true);
        m.setMode(ViewFilter::Unread);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later"}));   // no empty account header or folder
        QVERIFY(!m.shows(ViewKind::Folder, f.folder));
        m.setMode(ViewFilter::All);
        QCOMPARE(m.rowCount(), 7);
        QVERIFY(m.shows(ViewKind::Feed, f.feedB));
    }
    void sidebarHeldFeedStaysUntilLeft() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setMode(ViewFilter::Unread);
        m.setHeld(ViewKind::Feed, f.feedA);                          // Alpha is open in the article list
        const int row = m.rowForView(int(ViewKind::Feed), f.feedA);
        QVERIFY(row >= 0);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        for (const auto& a : s.articles({ViewKind::Feed, f.feedA})) s.setRead(a.id, true);
        QCOMPARE(m.rowForView(int(ViewKind::Feed), f.feedA), row);   // read to zero under the cursor: stays, badge gone
        QCOMPARE(role(m, row, "unreadCount").toInt(), 0);
        QVERIFY(m.shows(ViewKind::Feed, f.feedA));
        QVERIFY(m.shows(ViewKind::Folder, f.folder));
        QCOMPARE(reset.count(), 0);
        m.setHeld(ViewKind::Feed, f.feedB);                          // leaving it: Alpha and its folder go
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Beta"}));
        QVERIFY(!m.shows(ViewKind::Feed, f.feedA));
        QVERIFY(!m.shows(ViewKind::Folder, f.folder));
        ParsedItem fresh; fresh.guid = "a9"; fresh.title = "New"; fresh.publishedAt = QDateTime({2025, 9, 9}, {12, 0}, QTimeZone::UTC);
        s.upsertArticles(f.feedA, {fresh}, 200);                     // a sync brings something to show
        QVERIFY(m.rowForView(int(ViewKind::Feed), f.feedA) >= 0);
        QCOMPARE(m.rowForView(int(ViewKind::Folder), f.folder), 4);
    }
    void sidebarFeedReadToZeroHidesWhenNotHeld() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setMode(ViewFilter::Unread);                               // the top row is open: nothing held
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        const auto alpha = s.articles({ViewKind::Feed, f.feedA});
        s.setRead(alpha[0].id, true);                                // one unread left: counts change in place
        QCOMPARE(reset.count(), 0);
        QCOMPARE(role(m, m.rowForView(int(ViewKind::Feed), f.feedA), "unreadCount").toInt(), 1);
        s.setRead(s.articles({ViewKind::Feed, f.feedB})[0].id, true);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Alpha"}));
        QVERIFY(!m.shows(ViewKind::Feed, f.feedB));
        s.setRead(alpha[1].id, true);                                // the folder's last shown feed: the folder and header go too
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later"}));
        QVERIFY(!m.shows(ViewKind::Folder, f.folder));
    }
    void sidebarHeldFolderKeepsItsRowNotItsFeeds() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        FeedRecord fc; fc.accountId = f.acc; fc.folderId = f.folder; fc.url = "https://c/feed"; fc.title = "Gamma";
        const qint64 feedC = s.upsertFeed(fc);
        ParsedItem c1; c1.guid = "c1"; c1.title = "Gamma one"; c1.publishedAt = QDateTime({2025, 9, 4}, {12, 0}, QTimeZone::UTC);
        s.upsertArticles(feedC, {c1}, 100);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setMode(ViewFilter::Unread);
        m.setHeld(ViewKind::Folder, f.folder);                       // the folder is open
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Alpha", "Gamma", "Beta"}));
        for (const auto& a : s.articles({ViewKind::Feed, f.feedA})) s.setRead(a.id, true);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Gamma", "Beta"}));   // its feeds follow the rule
        s.setRead(s.articles({ViewKind::Feed, feedC})[0].id, true);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Beta"}));   // the held folder stays, empty
        QVERIFY(m.shows(ViewKind::Folder, f.folder));
        m.setHeld(ViewKind::All, 0);                                 // leaving it: the folder goes
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Beta"}));
        QVERIFY(!m.shows(ViewKind::Folder, f.folder));
    }
    void sidebarHeldFeedInsideAFolderKeepsTheFolder() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setMode(ViewFilter::Unread);
        m.setHeld(ViewKind::Feed, f.feedA);
        for (const auto& a : s.articles({ViewKind::Feed, f.feedA})) s.setRead(a.id, true);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Alpha", "Beta"}));
        m.toggleFolder(f.folder);                                    // collapsed, the folder still stands for the held feed
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Beta"}));
        m.toggleFolder(f.folder);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Alpha", "Beta"}));
        m.setHeld(ViewKind::Folder, f.folder);                       // up to the folder: Alpha goes, the folder stays
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Beta"}));
    }
    void sidebarSetHeldRebuildsOnlyWhenRowsChange() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setMode(ViewFilter::Unread);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        QSignalSpy changed(&m, &QAbstractItemModel::dataChanged);
        m.setHeld(ViewKind::Feed, f.feedA);                          // shown anyway: nothing to redo
        m.setHeld(ViewKind::Folder, f.folder);
        m.setHeld(ViewKind::Feed, f.feedB);
        m.setHeld(ViewKind::ReadLater, 0);
        m.setHeld(ViewKind::All, 0);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(changed.count(), 0);
        m.setMode(ViewFilter::All);
        reset.clear();
        for (const auto& a : s.articles({ViewKind::Feed, f.feedA})) s.setRead(a.id, true);
        m.setHeld(ViewKind::Feed, f.feedA);                          // All mode shows everything: holding changes nothing
        m.setHeld(ViewKind::All, 0);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(m.rowCount(), 7);
    }
    void sidebarModeSetDropsTheHold() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        m.setMode(ViewFilter::Unread);
        m.setHeld(ViewKind::Feed, f.feedB);
        s.setRead(s.articles({ViewKind::Feed, f.feedB})[0].id, true);
        QVERIFY(m.shows(ViewKind::Feed, f.feedB));
        m.setMode(ViewFilter::Unread);                               // a mode set decides afresh; the caller holds again what stays
        QVERIFY(!m.shows(ViewKind::Feed, f.feedB));
        QCOMPARE(m.rowForView(int(ViewKind::Feed), f.feedB), -1);
    }
    void sidebarStarredModeBadgesAndRows() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        const qint64 a = s.articles({ViewKind::Feed, f.feedA})[0].id;
        s.setStarred(a, true); s.setRead(a, true);                  // starred and read: still listed and counted
        SidebarModel m(s);
        m.setMode(ViewFilter::Starred);
        QCOMPARE(titles(m), QStringList({"All Starred", "Today", "Read Later", "Local", "Tech", "Alpha"}));
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 1);
        QCOMPARE(role(m, 2, "unreadCount").toInt(), 0);
        QCOMPARE(role(m, 4, "unreadCount").toInt(), 1);
        QCOMPARE(role(m, 5, "unreadCount").toInt(), 1);
        m.setHeld(ViewKind::Feed, f.feedA);
        s.setStarred(a, false);                                     // unstarred while open: the row stays, its badge goes
        QCOMPARE(m.rowCount(), 6);
        QCOMPARE(role(m, 5, "unreadCount").toInt(), 0);
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 0);
        m.setHeld(ViewKind::All, 0);                                // left: Alpha, its folder and header go
        QCOMPARE(titles(m), QStringList({"All Starred", "Today", "Read Later"}));
        const qint64 b = s.articles({ViewKind::Feed, f.feedB})[0].id;
        s.setStarred(b, true);
        QCOMPARE(titles(m), QStringList({"All Starred", "Today", "Read Later", "Local", "Beta"}));
        s.setStarred(b, false);                                     // unstarred while not open: hides at once
        QCOMPARE(titles(m), QStringList({"All Starred", "Today", "Read Later"}));
    }
    void sidebarCollapsedFolderInUnreadMode() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        FeedRecord empty; empty.accountId = f.acc; empty.folderId = f.folder; empty.url = "https://e/feed"; empty.title = "Empty";
        s.upsertFeed(empty);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setMode(ViewFilter::Unread);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Alpha", "Beta"}));
        m.toggleFolder(f.folder);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Beta"}));
        m.toggleFolder(f.folder);                                    // expanding brings back only what the mode shows
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Alpha", "Beta"}));
        m.toggleFolder(f.folder);
        for (const auto& a : s.articles({ViewKind::Feed, f.feedA})) s.setRead(a.id, true);
        m.setMode(ViewFilter::Unread);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Beta"}));
    }
    void sidebarShowsFailingFeedsInEveryMode() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        s.setRead(s.articles({ViewKind::Feed, f.feedB})[0].id, true);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setMode(ViewFilter::Unread);
        QCOMPARE(m.rowForView(int(ViewKind::Feed), f.feedB), -1);
        auto beta = *s.feed(f.feedB); beta.lastError = "HTTP 404"; s.updateFeedState(beta);   // a fetch fails
        const int row = m.rowForView(int(ViewKind::Feed), f.feedB);
        QVERIFY(row >= 0);                                           // its error, Retry and Remove stay reachable
        QCOMPARE(role(m, row, "hasError").toBool(), true);
        m.setMode(ViewFilter::Starred);                              // nothing starred, but still failing
        QVERIFY(m.rowForView(int(ViewKind::Feed), f.feedB) >= 0);
        QVERIFY(m.shows(ViewKind::Feed, f.feedB));
        m.setMode(ViewFilter::Unread);
        m.setHeld(ViewKind::Feed, f.feedB);
        m.setHeld(ViewKind::All, 0);                                 // left, read down, but failing: stays
        QVERIFY(m.rowForView(int(ViewKind::Feed), f.feedB) >= 0);
        beta.lastError.clear(); s.updateFeedState(beta);             // fixed, and nothing unread: it goes
        QCOMPARE(m.rowForView(int(ViewKind::Feed), f.feedB), -1);
        QVERIFY(!m.shows(ViewKind::Feed, f.feedB));
    }
    void sidebarAccountFilterScopesRows() {
        Store s; QVERIFY(s.open(":memory:"));
        seed(s);
        AccountRecord b; b.kind = "freshrss"; b.name = "FR"; const qint64 accB = rill::AccountFixture::insert(s, b);
        FeedRecord fb; fb.accountId = accB; fb.url = "https://fr/feed"; fb.title = "FR feed"; s.upsertFeed(fb);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        QCOMPARE(m.rowCount(), 9);                                   // 2 smart + Local(+Tech, Alpha, Beta) + FR(+FR feed)
        m.setAccountFilter(accB);
        QCOMPARE(m.accountFilter(), accB);
        QCOMPARE(m.rowCount(), 5);                                   // 2 smart + FR header + FR feed
        QCOMPARE(role(m, 3, "title").toString(), "FR");
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 0);              // top row count scoped to FR (no articles)
        m.setAccountFilter(0);
        QCOMPARE(m.rowCount(), 9);
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 3);
    }
    void sidebarFolderCollapseUsesRemoveAndInsertRanges() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        QSignalSpy removed(&m, &QAbstractItemModel::rowsRemoved);
        QSignalSpy inserted(&m, &QAbstractItemModel::rowsInserted);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        QCOMPARE(role(m, 4, "expanded").toBool(), true);
        m.toggleFolder(f.folder);
        QCOMPARE(m.rowCount(), 6);                                   // Alpha hidden
        QCOMPARE(removed.count(), 1);
        QCOMPARE(removed[0][1].toInt(), 5); QCOMPARE(removed[0][2].toInt(), 5);
        QCOMPARE(role(m, 4, "expanded").toBool(), false);
        QVERIFY(m.isCollapsed(f.folder));
        QCOMPARE(role(m, 5, "title").toString(), "Beta");
        m.toggleFolder(f.folder);
        QCOMPARE(m.rowCount(), 7);
        QCOMPARE(inserted.count(), 1);
        QCOMPARE(role(m, 5, "title").toString(), "Alpha");
        QCOMPARE(reset.count(), 0);
        s.upsertFeed([&] { FeedRecord g; g.accountId = f.acc; g.url = "https://g/feed"; g.title = "Gamma"; return g; }());
        QCOMPARE(inserted.count(), 2);                               // a new feed comes in alone too
        QCOMPARE(reset.count(), 0);
        m.toggleFolder(f.folder);
        QCOMPARE(m.rowCount(), 7);                                   // Alpha hidden again after rebuild keeps collapsed state
    }
    void sidebarExpansionFollowsExternalMove() {
        QTemporaryDir dir;
        const auto path = dir.filePath("expand.db");
        Store s; QVERIFY(s.open(path));
        const Fx f = seed(s);
        SidebarModel m(s, ViewFilter::Unread);
        QAbstractItemModelTester tester(&m);
        m.toggleFolder(f.folder);
        Store other; QVERIFY(other.open(path));
        auto beta = *other.feed(f.feedB);
        beta.folderId = f.folder;
        QVERIFY(other.editFeedDetails(beta, /*move=*/true));

        m.toggleFolder(f.folder);
        QCOMPARE(titles(m), QStringList({"All Unread", "Today", "Read Later", "Local", "Tech", "Alpha", "Beta"}));
        QCOMPARE(m.rows()[4].unread, 3);
        QCOMPARE(m.rows()[6].folderId, f.folder);
        m.toggleFolder(f.folder);
        QCOMPARE(m.rowForView(int(ViewKind::Feed), f.feedB), -1);
        QCOMPARE(m.hiddenParentRow(int(ViewKind::Feed), f.feedB), 4);
    }
    void sidebarFeedStateUpdatesInPlace() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        QSignalSpy changed(&m, &QAbstractItemModel::dataChanged);
        auto feed = *s.feed(f.feedB); feed.lastError = "timeout"; feed.iconPath = "/tmp/b.png";
        s.updateFeedState(feed);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(role(m, 6, "hasError").toBool(), true);
        QCOMPARE(role(m, 6, "errorText").toString(), "timeout");
        QCOMPARE(role(m, 6, "iconPath").toString(), "/tmp/b.png");
    }
    // Another connection to the same library moves a feed. This Store emits no feedsChanged, so the
    // next count refresh must bring the folder membership along with the counts.
    void sidebarCountRefreshFollowsExternalMove_data() {
        QTest::addColumn<ViewFilter>("mode");
        QTest::addColumn<bool>("held");
        QTest::newRow("unread") << ViewFilter::Unread << false;
        QTest::newRow("unread, feed open") << ViewFilter::Unread << true;
        QTest::newRow("all, feed open") << ViewFilter::All << true;
    }
    void sidebarCountRefreshFollowsExternalMove() {
        QFETCH(ViewFilter, mode);
        QFETCH(bool, held);
        QTemporaryDir dir;
        const auto path = dir.filePath("move.db");
        Store s; QVERIFY(s.open(path));
        const Fx f = seed(s);
        FolderRecord wo; wo.accountId = f.acc; wo.title = "Work"; const qint64 work = s.upsertFolder(wo);
        ParsedItem b2; b2.guid = "b2"; b2.title = "Compost"; b2.publishedAt = QDateTime({2025, 9, 4}, {12, 0}, QTimeZone::UTC);
        s.upsertArticles(f.feedB, {b2}, 100);
        Store other; QVERIFY(other.open(path));
        SidebarModel m(s, mode);
        QAbstractItemModelTester tester(&m);
        if (held) m.setHeld(ViewKind::Feed, f.feedA);
        const auto unread = [&](ViewKind kind, qint64 id) {
            const int row = m.rowForView(int(kind), id);
            return row < 0 ? -1 : role(m, row, "unreadCount").toInt();
        };
        const QString top = mode == ViewFilter::All ? "All Articles" : "All Unread";
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        QSignalSpy changed(&m, &QAbstractItemModel::dataChanged);
        const auto changedRows = [&] {
            QSet<int> rows;
            for (const auto& args : std::as_const(changed)) rows << args[0].toModelIndex().row();
            return rows;
        };

        s.setRead(s.articles({ViewKind::Feed, f.feedB})[0].id, true);   // an ordinary read changes counts in place
        QCOMPARE(reset.count(), 0);
        QVERIFY(changedRows().contains(m.rowForView(int(ViewKind::Feed), f.feedB)));
        QVERIFY(!changedRows().contains(m.rowForView(int(ViewKind::Folder), f.folder)));
        QCOMPARE(unread(ViewKind::Feed, f.feedB), 1);
        QCOMPARE(unread(ViewKind::Folder, f.folder), 2);

        auto alpha = *other.feed(f.feedA);
        alpha.folderId = work;
        QVERIFY(other.editFeedDetails(alpha, /*move=*/true));
        const auto articles = s.articles({ViewKind::Feed, f.feedA});
        s.setRead(articles[0].id, true);
        if (mode == ViewFilter::All) {
            QCOMPARE(titles(m), QStringList({top, "Today", "Read Later", "Local", "Tech", "Work", "Alpha", "Beta"}));
            QCOMPARE(unread(ViewKind::Folder, f.folder), 0);
        } else {
            QCOMPARE(titles(m), QStringList({top, "Today", "Read Later", "Local", "Work", "Alpha", "Beta"}));   // empty Tech is hidden
            QVERIFY(!m.shows(ViewKind::Folder, f.folder));
        }
        QCOMPARE(unread(ViewKind::Folder, work), 1);
        QCOMPARE(unread(ViewKind::Feed, f.feedA), 1);
        QCOMPARE(role(m, m.rowForView(int(ViewKind::Feed), f.feedA), "depth").toInt(), 2);
        QCOMPARE(m.hiddenParentRow(int(ViewKind::Feed), f.feedA), -1);
        m.toggleFolder(work);                                        // collapsing the new folder hides the feed under it
        QCOMPARE(m.rowForView(int(ViewKind::Feed), f.feedA), -1);
        QCOMPARE(m.hiddenParentRow(int(ViewKind::Feed), f.feedA), m.rowForView(int(ViewKind::Folder), work));
        m.toggleFolder(work);

        reset.clear();
        changed.clear();
        s.setRead(articles[1].id, true);                             // no membership change
        QCOMPARE(unread(ViewKind::Folder, work), held ? 0 : -1);     // an open feed keeps its folder in Unread
        QCOMPARE(unread(ViewKind::Feed, f.feedA), held ? 0 : -1);
        if (held) {                                                  // so its rows keep their places: counts in place
            QVERIFY(changedRows().contains(m.rowForView(int(ViewKind::Feed), f.feedA)));
        }                                                            // otherwise Alpha and Work leave Unread
        QCOMPARE(reset.count(), 0);
    }
    void sidebarNextSelectableRowSkipsHeaders() {
        Store s; QVERIFY(s.open(":memory:"));
        seed(s);
        SidebarModel m(s);
        QCOMPARE(m.nextSelectableRow(0, 1), 1);                      // All → Today
        QCOMPARE(m.nextSelectableRow(2, 1), 4);                      // Read Later → skips "Local" header → Tech
        QCOMPARE(m.nextSelectableRow(4, -1), 2);
        QCOMPARE(m.nextSelectableRow(6, 1), -1);
        QCOMPARE(m.nextSelectableRow(0, -1), -1);
    }
    void articleModelAccountScopeAndAccountRole() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        AccountRecord b; b.kind = "freshrss"; b.name = "FR"; const qint64 accB = rill::AccountFixture::insert(s, b);
        FeedRecord fb; fb.accountId = accB; fb.url = "https://fr/feed"; fb.title = "FR feed"; const qint64 feedFr = s.upsertFeed(fb);
        ParsedItem i; i.guid = "r1"; i.title = "R1"; i.publishedAt = QDateTime({2025, 9, 9}, {0, 0}, QTimeZone::UTC);
        s.upsertArticles(feedFr, {i}, 1);
        ArticleListModel m(s);
        m.setView(int(ViewKind::All), 0, accB);
        QCOMPARE(m.rowCount(), 1);
        QCOMPARE(role(m, 0, "accountId").toLongLong(), accB);
        m.setView(int(ViewKind::All), 0);
        QCOMPARE(m.rowCount(), 4);
        QCOMPARE(role(m, 3, "accountId").toLongLong(), f.acc);
    }
    void rowAccessors() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        ArticleListModel m(s);
        m.setView(int(ViewKind::All), 0);
        QCOMPARE(m.rowCount(), 3);
        s.setRead(m.articleIdAt(0), true);
        QCOMPARE(m.isReadAt(0), true);
        QCOMPARE(m.isReadAt(1), false);
        QCOMPARE(m.accountIdAt(0), f.acc);
        QCOMPARE(m.isReadAt(99), true);
        QCOMPARE(m.accountIdAt(99), qint64(0));
    }
    void clearReadRefillsParentFromOlderDescendants_data() {
        QTest::addColumn<QString>("query");
        QTest::newRow("list") << QString();
        QTest::newRow("search") << QString("rust");
    }
    void clearReadRefillsParentFromOlderDescendants() {
        QFETCH(QString, query);
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        FolderRecord folder; folder.accountId = f.acc; folder.title = "Parent";
        const auto parent = s.upsertFolder(folder);
        QVERIFY(s.moveFolder(f.folder, parent));
        constexpr int pages = 3;
        QList<ParsedItem> items;
        for (int i = 0; i < pages * ArticlePage::size; ++i) {
            ParsedItem it; it.guid = QString::number(i); it.title = "Rust";
            it.publishedAt = QDateTime::fromSecsSinceEpoch(1800000000, QTimeZone::UTC);
            items << it;
        }
        s.upsertArticles(f.feedA, items, 50);
        const ViewSelector root{ViewKind::Folder, parent};
        QCOMPARE(s.markAllRead(root, 50).changed, pages * ArticlePage::size);
        QCOMPARE(s.unreadCount(root), 2);
        ArticleListModel m(s);
        m.setView(root);
        m.setSearchQuery(query);
        qint64 previous = std::numeric_limits<qint64>::max();
        for (int page = 0; page < pages; ++page) {
            QCOMPARE(m.count(), ArticlePage::size);
            for (const auto& row : m.rows()) {
                QVERIFY(row.id < previous);   // identical publication times across pages
                previous = row.id;
            }
            m.clearRead();
        }
        QCOMPARE(m.count(), 2);
        QVERIFY(!m.isReadAt(0));
        m.reload();
        QCOMPARE(m.count(), 2);
        ParsedItem arrival; arrival.guid = "new-" + query; arrival.title = "Rust";
        arrival.publishedAt = QDateTime::fromSecsSinceEpoch(1900000000, QTimeZone::UTC);
        s.upsertArticles(f.feedA, {arrival}, 200);
        QCOMPARE(m.count(), 3);
        QCOMPARE(s.article(m.articleIdAt(0))->guid, arrival.guid);
        s.setRead(m.articleIdAt(0), true);
        m.clearRead();
        QCOMPARE(m.count(), 2);
    }
    void clearedArticlesReturnWhenUnread() {
        Store s; QVERIFY(s.open(":memory:"));
        const auto f = seed(s);
        ArticleListModel model(s);
        model.setView({ViewKind::Folder, f.folder});
        const auto id = model.articleIdAt(0);
        s.setRead(id, true);
        model.clearRead();
        QCOMPARE(model.count(), 1);
        s.setRead(id, false);
        QCOMPARE(model.count(), 2);
        s.setRead(id, true);
        QCOMPARE(model.count(), 2); // the old clear no longer applies

        ArticleRecord remote; remote.feedId = f.feedA; remote.guid = remote.remoteId = "remote";
        remote.title = "Remote"; remote.isRead = true;
        const auto rid = s.insertRemoteArticle(remote);
        model.setSearchQuery("remote");
        model.clearRead();
        QCOMPARE(model.count(), 0);
        s.applyRemoteState(f.acc, {"remote"}, {});
        QCOMPARE(model.articleIdAt(0), rid);
        QCOMPARE(model.isReadAt(0), false);

        const auto feed = s.feeds(s.accountByKind("readlater")->id).first();
        const auto link = s.saveReadLater(feed.id, "https://example.test", 100);
        model.setView({ViewKind::ReadLater});
        s.setRead(link, true);
        model.clearRead();
        QCOMPARE(model.count(), 0);
        QCOMPARE(s.saveReadLater(feed.id, "https://example.test", 200), link);
        QCOMPARE(model.articleIdAt(0), link);
        QVERIFY(!model.isReadAt(0));
    }
    void articleModelClearReadRemovesRowsUntilViewChanges() {
        Store s; QVERIFY(s.open(":memory:"));
        seed(s);
        ArticleListModel m(s);
        QAbstractItemModelTester tester(&m);
        m.setView(int(ViewKind::All), 0);
        s.setRead(m.articleIdAt(0), true);
        s.setRead(m.articleIdAt(2), true);
        QSignalSpy removed(&m, &QAbstractItemModel::rowsRemoved);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        m.clearRead();
        QCOMPARE(m.rowCount(), 1);
        QCOMPARE(removed.count(), 2);
        QCOMPARE(reset.count(), 0);
        s.setStarred(m.articleIdAt(0), true);                        // a store change reloads; hidden rows stay hidden
        QCOMPARE(m.rowCount(), 1);
        m.setView(int(ViewKind::All), 0);
        QCOMPARE(m.rowCount(), 3);
    }
    void accountsModelRowsAndCounts() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        AccountsModel m(s);
        QAbstractItemModelTester tester(&m);
        QCOMPARE(m.rowCount(), 3);                                   // All accounts, Local, Read Later
        QCOMPARE(role(m, 0, "accountId").toLongLong(), 0);
        QCOMPARE(role(m, 0, "kind").toString(), "all");
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 3);
        QCOMPARE(role(m, 1, "name").toString(), "Local");
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 3);
        QCOMPARE(role(m, 2, "kind").toString(), "readlater");
        QCOMPARE(m.rowForAccount(f.acc), 1);
        QSignalSpy changed(&m, &QAbstractItemModel::dataChanged);
        s.setRead(s.articles({ViewKind::All})[0].id, true);
        QVERIFY(changed.count() >= 1);
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 2);
        AccountRecord b; b.kind = "freshrss"; b.name = "FR"; rill::AccountFixture::insert(s, b);
        QCOMPARE(m.rowCount(), 4);
    }
    void accountsModelUpdatesInPlace() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        AccountsModel m(s);
        QAbstractItemModelTester tester(&m);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        QSignalSpy changed(&m, &QAbstractItemModel::dataChanged);
        s.setAccountMarkReadOnScroll(f.acc, true);
        FeedRecord g; g.accountId = f.acc; g.url = "https://g/feed"; s.upsertFeed(g);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(changed.count(), 0);
        s.setAccountSyncResult(f.acc, 123, "auth: expired");          // a sync end: same rows, new state
        QCOMPARE(reset.count(), 0);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed[0][0].toModelIndex().row(), 1);
        QCOMPARE(role(m, 1, "lastSyncAt").toLongLong(), 123);
        QCOMPARE(role(m, 1, "lastError").toString(), "auth: expired");
        auto acc = *s.account(f.acc); acc.name = "Mine"; s.updateAccount(acc);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(changed.count(), 2);
        QCOMPARE(role(m, 1, "name").toString(), "Mine");
        s.removeFeed(f.feedB);                                       // the unread count drops in place
        QCOMPARE(reset.count(), 0);
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 2);
    }
};
QTEST_GUILESS_MAIN(tst_models)
#include "tst_models.moc"
