#include "AppController.h"
#include "BrowserFocus.h"
#include "SignInError.h"
#include <QPointer>
#include <optional>
#include "Log.h"
#include "models/FeedTitle.h"
#include "parse/Opml.h"
#include "reader/ArticleDocument.h"
#include "sources/FreshRssClient.h"
#include "sources/SubscriptionBatch.h"
#include "Url.h"
#include "YouTube.h"
#include <algorithm>
#include <utility>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDesktopServices>
#include <QFile>
#include <QFont>
#include <QSaveFile>
#include <QGuiApplication>
#include <QNetworkAccessManager>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <QtConcurrentRun>
#include <QUrl>
#include <QUrlQuery>

using namespace rill;

AppController::AppController(Store& store, SyncEngine& engine, Settings& settings, ThemeProvider& theme,
                             ReaderExtractor* extractor, QNetworkAccessManager* nam, QObject* parent)
    : QObject(parent), m_store(store), m_engine(engine), m_settings(settings), m_theme(theme), m_extractor(extractor),
      m_nam(nam), m_discovery(networkManager()), m_editDiscovery(networkManager()), m_opmlDiscovery(networkManager()),
      m_sidebar(store, ViewFilter(settings.viewMode()), localDay(QDateTime::currentDateTime())), m_articles(store),
      m_accounts(store) {
    connect(&m_store, &Store::importReleased, this, &AppController::flushImportEdits);
    connect(&m_engine, &SyncEngine::syncingChanged, this, &AppController::syncingChanged);
    connect(&m_store, &Store::feedsChanged, this, [this] { emit accountStatusChanged(0); });
    connect(&m_store, &Store::accountsChanged, this, [this] { emit accountStatusChanged(0); });
    connect(&m_engine, &SyncEngine::refreshStarted, this, [this](qint64 id) {
        m_refreshingAccount = id;
        emit accountStatusChanged(id);
    });
    // Only count edits that survived their own account's drain. A subscription
    // job may have kept the engine busy while new article actions arrived.
    connect(&m_engine, &SyncEngine::accountStarted, this, [this] {
        m_pendingAtJobStart = m_store.lastPendingActionId();
    });
    connect(&m_engine, &SyncEngine::accountFinished, this, [this](qint64 accountId, const QString& error) {
        if (m_refreshingAccount == accountId) {
            m_refreshingAccount = 0;
            emit accountStatusChanged(accountId);
        }
        QSet<qint64> survivors;
        for (const auto& p : m_store.pendingActions(accountId)) if (p.id <= m_pendingAtJobStart) survivors.insert(p.id);
        if (survivors.isEmpty()) m_survivors.remove(accountId); else m_survivors.insert(accountId, survivors);
        updatePendingCount();
        if (error.isEmpty()) m_fullTextOfflineUntil.remove(accountId);   // reachable again, including after a key rotation
        const auto acc = m_store.account(accountId);
        if (!acc || accountId == m_rotatingMiniflux) return;   // removed or replaced while its sync was in flight: nothing was updated
        // One account's success says nothing about another that still fails or waits for a sign-in.
        const QString failure = error.isEmpty() ? accountFailure(accountId) : QStringLiteral("%1: %2").arg(acc->name, error);
        setStatus(failure.isEmpty() ? QStringLiteral("Updated %1 at %2").arg(acc->name, QDateTime::currentDateTime().toString("HH:mm")) : failure,
                  !failure.isEmpty());
        // Offline is reported once (spec §17: the footer's pending count carries it after that), not
        // with a toast on every cycle until the network comes back.
        const bool offline = error.startsWith("network:") || error.startsWith("keyring:");
        const bool wasOffline = offline && m_offlineAccounts.contains(accountId);
        if (offline) m_offlineAccounts.insert(accountId); else m_offlineAccounts.remove(accountId);
        if (!error.isEmpty() && !wasOffline) emit toast(QStringLiteral("%1: %2").arg(acc->name, error));
        if (error.startsWith("auth:")) emit authRequired(accountId, acc->name);
    });
    connect(&m_engine, &SyncEngine::connectionChecked, &m_readLater, &ReadLaterController::setOnline);
    // Rules act for one account at a time, even if its server or websites do not answer.
    connect(&m_engine, &SyncEngine::accountFinished, &m_readLater, [this] { if (m_readLater.pages()) m_readLater.pages()->wake(); });
    connect(&m_engine, &SyncEngine::actionsDropped, this, [this](qint64 accountId, int count) {
        const auto acc = m_store.account(accountId);
        emit toast(QStringLiteral("%1: %2")
                       .arg(acc ? acc->name : QStringLiteral("Account"),
                            count == 1 ? QStringLiteral("1 unsynced change was dropped")
                                       : QStringLiteral("%1 unsynced changes were dropped").arg(count)));
    });
    // The open article may be absent from the filtered list when its feed is removed.
    connect(&m_store, &Store::articlesChanged, this, &AppController::articleDetailsChanged);
    connect(&m_store, &Store::feedsChanged, this, &AppController::articleDetailsChanged);
    // A write through another connection to this library emits nothing here. The sidebar, connected
    // first, reads the removal with the next article change, so leave the view then too. A tag view
    // goes where it goes when the tag is removed here.
    const auto leaveRemovedView = [this] {
        if (m_view.kind == ViewKind::Tag) leaveRemovedTag();
        else if (!m_sidebar.contains(m_view.kind, m_view.id)) openView(int(ViewKind::All), 0);
    };
    connect(&m_store, &Store::feedsChanged, this, leaveRemovedView);
    connect(&m_store, &Store::articlesChanged, this, leaveRemovedView);
    // Expanding a folder reads such a removal too and blanks the title. Queued, since the sidebar may be mid-update.
    connect(&m_sidebar, &SidebarModel::heldTitleChanged, this, leaveRemovedView, Qt::QueuedConnection);
    // The sidebar connected first, so its rows already show the change.
    connect(&m_store, &Store::tagsChanged, this, &AppController::leaveRemovedTag);
    connect(&m_store, &Store::tagsChanged, this, &AppController::articleDetailsChanged);
    connect(&m_store, &Store::highlightsChanged, this, [this](qint64 articleId) { emit highlightsChanged(itemKey(articleId)); });
    connect(&m_store, &Store::pendingActionsChanged, this, &AppController::updatePendingCount);
    connect(&m_settings, &Settings::changed, this, &AppController::applySettings);
    connect(&m_store, &Store::filterRulesChanged, this, &AppController::hideRulesChanged);
    connect(&m_articles, &QAbstractItemModel::modelReset, this, [this] { m_seenArticles.clear(); });
    // A search is typed into the list directly. It must not start from a day that has ended.
    connect(&m_articles, &ArticleListModel::searchQueryChanged, this, &AppController::checkDay);
    m_dayTimer.setSingleShot(true);
    m_dayTimer.setTimerType(Qt::PreciseTimer);   // a coarse timer may fire just before midnight
    connect(&m_dayTimer, &QTimer::timeout, this, &AppController::checkDay);
    // A machine waking up is usually brought to the front; the timer covers one that is not.
    if (const auto* gui = qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
        connect(gui, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state == Qt::ApplicationActive) checkDay();
        });
    checkDay();
    m_view.filter = m_sidebar.mode();   // the sidebar was built in the remembered mode
    m_view.includeHidden = m_settings.showHidden();
    m_sidebar.setIncludeHidden(m_view.includeHidden);
    m_accounts.setIncludeHidden(m_view.includeHidden);
    m_articles.setView(m_view);
    connect(&m_store, &Store::feedsChanged, this, &AppController::updateWelcome);
    connect(&m_store, &Store::articlesChanged, this, &AppController::updateWelcome);
    connect(&m_store, &Store::accountsChanged, this, &AppController::updateWelcome);
    connect(&m_articles, &ArticleListModel::countChanged, this, &AppController::updateWelcome);
    connect(&m_engine, &SyncEngine::syncingChanged, this, &AppController::updateWelcome);
    updateWelcome();
    connect(&m_store, &Store::accountsChanged, this, &AppController::updateFirstSync);
    connect(&m_store, &Store::feedsChanged, this, &AppController::updateFirstSync);
    connect(this, &AppController::accountFilterChanged, this, &AppController::updateFirstSync);
    updateFirstSync();
    // One change can come with several of these signals, and a sync with many changes. Look once after them.
    m_markableTimer.setSingleShot(true);
    m_markableTimer.setInterval(0);
    connect(&m_markableTimer, &QTimer::timeout, this, &AppController::updateCanMarkAllRead);
    const auto checkLater = [this] { if (!m_markableTimer.isActive()) m_markableTimer.start(); };
    connect(&m_store, &Store::articlesChanged, &m_markableTimer, checkLater);
    connect(&m_store, &Store::feedsChanged, &m_markableTimer, checkLater);
    connect(&m_store, &Store::accountsChanged, &m_markableTimer, checkLater);
    connect(&m_store, &Store::tagsChanged, &m_markableTimer, checkLater);
    // Another view, search or day, and edits waiting for an import.
    connect(&m_articles, &QAbstractItemModel::modelReset, &m_markableTimer, checkLater);
    connect(&m_articles, &QAbstractItemModel::dataChanged, &m_markableTimer, checkLater);
    checkLater();
    applySettings();
    updatePendingCount();
}

AppController::~AppController() {
    // The event loop may stop before the worker's finished signal arrives.
    if (!m_importEdits.isEmpty()) {
        m_extractor = nullptr; // Save queued links without starting network work on shutdown.
        m_store.finishImport();
    }
}

void AppController::flushImportEdits() {
    if (m_importEdits.isEmpty()) return;
    const auto edits = std::exchange(m_importEdits, {});
    for (const auto& edit : edits) edit();
    m_articles.clearFlagPreviews();
    emit articleDetailsChanged();
}

void AppController::applySettings() {
    // Settings::changed fires for every key (pane widths, toggles). Restarting the refresh timer
    // on each of those would postpone auto-refresh forever, and a font override restyles the app.
    const int interval = m_settings.refreshIntervalMinutes();
    if (interval != m_appliedInterval) { m_appliedInterval = interval; m_engine.setIntervalMinutes(interval); }
    m_engine.setRetentionDays(m_settings.retentionDays());
    QString font = m_settings.readingFont();
    if (font.isEmpty() && m_settings.readingStyle() == u"editorial") {
        // Qt Quick needs a family name for the headline and preview. Ask Qt for
        // the desktop's serif face, just as the article asks WebEngine for serif.
        font = QStringLiteral("serif");
        if (qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
            QFont serif;
            serif.setStyleHint(QFont::Serif);
            font = serif.defaultFamily();
        }
    }
    if (font != m_appliedFont) { m_appliedFont = font; m_theme.setReadingFontOverride(font); }
    applyShowHidden();
    applyOfflineImages();
}

void AppController::setOfflineImages(OfflineImageCache* cache) {
    m_offline = cache;
    if (!cache) return;
    // A start is not a change of setting: it does not fill the cache. Copies no page shows go
    // before the limit takes any. That reads every saved page, so it runs a few at a time.
    cache->restore(m_settings.offlineImages(), m_settings.remoteImages(), qint64(m_settings.offlineImageLimitMB()) * 1024 * 1024);
    cache->removeOrphansInSteps([self = QPointer(this), cache] {
        if (self && self->m_offline == cache) cache->setLimit(qint64(self->m_settings.offlineImageLimitMB()) * 1024 * 1024);
    });
}

void AppController::applyOfflineImages() {
    if (!m_offline) return;
    m_offline->setLimit(qint64(m_settings.offlineImageLimitMB()) * 1024 * 1024);
    m_offline->setDownloadsAllowed(m_settings.remoteImages());
    m_offline->setEnabled(m_settings.offlineImages());
}

// The images a saved page names before a save replaces its text, for savedPageChanged().
QSet<QString> AppController::savedPageImages(qint64 articleId) const {
    return m_offline && m_offline->enabled() ? m_offline->pageKeys(articleId) : QSet<QString>();
}

// A save or re-save stored a new copy of the page: fetch its images and forget those it dropped.
void AppController::savedPageChanged(qint64 articleId, const QSet<QString>& before) {
    if (m_offline) m_offline->pageChanged(articleId, before);
}

// Hidden articles appear in the list, the badges and bulk actions together.
void AppController::applyShowHidden() {
    const bool show = m_settings.showHidden();
    if (show == m_view.includeHidden) return;
    m_view.includeHidden = show;
    m_confirmReadIds.clear();
    m_sidebar.setIncludeHidden(show);
    m_accounts.setIncludeHidden(show);
    m_articles.setIncludeHidden(show);
}

void AppController::ensureDefaultAccounts() {
    if (m_store.accounts().isEmpty()) m_whatsNew.newLibrary(m_settings);
    if (!m_store.accountByKind("local")) { AccountRecord a; a.kind = "local"; a.name = "Local"; m_store.addAccount(a); }
    auto rl = m_store.accountByKind("readlater");
    if (!rl) { AccountRecord a; a.kind = "readlater"; a.name = "Read Later"; m_store.addAccount(a); rl = m_store.accountByKind("readlater"); }
    if (rl && m_store.feeds(rl->id).isEmpty()) { FeedRecord f; f.accountId = rl->id; f.url = "rill:readlater"; f.title = "Read Later"; m_store.upsertFeed(f); }
}

void AppController::updateWelcome() {
    // Keep an active reader through intermediate sync snapshots. A background
    // refresh of just the built-ins must also leave welcome's focus alone.
    if (syncing() && !m_showWelcome) return;
    const bool show = !m_articles.loadFailed() && !hasSubscriptions()
                      && m_accounts.connectedServers().isEmpty() && !hasSavedItems();
    if (show == m_showWelcome) return;
    m_showWelcome = show;
    emit showWelcomeChanged();
}

void AppController::updateFirstSync() {
    const auto accounts = m_store.accounts();
    const auto waits = [](const AccountRecord& a) { return (a.kind == "freshrss" || a.kind == "miniflux") && !a.lastSyncAt; };
    bool awaiting = std::any_of(accounts.cbegin(), accounts.cend(), [&](const AccountRecord& a) {
        return waits(a) && (!m_accountFilter || a.id == m_accountFilter);
    });
    // Across all accounts, one that waits doesn't speak for others that have subscriptions. The footer has its error.
    if (awaiting && !m_accountFilter)
        awaiting = std::none_of(accounts.cbegin(), accounts.cend(), [&](const AccountRecord& a) {
            return a.kind != "readlater" && !waits(a) && m_store.subscriptionCount(a.id) > 0;   // Read Later keeps a feed of its own
        });
    if (awaiting == m_awaitingFirstSync) return;
    m_awaitingFirstSync = awaiting;
    emit awaitingFirstSyncChanged();
}

bool AppController::hasSavedItems() const {
    // A failed read is not proof of an empty library.
    return m_store.hasSavedItems().value_or(true);
}

ViewSelector AppController::scoped(int viewKind, qint64 id) const {
    ViewSelector v; v.kind = ViewKind(viewKind); v.id = id; v.accountId = m_accountFilter; v.filter = m_view.filter;
    v.includeHidden = m_view.includeHidden;
    if (v.kind == ViewKind::Today) v.day = m_today;
    return v;
}

bool AppController::validView(int viewKind, qint64 id) {
    switch (ViewKind(viewKind)) {
    case ViewKind::ReadLater: case ViewKind::All: case ViewKind::Today: return true;
    case ViewKind::Folder: case ViewKind::Feed: case ViewKind::Tag: return id > 0;
    }
    return false;
}

void AppController::setClock(std::function<QDateTime()> clock) {
    m_clock = std::move(clock);
    checkDay();
}

void AppController::setDayCheckInterval(int ms) {
    m_dayCheckMs = std::max(ms, 1);
    scheduleDayCheck();
}

bool AppController::checkDay() {
    const auto day = localDay(m_clock());
    const bool moved = day != m_today && m_view.kind == ViewKind::Today;
    if (day != m_today) {
        m_today = day;
        m_sidebar.setToday(day);
        if (m_view.kind == ViewKind::Today) {
            // A confirmation counted the previous day's articles. Accepting it says so.
            if (!m_confirmReadIds.isEmpty()) m_confirmExpired = true;
            m_confirmReadIds.clear();
            m_view.day = day;
            m_articles.setDay(day);
        }
    }
    scheduleDayCheck();
    return moved;
}

