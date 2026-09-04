#include "AppController.h"
#include "Log.h"
#include "parse/Opml.h"
#include <QDateTime>
#include <QFile>

using namespace rill;

namespace {
// Only accounts with a remote Source ever have their pending-action queue drained (see
// SyncEngine::runAccount), so queueing actions for local/read-later accounts would grow
// pendingActionCount() forever without ever being consumed.
bool accountSyncsRemotely(const AccountRecord& account) { return account.kind == "freshrss"; }
}

AppController::AppController(Store& store, SyncEngine& engine, QObject* parent)
    : QObject(parent), m_store(store), m_engine(engine), m_sidebar(store), m_articles(store) {
    connect(&m_engine, &SyncEngine::syncingChanged, this, &AppController::syncingChanged);
    connect(&m_engine, &SyncEngine::accountFinished, this, [this](qint64 accountId, const QString& error) {
        const auto acc = m_store.account(accountId);
        const QString name = acc ? acc->name : QString::number(accountId);
        setStatus(error.isEmpty() ? QStringLiteral("Updated %1 at %2").arg(name, QDateTime::currentDateTime().toString("HH:mm"))
                                  : QStringLiteral("%1: %2").arg(name, error));
        updatePendingCount();
    });
    updatePendingCount();
}

void AppController::ensureDefaultAccounts() {
    if (!m_store.accountByKind("local")) {
        AccountRecord a; a.kind = "local"; a.name = "Local";
        m_store.addAccount(a);
    }
    auto rl = m_store.accountByKind("readlater");
    if (!rl) {
        AccountRecord a; a.kind = "readlater"; a.name = "Read Later";
        const qint64 id = m_store.addAccount(a);
        rl = m_store.account(id);
    }
    if (m_store.feeds(rl->id).isEmpty()) {
        FeedRecord f; f.accountId = rl->id; f.url = "rill:readlater"; f.title = "Read Later";
        m_store.upsertFeed(f);
    }
}

void AppController::selectView(int viewKind, qint64 id) { m_articles.setView(viewKind, id); }

void AppController::refresh() { m_engine.refreshAll(true); }

void AppController::queueFor(qint64 articleId, const QString& action) {
    const auto article = m_store.article(articleId);
    if (!article) return;
    const auto feed = m_store.feed(article->feedId);
    if (!feed) return;
    const auto account = m_store.account(feed->accountId);
    if (!account || !accountSyncsRemotely(*account)) return;
    m_engine.queue().record(feed->accountId, articleId, action, QDateTime::currentSecsSinceEpoch());
    updatePendingCount();
}

void AppController::setRead(qint64 articleId, bool read) {
    const auto article = m_store.article(articleId);
    if (!article || article->isRead == read) return;
    m_store.setRead(articleId, read);
    queueFor(articleId, read ? "read" : "unread");
}

void AppController::setStarred(qint64 articleId, bool starred) {
    const auto article = m_store.article(articleId);
    if (!article || article->isStarred == starred) return;
    m_store.setStarred(articleId, starred);
    queueFor(articleId, starred ? "star" : "unstar");
}

bool AppController::addFeed(const QString& url, const QString& title) {
    const auto local = m_store.accountByKind("local");
    if (!local) return false;
    for (const auto& f : m_store.feeds(local->id)) if (f.url == url) return false;
    // Leave the title empty when none is given; the next successful refresh fills it in from
    // the parsed feed (SyncEngine::applyBatch), and the models fall back to displayTitle() until then.
    FeedRecord f; f.accountId = local->id; f.url = url; f.title = title;
    return m_store.upsertFeed(f) > 0;
}

QString AppController::importOpml(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return QStringLiteral("Error: cannot open %1").arg(path);
    OpmlDocument doc; QString err;
    if (!Opml::parse(file.readAll(), doc, &err)) return QStringLiteral("Error: %1").arg(err);
    const auto local = m_store.accountByKind("local");
    if (!local) return QStringLiteral("Error: no local account");
    QSet<QString> existing;
    for (const auto& f : m_store.feeds(local->id)) existing.insert(f.url);
    int imported = 0, skipped = 0;
    const auto add = [&](const OpmlFeed& of, std::optional<qint64> folderId) {
        if (of.xmlUrl.isEmpty() || existing.contains(of.xmlUrl)) { ++skipped; return; }
        FeedRecord f; f.accountId = local->id; f.url = of.xmlUrl; f.siteUrl = of.htmlUrl;
        f.title = of.title.isEmpty() ? of.xmlUrl : of.title; f.folderId = folderId;
        m_store.upsertFeed(f);
        existing.insert(of.xmlUrl);
        ++imported;
    };
    for (const auto& of : doc.rootFeeds) add(of, std::nullopt);
    for (const auto& folder : doc.folders) {
        FolderRecord fr; fr.accountId = local->id; fr.title = folder.title;
        const qint64 folderId = m_store.upsertFolder(fr);
        for (const auto& of : folder.feeds) add(of, folderId);
    }
    return QStringLiteral("Imported %1 feeds in %2 folders (%3 skipped)").arg(imported).arg(doc.folders.size()).arg(skipped);
}

QVariantMap AppController::articleDetails(qint64 id) {
    const auto a = m_store.article(id);
    if (!a) return {};
    const auto feed = m_store.feed(a->feedId);
    return {{"id", a->id}, {"title", a->title}, {"url", a->url}, {"author", a->author}, {"publishedAt", a->publishedAt},
            {"contentHtml", a->contentHtml}, {"readerHtml", a->readerHtml}, {"feedTitle", feed ? feed->title : QString()},
            {"isRead", a->isRead}, {"isStarred", a->isStarred}};
}

void AppController::updatePendingCount() {
    const int n = m_store.pendingActionCount();
    if (n == m_pendingCount) return;
    m_pendingCount = n;
    emit pendingCountChanged();
}

void AppController::setStatus(const QString& s) {
    if (s == m_status) return;
    m_status = s;
    emit statusMessageChanged();
}
