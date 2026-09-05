#include "AppController.h"
#include "Log.h"
#include "models/FeedTitle.h"
#include "parse/Opml.h"
#include "reader/ArticleDocument.h"
#include "sources/FreshRssClient.h"
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QFile>
#include <QGuiApplication>
#include <QNetworkAccessManager>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

using namespace rill;

AppController::AppController(Store& store, SyncEngine& engine, Settings& settings, ThemeProvider& theme,
                             ReaderExtractor* extractor, QNetworkAccessManager* nam, QObject* parent)
    : QObject(parent), m_store(store), m_engine(engine), m_settings(settings), m_theme(theme), m_extractor(extractor),
      m_nam(nam), m_sidebar(store), m_articles(store), m_accounts(store) {
    connect(&m_engine, &SyncEngine::syncingChanged, this, &AppController::syncingChanged);
    connect(&m_engine, &SyncEngine::accountFinished, this, [this](qint64 accountId, const QString& error) {
        const auto acc = m_store.account(accountId);
        const QString name = acc ? acc->name : QString::number(accountId);
        setStatus(error.isEmpty() ? QStringLiteral("Updated %1 at %2").arg(name, QDateTime::currentDateTime().toString("HH:mm"))
                                  : QStringLiteral("%1: %2").arg(name, error));
        if (!error.isEmpty()) emit toast(QStringLiteral("%1: %2").arg(name, error));
        if (error.startsWith("auth:")) emit authRequired(accountId, name);
        updatePendingCount();
    });
    connect(&m_settings, &Settings::changed, this, &AppController::applySettings);
    applySettings();
    updatePendingCount();
}

void AppController::applySettings() {
    m_engine.setIntervalMinutes(m_settings.refreshIntervalMinutes());
    m_engine.setRetentionDays(m_settings.retentionDays());
    m_theme.setReadingFontOverride(m_settings.readingFont());
}

void AppController::ensureDefaultAccounts() {
    if (!m_store.accountByKind("local")) { AccountRecord a; a.kind = "local"; a.name = "Local"; m_store.addAccount(a); }
    auto rl = m_store.accountByKind("readlater");
    if (!rl) { AccountRecord a; a.kind = "readlater"; a.name = "Read Later"; rl = m_store.account(m_store.addAccount(a)); }
    if (rl && m_store.feeds(rl->id).isEmpty()) { FeedRecord f; f.accountId = rl->id; f.url = "rill:readlater"; f.title = "Read Later"; m_store.upsertFeed(f); }
}

ViewSelector AppController::scoped(int viewKind, qint64 id) const {
    ViewSelector v; v.kind = ViewKind(viewKind); v.id = id; v.accountId = m_accountFilter;
    return v;
}

void AppController::setAccountFilter(qint64 accountId) {
    if (accountId == m_accountFilter) return;
    m_accountFilter = accountId;
    m_sidebar.setAccountFilter(accountId);
    emit accountFilterChanged();
    selectView(int(m_view.kind), m_view.id);
}

void AppController::selectView(int viewKind, qint64 id) {
    m_view = scoped(viewKind, id);
    m_articles.setView(m_view);
    emit viewChanged();
}

void AppController::refresh() { m_engine.refreshAll(true); }
void AppController::refreshFeed(qint64 feedId) { m_engine.refreshFeed(feedId); }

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

int AppController::unreadCountInView(int viewKind, qint64 id) {
    return m_store.unreadCount(scoped(viewKind, id));
}