// The list on screen belonged to the previous day: an action the user started on it must not
// apply to the new day's articles, which they have not seen yet.
bool AppController::todayMovedUnderAction(int viewKind) {
    if (!checkDay() || viewKind != int(ViewKind::Today)) return false;
    emit toast(QStringLiteral("The day changed, so nothing was marked as read."));
    return true;
}

// Timers stop while a machine sleeps and a time zone can change at any moment, so the wait is
// bounded as well as aimed at the end of the day.
void AppController::scheduleDayCheck() {
    const auto left = m_clock().msecsTo(QDateTime::fromSecsSinceEpoch(m_today.end));
    m_dayTimer.start(int(std::clamp<qint64>(left, 0, m_dayCheckMs)));
}

void AppController::setAccountFilter(qint64 accountId) {
    if (accountId == m_accountFilter) return;
    m_accountFilter = accountId;
    m_sidebar.setAccountFilter(accountId);
    emit accountFilterChanged();
    selectView(int(m_view.kind), m_view.id);
}

void AppController::setViewMode(int mode) { applyViewMode(mode, true); }

// remember: the user chose it, so Rill opens in it. rill open switches only this window.
void AppController::applyViewMode(int mode, bool remember) {
    if (mode < int(ViewFilter::All) || mode > int(ViewFilter::Starred)) return;
    if (remember) m_settings.setViewMode(mode);   // also when this window already shows it after rill open
    if (mode == viewMode()) return;
    checkDay();
    m_view.filter = ViewFilter(mode);
    m_sidebar.setMode(m_view.filter);
    emit viewModeChanged();
    // A feed or folder the new mode still shows stays selected, and with it an open search and the
    // open article; anything else goes to the top row. setMode above dropped the held view, so a
    // view that stays is held again (its row is shown already: no second rebuild).
    if (m_sidebar.shows(m_view.kind, m_view.id)) { m_sidebar.setHeld(m_view.kind, m_view.id); m_articles.setFilter(m_view.filter); }
    else openView(int(ViewKind::All), 0);
}

void AppController::selectView(int viewKind, const QVariant& idValue) {
    auto id = idValue.toLongLong();
    if (!validView(viewKind, id)) return;
    // The UI can only select rows the sidebar shows; anything else lands on the top row.
    if (!m_sidebar.contains(ViewKind(viewKind), id) || !m_sidebar.shows(ViewKind(viewKind), id)) { viewKind = int(ViewKind::All); id = 0; }
    openView(viewKind, id);
}

bool AppController::openAdjacentView(bool forward) {
    const bool folder = m_view.kind == ViewKind::Folder;
    if ((m_view.kind != ViewKind::Feed && !folder) || !m_articles.atViewEdge(forward)) return false;
    const auto& rows = m_sidebar.rows();
    int from = m_sidebar.rowForView(int(m_view.kind), m_view.id);
    // A collapsed folder can hide the open view. Its row stands in for it.
    if (from < 0) from = m_sidebar.hiddenParentRow(int(m_view.kind), m_view.id);
    if (from < 0) return false;
    const auto account = rows[from].accountId;
    int depth = rows[from].depth;
    const int step = forward ? 1 : -1;
    for (int i = from + step; i >= 0 && i < rows.size(); i += step) {
        if (rows[i].viewKind != int(m_view.kind) || rows[i].accountId != account) continue;
        if (folder) {
            // A folder lists its subfolders' articles too, so neither those nor the folders around it come next.
            if (rows[i].depth > depth) continue;
            if (!forward && rows[i].depth < depth) { depth = rows[i].depth; continue; }
        }
        const auto view = scoped(int(m_view.kind), rows[i].itemId);
        const auto result = m_articles.openViewEdge(view, forward);
        if (result == ArticleListModel::EdgeResult::Failed) return false;
        if (result == ArticleListModel::EdgeResult::Empty) continue;
        m_view = view;
        m_sidebar.setHeld(view.kind, view.id);
        emit viewChanged();
        return true;
    }
    return false;
}

static void revealInSidebar(SidebarModel& sidebar, int kind, qint64 id) {
    for (int row = sidebar.hiddenParentRow(kind, id); row >= 0; row = sidebar.hiddenParentRow(kind, id)) {
        const auto parent = sidebar.rows().at(row).itemId;
        sidebar.toggleFolder(parent);
        if (sidebar.isCollapsed(parent)) break;   // the snapshot read failed
    }
}

void AppController::openFeedView(qint64 feedId, qint64 keep) {
    // Held, so its row shows whatever the mode, and revealed in any collapsed folder.
    const int kind = int(ViewKind::Feed);
    openView(kind, feedId, keep);
    revealInSidebar(m_sidebar, kind, feedId);
}

void AppController::openView(int viewKind, qint64 id, qint64 keep) {
    if (ViewKind(viewKind) == ViewKind::Today) checkDay();   // the timer may not have run since a resume
    m_view = scoped(viewKind, id);
    // The open view keeps its row; the one left behind goes if it has nothing to show.
    m_sidebar.setHeld(m_view.kind, m_view.id);
    m_articles.setView(m_view, keep);
    emit viewChanged();
}

void AppController::refresh() { m_engine.refreshAll(true); }
void AppController::refreshFeed(qint64 feedId) { m_engine.refreshFeed(feedId); }

AppController::ArticleActions AppController::articleActions(const AccountRecord& account) const {
    if (account.kind == "local" || account.kind == "readlater") return {true, true, false};
    const auto caps = m_engine.capabilities(account);
    return {caps.syncRead, caps.syncStar, true};
}

QSet<qint64> AppController::readOnlyAccounts() const {
    QSet<qint64> excluded;
    for (const auto& account : m_store.accounts())
        if (!articleActions(account).read) excluded.insert(account.id);
    return excluded;
}

void AppController::changeFlag(qint64 articleId, bool readFlag, bool value) {
    const auto article = m_store.article(articleId);
    if (!article) return;
    const bool waiting = m_store.publishingImport();
    const bool current = waiting ? (readFlag ? m_articles.displayedRead(*article) : m_articles.displayedStar(*article))
                                 : (readFlag ? article->isRead : article->isStarred);
    if (current == value) return;
    const auto feed = m_store.feed(article->feedId);
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    if (!account) return;
    const auto actions = articleActions(*account);
    if (!(readFlag ? actions.read : actions.star)) return;
    if (waiting) {
        // Capture intent, never a row index or a toggle against future state.
        m_importEdits.append([this, articleId, readFlag, value] { changeFlag(articleId, readFlag, value); });
        m_articles.previewFlag(articleId, readFlag, value);
        emit articleDetailsChanged();
        return;
    }
    if (!m_store.beginBulk()) return emit toast("Could not save article change");
    if (readFlag) m_store.setRead(articleId, value);
    else m_store.setStarred(articleId, value);
    if (actions.remote) {
        const auto action = readFlag ? (value ? "read" : "unread") : (value ? "star" : "unstar");
        m_engine.queue().record(account->id, articleId, action, QDateTime::currentSecsSinceEpoch());
    }
    if (!m_store.endBulk()) emit toast("Could not save article change");
}

void AppController::setRead(const QVariant& articleId, bool read) {
    changeFlag(articleId.toLongLong(), true, read);
}

void AppController::setStarred(const QVariant& articleId, bool starred) {
    changeFlag(articleId.toLongLong(), false, starred);
}

// A search applies to the whole result set, independent of how far the list has paged.
SearchQuery AppController::searchFor(const ViewSelector& view) const {
    if (view.kind != m_view.kind || view.id != m_view.id) return {};
    return m_articles.search();
}

int AppController::unreadCountInView(int viewKind, const QVariant& idValue) {
    const auto id = idValue.toLongLong();
    if (!validView(viewKind, id)) return 0;
    if (todayMovedUnderAction(viewKind)) return -1;
    const ViewSelector v = scoped(viewKind, id);
    if (m_store.publishingImport())
        return int(m_store.unreadSnapshot(v, QDateTime::currentSecsSinceEpoch(), searchFor(v),
                                          readOnlyAccounts(), m_articles.previews()).size());
    return m_store.unreadCount(v, searchFor(v), readOnlyAccounts());
}

void AppController::updateCanMarkAllRead() {
    const auto search = searchFor(m_view);
    const bool can = m_store.publishingImport()
        ? !m_store.unreadSnapshot(m_view, QDateTime::currentSecsSinceEpoch(), search, readOnlyAccounts(), m_articles.previews()).isEmpty()
        : m_store.hasUnread(m_view, search, readOnlyAccounts());
    if (can == m_canMarkAllRead) return;
    m_canMarkAllRead = can;
    emit canMarkAllReadChanged();
}

// A stream scope uses one server call per account. Explicit IDs remain individually
// cancellable until their batch goes on the wire. Local and Read Later queue nothing.
// Return -1 for a failed transaction, distinct from a successful save that changed no rows.
int AppController::finishMarkRead(MarkAllReadResult result, const QString& scope, qint64 now) {
    QHash<qint64, qint64> streams;
    const auto& idsByAccount = result.idsByAccount;
    for (auto it = idsByAccount.cbegin(); it != idsByAccount.cend(); ++it) {
        const auto account = m_store.account(it.key());
        if (it->isEmpty() || !account || account->kind == "local" || account->kind == "readlater") continue;
        const auto caps = m_engine.capabilities(*account);
        if (!caps.syncRead) continue;
        // The server-side cut is the account's last sync, not `now`: anything the server crawled
        // since then has never been shown here, so it must stay unread there.
        const qint64 cutoff = account->lastSyncAt > 0 ? std::min(account->lastSyncAt, now) : now;
        auto& queue = m_engine.queue();
        if (scope.isEmpty() || !caps.markAllRead) {
            if (queue.recordReads(it.key(), *it, now)) continue;
        } else {
            const auto stream = queue.recordMarkAllRead(it.key(), scope, cutoff, now);
            if (stream) { streams.insert(it.key(), stream); continue; }
        }
        m_store.endBulk(false);
        return -1;
    }
    if (!m_store.endBulk()) return -1;
    if (!result.changed) return 0;
    m_lastMarkRead = std::move(result);
    m_readStreams = std::move(streams);
    emit markReadUndoChanged(m_lastMarkRead.changed);
    return m_lastMarkRead.changed;
}

int AppController::undoMarkRead() {
    if (!m_lastMarkRead.changed) return 0;
    const auto failed = [this] {
        emit markReadUndoFailed();
        return 0;
    };
    if (!m_store.beginBulk(/*reserveWriter=*/true)) return failed();
    const auto now = QDateTime::currentSecsSinceEpoch();
    int changed = 0;
    for (auto it = m_lastMarkRead.idsByAccount.cbegin(); it != m_lastMarkRead.idsByAccount.cend(); ++it) {
        const auto account = m_store.account(it.key());
        if (!account) continue;
        const auto actions = articleActions(*account);
        if (!actions.read) continue;
        const auto result = m_store.undoMarkRead(it.key(), *it, m_lastMarkRead.unreadRevisions);
        if (!result || (actions.remote && !m_engine.queue().undoReads(it.key(), *result, m_readStreams.value(it.key()), now))) {
            m_store.endBulk(false);
            return failed();
        }
        changed += int(result->restored.size());
    }
    if (!m_store.endBulk()) return failed();
    m_lastMarkRead = {};
    m_readStreams.clear();
    emit markReadUndoChanged(0);
    return changed;
}

bool AppController::hasReadOnlyUnread() const {
    const auto excluded = readOnlyAccounts();
    if (excluded.isEmpty()) return false;
    for (const auto account : m_store.unreadAccountIds(m_view, searchFor(m_view)))
        if (excluded.contains(account)) return true;
    return false;
}

int AppController::prepareMarkAllRead() {
    m_confirmExpired = false;
    if (todayMovedUnderAction(int(m_view.kind))) {
        m_confirmReadIds.clear();
        return -1;
    }
    m_confirmReadIds = m_store.unreadSnapshot(m_view, QDateTime::currentSecsSinceEpoch(), searchFor(m_view),
                                             readOnlyAccounts(), m_articles.previews());
    m_confirmIncludesHidden = m_view.includeHidden;
    return int(m_confirmReadIds.size());
}

int AppController::confirmMarkAllRead() {
    checkDay();
    if (std::exchange(m_confirmExpired, false)) {
        emit toast(QStringLiteral("The day changed, so nothing was marked as read."));
        return 0;
    }
    const auto snapshot = std::exchange(m_confirmReadIds, {});
    return markReadByIds(snapshot.keys(), snapshot, m_confirmIncludesHidden);
}

int AppController::markReadByIds(const QList<qint64>& ids, const QHash<qint64, qint64>& revisions, bool includeHidden) {
    if (ids.isEmpty()) return 0;
    // Keep the confirmed IDs and unread revisions even if the view changes.
    const auto save = [this, ids, revisions, includeHidden] {
        if (!m_store.beginBulk(/*reserveWriter=*/true)) return -1;
        // A server stream could now include arrivals outside the confirmed or searched set.
        return finishMarkRead(m_store.markReadByIds(ids, revisions, readOnlyAccounts(), includeHidden), {},
                              QDateTime::currentSecsSinceEpoch());
    };
    if (m_store.publishingImport()) {
        m_importEdits.append([this, save] {
            // Post-commit listeners such as the sidebar can fail their own transactions.
            if (save() < 0) emit toast("Could not save article changes");
        });
        m_articles.previewReads(ids);
        emit articleDetailsChanged();
        return 0; // No rows have committed yet.
    }
    return std::max(0, save());
}

int AppController::markAllRead(int viewKind, const QVariant& idValue) {
    const auto id = idValue.toLongLong();
    if (!validView(viewKind, id) || todayMovedUnderAction(viewKind)) return 0;
    const ViewSelector v = scoped(viewKind, id);
    const qint64 now = QDateTime::currentSecsSinceEpoch();   // one cutoff for the local mark and the queued server call
    if (const auto query = searchFor(v); !query.isEmpty() || m_store.publishingImport()) {
        const auto snapshot = m_store.unreadSnapshot(v, now, query, readOnlyAccounts(), m_articles.previews());
        return markReadByIds(snapshot.keys(), snapshot, v.includeHidden);
    }
    // The server's mark-all-as-read covers one stream of one account. All maps onto each account's
    // reading list (an account filter only leaves that account's ids), Feed/Folder onto their
    // stream. Read Later has no such stream, and neither has "starred in this feed", so those
    // queue per-article reads. So does any view while a rule is enabled: a stream would also
    // cover the articles it hides, including ones the server has that this library has not seen.
    QString scope;
    if (v.filter != ViewFilter::Starred && !m_store.hasActiveFilters()) {
        switch (v.kind) {
        case ViewKind::All: scope = "all"; break;
        case ViewKind::Feed: scope = "feed:" + QString::number(v.id); break;
        case ViewKind::Folder: scope = "folder:" + QString::number(v.id); break;
        // A server marks a stream read up to a time, never from one: it would clear earlier days too.
        case ViewKind::Today:
        case ViewKind::ReadLater:
        case ViewKind::Tag: break;
        }
    }
    if (!m_store.beginBulk()) return 0;
    return std::max(0, finishMarkRead(m_store.markAllRead(v, now, readOnlyAccounts()), scope, now));
}

void AppController::openInBrowser(const QString& url, bool background) {
    if (url.trimmed().isEmpty()) return;
    // Links come from untrusted feed content: xdg-open would happily run file:///usr/bin/xterm or
    // hand smb:// and custom schemes to whatever handler is installed. Only web and mail links go out.
    QUrl target(url.trimmed());
    const bool mail = target.isValid() && target.scheme().compare(QLatin1String("mailto"), Qt::CaseInsensitive) == 0 && !target.path().isEmpty();
    if (!isWebUrl(target) && !mail) { emit toast(QStringLiteral("Unsupported link")); return; }
    if (mail) {
        // Some mail clients honour attach=/attachment= in a mailto: link, which would let an article
        // mail out a local file: pass on only the address and the plain header fields.
        QUrlQuery kept;
        for (const auto& [key, value] : QUrlQuery(target).queryItems(QUrl::FullyEncoded)) {
            const QString k = key.toLower();
            if (k == QLatin1String("subject") || k == QLatin1String("body") || k == QLatin1String("cc")) kept.addQueryItem(key, value);
        }
        target.setQuery(kept);
        target.setFragment({});
    }
#ifdef Q_OS_MACOS
    // `open -g` hands the link to the default browser without bringing it to the front. The URL was
    // checked above, so it starts with a scheme and can't be mistaken for an option.
    if (background && QProcess::startDetached(QStringLiteral("/usr/bin/open"), {QStringLiteral("-g"), target.toString(QUrl::FullyEncoded)})) return;
#endif
    const QString hyprctl = background ? QStandardPaths::findExecutable("hyprctl") : QString();
    m_browserFocus.reset(hyprctl.isEmpty() ? nullptr : new BrowserFocus(hyprctl, m_browserFocus ? m_browserFocus->waitingLinks() : 0));
    QDesktopServices::openUrl(target);
}

