#include <QtQuickTest/quicktest.h>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QDateTime>
#include <QtQml>
#include <QtQml/qqmlextensionplugin.h>
#include <QtWebEngineQuick/qtwebenginequickglobal.h>
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"
#include "AppController.h"
#include "Settings.h"

Q_IMPORT_QML_PLUGIN(RillPlugin)

namespace {
rill::ParsedItem item(const QString& title, qint64 published) {
    rill::ParsedItem i;
    i.guid = "urn:" + title; i.url = "https://example.test/" + title; i.title = title; i.author = "Seed";
    i.summary = title + " summary"; i.contentHtml = "<p>" + title + "</p>";
    i.publishedAt = QDateTime::fromSecsSinceEpoch(published, Qt::UTC);
    return i;
}

// Returns the 5 seeded article ids in a fixed order: Alpha one, Alpha two, Alpha three
// (read), Beta one, Beta two. TestSeed::resetArticles() uses this to restore the exact
// seeded read/starred state before every ArticleList test, since App's models wrap one
// Store shared by the whole test binary and QtQuickTest runs tst_*.qml functions in
// alphabetical order rather than declaration order.
QList<qint64> seed(rill::Store& store) {
    const qint64 local = store.accountByKind("local")->id;
    rill::FolderRecord tech; tech.accountId = local; tech.title = "Tech";
    const qint64 techId = store.upsertFolder(tech);
    rill::FeedRecord alpha; alpha.accountId = local; alpha.folderId = techId; alpha.url = "https://alpha.example/feed"; alpha.title = "Alpha";
    rill::FeedRecord beta; beta.accountId = local; beta.url = "https://beta.example/feed"; beta.title = "Beta";
    const qint64 alphaId = store.upsertFeed(alpha), betaId = store.upsertFeed(beta);
    store.upsertArticles(alphaId, {item("Alpha one", 1700000300), item("Alpha two", 1700000200), item("Alpha three", 1700000100)}, 1700000400);
    store.upsertArticles(betaId, {item("Beta one", 1700000250), item("Beta two", 1700000050)}, 1700000400);
    // Local feeds store `guid`, not `remoteId`, so articleByRemoteId() finds nothing here; the
    // Feed view orders newest first, so the last row is "Alpha three".
    const QList<rill::ArticleRecord> alphaRows = store.articles({rill::ViewKind::Feed, alphaId});
    const QList<rill::ArticleRecord> betaRows = store.articles({rill::ViewKind::Feed, betaId});
    store.setRead(alphaRows.last().id, true);
    return {alphaRows[0].id, alphaRows[1].id, alphaRows[2].id, betaRows[0].id, betaRows[1].id};
}

// Test-only helper exposed to QML as the "TestSeed" singleton:
//  - resetArticles() restores the fixed seed's read/starred state before every ArticleList
//    test. App's models wrap one Store shared by the whole test binary, and activating a
//    row permanently marks it read, so without a reset the exact per-test row/count
//    assertions would depend on alphabetical test execution order.
//  - addFeedWithUnread()/removeFeed() let tst_main.qml push a view over the >50-unread
//    threshold that Main.qml's markAllRead() gates on, without disturbing the 5-row seed;
//    removeFeed() cascades to the feed's articles so the store is fully restored after.
class TestSeed : public QObject {
    Q_OBJECT
public:
    TestSeed(rill::Store& store, qint64 accountId, const QList<qint64>& seedIds)
        : m_store(store), m_accountId(accountId), m_seedIds(seedIds) {}

    Q_INVOKABLE void resetArticles() {
        for (int i = 0; i < m_seedIds.size(); ++i) {
            m_store.setStarred(m_seedIds[i], false);
            m_store.setRead(m_seedIds[i], i == 2);   // only "Alpha three" starts read
        }
    }
    Q_INVOKABLE qint64 addFeedWithUnread(int count) {
        rill::FeedRecord f;
        f.accountId = m_accountId;
        f.url = QStringLiteral("https://bulk.example/feed");
        f.title = QStringLiteral("Bulk");
        const qint64 feedId = m_store.upsertFeed(f);
        QList<rill::ParsedItem> items;
        items.reserve(count);
        for (int i = 0; i < count; ++i)
            items << item(QStringLiteral("Bulk %1").arg(i), 1600000000 + i);
        m_store.upsertArticles(feedId, items, 1600001000);
        return feedId;
    }
    Q_INVOKABLE void removeFeed(qint64 feedId) { m_store.removeFeed(feedId); }

private:
    rill::Store& m_store;
    qint64 m_accountId;
    QList<qint64> m_seedIds;
};
}

int main(int argc, char** argv) {
    QtWebEngineQuick::initialize();
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName("rill-qml-tests");

    rill::Store store;
    if (!store.open(":memory:")) return 2;
    QTemporaryDir tmp;
    Settings settings(tmp.filePath("settings.ini"));
    rill::ThemeProvider theme(QStringLiteral("/nonexistent-rill-theme-dir"));
    theme.setFontResolver([](const QString&) { return QStringLiteral("monospace"); });
    rill::SyncEngine engine(store);                 // no source factory: refresh is a no-op
    AppController controller(store, engine, settings, theme, nullptr);
    controller.ensureDefaultAccounts();
    const QList<qint64> seedIds = seed(store);

    const qint64 localAccountId = store.accountByKind("local")->id;
    static TestSeed testSeed(store, localAccountId, seedIds);

    qmlRegisterSingletonInstance("Rill", 1, 0, "Theme", &theme);
    qmlRegisterSingletonInstance("Rill", 1, 0, "App", &controller);
    qmlRegisterSingletonInstance("Rill", 1, 0, "TestSeed", &testSeed);
    return quick_test_main(argc, argv, "rillqml", QUICK_TEST_SOURCE_DIR);
}
#include "main.moc"