int AppController::markAllRead(int viewKind, qint64 id) {
    const ViewSelector v = scoped(viewKind, id);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    // Feed/Folder views map cleanly onto a single "mark_all_read" scope on the server. Every
    // other view (Unread/All/Starred/ReadLater) mixes articles from many feeds/accounts, and an
    // account filter narrows a scope-based view further than the server-side scope can express —
    // so those record one "read" action per remote article instead.
    const bool useScope = (v.kind == ViewKind::Feed || v.kind == ViewKind::Folder) && m_accountFilter == 0;

    QList<qint64> remoteAccounts;
    QList<std::pair<qint64, qint64>> perArticleActions; // (accountId, articleId)
    if (useScope) {
        for (qint64 accountId : m_store.unreadAccountIds(v)) {
            const auto account = m_store.account(accountId);
            if (account && accountSyncsRemotely(*account)) remoteAccounts << accountId;
        }
    } else {
        for (const auto& a : m_store.articles(v, 100000)) {
            if (a.isRead) continue;
            const auto feed = m_store.feed(a.feedId);
            if (!feed) continue;
            const auto account = m_store.account(feed->accountId);
            if (account && accountSyncsRemotely(*account)) perArticleActions.append({feed->accountId, a.id});
        }
    }

    const int n = m_store.markAllRead(v, now);
    if (n > 0) {
        if (useScope) {
            QString scope;
            switch (v.kind) {
            case ViewKind::Feed: scope = "feed:" + QString::number(v.id); break;
            case ViewKind::Folder: scope = "folder:" + QString::number(v.id); break;
            default: scope = "all"; break;
            }
            for (qint64 accountId : remoteAccounts)
                m_engine.queue().recordMarkAllRead(accountId, scope, now, now);
        } else {
            for (const auto& [accountId, articleId] : perArticleActions)
                m_engine.queue().record(accountId, articleId, "read", now);
        }
        updatePendingCount();
    }
    return n;
}

void AppController::openInBrowser(const QString& url, bool background) {
    if (url.isEmpty()) return;
    QDesktopServices::openUrl(QUrl(url));
    if (!background) return;
    const QString hyprctl = QStandardPaths::findExecutable("hyprctl");
    if (hyprctl.isEmpty()) return;
    QTimer::singleShot(300, this, [hyprctl] { QProcess::startDetached(hyprctl, {"dispatch", "focuswindow", "class:rill"}); });
}

void AppController::copyLink(const QString& url) {
    if (auto* clipboard = QGuiApplication::clipboard()) clipboard->setText(url);
    emit toast(QStringLiteral("Link copied"));
}

bool AppController::markReadOnScroll(qint64 accountId) {
    const auto acc = m_store.account(accountId);
    return acc && acc->markReadOnScroll;
}

void AppController::setMarkReadOnScroll(qint64 accountId, bool on) {
    const auto acc = m_store.account(accountId);
    if (!acc || acc->markReadOnScroll == on) return;
    m_store.setAccountMarkReadOnScroll(accountId, on);
}

bool AppController::addFeed(const QString& url, const QString& title) {
    const auto local = m_store.accountByKind("local");
    const QString trimmed = url.trimmed();
    if (!local || trimmed.isEmpty()) return false;
    for (const auto& f : m_store.feeds(local->id)) if (f.url == trimmed) return false;
    FeedRecord f; f.accountId = local->id; f.url = trimmed; f.title = title;
    const qint64 id = m_store.upsertFeed(f);
    if (id > 0) m_engine.refreshFeed(id);
    return id > 0;
}

bool AppController::removeFeed(qint64 feedId) {
    if (!m_store.feed(feedId)) return false;
    m_store.removeFeed(feedId);
    return true;
}

bool AppController::renameFeed(qint64 feedId, const QString& title) {
    auto feed = m_store.feed(feedId);
    if (!feed) return false;
    feed->title = title;
    m_store.updateFeed(*feed);
    return true;
}

QVariantMap AppController::feedDetails(qint64 feedId) {
    const auto f = m_store.feed(feedId);
    if (!f) return {};
    return {{"id", f->id}, {"title", f->title}, {"url", f->url}, {"siteUrl", f->siteUrl}, {"alwaysReaderView", f->alwaysReaderView},
            {"lastError", f->lastError}, {"accountId", f->accountId}};
}

void AppController::setFeedAlwaysReaderView(qint64 feedId, bool on) {
    auto feed = m_store.feed(feedId);
    if (!feed || feed->alwaysReaderView == on) return;
    feed->alwaysReaderView = on;
    m_store.updateFeed(*feed);
}

void AppController::openFeedMenuAction(qint64 feedId, const QString& action) {
    if (action == "refresh") { refreshFeed(feedId); return; }
    if (action == "remove") { removeFeed(feedId); return; }
    if (action == "reader:on") { setFeedAlwaysReaderView(feedId, true); return; }
    if (action == "reader:off") { setFeedAlwaysReaderView(feedId, false); return; }
    if (action.startsWith("rename:")) { renameFeed(feedId, action.mid(7)); return; }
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
        FeedRecord f; f.accountId = local->id; f.url = of.xmlUrl; f.siteUrl = of.htmlUrl; f.title = of.title; f.folderId = folderId;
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
    if (imported > 0) m_engine.refreshAll(true);
    return QStringLiteral("Imported %1 feeds in %2 folders (%3 skipped)").arg(imported).arg(doc.folders.size()).arg(skipped);
}