void AppController::copyText(const QString& text) {
    // A process without a GUI (the command line, tests) has no clipboard to reach.
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) return;
    if (auto* clipboard = QGuiApplication::clipboard()) clipboard->setText(text);
}

void AppController::copyLink(const QString& url) {
    copyText(url);
    emit toast(QStringLiteral("Link copied"));
}

void AppController::noteVisibleRows(int first, int end) {
    for (int i = std::max(first, 0); i < std::min(end, m_articles.count()); ++i)
        if (!m_articles.isReadAt(i)) m_seenArticles.insert(m_articles.articleIdAt(i));
}

void AppController::resetVisibleRows(int passed) {
    // Discard the old viewport without writing. Keep only IDs already
    // scrolled past if the user's last scroll is still awaiting its timer.
    const auto seen = std::exchange(m_seenArticles, {});
    for (int i = 0; i < std::min(passed, m_articles.count()); ++i) {
        const auto id = m_articles.articleIdAt(i);
        if (seen.contains(id)) m_seenArticles.insert(id);
    }
}

void AppController::markScrolledRows(int passed) {
    const auto seen = std::exchange(m_seenArticles, {});
    // Take one snapshot of the account preferences and publish one model update
    // after the entire scroll. Reloading the list inside this loop shifts rows.
    passed = std::clamp(passed, 0, m_articles.count());
    if (!passed || seen.isEmpty()) return;
    QHash<qint64, bool> enabled;
    for (const auto& account : m_store.accounts()) {
        if (!m_pendingScroll.value(account.id, account.markReadOnScroll)) continue;
        const auto actions = articleActions(account);
        if (actions.read) enabled.insert(account.id, actions.remote);
    }
    if (enabled.isEmpty()) return;
    const auto now = QDateTime::currentSecsSinceEpoch();
    const bool waiting = m_store.publishingImport();
    if (!waiting && !m_store.beginBulk()) return;
    for (int i = 0; i < passed; ++i) {
        if (!seen.contains(m_articles.articleIdAt(i))) continue;
        const auto account = m_articles.accountIdAt(i);
        if (!enabled.contains(account) || m_articles.isReadAt(i)) continue;
        const auto id = m_articles.articleIdAt(i);
        if (waiting) { setRead(id, true); continue; }
        m_store.setRead(id, true);
        if (enabled.value(account)) m_engine.queue().record(account, id, "read", now);
    }
    if (!waiting && !m_store.endBulk()) emit toast("Could not save article changes");
}

bool AppController::markReadOnScroll(qint64 accountId) {
    const auto acc = m_store.account(accountId);
    return acc && m_pendingScroll.value(accountId, acc->markReadOnScroll);
}

void AppController::setMarkReadOnScroll(qint64 accountId, bool on) {
    const auto acc = m_store.account(accountId);
    if (!acc || (on && !articleActions(*acc).read)) return;
    if (m_store.publishingImport()) {
        // Only the final preference needs saving. Scrolls capture their IDs
        // using the preference in effect when the rows pass the viewport.
        if (!m_pendingScroll.contains(accountId))
            m_importEdits.append([this, accountId] { setMarkReadOnScroll(accountId, m_pendingScroll.take(accountId)); });
        m_pendingScroll.insert(accountId, on);
        return;
    }
    if (acc->markReadOnScroll != on && !m_store.setAccountMarkReadOnScroll(accountId, on)) {
        emit scrollPreferenceRejected(accountId, acc->markReadOnScroll);
        emit toast("Could not save mark read on scroll");
    }
}

static QString providerName(const AccountRecord& account) {
    if (account.kind == "freshrss") return QStringLiteral("FreshRSS");
    if (account.kind == "miniflux") return QStringLiteral("Miniflux");
    return account.name;
}

// Two accounts can share a name and host. The user and endpoint tell them apart.
static QString accountLabel(const AccountRecord& account) {
    QString where = QUrl(account.endpoint).adjusted(QUrl::RemoveScheme | QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment).toDisplayString().mid(2);
    if (!account.username.isEmpty()) where = account.username + '@' + where;
    return where.isEmpty() ? account.name : account.name + " · " + where;
}

QVariantList AppController::subscriptionAccounts() {
    QVariantList choices;
    for (const auto& account : m_store.accounts()) {
        if (account.kind == "local")
            choices.prepend(QVariantMap{{"id", itemKey(account.id)}, {"name", "Local"}});
        else if (m_engine.capabilities(account).subscriptionChanges.contains(SubscriptionChange::Kind::Subscribe))
            choices.append(QVariantMap{{"id", itemKey(account.id)}, {"name", accountLabel(account)}});
    }
    return choices;
}

// category: null keeps the feed's category; an empty string moves it to the account's default.
void AppController::changeRemoteFeed(const QVariant& id, const QString& stream, const QString& title,
                                     const QVariant& category, const QVariantMap& removal) {
    using Kind = SubscriptionChange::Kind;
    const auto feed = m_store.feed(id.toLongLong());
    if (!feed || stream.isEmpty() || feed->remoteId != stream || isEditable(*feed)) {
        emit feedEditFinished("Subscription changed. Reopen the editor.");
        return;
    }
    const bool removing = !removal.isEmpty();
    if (removing && syncing()) {
        emit feedEditFinished("Wait for sync to finish, then confirm again.");
        return;
    }
    if (removing && removalCounts(id) != removal) {
        emit feedEditFinished("Subscription changed. Review before confirming.");
        return;
    }
    SubscriptionChange change{removing ? Kind::Unsubscribe : category.isNull() ? Kind::RenameFeed : Kind::MoveFeed};
    change.accountId = feed->accountId;
    change.feedId = feed->id;
    change.feedRemoteId = stream;
    if (!removing) {
        change.title = title.trimmed();
        change.category = category.toString().trimmed();
    }
    runRemoteEdit(std::move(change));
}

QVariantMap AppController::remoteFolderDetails(const QVariant& idValue) {
    const auto folder = m_store.folder(idValue.toLongLong());
    const auto account = folder && !folder->remoteId.isEmpty() ? m_store.account(folder->accountId) : std::nullopt;
    if (!account) return {};
    const auto caps = m_engine.capabilities(*account);
    const bool rename = caps.subscriptionChanges.contains(SubscriptionChange::Kind::RenameFolder);
    const bool remove = caps.subscriptionChanges.contains(SubscriptionChange::Kind::RemoveFolder);
    if (!rename && !remove) return {};
    int feeds = 0, categories = 0;
    for (const auto& feed : m_store.feeds(account->id)) feeds += feed.folderId == folder->id;
    for (const auto& other : m_store.folders(account->id)) categories += !other.remoteId.isEmpty();
    // Where removal would delete the feeds too, only an empty category can go,
    // and never the last one: such a server keeps every feed in a category.
    return {{"id", itemKey(folder->id)}, {"title", folder->title}, {"stream", folder->remoteId},
            {"accountName", accountLabel(*account)}, {"provider", providerName(*account)},
            {"canRename", rename}, {"canRemove", remove}, {"feeds", feeds},
            {"removalDeletesFeeds", caps.folderRemovalDeletesFeeds},
            {"lastCategory", caps.folderRemovalDeletesFeeds && categories <= 1}};
}

void AppController::changeRemoteFolder(const QVariant& id, const QString& stream, const QString& title, bool removing) {
    using Kind = SubscriptionChange::Kind;
    const auto folder = m_store.folder(id.toLongLong());
    if (!folder || stream.isEmpty() || folder->remoteId != stream) {
        emit feedEditFinished("Category changed. Reopen the editor.");
        return;
    }
    SubscriptionChange change{removing ? Kind::RemoveFolder : Kind::RenameFolder};
    change.accountId = folder->accountId;
    change.folderId = folder->id;
    change.folderRemoteId = stream;
    if (!removing) change.title = title.trimmed();
    runRemoteEdit(std::move(change));
}

void AppController::runRemoteEdit(SubscriptionChange change) {
    const auto generation = ++m_editGeneration;
    change.cancelled = [this, generation] { return generation != m_editGeneration; };
    m_engine.applySubscriptionChange(change, [this, generation](Result<Unit> result) {
        if (generation == m_editGeneration) emit feedEditFinished(result.error);
        else emit toast(result.ok ? "Subscription updated" : result.error);
    });
}

void AppController::addFeed(const QString& input, const QString& title, bool selected, const QString& advertisedTitle,
                            const QVariant& destination) {
    cancelFeedDiscovery();
    const auto account = destination.isNull() ? m_store.accountByKind("local") : m_store.account(destination.toLongLong());
    const bool remote = account && account->kind != "local";
    const auto url = subscriptionUrl(input);
    if (remote && !url.userInfo().isEmpty()) {
        emit feedSubscriptionFailed("Use a feed address without embedded credentials for remote subscriptions.");
        return;
    }
    if (!account || url.isEmpty() || m_store.subscribed(account->id, url)
        || (remote && !m_engine.capabilities(*account).subscriptionChanges.contains(SubscriptionChange::Kind::Subscribe))) {
        emit feedSubscriptionFailed("Already subscribed or invalid URL");
        return;
    }
    m_discovery.discover(url, [this, accountId = account->id, remote, title, selected, advertisedTitle](Result<QList<FeedCandidate>> result) {
        if (!result.ok) { emit feedSubscriptionFailed(result.error); return; }
        const auto& candidate = result.value.first();
        if (!candidate.validated) {
            if (selected) {
                emit feedSubscriptionFailed("That link is a website. Choose another feed or enter a direct feed URL.");
                return;
            }
            QVariantList choices;
            for (const auto& item : result.value)
                choices << QVariantMap{{"url", item.url.toString()}, {"title", item.title},
                                       {"displayUrl", item.url.toDisplayString(QUrl::RemoveUserInfo)}};
            emit feedChoicesReady(choices);
            return;
        }

        const auto generation = m_addGeneration;
        commitSubscription(accountId, candidate, title, selected ? advertisedTitle : QString(),
                           [this, generation] { return generation != m_addGeneration; },
                           [this, accountId, remote, generation](Result<qint64> result) {
            // notice: something the server did differently, such as keeping its own title.
            const auto message = result.notice.isEmpty() ? QStringLiteral("Subscribed") : result.notice;
            if (remote && generation != m_addGeneration) emit toast(result.ok ? message : result.error);
            else if (result.ok) emit feedSubscribed(accountId, result.notice);
            else emit feedSubscriptionFailed(result.error);
        });
    });
}

void AppController::commitSubscription(qint64 accountId, const FeedCandidate& candidate, const QString& title,
                                       const QString& fallbackTitle, std::function<bool()> cancelled, Callback<qint64> done) {
    // Recheck the final URL after redirects and any imports during the request.
    const auto& response = *candidate.validated;
    const auto account = m_store.account(accountId);
    // The saved feed, by its requested address or the one its redirects led to.
    const auto existing = [this, accountId, url = response.requestedUrl, hash = response.resolvedUrlHash,
                           legacy = response.legacyRootHash] {
        return m_store.subscribedFeed(accountId, QUrl(url), 0, hash, legacy);
    };
    const auto duplicate = [existing] { return existing().has_value(); };
    if (!account || duplicate()) {
        done(Result<qint64>::failure("Already subscribed or invalid URL"));
        return;
    }
    if (account->kind != "local") {
        SubscriptionChange change{SubscriptionChange::Kind::Subscribe};
        change.accountId = accountId;
        change.url = response.requestedUrl;
        change.resolvedUrlHash = response.resolvedUrlHash;
        change.title = title.trimmed();
        // A second request for the same feed, from a retry or the window, waits behind the first.
        // Once the first has been saved, it is dropped before anything is sent.
        change.cancelled = [cancelled, duplicate] { return (cancelled && cancelled()) || duplicate(); };
        m_engine.applySubscriptionChange(change, [this, accountId, existing, done = std::move(done)](Result<Unit> result) {
            if (result.ok) m_engine.refreshAccount(accountId);
            else if (existing()) return done(Result<qint64>::failure("Already subscribed or invalid URL"));
            if (!result.ok) return done(Result<qint64>::failure(result.error));
            done(Result<qint64>::success(existing().value_or(0), result.notice));   // 0 until the account lists it
        });
        return;
    }
    if (cancelled && cancelled()) {
        done(Result<qint64>::failure("Subscription cancelled"));
        return;
    }
    // Keep the response we validated, including the first articles and cache
    // headers. A second request could return a different document.
    FeedRecord feed;
    feed.accountId = accountId;
    feed.url = response.requestedUrl;
    feed.resolvedUrlHash = response.resolvedUrlHash;
    feed.title = title.trimmed();
    if (feed.title.isEmpty()) feed.title = candidate.title.trimmed();
    if (feed.title.isEmpty()) feed.title = fallbackTitle.trimmed();
    feed.siteUrl = response.feed.siteUrl;
    feed.etag = response.etag;
    feed.lastModified = response.lastModified;
    if (!m_store.saveValidatedFeed(feed, response.feed.items, QDateTime::currentSecsSinceEpoch(), false,
                                   response.legacyRootHash)) {
        done(Result<qint64>::failure("Could not save this subscription"));
        return;
    }
    m_readLater.setOnline(true);                        // rules may also have acted on what waited for them
    done(Result<qint64>::success(existing().value_or(0)));
}

// Only the local account's subscriptions are Rill's to change. A FreshRSS feed removed here comes
// back on the next sync (minus its cascaded pending stars) and a rename is reverted, so refuse
// both rather than lose the edit silently.
bool AppController::isEditable(const FeedRecord& feed) const {
    const auto acc = m_store.account(feed.accountId);
    return acc && acc->kind == "local";
}

bool AppController::validDestination(qint64 accountId, qint64 folderId) const {
    if (!folderId) return true;
    const auto folder = m_store.folder(folderId);
    return folder && folder->accountId == accountId && folder->remoteId.isEmpty();
}

QVariantMap AppController::folderDetails(const QVariant& idValue) {
    const auto id = idValue.toLongLong();
    const auto f = m_store.folder(id);
    if (!f || !f->remoteId.isEmpty()) return {};
    const auto account = m_store.account(f->accountId);
    if (!account || account->kind != "local") return {};
    return {{"id", itemKey(id)}, {"title", f->title}, {"parentId", itemKey(f->parentId.value_or(0))}};
}

QVariantList AppController::folderChoices(const QVariant& excludeIdValue) {
    const auto excludeId = excludeIdValue.toLongLong();
    const auto local = m_store.accountByKind("local");
    if (!local) return {};
    QVariantList choices{QVariantMap{{"id", 0}, {"path", "Local (top level)"}}};
    QHash<qint64, QList<FolderRecord>> children;
    for (const auto& f : m_store.folders(local->id))
        if (f.id != excludeId && f.remoteId.isEmpty()) children[f.parentId.value_or(0)].append(f);
    const auto append = [&](auto& self, qint64 parent, const QString& prefix) -> void {
        QHash<QString, int> occurrences;
        for (const auto& f : children.value(parent)) {
            const int n = ++occurrences[f.title];
            const QString path = prefix + f.title + (n > 1 ? QStringLiteral(" (%1)").arg(n) : QString());
            choices << QVariantMap{{"id", itemKey(f.id)}, {"path", path}};
            self(self, f.id, path + " › ");
        }
    };
    append(append, 0, {});
    return choices;
}

