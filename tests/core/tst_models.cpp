#include <QtTest>
#include <QAbstractItemModelTester>
#include <QRegularExpression>
#include "store/Store.h"
#include "models/SidebarModel.h"
#include "models/ArticleListModel.h"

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
    void sidebarStructureAndCounts() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        QAbstractItemModelTester tester(&m);
        QCOMPARE(m.rowCount(), 8);
        const QStringList titles = {"Unread", "Starred", "Read Later", "All", "Local", "Tech", "Alpha", "Beta"};
        for (int i = 0; i < 8; ++i) QCOMPARE(role(m, i, "title").toString(), titles[i]);
        QCOMPARE(role(m, 0, "viewKind").toInt(), int(ViewKind::Unread));
        QCOMPARE(role(m, 4, "kind").toString(), "account");
        QCOMPARE(role(m, 4, "viewKind").toInt(), -1);
        QCOMPARE(role(m, 5, "viewKind").toInt(), int(ViewKind::Folder));
        QCOMPARE(role(m, 5, "itemId").toLongLong(), f.folder);
        QCOMPARE(role(m, 6, "depth").toInt(), 2);
        QCOMPARE(role(m, 6, "viewKind").toInt(), int(ViewKind::Feed));
        QCOMPARE(role(m, 6, "itemId").toLongLong(), f.feedA);
        QCOMPARE(role(m, 7, "depth").toInt(), 1);
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 3);
        QCOMPARE(role(m, 4, "unreadCount").toInt(), 3);
        QCOMPARE(role(m, 5, "unreadCount").toInt(), 2);
        QCOMPARE(role(m, 6, "unreadCount").toInt(), 2);
        QCOMPARE(role(m, 7, "unreadCount").toInt(), 1);
        QCOMPARE(m.rowForView(int(ViewKind::Feed), f.feedB), 7);
        QCOMPARE(m.rowForView(int(ViewKind::Feed), 999), -1);
    }
    void emptyTitledFeedFallsBackToHostInSidebar() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "local"; a.name = "Local"; const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = "https://example.com/feed.xml";   // no title
        const qint64 feedId = s.upsertFeed(f);
        SidebarModel m(s);
        const int row = m.rowForView(int(ViewKind::Feed), feedId);
        QVERIFY(row >= 0);
        QCOMPARE(role(m, row, "title").toString(), "example.com");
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
        QCOMPARE(role(m, 7, "unreadCount").toInt(), 0);
        QCOMPARE(role(m, 0, "unreadCount").toInt(), 2);
        s.setStarred(rows[0].id, true);
        QCOMPARE(role(m, 1, "unreadCount").toInt(), 1);
    }
    void sidebarRebuildsWhenFeedsChange() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        SidebarModel m(s);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        FeedRecord fc; fc.accountId = f.acc; fc.url = "https://c/feed"; fc.title = "Gamma"; fc.lastError = "boom";
        const qint64 id = s.upsertFeed(fc);
        auto rec = *s.feed(id); rec.lastError = "boom"; s.updateFeed(rec);
        QVERIFY(reset.count() >= 1);
        QCOMPARE(m.rowCount(), 9);
        QCOMPARE(role(m, 8, "hasError").toBool(), true);
        QCOMPARE(role(m, 8, "errorText").toString(), "boom");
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
        m.setView(int(ViewKind::Unread), 0);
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
        m.setView(int(ViewKind::Unread), 0);
        QCOMPARE(m.rowCount(), 2);
    }
    void newArticlesResetTheModel() {
        Store s; QVERIFY(s.open(":memory:"));
        const Fx f = seed(s);
        ArticleListModel m(s);
        m.setView(int(ViewKind::All), 0);
        QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
        ParsedItem i; i.guid = "b2"; i.title = "New"; i.publishedAt = QDateTime({2025, 9, 9}, {0, 0}, QTimeZone::UTC);
        s.upsertArticles(f.feedB, {i}, 200);
        QCOMPARE(reset.count(), 1);
        QCOMPARE(m.rowCount(), 4);
        QCOMPARE(role(m, 0, "title").toString(), "New");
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
};
QTEST_GUILESS_MAIN(tst_models)
#include "tst_models.moc"