QString AppController::exportOpml(const QString& path) {
    const auto local = m_store.accountByKind("local");
    if (!local) return QStringLiteral("Error: no local account");
    OpmlDocument doc;
    doc.title = "Rill subscriptions";
    QHash<qint64, int> folderIndex;
    for (const auto& folder : m_store.folders(local->id)) {
        OpmlFolder of; of.title = folder.title;
        folderIndex[folder.id] = doc.folders.size();
        doc.folders << of;
    }
    int count = 0;
    for (const auto& f : m_store.feeds(local->id)) {
        OpmlFeed of; of.title = displayTitle(f); of.xmlUrl = f.url; of.htmlUrl = f.siteUrl;
        if (f.folderId && folderIndex.contains(*f.folderId)) doc.folders[folderIndex[*f.folderId]].feeds << of;
        else doc.rootFeeds << of;
        ++count;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return QStringLiteral("Error: cannot write %1").arg(path);
    file.write(Opml::write(doc));
    return QStringLiteral("Exported %1 feeds").arg(count);
}

QVariantMap AppController::articleDetails(qint64 id) {
    const auto a = m_store.article(id);
    if (!a) return {};
    const auto feed = m_store.feed(a->feedId);
    return {{"id", a->id}, {"title", a->title}, {"url", a->url}, {"author", a->author}, {"publishedAt", a->publishedAt},
            {"summary", a->summary}, {"feedTitle", feed ? displayTitle(*feed) : QString()}, {"feedId", a->feedId},
            {"accountId", feed ? feed->accountId : 0}, {"isRead", a->isRead}, {"isStarred", a->isStarred},
            {"hasReader", !a->readerHtml.isEmpty()}, {"alwaysReaderView", feed && feed->alwaysReaderView}};
}

ArticleDocumentOptions AppController::documentOptions() const {
    ArticleDocumentOptions opt;
    opt.readingFont = m_settings.readingFont();
    opt.fontSize = m_settings.readingFontSize();
    opt.bionic = m_settings.bionic();
    return opt;
}

QString AppController::articleHtml(qint64 id, bool readerView) {
    const auto a = m_store.article(id);
    if (!a) return {};
    const QString body = (readerView && !a->readerHtml.isEmpty()) ? a->readerHtml : a->contentHtml;
    return articleDocument(body, QUrl(a->url), m_theme, documentOptions());
}

bool AppController::hasReaderHtml(qint64 id) {
    const auto a = m_store.article(id);
    return a && !a->readerHtml.isEmpty();
}

void AppController::requestReader(qint64 id) {
    const auto a = m_store.article(id);
    if (!a) { emit readerFailed(id, "unknown article"); return; }
    if (!a->readerHtml.isEmpty()) { emit readerReady(id); return; }
    if (m_readerPending.contains(id)) return;
    if (!m_extractor || a->url.isEmpty()) {
        QTimer::singleShot(0, this, [this, id] { emit readerFailed(id, "Reader View is unavailable for this article"); });
        return;
    }
    m_readerPending.insert(id);
    m_extractor->extract(QUrl(a->url), [this, id](ExtractResult r) {
        m_readerPending.remove(id);
        if (!r.ok) { emit readerFailed(id, r.error); return; }
        m_store.setReaderHtml(id, r.contentHtml);
        emit readerReady(id);
    });
}

void AppController::addReadLater(const QString& url) {
    const QUrl parsed(url.trimmed());
    if (!parsed.isValid() || (parsed.scheme() != "http" && parsed.scheme() != "https")) { emit toast("Not a valid URL"); return; }
    const auto rl = m_store.accountByKind("readlater");
    if (!rl || m_store.feeds(rl->id).isEmpty()) { emit toast("Read Later is not set up"); return; }
    const qint64 feedId = m_store.feeds(rl->id)[0].id;
    if (!m_extractor) {
        QTimer::singleShot(0, this, [this] { emit toast("Cannot fetch the page: reader unavailable"); });
        return;
    }
    m_extractor->extract(parsed, [this, parsed, feedId](ExtractResult r) {
        ArticleRecord art;
        art.feedId = feedId; art.guid = parsed.toString(); art.url = parsed.toString();
        art.title = r.ok && !r.title.isEmpty() ? r.title : parsed.toString();
        art.author = r.byline; art.readerHtml = r.ok ? r.contentHtml : QString();
        art.contentHtml = r.ok ? r.contentHtml : QStringLiteral("<p><a href=\"%1\">%1</a></p>").arg(parsed.toString().toHtmlEscaped());
        art.publishedAt = QDateTime::currentSecsSinceEpoch(); art.fetchedAt = art.publishedAt;
        m_store.insertRemoteArticle(art);
        emit toast(r.ok ? QStringLiteral("Saved to Read Later") : QStringLiteral("Saved link only: %1").arg(r.error));
    });
}

QNetworkAccessManager* AppController::networkManager() {
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    return m_nam;
}

void AppController::addFreshRssAccount(const QString& name, const QString& endpoint, const QString& email, const QString& password) {
    auto* client = new FreshRssClient(networkManager(), this);
    client->setEndpoint(endpoint.trimmed());
    client->login(email.trimmed(), password, [this, client, name, endpoint, email](Result<QString> r) {
        client->deleteLater();
        if (!r.ok) { emit accountSetupFailed(r.error); return; }
        AccountRecord a; a.kind = "freshrss"; a.name = name.trimmed().isEmpty() ? QStringLiteral("FreshRSS") : name.trimmed();
        a.endpoint = endpoint.trimmed(); while (a.endpoint.endsWith('/')) a.endpoint.chop(1);
        a.username = email.trimmed(); a.authToken = r.value;
        const qint64 id = m_store.addAccount(a);
        emit accountSetupSucceeded(id);
        emit toast(QStringLiteral("Signed in to %1").arg(a.name));
        m_engine.refreshAll(true);
    });
}

void AppController::reloginAccount(qint64 accountId, const QString& password) {
    const auto acc = m_store.account(accountId);
    if (!acc || acc->kind != "freshrss") { emit accountSetupFailed("Not a FreshRSS account"); return; }
    auto* client = new FreshRssClient(networkManager(), this);
    client->setEndpoint(acc->endpoint);
    client->login(acc->username, password, [this, client, accountId, name = acc->name](Result<QString> r) {
        client->deleteLater();
        if (!r.ok) { emit accountSetupFailed(r.error); return; }
        const auto current = m_store.account(accountId);
        if (!current) { emit accountSetupFailed("Account no longer exists"); return; }
        m_store.setAccountAuthToken(accountId, r.value);
        m_store.setAccountSyncResult(accountId, current->lastSyncAt, QString());
        emit accountSetupSucceeded(accountId);
        emit toast(QStringLiteral("Signed in to %1").arg(name));
        m_engine.refreshAll(true);
    });
}

bool AppController::removeAccount(qint64 accountId) {
    const auto acc = m_store.account(accountId);
    if (!acc || acc->kind == "local" || acc->kind == "readlater") return false;
    if (m_accountFilter == accountId) setAccountFilter(0);
    m_store.removeAccount(accountId);
    return true;
}

QVariantMap AppController::accountDetails(qint64 accountId) {
    const auto a = m_store.account(accountId);
    if (!a) return {};
    return {{"id", a->id}, {"name", a->name}, {"kind", a->kind}, {"endpoint", a->endpoint}, {"username", a->username},
            {"lastError", a->lastError}, {"lastSyncAt", a->lastSyncAt}, {"needsLogin", a->lastError.startsWith("auth:")}};
}

void AppController::handleInstanceMessage(const QString& line) {
    if (line == "raise") { emit raiseRequested(); return; }
    if (line.startsWith("add ")) { addReadLater(line.mid(4).trimmed()); emit raiseRequested(); return; }
    if (line.startsWith("import ")) {
        const QString message = importOpml(line.mid(7).trimmed());
        emit toast(message);
        emit raiseRequested();
        return;
    }
    qCWarning(rillReader) << "unknown instance message" << line;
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