void AppController::revealCreatedFolder(const QVariant& folderId) {
    const auto id = folderId.toLongLong();
    if (!m_sidebar.contains(ViewKind::Folder, id)) {
        emit toast("Folder created in Local. Switch accounts to see it.");
        return;
    }
    // Hold even an empty folder in Unread or Starred, then reveal any collapsed path.
    const int kind = int(ViewKind::Folder);
    openView(kind, id);
    revealInSidebar(m_sidebar, kind, id);
}

qint64 AppController::saveFolder(qint64 id, const QString& title, qint64 parentId) {
    // Reserve the writer before checking siblings, including for root-level creations.
    if (!m_store.beginBulk(/*reserveWriter=*/true)) return 0;
    const auto saved = saveFolderInTransaction(id, title, parentId);
    return m_store.endBulk(saved != 0) ? saved : 0;
}

qint64 AppController::saveFolderInTransaction(qint64 id, const QString& title, qint64 parentId) {
    const auto local = m_store.accountByKind("local");
    const auto name = title.trimmed();
    if (!local || name.isEmpty() || !validDestination(local->id, parentId)) return 0;
    FolderRecord folder;
    folder.accountId = local->id;
    folder.title = name;
    if (parentId) folder.parentId = parentId;
    if (id) {
        const auto old = m_store.folder(id);
        if (!old || old->accountId != local->id || !old->remoteId.isEmpty()) return 0;
        if (old->parentId == folder.parentId && old->title == name) return id;
    }
    // Import may preserve identical siblings. Never merge an interactive edit into one.
    for (const auto& sibling : m_store.folders(local->id))
        if (sibling.id != id && sibling.parentId == folder.parentId && sibling.title == name) return 0;
    if (!id) return m_store.upsertFolder(folder);
    return m_store.moveFolder(id, folder.parentId, name) ? id : 0;
}

bool AppController::removeFolder(const QVariant& idValue) {
    const auto id = idValue.toLongLong();
    return !folderDetails(id).isEmpty() && m_store.removeFolder(id);
}

void AppController::editFeed(const QVariant& idValue, const QString& title, const QString& input, const QVariant& folderIdValue) {
    const auto id = idValue.toLongLong();
    // Null leaves the current folder alone. Zero explicitly moves to the root.
    const bool move = !folderIdValue.isNull();
    const auto folderId = folderIdValue.toLongLong();
    m_editDiscovery.cancel();
    const auto original = m_store.feed(id);
    const auto url = subscriptionUrl(input);
    if (!original || !isEditable(*original) || !validDestination(original->accountId, folderId)) {
        emit feedEditFinished("Choose a local subscription and folder.");
        return;
    }
    const bool changed = url != subscriptionUrl(original->url);
    if (url.isEmpty() || (changed && m_store.subscribed(original->accountId, url, id))) {
        emit feedEditFinished("Invalid URL or already subscribed.");
        return;
    }
    const auto save = [this, original = *original, name = title.trimmed(), folderId, move](const FeedCandidate* candidate) {
        // Recheck the target after discovery. The store merges preferences under its writer lock.
        auto feed = m_store.feed(original.id);
        if (!feed || feed->accountId != original.accountId || !isEditable(*feed) || feed->url != original.url
            || feed->addressRevision != original.addressRevision
            || !validDestination(feed->accountId, folderId)) {
            emit feedEditFinished("Subscription or folder changed. Reopen the editor.");
            return;
        }
        feed->title = name;
        if (move) feed->folderId = folderId ? std::optional(folderId) : std::nullopt;
        if (candidate) {
            const auto& response = *candidate->validated;
            if (m_store.subscribed(feed->accountId, QUrl(response.requestedUrl), feed->id, response.resolvedUrlHash, response.legacyRootHash)) {
                emit feedEditFinished("Already subscribed to this feed.");
                return;
            }
            feed->url = response.requestedUrl;
            feed->resolvedUrlHash = response.resolvedUrlHash;
            feed->siteUrl = response.feed.siteUrl;
            feed->iconPath.clear();
            feed->etag = response.etag;
            feed->lastModified = response.lastModified;
            feed->failCount = 0;
            feed->lastError.clear();
            feed->nextRefreshAt = 0;
        }
        QList<RuleNotice> notices;
        const bool ok = candidate
            ? m_store.saveValidatedFeed(*feed, candidate->validated->feed.items, QDateTime::currentSecsSinceEpoch(),
                                        move, candidate->validated->legacyRootHash, &notices)
            : m_store.editFeedDetails(*feed, move);
        if (ok && candidate) {
            m_readLater.setOnline(true);
            emit feedAddressChanged(feed->accountId);
            if (!notices.isEmpty()) m_engine.announce(notices);
        }
        emit feedEditFinished(ok ? QString() : QStringLiteral("Could not save subscription."));
    };
    if (!changed) {
        save(nullptr);
        return;
    }
    m_editDiscovery.discover(url, [this, save](Result<QList<FeedCandidate>> result) {
        if (!result.ok) { emit feedEditFinished(result.error); return; }
        const auto& candidate = result.value.first();
        if (!candidate.validated) { emit feedEditFinished("Enter a direct feed URL."); return; }
        save(&candidate);
    });
}

QVariantMap AppController::removalCounts(const QVariant& feedIdValue) {
    const auto feedId = feedIdValue.toLongLong();
    if (!m_store.beginBulk()) return {};
    const auto feed = m_store.feed(feedId);
    const auto counts = feed && (isEditable(*feed) || feedDetails(feedId)["canUnsubscribe"].toBool()) ? m_store.feedCounts(feedId) : std::nullopt;
    if (!m_store.endBulk() || !counts) return {};
    QByteArray identity;
    QDataStream out(&identity, QIODevice::WriteOnly);
    const int rules = rulesLimitedTo("feed", feedId);
    out << feedId << feed->accountId << feed->remoteId << feed->title << feed->url << feed->addressRevision << counts->fingerprint << rules;
    const auto token = QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex();
    return {{"articles", counts->articles}, {"starred", counts->starred}, {"rules", rules}, {"title", feed->title},
            {"url", QUrl(feed->url).toDisplayString(QUrl::RemoveUserInfo)}, {"token", QString::fromLatin1(token)}};
}

bool AppController::removeFeed(const QVariant& feedIdValue, const QVariantMap& expected) {
    const auto feedId = feedIdValue.toLongLong();
    if (!m_store.beginBulk(/*reserveWriter=*/true)) return false;
    const auto feed = m_store.feed(feedId);
    const auto current = feed && isEditable(*feed) ? removalCounts(feedId) : QVariantMap{};
    if (current.isEmpty()) {
        m_store.endBulk(false);
        if (feed && !isEditable(*feed)) emit toast(QStringLiteral("Only local feeds can be renamed or removed"));
        return false;
    }
    return m_store.endBulk(current == expected && m_store.removeFeed(feedId));
}

bool AppController::renameFeed(qint64 feedId, const QString& title) {
    auto feed = m_store.feed(feedId);
    if (!feed) return false;
    if (!isEditable(*feed)) { emit toast(QStringLiteral("Only local feeds can be renamed or removed")); return false; }
    feed->title = title;
    if (m_store.editFeedDetails(*feed, /*move=*/false)) return true;
    emit toast(QStringLiteral("Could not rename feed"));
    return false;
}

static QString readingModeName(ReadingMode mode) {
    if (mode == ReadingMode::Website) return QStringLiteral("website");
    if (mode == ReadingMode::Reader) return QStringLiteral("reader");
    return QStringLiteral("feed");
}

QVariantMap AppController::feedDetails(const QVariant& feedIdValue) {
    const auto feedId = feedIdValue.toLongLong();
    const auto f = m_store.feed(feedId);
    if (!f) return {};
    const auto account = m_store.account(f->accountId);
    const auto edits = account && !f->remoteId.isEmpty() ? m_engine.capabilities(*account).subscriptionChanges
                                                         : QSet<SubscriptionChange::Kind>{};
    const auto folder = f->folderId ? m_store.folder(*f->folderId) : std::nullopt;
    return {{"stream", f->remoteId}, {"category", folder ? folder->title : QString()},
            {"accountName", account ? accountLabel(*account) : QString()},
            {"provider", account ? providerName(*account) : QString()},
            // FreshRSS keeps a default category. Miniflux files every feed under a named one.
            {"defaultCategory", account && account->kind == "freshrss"},
            {"canRename", edits.contains(SubscriptionChange::Kind::RenameFeed)},
            {"canMove", edits.contains(SubscriptionChange::Kind::MoveFeed)},
            {"canUnsubscribe", edits.contains(SubscriptionChange::Kind::Unsubscribe)},
            {"id", itemKey(f->id)}, {"title", f->title}, {"url", f->url}, {"siteUrl", f->siteUrl}, {"readingMode", readingModeName(f->readingMode)},
            {"lastError", f->lastError}, {"accountId", f->accountId}, {"editable", isEditable(*f)},
            {"folderId", itemKey(f->folderId.value_or(0))}};
}

void AppController::openFeedMenuAction(const QVariant& feedIdValue, const QString& action) {
    const auto feedId = feedIdValue.toLongLong();
    if (action == "refresh") { refreshFeed(feedId); return; }
    if (action == "remove") {
        const auto feed = m_store.feed(feedId);
        if (feed && (isEditable(*feed) || feedDetails(feedId)["canUnsubscribe"].toBool())) emit feedRemovalRequested(itemKey(feedId));
        else emit toast("Only local subscriptions can be removed.");
        return;
    }
    for (auto mode : {ReadingMode::Feed, ReadingMode::Reader, ReadingMode::Website}) {
        if (action != "reading:" + readingModeName(mode)) continue;
        if (!m_store.setFeedReadingMode(feedId, mode)) emit toast(QStringLiteral("Could not save reading preference"));
        return;
    }
    if (action.startsWith("rename:")) { renameFeed(feedId, action.mid(7)); return; }
}

// A web address as the menu shows and copies it: never another scheme, and without credentials.
static QString webAddress(const QString& text) {
    const QUrl url(text.trimmed());
    return isWebUrl(url) ? url.toString(QUrl::RemoveUserInfo | QUrl::FullyEncoded) : QString();
}

QString AppController::searchKey() const {
    const auto query = m_articles.search();
    return QString::number(int(query.mode())) + ':' + query.text();
}

std::optional<Store::UnreadSplit> AppController::unreadAround(qint64 articleId) const {
    const auto article = m_store.article(articleId);
    if (!article) return std::nullopt;
    // List order is published_at, then id: a stable place for the article on every page, however many share its date.
    return m_store.unreadAround(m_view, QDateTime::currentSecsSinceEpoch(), ArticleCursor{article->publishedAt, article->id},
                                searchFor(m_view), readOnlyAccounts(), m_articles.previews());
}

QVariantMap AppController::articleMenu(const QVariant& articleId) {
    m_around.reset();
    const auto article = m_store.article(articleId.toLongLong());
    const auto feed = article ? m_store.feed(article->feedId) : std::nullopt;
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    if (!account) return {};
    // The list on screen belonged to a day that has ended: the new day's list replaces it, unseen.
    if (checkDay()) {
        emit toast(QStringLiteral("The day changed. Choose again in the new day's list."));
        return {};
    }
    const bool saved = account->kind == "readlater";
    const QString site = saved ? QString() : webAddress(feed->siteUrl);
    const QString address = saved ? QString() : webAddress(feed->url);
    if (auto split = unreadAround(article->id))
        m_around = AroundSnapshot{article->id, m_view, searchKey(), std::move(split->newer), std::move(split->older)};
    else emit toast(QStringLiteral("Could not count the unread articles around this one"));
    return {{"id", itemKey(article->id)}, {"feedId", itemKey(feed->id)}, {"feedTitle", saved ? account->name : displayTitle(*feed)},
            {"canGoToFeed", true}, {"canRefresh", !saved && m_engine.refreshes(*account)},
            {"siteUrl", site}, {"canCopySite", !site.isEmpty()}, {"feedUrl", address}, {"canCopyFeed", !address.isEmpty()},
            {"canMarkRead", articleActions(*account).read}, {"canDelete", saved},
            {"above", m_around ? int(m_around->above.size()) : 0}, {"below", m_around ? int(m_around->below.size()) : 0}};
}

int AppController::markReadAround(const QVariant& articleId, bool above) {
    const auto id = articleId.toLongLong();
    QHash<qint64, qint64> ids;
    if (auto counted = std::exchange(m_around, std::nullopt); counted && counted->articleId == id) {
        checkDay();
        if (counted->view != m_view || counted->search != searchKey()) {
            const bool dayMoved = m_view.kind == ViewKind::Today && counted->view.kind == ViewKind::Today && counted->view.day != m_view.day;
            emit toast(dayMoved ? QStringLiteral("The day changed, so nothing was marked as read.")
                                : QStringLiteral("The list changed, so nothing was marked as read."));
            return 0;
        }
        ids = above ? counted->above : counted->below;
    } else {
        if (todayMovedUnderAction(int(m_view.kind))) return 0;
        const auto current = unreadAround(id);
        if (!current) { emit toast(QStringLiteral("Could not mark articles as read")); return 0; }
        ids = above ? current->newer : current->older;
    }
    // Explicit IDs, never a server stream: a stream would also clear rows outside this list.
    return markReadByIds(ids.keys(), ids, m_view.includeHidden);
}

bool AppController::showArticleFeed(const QVariant& articleId, bool keep) {
    const auto article = m_store.article(articleId.toLongLong());
    const auto feed = article ? m_store.feed(article->feedId) : std::nullopt;
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    if (!account) {
        if (articleId.toLongLong() > 0) emit toast(QStringLiteral("This article is no longer in the library."));
        return false;
    }
    if (m_accountFilter && m_accountFilter != account->id) setAccountFilter(0);
    // The article stays listed and open in its feed, even when the view mode would leave it out.
    if (account->kind == "readlater") {
        openView(int(ViewKind::ReadLater), 0, keep ? article->id : 0);
        return true;
    }
    // Another connection can add the feed without notifying this sidebar.
    if (!m_sidebar.contains(ViewKind::Feed, feed->id)) m_sidebar.rebuild();
    if (!m_sidebar.contains(ViewKind::Feed, feed->id)) {
        emit toast(QStringLiteral("This feed is not in the sidebar."));
        return false;
    }
    openFeedView(feed->id, keep ? article->id : 0);
    return true;
}

bool AppController::copyFeedAddress(const QVariant& articleId, const QString& which) {
    const auto article = m_store.article(articleId.toLongLong());
    const auto feed = article ? m_store.feed(article->feedId) : std::nullopt;
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    if (!account) {
        if (articleId.toLongLong() > 0) emit toast(QStringLiteral("This article is no longer in the library."));
        return false;
    }
    if (account->kind == "readlater" || (which != "site" && which != "feed")) return false;
    const QString address = webAddress(which == "site" ? feed->siteUrl : feed->url);
    if (address.isEmpty()) return false;
    copyText(address);
    emit toast(which == "site" ? QStringLiteral("Home page address copied") : QStringLiteral("Feed address copied"));
    return true;
}

int AppController::refreshFolder(const QVariant& folderId) {
    const auto folder = m_store.folder(folderId.toLongLong());
    const auto account = folder ? m_store.account(folder->accountId) : std::nullopt;
    if (!account) return 0;
    bool ok = false;
    const auto feeds = m_store.folderFeedIds(folder->id, &ok);   // a set: a feed in nested folders is asked for once
    if (!ok) {
        emit toast(QStringLiteral("Could not refresh this folder"));
        return 0;
    }
    if (feeds.isEmpty() || !m_engine.refreshes(*account)) {
        emit toast(feeds.isEmpty() ? QStringLiteral("This folder has no feeds to refresh.")
                                   : QStringLiteral("This account can’t be refreshed."));
        return 0;
    }
    m_engine.refreshFeeds(account->id, feeds);
    return int(feeds.size());
}

bool AppController::canRefreshFolder(const QVariant& folderId) {
    const auto folder = m_store.folder(folderId.toLongLong());
    const auto account = folder ? m_store.account(folder->accountId) : std::nullopt;
    return account && m_engine.refreshes(*account);
}

std::optional<OpmlImportResult> AppController::importOpmlFile(const QString& path, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) { *error = QStringLiteral("cannot open %1").arg(path); return {}; }
    OpmlDocument doc;
    if (!Opml::parse(file.readAll(), doc, error)) return {};
    const auto local = m_store.accountByKind("local");
    if (!local) { *error = QStringLiteral("no local account"); return {}; }
    const auto result = m_store.importOpml(local->id, doc);
    if (!result) *error = QStringLiteral("could not save OPML subscriptions");
    return result;
}

QString AppController::importOpml(const QString& path, bool refreshAfter) {
    QString error;
    const auto result = importOpmlFile(path, &error);
    if (!result) return QStringLiteral("Error: %1").arg(error);
    if (refreshAfter && result->imported > 0) m_engine.refreshAll(true);
    return QStringLiteral("Imported %1 feeds in %2 folders (%3 skipped)")
        .arg(result->imported).arg(result->folders).arg(result->skipped);
}

namespace {
// A remote feed's address or title may carry the login its server uses to fetch the feed. The export leaves that
// out by cutting text: QUrl would also rewrite the escapes, and returns nothing for an address it can't parse.

// A pattern that also matches punctuation escaped once or more, as in an address inside another one's ?url=.
// <end> ends a host, and is what a login that can be cut out safely doesn't contain.
QRegularExpression pattern(QString text) {
    static const QList<std::pair<QString, QString>> names{
        // Parts of an address, then of a title.
        {"<login>", "(?!(?:acct|mailto)<colon>)(?:(?!<end>|<equals>|<colon>).)+<colon>(?:(?!<end>).)+<at>"},
        {"<start>", R"((?<![^\s()<>"'/?&=;,]))"},
        {"<user>", R"((?!(?:acct|mailto)<colon>)(?:(?!<colon>)[^\s/?#()<>"'])+)"},
        {"<port>", R"(\d{1,5}(?:<end>|$))"},
        {"<end>", "(?:[/?#&;,]|%(?:25)*(?:2F|3F|23|26|3B|2C))"},
        {"<colon>", "(?::|%(?:25)*3A)"},
        {"<slash>", "(?:/|%(?:25)*2F)"},
        {"<equals>", "(?:=|%(?:25)*3D)"},
        {"<at>", "(?:@|%(?:25)*40)"}};
    for (const auto& [name, value] : names) text.replace(name, value);
    return QRegularExpression(text, QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption
                                        | QRegularExpression::UseUnicodePropertiesOption);
}

// QRegularExpression reports no match on text too long for it, which here would let a login through. Longer
// addresses and titles are left out.
constexpr qsizetype kLongestText = 10'000;

// The start of an address: scheme, login and host. As in QUrl, a login ends at the last @ before the path. "feed:"
// may precede another scheme.
const QRegularExpression& addressStart() {
    static const auto re = pattern(R"(^(\s*(?:[a-z][a-z0-9+.-]*:)*//)([^/?#]*@)?(\[[^\]]*\]|[^/?#:]*))");
    return re;
}

// The address without user:password@, nor one in an address it contains. Nothing if something that may be a login
// remains, such as one whose password has a separator in it: where it ends is then a guess.
std::optional<QString> addressWithoutLogin(QString address) {
    if (address.size() > kLongestText) return {};
    static const auto inner = pattern("(<colon><slash>{2})(?:(?!<end>).)+<at>");
    address.replace(addressStart(), "\\1\\3").replace(inner, "\\1");
    static const auto at = pattern("<at>");
    const auto url = normalizeWebUrl(address);
    if ((url.isEmpty() || !url.userInfo().isEmpty()) && address.contains(at)) return {};

    // The rest may hold another address. Where its host belongs, name:anything@ unless it is host.name:port.
    static const auto atHost = pattern(
        R"((?:<colon><slash>{1,2}|<slash>{2})(?!\[)(?!(?:localhost|(?:(?!<end>|<colon>).)+\.(?:(?!<end>|<colon>).)+)<colon><port>))"
        "(?:(?!<end>|<colon>).)+<colon>(?!<slash>{2}).*<at>");
    // Without a scheme: name:word@ as a path segment, or as a value if a path or port follows its host. A search
    // such as ?q=from:me@host.example has neither.
    static const auto bare = pattern(
        "(?:<slash><login>|(?:<end>|<equals>)<login>[\\w.-]+(?:<slash>|<colon>))");
    const auto rest = QStringView(address).mid(addressStart().match(address).capturedLength());
    for (const auto* re : {&atHost, &bare})
        if (const auto match = re->matchView(rest); match.hasMatch() || !match.isValid()) return {};   // invalid: it gave up
    return address;
}

// A title may be the feed's address, contain one, or have it without the scheme.
QString titleWithoutLogin(QString title, const QStringList& addresses = {}) {
    if (title.size() > kLongestText) return {};
    // Before the feed's own host: its own login, or any other whatever the password contains.
    for (const auto& address : addresses) {
        const auto start = addressStart().match(address);
        const auto login = start.captured(2), host = start.captured(3);
        if (host.isEmpty()) continue;
        if (!login.isEmpty())
            for (const auto& text : {login, QUrl::fromPercentEncoding(login.toUtf8())})
                title.replace(text + host, host, Qt::CaseInsensitive);
        title.remove(pattern(R"((?:(?<=//)[^\s:/]+:(?!\d{1,5}(?:[\s/?#]|$)).*|<start><user>:(?!\s|//)\S*)@(?=)"
                             + QRegularExpression::escape(host) + ")"));
    }
    static const auto address = pattern(R"([a-z][a-z0-9+.-]*<colon><slash>{2}\S*)");
    qsizetype from = 0;
    for (auto m = address.match(title); m.hasMatch(); m = address.match(title, from)) {
        const auto clean = addressWithoutLogin(m.captured()).value_or(QString());
        title.replace(m.capturedStart(), m.capturedLength(), clean);
        from = m.capturedStart() + clean.size();
    }
    // user:password@ before something like a host. "Podcast:Live@Home" is a name.
    static const auto bare = pattern(R"(<start><user><colon>[^\s/?#]+<at>(?=\[|localhost|[\w-]+(?:\.\w|:\d|/)))");
    title.remove(bare);
    return title.trimmed().isEmpty() ? QString() : title;
}
}

Result<AppController::OpmlExport> AppController::subscriptionsOpml(const Store& store, qint64 accountId) {
    using R = Result<OpmlExport>;
    const auto unreadable = QStringLiteral("Cannot read the library.");
    const auto accounts = store.accountSummaries(accountId);
    if (!accounts) return R::failure(unreadable);
    const auto account = std::find_if(accounts->begin(), accounts->end(),
                                      [&](const AccountRecord& a) { return accountId || a.kind == "local"; });
    if (account == accounts->end())
        return R::failure(accountId ? QStringLiteral("No account with that ID.") : QStringLiteral("No Local account."));
    if (account->kind == "readlater") return R::failure(QStringLiteral("Read Later has no subscriptions to export."));
    bool read = false;
    const auto tree = store.subscriptions(account->id, &read);
    if (!read) return R::failure(unreadable);

    // Local's addresses are the user's own and stay whole, so that the export can restore them.
    const bool local = account->kind == "local";
    OpmlDocument doc;
    doc.title = "Rill subscriptions";
    OpmlExport result;
    const auto exportChildren = [&](auto& self, qint64 parent, QList<OpmlFeed>& feeds, QList<OpmlFolder>& folders) -> void {
        for (auto f : tree.feeds.value(parent)) {
            if (!local) {
                const auto url = addressWithoutLogin(f.url);
                if (!url) { result.skipped.append(f.id); continue; }
                f.title = titleWithoutLogin(f.title, {f.url, f.siteUrl});
                f.url = *url;
                f.siteUrl = addressWithoutLogin(f.siteUrl).value_or(QString());
            }
            feeds.append({displayTitle(f), f.url, f.siteUrl});
            ++result.feeds;
        }
        for (const auto& folder : tree.folders.value(parent)) {
            OpmlFolder child; child.title = local ? folder.title : titleWithoutLogin(folder.title);
            self(self, folder.id, child.feeds, child.children);
            folders.append(std::move(child));
        }
    };
    exportChildren(exportChildren, 0, doc.rootFeeds, doc.folders);
    result.xml = Opml::write(doc);
    return R::success(std::move(result));
}

QString AppController::exportOpml(const QString& path, const QVariant& accountId) {
    const auto id = accountId.toLongLong();
    if (!accountId.isNull() && id <= 0) return QStringLiteral("Error: No account with that ID.");
    const auto result = subscriptionsOpml(m_store, id);
    if (!result.ok) return QStringLiteral("Error: %1").arg(result.error);
    const auto& xml = result.value.xml;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return QStringLiteral("Error: cannot write %1").arg(path);
    if (file.write(xml) != xml.size() || !file.commit()) return QStringLiteral("Error: cannot write %1: %2").arg(path, file.errorString());
    const auto exported = QStringLiteral("Exported %1 feeds").arg(result.value.feeds);
    const auto skipped = result.value.skipped.size();
    return skipped ? exported + QStringLiteral(". Skipped %1 because the address may contain login details.").arg(skipped) : exported;
}

QVariantList AppController::exportAccounts() {
    QVariantList choices;
    for (const auto& account : m_store.accounts()) {
        if (account.kind == "local") choices.prepend(QVariantMap{{"id", itemKey(account.id)}, {"name", "Local"}});
        else if (account.kind != "readlater") choices.append(QVariantMap{{"id", itemKey(account.id)}, {"name", accountLabel(account)}});
    }
    return choices;
}

struct AppController::OpmlImport {
    // New rows wait to be sent; Failed and NotSent ones can be retried.
    enum class State { New, Duplicate, Repeated, Unsupported, Added, Failed, NotSent };
    struct Row {
        OpmlEntry entry;
        QString url, category;   // the subscription address and, for a remote account, its category
        State state = State::New;
        QString error, notice;
    };
    qint64 accountId = 0;
    QString kind;
    bool remote = false;
    OpmlDocument doc;        // Local imports the whole tree at once
    QList<Row> rows;
    QList<int> queue;        // rows this run still has to send
    int current = -1;        // the row being resolved or sent
    int sent = 0, total = 0; // of this run
    bool running = false, cancelled = false, finished = false;
    bool resolving = false;  // waiting for the feed's address to be checked
    int networkFailures = 0; // in a row: one may be a feed the server cannot fetch, two say the server is gone
    bool refreshAfter = false;
    bool signedOut = false;           // the server or the keyring refused the account: nothing more can be asked
    std::shared_ptr<SubscriptionBatch> batch = std::make_shared<SubscriptionBatch>();
    QList<int> asked;                 // rows this run sent to the server, with what it sent
    QList<SubscriptionChange> changes;
    QStringList notices;              // about the run rather than one feed
};

QVariantMap AppController::previewOpmlImport(const QString& path, const QVariant& accountId) {
    using State = OpmlImport::State;
    const auto failure = [](const QString& error) { return QVariantMap{{"ok", false}, {"error", error}}; };
    if (m_opml && m_opml->running) return failure("An import is still running.");
    m_opml.reset();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return failure(QStringLiteral("Cannot open %1").arg(path));
    OpmlDocument doc;
    QString error;
    if (!Opml::parse(file.readAll(), doc, &error)) return failure(QStringLiteral("Not a readable OPML file: %1").arg(error));
    const auto account = accountId.isNull() ? m_store.accountByKind("local") : m_store.account(accountId.toLongLong());
    if (!account || account->kind == "readlater"
        || (account->kind != "local"
            && !m_engine.capabilities(*account).subscriptionChanges.contains(SubscriptionChange::Kind::Subscribe)))
        return failure("This account cannot add subscriptions.");

    auto run = std::make_shared<OpmlImport>();
    run->accountId = account->id;
    run->kind = account->kind;
    run->remote = account->kind != "local";
    // One spelling per category name, ignoring case: the account's own where it has the category,
    // else the file's first. Every server then files the group together, however it compares names.
    QHash<QString, QString> spelling;
    QSet<QString> existing;
    for (const auto& folder : m_store.folders(account->id)) {
        const auto key = folder.title.toCaseFolded();
        existing.insert(key);
        if (!spelling.contains(key)) spelling.insert(key, folder.title);
    }
    QSet<QByteArray> seen;
    int fresh = 0, duplicates = 0, repeated = 0, unsupported = 0, root = 0;
    for (auto& entry : Opml::entries(doc)) {
        OpmlImport::Row row;
        const auto url = subscriptionUrl(entry.feed.xmlUrl);
        row.url = url.toString();
        if (run->remote) {
            const auto name = Opml::categoryName(entry.path);
            const auto key = name.toCaseFolded();
            if (!name.isEmpty() && !spelling.contains(key)) spelling.insert(key, name);
            row.category = name.isEmpty() ? QString() : spelling.value(key);
        }
        if (url.isEmpty() || (run->remote && !url.userInfo().isEmpty())) {
            row.state = State::Unsupported;
            row.error = url.isEmpty() ? QStringLiteral("Not a feed address")
                                      : QStringLiteral("Remote accounts take feed addresses without embedded credentials");
            ++unsupported;
        } else if (const auto identity = subscriptionHash(url); seen.contains(identity)) {
            row.state = State::Repeated;
            ++repeated;
        } else {
            seen.insert(identity);
            if (m_store.subscribed(account->id, url)) {
                row.state = State::Duplicate;
                ++duplicates;
            } else {
                ++fresh;
                root += entry.path.isEmpty() || (run->remote && row.category.isEmpty());
            }
        }
        row.entry = std::move(entry);
        run->rows.append(std::move(row));
    }

    // Where the new feeds go on a server with flat categories.
    QVariantList categories;
    QHash<QString, int> byName;
    if (run->remote) {
        for (const auto& row : std::as_const(run->rows)) {
            if (row.state != State::New || row.category.isEmpty()) continue;
            const auto key = row.category.toCaseFolded();
            if (const auto it = byName.constFind(key); it != byName.cend()) {
                auto item = categories[*it].toMap();
                item["feeds"] = item["feeds"].toInt() + 1;
                categories[*it] = item;
                continue;
            }
            byName.insert(key, int(categories.size()));
            QStringList path;
            for (const auto& title : row.entry.path)
                if (const auto level = title.simplified(); !level.isEmpty()) path << level;
            categories.append(QVariantMap{{"path", path}, {"category", row.category}, {"feeds", 1},
                                          {"existing", existing.contains(key)}});
        }
    }
    int folders = 0;
    const auto countFolders = [&](auto& self, const QList<OpmlFolder>& list) -> void {
        for (const auto& folder : list) { ++folders; self(self, folder.children); }
    };
    countFolders(countFolders, doc.folders);
    run->doc = std::move(doc);
    m_opml = run;
    return {{"ok", true}, {"account", itemKey(account->id)}, {"destination", run->remote ? accountLabel(*account) : QStringLiteral("Local")},
            {"provider", run->remote ? providerName(*account) : QStringLiteral("Local")}, {"remote", run->remote},
            {"feeds", int(run->rows.size())}, {"newFeeds", fresh}, {"duplicates", duplicates}, {"repeated", repeated},
            {"unsupported", unsupported}, {"rootFeeds", root}, {"folders", folders}, {"categories", categories}};
}

bool AppController::startOpmlImport() {
    const auto run = m_opml;
    if (!run || run->running) return false;
    const auto account = m_store.account(run->accountId);
    if (!account || account->kind != run->kind) {
        m_opml.reset();
        emit toast("The account changed. Choose the file again.");
        return false;
    }
    if (!run->remote) {
        if (run->finished) return false;
        run->finished = true;
        const auto result = m_store.importOpml(run->accountId, run->doc);
        if (result && result->imported > 0) m_engine.refreshAll(true);
        const auto message = result ? QStringLiteral("Imported %1 feeds in %2 folders (%3 skipped)")
                                          .arg(result->imported).arg(result->folders).arg(result->skipped)
                                    : QStringLiteral("Error: could not save OPML subscriptions");
        // Local skips subscribed, repeated and invalid addresses alike.
        emit opmlImportFinished({{"added", result ? result->imported : 0}, {"duplicates", 0}, {"skipped", result ? result->skipped : 0},
                                 {"failed", result ? 0 : 1}, {"notSent", 0}, {"failures", QVariantList{}},
                                 {"skippedRows", QVariantList{}}, {"notices", QStringList{}}, {"message", message},
                                 {"retryable", false}});
        return true;
    }
    run->queue.clear();
    for (int i = 0; i < run->rows.size(); ++i)
        if (run->rows[i].state == OpmlImport::State::New) run->queue.append(i);
    runOpmlImport(run);
    return true;
}

bool AppController::retryOpmlImport() {
    using State = OpmlImport::State;
    const auto run = m_opml;
    if (!run || run->running || !run->remote) return false;
    run->queue.clear();
    // Rows a stopped run never sent go first: a feed the server failed on must not stop them again.
    for (const auto state : {State::NotSent, State::Failed}) {
        for (int i = 0; i < run->rows.size(); ++i) {
            if (run->rows[i].state != state) continue;
            run->queue.append(i);
        }
    }
    if (run->queue.isEmpty()) return false;
    for (const int i : std::as_const(run->queue)) {
        run->rows[i].state = State::New;
        run->rows[i].error.clear();
    }
    runOpmlImport(run);
    return true;
}

void AppController::cancelOpmlImport() {
    const auto run = std::exchange(m_opml, nullptr);
    if (!run) return;
    run->cancelled = true;
    // A pending address check would never answer. Stop here instead.
    if (run->resolving) {
        m_opmlDiscovery.cancel();
        run->resolving = false;
        if (run->current >= 0) {
            run->rows[run->current].state = OpmlImport::State::NotSent;
            run->rows[run->current].error = QStringLiteral("Import cancelled");
        }
        sendNextOpmlRow(run);
    }
}

void AppController::runOpmlImport(const std::shared_ptr<OpmlImport>& run) {
    run->running = true;
    run->sent = 0;
    run->total = int(run->queue.size());
    run->batch->start();
    run->asked.clear();
    run->changes.clear();
    run->notices.clear();
    run->networkFailures = 0;
    run->refreshAfter = false;
    run->signedOut = false;
    emit opmlImportProgress(0, run->total);
    // Never from within the caller: the result signals follow the call that started the run.
    QTimer::singleShot(0, this, [this, run] { sendNextOpmlRow(run); });
}

void AppController::sendNextOpmlRow(const std::shared_ptr<OpmlImport>& run) {
    using State = OpmlImport::State;
    // A failure that every later request would share ends the run; its rows wait for a retry.
    const auto stop = [run](const QString& error) {
        for (const int i : std::as_const(run->queue)) {
            run->rows[i].state = State::NotSent;
            run->rows[i].error = error;
        }
        run->queue.clear();
    };
    if (run->cancelled) stop(QStringLiteral("Import cancelled"));
    if (run->queue.isEmpty()) return finishOpmlImport(run);
    const int index = run->queue.takeFirst();
    run->current = index;
    auto& row = run->rows[index];
    const auto account = m_store.account(run->accountId);
    if (!account || account->kind != run->kind) {
        row.state = State::Failed;
        row.error = QStringLiteral("Account no longer exists");
        stop(row.error);
        return finishOpmlImport(run);
    }
    // Another window, a refresh or an earlier row may have added the feed since the preview.
    if (m_store.subscribed(run->accountId, QUrl(row.url))) {
        row.state = State::Duplicate;
        return nextOpmlRow(run);
    }
    // Like Add subscription, learn where the address leads, so a feed the server keeps under its
    // redirect target is recognized now, on retry and in a later import. The server decides either way.
    run->resolving = true;
    m_opmlDiscovery.discover(QUrl(row.url), [this, run, index](Result<QList<FeedCandidate>> found) {
        run->resolving = false;
        const auto* checked = found.ok && !found.value.isEmpty() && found.value.first().validated
                                  ? &*found.value.first().validated : nullptr;
        sendOpmlRow(run, index, checked ? *checked : FeedFetchResult());
    });
}

void AppController::sendOpmlRow(const std::shared_ptr<OpmlImport>& run, int index, const FeedFetchResult& checked) {
    using State = OpmlImport::State;
    auto& row = run->rows[index];
    // A YouTube channel's page stands for its feed, which an ID names even if the check failed.
    const auto feed = youtubeFeed(QUrl(row.url)).toString();
    const QString address = !checked.requestedUrl.isEmpty() ? checked.requestedUrl : !feed.isEmpty() ? feed : row.url;
    const auto subscribed = [this, run, url = address, resolved = checked.resolvedUrlHash, legacy = checked.legacyRootHash] {
        return m_store.subscribedFeed(run->accountId, QUrl(url), 0, resolved, legacy).has_value();
    };
    if (run->cancelled) {
        row.state = State::NotSent;
        row.error = QStringLiteral("Import cancelled");
        return nextOpmlRow(run);
    }
    if (subscribed()) {
        row.state = State::Duplicate;
        return nextOpmlRow(run);
    }
    SubscriptionChange change{SubscriptionChange::Kind::Subscribe};
    change.accountId = run->accountId;
    change.url = address;
    change.resolvedUrlHash = checked.resolvedUrlHash;
    change.redirectHashes = checked.redirectHashes;
    change.batch = run->batch;
    change.title = row.entry.feed.title.trimmed();
    change.category = row.category;
    // The file may hold a channel's page and its feed. The account may not list the first one yet.
    if (run->batch->added(change)) {
        row.state = State::Duplicate;
        return nextOpmlRow(run);
    }
    run->asked << index;
    run->changes << change;
    const auto sent = run->changes.size() - 1;
    change.cancelled = [run, subscribed] { return run->cancelled || subscribed(); };
    m_engine.applySubscriptionChange(change, [this, run, index, sent, subscribed](Result<Unit> result) {
        auto& row = run->rows[index];
        row.notice = result.notice;
        const auto& e = result.error;
        const bool network = !result.ok && e.startsWith("network:");
        run->networkFailures = network ? run->networkFailures + 1 : 0;
        if (result.ok) {
            row.state = run->batch->added(run->changes[sent]) ? State::Added : State::Duplicate;
            row.error.clear();
        } else if (subscribed()) {
            row.state = State::Duplicate;
        } else if (run->cancelled) {
            row.state = State::NotSent;
            row.error = e;
        } else {
            row.state = State::Failed;
            row.error = e;
            // Rill's copy of the account is out of date: every row would be refused until a refresh.
            const bool stale = e.contains(QStringLiteral("subscriptions changed"), Qt::CaseInsensitive);
            run->refreshAfter = run->refreshAfter || stale;
            run->signedOut = e.startsWith("auth:") || e.startsWith("keyring:");
            if (stale || run->networkFailures >= 2 || run->signedOut
                || e == "Account no longer exists" || e == "Invalid subscription target" || e == "Subscription change unavailable") {
                for (const int i : std::as_const(run->queue)) {
                    run->rows[i].state = State::NotSent;
                    run->rows[i].error = e;
                }
                run->queue.clear();
            }
        }
        nextOpmlRow(run);
    });
}

void AppController::nextOpmlRow(const std::shared_ptr<OpmlImport>& run) {
    run->current = -1;
    ++run->sent;
    // A closed dialog's run must not move the progress of a newer one.
    if (!run->cancelled) emit opmlImportProgress(run->sent, run->total);
    QTimer::singleShot(0, this, [this, run] { sendNextOpmlRow(run); });
}

void AppController::finishOpmlImport(const std::shared_ptr<OpmlImport>& run) {
    if (!run->running) return;
    if (run->asked.isEmpty() || run->signedOut) return settleOpmlImport(run, Result<SubscriptionSnapshot>::failure({}));
    m_engine.listSubscriptions(run->accountId, [this, run](const Result<SubscriptionSnapshot>& listed) { settleOpmlImport(run, listed); });
}

// The feeds were sent without listing the account after each one. Correct every row by what the server holds now.
void AppController::settleOpmlImport(const std::shared_ptr<OpmlImport>& run, const Result<SubscriptionSnapshot>& listed) {
    using State = OpmlImport::State;
    using Outcome = SubscriptionBatch::Outcome;
    const auto account = m_store.account(run->accountId);
    AccountRecord named;   // the account may be gone by now
    named.kind = run->kind;
    const auto provider = providerName(named);
    const auto outcomes = listed.ok ? run->batch->settle(run->changes, listed.value) : QList<Outcome>();
    int added = 0;
    bool unseen = false;   // feeds on the server that Rill had not stored when the run began
    for (qsizetype i = 0; i < run->asked.size(); ++i) {
        auto& row = run->rows[run->asked[i]];
        const auto became = listed.ok ? outcomes[i].state
                            : run->batch->added(run->changes[i]) ? Outcome::State::Added : Outcome::State::Missing;
        if (became == Outcome::State::Added) {
            ++added;
            row.state = State::Added;
            row.error.clear();
            // Miniflux takes the name in a second request, which may be lost or never sent.
            if (const auto& title = run->changes[i].title; listed.ok && run->kind == "miniflux" && row.notice.isEmpty()
                    && !title.isEmpty() && !outcomes[i].title.isEmpty() && outcomes[i].title != title)
                row.notice = QStringLiteral("Subscribed. Miniflux kept the name “%1”.").arg(outcomes[i].title);
            if (const auto place = listed.ok ? outcomes[i].elsewhere : std::nullopt)
                row.notice += QStringLiteral("%1%2 keeps this feed in %3.")
                                  .arg(row.notice.isEmpty() ? QString() : QStringLiteral(" "), provider,
                                       place->isEmpty() ? QStringLiteral("its default category") : "“" + *place + "”");
        } else if (became == Outcome::State::Existing) {
            row.state = State::Duplicate;
            row.error.clear();
            row.notice.clear();
        } else if (listed.ok && (row.state == State::Added || row.state == State::Duplicate)) {
            row.state = State::Failed;
            row.error = QStringLiteral("%1 did not confirm the change. Refresh and retry.").arg(provider);
            row.notice.clear();
        }
        unseen = unseen || row.state == State::Added || row.state == State::Duplicate;
    }
    const auto leftover = listed.ok ? run->batch->emptyCategories(listed.value) : run->batch->unfilledCategories();
    // Closing the dialog discarded the plan, so only another import can fill the category then.
    const auto again = run->cancelled ? QStringLiteral("Import the file again") : QStringLiteral("Retry the feeds that failed");
    for (const auto& name : leftover)
        run->notices << (listed.ok ? QStringLiteral("The new category “%1” on %2 is empty. %3, or remove it in %2’s web app.")
                                   : QStringLiteral("The new category “%1” on %2 may be empty. %3, or check it in %2’s web app."))
                            .arg(name, provider, again);
    if (!listed.ok && added && account)
        run->notices << QStringLiteral("Rill could not check the added feeds and their names on %1. They appear after the next refresh.").arg(provider);
    run->running = false;
    // One refresh brings the articles of the new feeds, or brings Rill's copy up to date after
    // the server refused edits to an outdated one.
    if ((unseen || run->refreshAfter) && account) m_engine.refreshAccount(run->accountId);
    const auto summary = opmlSummary(*run);
    // A closed dialog no longer listens: say what was done before it closed.
    if (run->cancelled) {
        if (added || summary["failed"].toInt() > 0 || !run->notices.isEmpty())
            emit toast((QStringList{summary["message"].toString()} + run->notices).join(' '));
        return;
    }
    emit opmlImportFinished(summary);
}

QVariantMap AppController::opmlSummary(const OpmlImport& run) {
    using State = OpmlImport::State;
    int added = 0, duplicates = 0, skipped = 0, failed = 0, notSent = 0;
    QVariantList failures, skippedRows;
    auto notices = run.notices;
    for (const auto& row : run.rows) {
        const auto item = [&row] {
            return QVariantMap{{"title", row.entry.feed.title}, {"url", QUrl(row.url).toDisplayString(QUrl::RemoveUserInfo)},
                               {"category", row.category}, {"error", row.error}};
        };
        switch (row.state) {
        case State::Added: ++added; break;
        case State::Duplicate: case State::Repeated: ++duplicates; break;
        case State::Unsupported: ++skipped; skippedRows.append(item()); break;
        case State::Failed: ++failed; failures.append(item()); break;
        case State::NotSent: ++notSent; break;
        case State::New: break;
        }
        if (!row.notice.isEmpty() && !notices.contains(row.notice)) notices << row.notice;
    }
    QStringList parts{added == 1 ? QStringLiteral("Added 1 feed") : QStringLiteral("Added %1 feeds").arg(added)};
    if (duplicates) parts << QStringLiteral("%1 already subscribed").arg(duplicates);
    if (skipped) parts << QStringLiteral("%1 skipped").arg(skipped);
    if (failed) parts << QStringLiteral("%1 failed").arg(failed);
    if (notSent) parts << QStringLiteral("%1 not sent").arg(notSent);
    return {{"added", added}, {"duplicates", duplicates}, {"skipped", skipped}, {"failed", failed}, {"notSent", notSent},
            {"failures", failures}, {"skippedRows", skippedRows}, {"notices", notices}, {"message", parts.join(", ") + '.'},
            {"retryable", failed + notSent > 0}};
}

QVariantMap AppController::articleDetails(const QVariant& id) {
    const auto a = m_store.article(id.toLongLong());
    if (!a) return {};
    const auto feed = m_store.feed(a->feedId);
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    const auto actions = account ? articleActions(*account) : ArticleActions{};
    const bool saved = account && account->kind == "readlater";
    QStringList tags;
    if (saved) for (const auto& tag : m_store.articleTags(a->id).value_or(QList<TagRecord>())) tags << tag.label;
    return {{"saved", saved}, {"tags", tags}, {"canMarkRead", actions.read}, {"canStar", actions.star}, {"id", itemKey(a->id)}, {"title", a->title}, {"url", a->url}, {"author", a->author}, {"publishedAt", a->publishedAt},
            {"summary", a->summary}, {"feedTitle", feed ? displayTitle(*feed) : QString()}, {"feedId", a->feedId},
            {"accountId", feed ? feed->accountId : 0}, {"isRead", m_articles.displayedRead(*a)}, {"isStarred", m_articles.displayedStar(*a)},
            {"hasWebLink", isWebUrl(QUrl(a->url))}, {"hasReader", !a->readerHtml.isEmpty()}, {"readingMode", readingModeName(feed ? feed->readingMode : ReadingMode::Feed)}};
}

ArticleDocumentOptions AppController::documentOptions() const {
    ArticleDocumentOptions opt;
    opt.readingFont = m_settings.readingFont();
    opt.editorial = m_settings.readingStyle() == u"editorial";
    opt.fontSize = m_settings.readingFontSize();
    opt.lineHeight = m_settings.readingLineHeight();
    opt.measure = m_settings.readingMeasure();
    opt.bionic = m_settings.bionic();
    opt.remoteImages = m_settings.remoteImages();
    return opt;
}

QString AppController::articleHtml(const QVariant& id, bool readerView) {
    return renderArticle(articleContent(id, readerView), false);
}

// savedAccount: the Read Later account of a saved page, whose images may have stored copies.
QVariantMap AppController::storyThumbnail(const QVariant& id) const {
    if (!m_settings.storyThumbnails() || !m_settings.remoteImages()) return {};
    const auto article = m_store.article(id.toLongLong());
    if (!article) return {};
    // Bound the scan on the UI thread, even for long saved pages.
    const auto urls = documentImages(article->contentHtml.left(32768), QUrl(article->url));
    if (urls.isEmpty()) return {};
    const auto feed = m_store.feed(article->feedId);
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    const auto holds = [&](const QString& address) { return AddressGuard::sameOrigin(QUrl(address), urls.first()); };
    // Miniflux can pass on the images of every feed, from <endpoint>/proxy/<digest>/<address>, both in base64url.
    // Other services may share its address, so the path has to be exactly that.
    const auto proxied = [&] {
        static const QRegularExpression names("\\A/proxy/[A-Za-z0-9_-]+(=|%3D)*/[A-Za-z0-9_-]+(=|%3D)*\\z");
        const QString path = urls.first().path(QUrl::FullyEncoded), base = QUrl(account->endpoint).path(QUrl::FullyEncoded);
        return account->kind == "miniflux" && holds(account->endpoint) && path.startsWith(base) && names.match(path.mid(base.size())).hasMatch();
    };
    // The feed's own address counts where the feed cannot change it later. FreshRSS takes over a new one that the feed names.
    const bool fixed = account && (account->kind == "local" || account->kind == "miniflux");
    const bool own = fixed && (proxied() || holds(feed->url));
    return {{"url", urls.first()}, {"ownServer", own}};
}

QVariantMap AppController::articleContent(const QVariant& id, bool readerView) {
    const auto a = m_store.article(id.toLongLong());
    if (!a) return {};
    const QUrl link(a->url), base = isWebUrl(link) ? link : QUrl();
    const auto feed = m_store.feed(a->feedId);
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    const bool saved = account && account->kind == "readlater";
    const QString reader = readerView ? readerText(*a) : QString();
    return {{"id", itemKey(a->id)}, {"body", reader.isEmpty() ? a->contentHtml : reader}, {"baseUrl", base},
            {"documentUrl", documentUrl(base)}, {"video", bool(youtubeVideo(base))},
            {"savedAccount", saved ? itemKey(account->id) : QVariant(0)}};
}

QString AppController::renderArticle(const QVariantMap& content, bool loadImagesOnce) {
    m_renderedCopies.clear();
    if (content.isEmpty()) return {};
    auto options = documentOptions();
    options.loadImagesOnce = loadImagesOnce;
    const qint64 saved = content.value("savedAccount").toLongLong();
    if (m_offline && saved > 0 && m_offline->enabled() && options.remoteImages) {
        options.localImage = [cache = m_offline, saved](const QUrl& url) { return cache->localUrl(saved, url).toString(); };
        options.shownCopies = &m_renderedCopies;   // only what the document shows, not what it names
    }
    return articleDocument(content.value("body").toString(), content.value("baseUrl").toUrl(), m_theme, options);
}

// Opening a saved page fetches the images it has no copy of, for next time. Only an open: a
// restyle, a Reader toggle or a Clear re-renders without asking again.
void AppController::cacheSavedPage(const QVariant& id) {
    if (!m_offline || !m_offline->enabled() || !m_settings.remoteImages()) return;
    const auto a = m_store.article(id.toLongLong());
    const auto feed = a ? m_store.feed(a->feedId) : std::nullopt;
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    if (account && account->kind == "readlater") m_offline->cachePage(a->id);
}

// A video's page has no text but the description its feed already gives, and may be a cookie notice instead.
// A saved link has only what its page gave.
QString AppController::readerText(const ArticleRecord& article) const {
    if (!youtubeVideo(QUrl(article.url))) return article.readerHtml;
    const auto feed = m_store.feed(article.feedId);
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    if (account && account->kind == "readlater") return article.readerHtml;
    // A picture or a player alone is no text either: Rill's player replaces both.
    if (showsText(article.contentHtml)) return article.contentHtml;
    return isVideoText(article.readerHtml) ? article.readerHtml : QString();
}

bool AppController::hasReaderHtml(const QVariant& id) {
    const auto a = m_store.article(id.toLongLong());
    return a && !readerText(*a).isEmpty();
}

void AppController::requestReader(const QVariant& idValue, bool automatic) {
    const auto id = idValue.toLongLong();
    const auto a = m_store.article(id);
    if (!a) { emit readerFailed(itemKey(id), "unknown article"); return; }
    if (!readerText(*a).isEmpty()) { emit readerReady(itemKey(id)); return; }
    // The player is what the feed's default shows of a video. Only asking for Reader View asks YouTube.
    const bool video = bool(youtubeVideo(QUrl(a->url)));
    if (automatic && video) {
        QTimer::singleShot(0, this, [this, id] { emit readerReady(itemKey(id)); });
        return;
    }
    if (m_readerPending.contains(id)) {
        if (!automatic) m_readerPending[id] = true;
        return;
    }
    const auto feed = m_store.feed(a->feedId);
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    // A signed-out, locked or unreachable account would only fail, perhaps after a long
    // deadline. Go straight to the local extractor until a refresh succeeds again.
    const auto& last = account ? account->lastError : QString();
    const auto now = QDateTime::currentSecsSinceEpoch();
    // A server would keep what it finds on a video's page, even a cookie notice.
    const bool server = account && !video && !a->remoteId.isEmpty() && !last.startsWith("auth:") && !last.startsWith("network:")
        && !last.startsWith("keyring:") && m_fullTextOfflineUntil.value(account->id) <= now
        && m_engine.capabilities(*account).fullText;
    const bool local = m_extractor && isWebUrl(QUrl(a->url));   // feed-supplied: never fetch file: or other schemes
    if (!server && !local) {
        QTimer::singleShot(0, this, [this, id] { emit readerFailed(itemKey(id), "Reader View is unavailable for this article"); });
        return;
    }
    m_readerPending.insert(id, !automatic);
    auto finish = [self = QPointer(this), id, url = a->url](ExtractResult r) {
        if (!self) return;
        auto save = [self, id, url, r = std::move(r)] {
            if (!self) return;
            self->m_readerPending.remove(id);
            if (!r.ok) return emit self->readerFailed(itemKey(id), r.error);
            const auto before = self->savedPageImages(id);
            // A saved link whose text is still to come has it now, in every view.
            std::optional<Store::ArrivedPage> page;
            if (self->m_store.readLaterArrivedPage(page, [](const auto&) { return true; }, id) && page)
                self->m_store.setReadLaterContent(id, page->byRule ? r.title : QString(), r.byline, r.contentHtml);
            if (!self->m_store.setReaderHtml(id, url, r.contentHtml))
                return emit self->readerFailed(itemKey(id), "Could not save Reader View for this article");
            // A saved page's new Reader text may name images it has no copy of yet.
            self->savedPageChanged(id, before);
            emit self->readerReady(itemKey(id));
        };
        if (self->m_store.publishingImport()) self->m_importEdits.append(std::move(save));
        else save();
    };
    // The first success wins. When both fail, the local extractor's reason is shown.
    struct Race {
        bool settled = false, server = false, local = false, tried = false;
        std::optional<ExtractResult> localFailure;
        QString fallback;   // an unverified server copy, shown only if nothing better succeeds
    };
    auto race = std::make_shared<Race>();
    race->server = server;
    auto settle = [race, finish](ExtractResult r) {
        if (std::exchange(race->settled, true)) return;
        if (!r.ok && !race->fallback.isEmpty()) {
            r.ok = true;
            r.contentHtml = race->fallback;
        }
        finish(std::move(r));
    };
    auto extract = [this, race, settle, url = a->url] {
        // Several timers can call this. Extract at most once per request.
        if (race->tried || race->settled) return;
        race->tried = race->local = true;
        m_extractor->extract(QUrl(url), [race, settle](ExtractResult r) {
            race->local = false;
            if (r.ok || !race->server) return settle(std::move(r));
            race->localFailure = std::move(r);   // the server may still succeed
        });
    };
    if (!server) return extract();
    // Prefer the server's extraction. Its scraper may reach pages that need its cookies
    // or rules. A slow or unreachable server only delays the local extractor briefly.
    m_engine.fetchFullText(id, [self = QPointer(this), race, settle, extract, local, accountId = account->id](Result<QString> r) {
        if (!self) return;
        race->server = false;
        // An unreachable server would hold up the next articles too. Leave it alone for a while.
        if (r.error.startsWith("network:"))
            self->m_fullTextOfflineUntil.insert(accountId, QDateTime::currentSecsSinceEpoch() + 300);
        if (r.ok) {
            ExtractResult text;
            text.ok = true;
            text.contentHtml = r.value;
            return settle(text);
        }
        race->fallback = r.value;
        if (race->localFailure) return settle(*race->localFailure);
        if (race->local) return;   // its result settles the request
        if (local) return extract();
        ExtractResult failed;
        failed.error = r.error.startsWith("auth:") || r.error.startsWith("keyring:") || r.error.startsWith("network:")
            ? QStringLiteral("Miniflux could not fetch the full text") : r.error;
        settle(failed);
    }, [self = QPointer(this), extract, local, accountId = account->id] {
        // If the server was found unreachable while this request waited, do not send it.
        if (!self || self->m_fullTextOfflineUntil.value(accountId) > QDateTime::currentSecsSinceEpoch()) return false;
        // Count the head start from when the request reaches the server, not from a
        // place in the queue behind other articles' requests.
        if (local) QTimer::singleShot(self->m_readerHeadStartMs, self, extract);
        return true;
    });
    // A hung server can hold both slots until its deadline. Bound the wait in the queue too.
    if (local) QTimer::singleShot(m_readerQueueLimitMs, this, extract);
}

// Store-first (spec §12): the link is saved, unread, before the page is fetched, so quitting
// during the up-to-45 s extraction loses nothing. Content only ever replaces the link-only
// placeholder on success, so a failed re-add never downgrades an article saved earlier.
bool AppController::saveReadLater(const QString& url, Callback<SavedLink> done) {
    const QUrl target = readLaterUrl(url);
    if (target.isEmpty()) { done(Result<SavedLink>::failure("Not a valid URL")); return false; }
    const auto rl = m_store.accountByKind("readlater");
    const auto feeds = rl ? m_store.feeds(rl->id) : QList<FeedRecord>();
    if (feeds.isEmpty()) { done(Result<SavedLink>::failure("Read Later is not set up")); return false; }
    if (m_store.publishingImport()) {
        m_importEdits.append([this, url, done] { saveReadLater(url, done); });
        return true;
    }
    m_savingLink = true;
    const qint64 id = m_store.saveReadLater(feeds[0].id, target.toString(), QDateTime::currentSecsSinceEpoch(),
                                             normalizeWebUrl(url).toString());
    m_savingLink = false;
    if (id <= 0) { done(Result<SavedLink>::failure("Could not save the link")); return false; }
    if (!m_extractor) { done(Result<SavedLink>::success({id, false, false, "reader unavailable"})); return true; }
    // An earlier version may have stored the login that the page needs.
    const auto earlier = target.userInfo().isEmpty() ? m_store.article(id) : std::nullopt;
    const QUrl stored = earlier ? QUrl(earlier->url) : QUrl();
    const QUrl fetched = stored.userInfo().isEmpty() ? target : stored;
    m_extractor->extract(fetched, [this, id, done, fetched](ExtractResult r) {
        auto save = [this, id, done, fetched, r = std::move(r)] {
            const auto saved = m_store.article(id);
            if (!saved) return done(Result<SavedLink>::failure("The article was deleted before its page arrived"));
            if (!r.ok) {
                if (!r.title.isEmpty()) m_store.setReadLaterContent(id, r.title, r.byline, {});
                return done(Result<SavedLink>::success({id, false, !saved->readerHtml.isEmpty(), r.error}));
            }
            const auto before = savedPageImages(id);
            // A link stored with this login keeps it in the text too: the images need it.
            const bool known = QUrl(saved->url).userInfo() == fetched.userInfo();
            m_store.setReadLaterContent(id, r.title, r.byline, known ? r.contentHtml : withoutLoginOf(fetched, r.contentHtml));
            savedPageChanged(id, before);
            done(Result<SavedLink>::success({id, true, false, {}}));
        };
        if ((r.ok || !r.title.isEmpty()) && m_store.publishingImport()) m_importEdits.append(std::move(save));
        else save();
    });
    return true;
}

QVariantMap AppController::savedArticle(const QVariant& articleId) const {
    const auto article = m_store.article(articleId.toLongLong());
    const auto feed = article ? m_store.feed(article->feedId) : std::nullopt;
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    if (!account || account->kind != "readlater") return {};
    // Unreadable tags or highlights are unknown, not absent: the prompt must not promise there are none.
    const auto tags = m_store.articleTags(article->id);
    const auto highlights = m_store.highlights(article->id);
    const auto notes = highlights ? std::count_if(highlights->cbegin(), highlights->cend(),
                                                  [](const HighlightRecord& h) { return !h.note.isEmpty(); }) : -1;
    return {{"id", itemKey(article->id)}, {"title", article->title}, {"tags", tags ? int(tags->size()) : -1},
            {"highlights", highlights ? int(highlights->size()) : -1}, {"notes", int(notes)},
            {"shown", m_store.savedItemNotes(article->id).value_or(QString())}};
}

QString AppController::removeSavedArticle(const QVariant& articleId, const QString& shown) {
    if (m_store.publishingImport()) return QStringLiteral("Wait for the import to finish, then try again.");
    const auto id = articleId.toLongLong();
    const auto images = savedPageImages(id);
    bool changed = false;
    if (!m_store.removeSavedItem(id, shown.isEmpty() ? std::nullopt : std::optional(shown), &changed))
        return changed ? QStringLiteral("Its highlights or notes changed meanwhile. Look at them again first.") : m_store.article(id) ? QStringLiteral("Could not delete the article.")
                                   : QStringLiteral("This article is no longer in the library.");
    savedPageChanged(id, images);
    return {};
}

bool AppController::addReadLater(const QString& url) {
    const bool waiting = m_store.publishingImport();
    const bool accepted = saveReadLater(url, [this](Result<SavedLink> r) {
        if (!r.ok) return emit toast(r.error);
        if (r.value.extracted) return emit toast("Saved to Read Later");
        emit toast(r.value.keptEarlier ? QStringLiteral("Saved to Read Later (kept the earlier copy: %1)").arg(r.value.error)
                                       : QStringLiteral("Saved link only: %1").arg(r.value.error));
    });
    if (accepted && waiting) emit toast("Saving link after import");
    return accepted;
}

QNetworkAccessManager* AppController::networkManager() {
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    return m_nam;
}

static SignInError freshRssSignInError(const FreshRssClient& client) {
    if (client.endpoint().isEmpty())
        return {"Enter a valid FreshRSS server URL without credentials, query or fragment.", true};
    return signInError("FreshRSS", client.lastStatus(), client.timedOut());
}

void AppController::addFreshRssAccount(const QString& name, const QString& endpoint, const QString& email, const QString& password, bool testOnly) {
    const auto session = ++m_freshRssSession;
    auto* client = new FreshRssClient(networkManager(), this);
    client->setEndpoint(accountEndpoint(endpoint.trimmed(), true));
    AccountRecord a; a.kind = "freshrss"; a.name = name.trimmed().isEmpty() ? QStringLiteral("FreshRSS") : name.trimmed();
    a.endpoint = client->endpoint();
    a.username = email.trimmed();
    if (const auto existing = m_store.matchingAccount(a)) {
        client->deleteLater();
        return emit accountAlreadyConnected(a.kind, existing);
    }
    client->login(a.username, password, [this, client, session, a, testOnly](Result<QString> r) mutable {
        client->deleteLater();
        if (session != m_freshRssSession) return;
        if (!r.ok) {
            const auto error = freshRssSignInError(*client);
            return emit accountSetupFailed(error.message, error.serverField);
        }
        if (testOnly) return emit freshRssTestSucceeded();
        a.authToken = r.value;
        qint64 duplicate = 0;
        const qint64 id = m_store.addAccount(a, &duplicate);
        if (duplicate) return emit accountAlreadyConnected(a.kind, duplicate);
        if (!id) { emit accountSetupFailed("Could not save the account"); return; }
        emit accountSetupSucceeded(id);
        const bool plain = QUrl(a.endpoint).scheme().compare(QLatin1String("http"), Qt::CaseInsensitive) == 0;
        emit toast(plain ? QStringLiteral("Signed in to %1. Warning: plain http sends your password and token unencrypted").arg(a.name)
                         : QStringLiteral("Signed in to %1").arg(a.name));
        refreshAccount(id);
    });
}

void AppController::reloginAccount(qint64 accountId, const QString& password) {
    const auto session = ++m_freshRssSession;
    const auto acc = m_store.account(accountId);
    if (!acc || acc->kind != "freshrss") { emit accountSetupFailed("Not a FreshRSS account"); return; }
    auto* client = new FreshRssClient(networkManager(), this);
    client->setEndpoint(acc->endpoint);
    client->login(acc->username, password, [this, client, session, accountId, acc](Result<QString> r) {
        client->deleteLater();
        if (session != m_freshRssSession) return;
        if (!r.ok) {
            const auto error = freshRssSignInError(*client);
            return emit accountSetupFailed(error.message, error.serverField);
        }
        if (m_store.publishingImport()) return emit accountSetupFailed("An import is finishing. Please sign in again shortly.");
        if (!m_store.replaceCredential(*acc, r.value))
            return emit accountSetupFailed("Could not update the account. Please try again.");
        emit accountSetupSucceeded(accountId);
        emit toast(QStringLiteral("Signed in to %1").arg(acc->name));
        refreshAccount(accountId);
    });
}

bool AppController::removeAccount(qint64 accountId) {
    m_fullTextOfflineUntil.remove(accountId);
    const auto acc = m_store.account(accountId);
    if (!acc || acc->kind == "local" || acc->kind == "readlater") return false;
    if (!m_store.removeAccount(accountId, acc->authToken)) {
        emit toast("Could not remove the account.");
        return false;
    }
    if (m_accountFilter == accountId) setAccountFilter(0);
    if (m_statusError) {      // it can be this account's
        const QString failure = accountFailure();
        setStatus(failure, !failure.isEmpty());
    }
    if (acc->kind == "miniflux") forgetMinifluxKey(*acc);
    return true;
}

void AppController::refreshAccount(qint64 id) {
    if (!m_store.account(id)) return;
    // Keep a saved account busy even while another account owns the sync queue.
    ++m_requestedRefreshes[id];
    emit accountStatusChanged(id);
    m_engine.refreshAccount(id, [self = QPointer(this), id](std::optional<QString>) {
        if (!self || --self->m_requestedRefreshes[id] > 0) return;
        self->m_requestedRefreshes.remove(id);
        emit self->accountStatusChanged(id);
    });
}

QVariantMap AppController::accountDetails(qint64 accountId) {
    const auto a = m_store.account(accountId);
    if (!a) return {};
    const auto actions = articleActions(*a);
    return {{"canMarkRead", actions.read}, {"canStar", actions.star}, {"canRemove", actions.remote},
            {"id", a->id}, {"name", a->name}, {"kind", a->kind}, {"username", a->username},
            {"endpoint", QUrl(a->endpoint).toDisplayString(QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment)},
            {"syncing", m_refreshingAccount == accountId || m_requestedRefreshes.contains(accountId)},
            {"subscriptions", actions.remote ? m_store.subscriptionCount(accountId) : 0},
            {"lastError", a->lastError}, {"lastSyncAt", a->lastSyncAt}, {"needsLogin", (a->kind == "freshrss" || a->kind == "miniflux") && a->lastError.startsWith("auth:")}};
}

void AppController::handleInstanceMessage(const QString& line) {
    if (line == "raise") { emit raiseRequested(); return; }
    if (line.startsWith("add ")) { addReadLater(line.mid(4).trimmed()); emit raiseRequested(); return; }
    if (line.startsWith("subscribe ")) {
        const auto address = line.mid(10).trimmed();
        emit subscriptionRequested(address, normalizeWebUrl(address).toDisplayString(QUrl::RemoveUserInfo));
        emit raiseRequested();
        return;
    }
    if (line.startsWith("import ")) {
        const QString message = importOpml(line.mid(7).trimmed());
        emit toast(message);
        emit raiseRequested();
        return;
    }
    qCWarning(rillReader) << "unknown instance message" << line;
}

void AppController::updatePendingCount(const QList<qint64>& removedIds) {
    int n = 0;
    for (auto it = m_survivors.begin(); it != m_survivors.end();) {
        if (!removedIds.isEmpty()) {
            for (const auto id : removedIds) it->remove(id);
        } else {
            // A cascade can delete an unknown set of pending actions.
            QSet<qint64> still;
            for (const auto& p : m_store.pendingActions(it.key()))
                if (it->contains(p.id)) still.insert(p.id);
            *it = std::move(still);
        }
        if (it->isEmpty()) { it = m_survivors.erase(it); continue; }
        n += int(it->size());
        ++it;
    }
    if (n == m_pendingCount) return;
    m_pendingCount = n;
    emit pendingCountChanged();
}

QString AppController::accountFailure(qint64 except) const {
    for (const auto& a : m_store.accounts())
        if (a.id != except && !a.lastError.isEmpty()) return QStringLiteral("%1: %2").arg(a.name, a.lastError);
    return {};
}

void AppController::setStatus(const QString& s, bool error) {
    if (s == m_status && error == m_statusError) return;
    m_status = s;
    m_statusError = error;
    emit statusMessageChanged();
}

// ---- rules --------------------------------------------------------------

namespace {
QString scopeKey(const QString& kind, qint64 id) { return kind + ':' + QString::number(id); }
QVariantMap ruleMap(const FilterRule& rule) {
    return {{"id", itemKey(rule.id)}, {"pattern", rule.pattern}, {"regex", rule.regex},
            {"title", rule.title}, {"summary", rule.summary}, {"author", rule.author}, {"text", rule.text},
            {"link", rule.link}, {"enabled", rule.enabled}, {"acts", rule.kind == FilterRule::Kind::Act},
            {"markRead", rule.markRead}, {"star", rule.star}, {"saveLater", rule.saveLater}, {"notify", rule.notify},
            {"scope", rule.feedId ? scopeKey("feed", rule.feedId) : rule.folderId ? scopeKey("folder", rule.folderId)
                      : rule.accountId ? scopeKey("account", rule.accountId) : QString()}};
}
// An editor that leaves something out keeps what the stored rule says.
FilterRule ruleFrom(const QVariantMap& map, const Store& store) {
    FilterRule rule;
    const auto id = map.value("id").toLongLong();
    if (id) for (const auto& stored : store.filterRules()) if (stored.id == id) rule = stored;
    rule.id = id;
    rule.pattern = map.value("pattern", rule.pattern).toString();
    for (const auto& [key, field] : {std::pair{"regex", &rule.regex}, {"title", &rule.title}, {"summary", &rule.summary},
                                     {"author", &rule.author}, {"text", &rule.text}, {"link", &rule.link},
                                     {"enabled", &rule.enabled}, {"markRead", &rule.markRead}, {"star", &rule.star},
                                     {"saveLater", &rule.saveLater}, {"notify", &rule.notify}})
        *field = map.value(key, *field).toBool();
    if (map.contains("scope")) {
        const auto scope = map.value("scope").toString();
        const auto kind = scope.section(':', 0, 0);
        const auto id = scope.section(':', 1).toLongLong();
        rule.accountId = kind == "account" ? id : 0;
        rule.folderId = kind == "folder" ? id : 0;
        rule.feedId = kind == "feed" ? id : 0;
    }
    if (map.contains("acts")) rule.kind = map.value("acts").toBool() ? FilterRule::Kind::Act : FilterRule::Kind::Hide;
    return rule;
}
}

QVariantList AppController::hideRules() const {
    QVariantList out;
    for (const auto& rule : m_store.filterRules()) out << ruleMap(rule);
    return out;
}

void AppController::requestHideRulePreview(const QVariantMap& map) {
    const auto generation = ++*m_previewGeneration;
    const auto rule = ruleFrom(map, m_store);
    const auto report = [this, generation](const FilterPreview& p) {
        if (generation != *m_previewGeneration) return;   // superseded or cancelled
        emit hideRulePreviewReady({{"count", p.count}, {"unread", p.unread}, {"titles", p.titles}, {"error", p.error}});
    };
    const auto path = m_store.databasePath();
    // A private in-memory library has no second connection. Its scan stays
    // here, but still reports after the caller returns.
    if (path.isEmpty() || path == ":memory:") {
        QTimer::singleShot(0, this, [report, preview = m_store.previewFilterRule(rule)] { report(preview); });
        return;
    }
    // A read-only snapshot of its own lets typing continue during the scan. A scan that finishes
    // before then() attaches would run the continuation on the caller's stack, before an edit
    // could cancel it, so the result always arrives on a later turn of the event loop.
    QtConcurrent::run([path, rule, latest = m_previewGeneration, generation] {
        if (*latest != generation) return FilterPreview{};   // superseded while queued
        Store snapshot;
        QString error;
        if (!snapshot.openSnapshot(path, &error)) return FilterPreview{0, 0, {}, error};
        return snapshot.previewFilterRule(rule);
    }).then(this, [this, report](const FilterPreview& preview) {
        QTimer::singleShot(0, this, [report, preview] { report(preview); });
    });
}

QString AppController::saveHideRule(const QVariantMap& map) {
    const auto rule = ruleFrom(map, m_store);
    const auto error = m_store.saveFilterRule(rule).error;
    if (error.isEmpty()) askToNotify(rule);
    return error;
}

QString AppController::setHideRuleEnabled(const QVariant& id, bool enabled) {
    const auto error = m_store.setFilterRuleEnabled(id.toLongLong(), enabled);
    if (error.isEmpty()) for (const auto& rule : m_store.filterRules()) if (rule.id == id.toLongLong()) askToNotify(rule);
    return error;
}

// Once a rule needs the permission, not before.
void AppController::askToNotify(const FilterRule& rule) {
    if (m_announcements && rule.enabled && rule.kind == FilterRule::Kind::Act && rule.notify) m_announcements->notifier().askPermission();
}

void AppController::allowNotifications() {
    if (!m_announcements) return;
    auto& notifier = m_announcements->notifier();
    if (notifier.state() == Notifier::State::Refused) notifier.openSettings(); else notifier.askPermission();
}

bool AppController::removeHideRule(const QVariant& id) {
    return m_store.removeFilterRule(id.toLongLong());
}

void AppController::setNotifier(std::unique_ptr<Notifier> notifier, std::function<bool()> windowActive) {
    m_announcements = std::make_unique<Announcements>(m_store, m_settings, std::move(notifier), std::move(windowActive));
    connect(&m_engine, &SyncEngine::articlesMatched, m_announcements.get(), &Announcements::announce);
    connect(&m_announcements->notifier(), &Notifier::stateChanged, this, &AppController::notificationsChanged);
    connect(&m_announcements->notifier(), &Notifier::stillNotAsked, this, [this] {
        emit toast(QStringLiteral("macOS has not allowed Rill's notifications. You can allow them in System Settings, Notifications."));
    });
    connect(m_announcements.get(), &Announcements::summaryChosen, this, &AppController::raiseRequested);
    // An article deleted since leaves the window.
    connect(m_announcements.get(), &Announcements::articleChosen, this, [this](qint64 id) { if (!openArticle(id).ok) emit raiseRequested(); });
    emit notificationsChanged();
}

QString AppController::notifications() const {
    if (!m_announcements) return {};
    switch (m_announcements->notifier().state()) {
    case Notifier::State::Available: return QStringLiteral("available");
    case Notifier::State::NotAsked: return QStringLiteral("unasked");
    case Notifier::State::Refused: return QStringLiteral("refused");
    case Notifier::State::Unavailable: break;
    }
    return QStringLiteral("unavailable");
}

namespace {
bool announcesAll(const FilterRule& rule, const QString& scope) {
    return rule.kind == FilterRule::Kind::Act && rule.notify && rule.pattern.isEmpty() && ruleMap(rule).value("scope") == scope;
}
}

bool AppController::announces(const QString& scope) const {
    const auto rules = m_store.filterRules();
    return std::any_of(rules.cbegin(), rules.cend(), [&](const auto& rule) { return rule.enabled && announcesAll(rule, scope); });
}

QString AppController::setAnnounces(const QString& scope, bool on) {
    if (on == announces(scope)) return {};
    const auto only = [](const FilterRule& rule) { return !rule.markRead && !rule.star && !rule.saveLater; };
    // An enabled rule that does something else with all of these articles announces them too. The one that marks
    // them read comes first: beside it, no other rule would find any news.
    if (on) {
        std::optional<FilterRule> found;
        for (auto rule : m_store.filterRules()) {
            rule.notify = true;
            if (rule.enabled && announcesAll(rule, scope) && (!found || (rule.markRead && !found->markRead))) found = rule;
        }
        if (found) return saveHideRule(ruleMap(*found));
    }
    for (auto rule : m_store.filterRules()) {
        if (!announcesAll(rule, scope)) continue;
        if (on) {
            // Switching on a rule that does more would do more than was asked for.
            if (only(rule)) return setHideRuleEnabled(rule.id, true);
            continue;
        }
        if (!rule.enabled) continue;
        rule.notify = only(rule);
        const auto error = only(rule) ? m_store.setFilterRuleEnabled(rule.id, false) : m_store.saveFilterRule(rule).error;
        if (!error.isEmpty()) return error;
    }
    return on ? saveHideRule({{"pattern", ""}, {"acts", true}, {"notify", true}, {"scope", scope}}) : QString();
}

QVariantList AppController::ruleScopes() {
    QVariantList scopes{QVariantMap{{"key", ""}, {"name", "Everywhere"}, {"kind", ""}, {"suffix", ""}, {"depth", 0}, {"path", "Everywhere"}}};
    const auto add = [&](const QString& kind, qint64 id, const QString& name, int depth, const QString& above) {
        // A name that looks like a path itself is quoted in one.
        const auto part = name.contains(QStringLiteral(" › ")) ? QStringLiteral("“") + name + QStringLiteral("”") : name;
        const auto path = above.isEmpty() ? part : above + " › " + part;
        // A feed needs its kind only when its own name ends like the label of another place.
        static const QRegularExpression likeLabel(" \\((account|folder|feed)\\)$");
        const auto suffix = kind != "feed" || name.contains(likeLabel) ? " (" + kind + ')' : QString();
        scopes << QVariantMap{{"key", scopeKey(kind, id)}, {"name", name}, {"kind", kind}, {"suffix", suffix}, {"depth", depth}, {"path", path}};
        return path;
    };
    // Neighbors of the same name are told apart by number, never by one that another of them has as its name.
    const auto numbered = [](const QStringList& names) {
        const QSet<QString> taken(names.cbegin(), names.cend());
        QSet<QString> used;
        QStringList out;
        for (const auto& name : names) {
            auto label = name;
            for (int n = 2; used.contains(label) || (label != name && taken.contains(label)); ++n)
                label = name + " (" + QString::number(n) + ')';
            used.insert(label);
            out << label;
        }
        return out;
    };
    // First by what tells them apart in other ways: accounts and feeds have an address.
    const auto labels = [&](const auto& items, const auto& name, const auto& detailed) {
        QHash<QString, int> count;
        for (const auto& item : items) ++count[name(item)];
        QStringList out;
        for (const auto& item : items) out << (count[name(item)] > 1 ? detailed(item) : name(item));
        return numbered(out);
    };
    auto accounts = m_store.accounts();
    accounts.removeIf([](const AccountRecord& account) { return account.kind == "readlater"; });
    const auto accountNames = labels(accounts, [](const AccountRecord& account) { return account.name; }, accountLabel);
    for (qsizetype a = 0; a < accounts.size(); ++a) {
        const auto tree = m_store.subscriptions(accounts[a].id);
        const auto inside = [&](auto& self, qint64 parent, int depth, const QString& path) -> void {
            const auto title = [](const FolderRecord& folder) { return folder.title; };
            const auto folders = tree.folders.value(parent);
            const auto folderNames = labels(folders, title, title);
            for (qsizetype i = 0; i < folders.size(); ++i)
                self(self, folders[i].id, depth + 1, add("folder", folders[i].id, folderNames[i], depth, path));
            const auto feeds = tree.feeds.value(parent);
            const auto feedNames = labels(feeds, displayTitle, [](const FeedRecord& feed) {
                return displayTitle(feed) + " · " + QUrl(feed.url).toDisplayString(QUrl::RemoveUserInfo);
            });
            for (qsizetype i = 0; i < feeds.size(); ++i) add("feed", feeds[i].id, feedNames[i], depth, path);
        };
        inside(inside, 0, 1, add("account", accounts[a].id, accountNames[a], 0, {}));
    }
    return scopes;
}

int AppController::rulesLimitedTo(const QString& kind, const QVariant& idValue) {
    const auto id = idValue.toLongLong();
    int count = 0;
    for (const auto& rule : m_store.filterRules()) {
        if (kind == "feed") count += rule.feedId == id;
        else if (kind == "folder") count += rule.folderId == id;   // what is inside it moves up
        else if (rule.accountId) count += rule.accountId == id;
        else if (rule.folderId) count += m_store.folder(rule.folderId).value_or(FolderRecord{}).accountId == id;
        else if (rule.feedId) count += m_store.feed(rule.feedId).value_or(FeedRecord{}).accountId == id;
    }
    return count;
}

QVariantMap AppController::hideRuleSummary() const {
    return {{"hidden", m_store.hiddenCount().value_or(0)}};
}
