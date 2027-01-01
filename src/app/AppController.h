#pragma once
#include <QHash>
#include <atomic>
#include <functional>
#include <memory>
#include <QDateTime>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <optional>
#include <QVariantMap>
#include "Settings.h"
#include "models/AccountsModel.h"
#include "models/ArticleListModel.h"
#include "models/SidebarModel.h"
#include "reader/ArticleDocument.h"
#include "reader/OfflineImageCache.h"
#include "reader/ReaderExtractor.h"
#include "ReadLaterController.h"
#include "WhatsNew.h"
#include "update/Updater.h"
#include "sources/FeedDiscovery.h"
#include "sources/MinifluxKeyring.h"
#include "Announcements.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"

class QNetworkAccessManager;

class AppController : public QObject {
    Q_OBJECT
    Q_PROPERTY(rill::SidebarModel* sidebar READ sidebar CONSTANT)
    Q_PROPERTY(rill::ArticleListModel* articles READ articles CONSTANT)
    Q_PROPERTY(rill::AccountsModel* accounts READ accounts CONSTANT)
    Q_PROPERTY(Settings* settings READ settings CONSTANT)
    // Copies of Read Later pages' images, or null without one. Set before QML loads.
    Q_PROPERTY(rill::OfflineImageCache* offlineImages READ offlineImages CONSTANT)
    // Read Later sync: its connection, status and recovered notes.
    Q_PROPERTY(ReadLaterController* readLater READ readLater CONSTANT)
    // null for a copy that something else updates.
    Q_PROPERTY(Updater* updates READ updates CONSTANT)
    Q_PROPERTY(WhatsNew* whatsNew READ whatsNew CONSTANT)
    Q_PROPERTY(bool syncing READ syncing NOTIFY syncingChanged)
    // A connected server in the current account filter has not finished its first sync, and
    // without a filter no other account has subscriptions either.
    Q_PROPERTY(bool awaitingFirstSync READ awaitingFirstSync NOTIFY awaitingFirstSyncChanged)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY pendingCountChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY statusMessageChanged)
    Q_PROPERTY(bool statusError READ statusError NOTIFY statusMessageChanged)
    Q_PROPERTY(qint64 accountFilter READ accountFilter WRITE setAccountFilter NOTIFY accountFilterChanged)
    Q_PROPERTY(int viewKind READ viewKind NOTIFY viewChanged)
    Q_PROPERTY(QVariant viewId READ viewKey NOTIFY viewChanged)
    Q_PROPERTY(int viewMode READ viewMode WRITE setViewMode NOTIFY viewModeChanged)
    // Whether prepareMarkAllRead() would find anything. Follows a change once it has settled.
    Q_PROPERTY(bool canMarkAllRead READ canMarkAllRead NOTIFY canMarkAllReadChanged)
    Q_PROPERTY(bool showWelcome READ showWelcome NOTIFY showWelcomeChanged)
    // Rules that hide articles or act on new ones, oldest first: {id, pattern, regex, enabled}, the fields {title,
    // summary, author, text, link}, {acts, markRead, star, saveLater, notify} and the scope, a key of ruleScopes().
    Q_PROPERTY(QVariantList hideRules READ hideRules NOTIFY hideRulesChanged)
    // Whether the desktop shows notifications: "available", "unavailable" while no service does, "unasked" or
    // "refused" while macOS does not allow them, or empty where Rill has none.
    Q_PROPERTY(QString notifications READ notifications NOTIFY notificationsChanged)
public:
    AppController(rill::Store& store, rill::SyncEngine& engine, Settings& settings, rill::ThemeProvider& theme,
                  rill::ReaderExtractor* extractor, QNetworkAccessManager* nam = nullptr, QObject* parent = nullptr);

    ~AppController() override;
    void ensureDefaultAccounts();

    rill::SidebarModel* sidebar() { return &m_sidebar; }
    rill::ArticleListModel* articles() { return &m_articles; }
    rill::AccountsModel* accounts() { return &m_accounts; }
    Settings* settings() { return &m_settings; }
    rill::OfflineImageCache* offlineImages() const { return m_offline; }
    // Follows the offline image settings from now on, removing copies no saved page shows.
    void setOfflineImages(rill::OfflineImageCache* cache);
    Updater* updates() const { return m_updater; }
    void setUpdater(Updater* updater) { m_updater = updater; }   // before QML loads
    // The window's notifications. Before QML loads; without one, rules announce nothing.
    void setNotifier(std::unique_ptr<Notifier> notifier, std::function<bool()> windowActive);
    QString notifications() const;
    WhatsNew* whatsNew() { return &m_whatsNew; }
    ReadLaterController* readLater() { return &m_readLater; }
    // A page another device saved gets its text as one saved here does. By itself only from a public
    // address. It keeps the title it came with, even if that is only the link: devices that each took their
    // own from the website would send titles back and forth, and a title is all that could tell someone
    // with access to the location what this computer found behind a link they put there.
    void fetchArrivedPage(const rill::Store::ArrivedPage& page, bool opened, std::function<void(const ArrivedPages::Outcome&)> done);
    bool syncing() const { return m_engine.isSyncing(); }
    int pendingCount() const { return m_pendingCount; }
    QString statusMessage() const { return m_status; }
    bool statusError() const { return m_statusError; }
    bool awaitingFirstSync() const { return m_awaitingFirstSync; }
    qint64 accountFilter() const { return m_accountFilter; }
    void setAccountFilter(qint64 accountId);
    int viewKind() const { return int(m_view.kind); }
    QVariant viewKey() const { return rill::itemKey(m_view.id); }
    Q_INVOKABLE bool viewReplaced() const { return m_viewReplaced; }   // in viewChanged: nobody chose this view, the open one is gone
    qint64 viewId() const { return m_view.id; }
    // The Starred / Unread / All switch (rill::ViewFilter), persisted in Settings.
    int viewMode() const { return int(m_view.filter); }
    void setViewMode(int mode);
    bool showWelcome() const { return m_showWelcome; }
    bool hasSubscriptions() const { return m_sidebar.hasSubscriptions(); }
    bool hasSavedItems() const;

    // J (forward) or K past the end of the open feed or folder: opens the next one with something to show, in
    // sidebar order, and stops before its first (J) or after its last (K) article. False when there is none.
    Q_INVOKABLE bool openAdjacentView(bool forward);
    Q_INVOKABLE void selectView(int viewKind, const QVariant& idValue);
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void refreshFeed(qint64 feedId);
    Q_INVOKABLE void setRead(const QVariant& articleId, bool read);
    Q_INVOKABLE void setStarred(const QVariant& articleId, bool starred);
    // -1 when Today just moved to a new day: the action stops and a toast says why.
    Q_INVOKABLE int unreadCountInView(int viewKind, const QVariant& idValue);
    Q_INVOKABLE bool hasReadOnlyUnread() const;
    bool canMarkAllRead() const { return m_canMarkAllRead; }
    Q_INVOKABLE int prepareMarkAllRead();      // -1 as unreadCountInView
    Q_INVOKABLE int confirmMarkAllRead();
    Q_INVOKABLE void cancelMarkAllRead() { m_confirmReadIds.clear(); m_confirmExpired = false; }
    Q_INVOKABLE int undoMarkRead();
    Q_INVOKABLE int markAllRead(int viewKind, const QVariant& idValue);
    Q_INVOKABLE void openInBrowser(const QString& url, bool background);
    Q_INVOKABLE void copyLink(const QString& url);
    Q_INVOKABLE void noteVisibleRows(int first, int end);
    Q_INVOKABLE void resetVisibleRows(int passed = 0);
    Q_INVOKABLE void markScrolledRows(int passed);
    Q_INVOKABLE bool markReadOnScroll(qint64 accountId);
    Q_INVOKABLE void setMarkReadOnScroll(qint64 accountId, bool on);
    Q_INVOKABLE void addFeed(const QString& url, const QString& title = {}, bool selected = false,
                             const QString& advertisedTitle = {}, const QVariant& destination = {});
    Q_INVOKABLE QVariantList subscriptionAccounts();
    Q_INVOKABLE void changeRemoteFeed(const QVariant& id, const QString& stream, const QString& title,
                                      const QVariant& category, const QVariantMap& removal);
    Q_INVOKABLE QVariantMap remoteFolderDetails(const QVariant& id);
    Q_INVOKABLE void changeRemoteFolder(const QVariant& id, const QString& stream, const QString& title, bool removing);
    Q_INVOKABLE void cancelFeedDiscovery() { ++m_addGeneration; m_discovery.cancel(); }
    Q_INVOKABLE QVariantList folderChoices(const QVariant& excludeIdValue = 0);
    Q_INVOKABLE QVariantMap folderDetails(const QVariant& idValue);
    qint64 saveFolder(qint64 id, const QString& title, qint64 parentId);
    Q_INVOKABLE QVariant saveFolder(const QVariant& id, const QString& title, const QVariant& parentId) {
        return rill::itemKey(saveFolder(id.toLongLong(), title, parentId.toLongLong()));
    }
    Q_INVOKABLE bool removeFolder(const QVariant& idValue);
    Q_INVOKABLE void editFeed(const QVariant& idValue, const QString& title, const QString& url, const QVariant& folderIdValue);
    Q_INVOKABLE void cancelFeedEdit() { ++m_editGeneration; m_editDiscovery.cancel(); }
    Q_INVOKABLE QVariantMap removalCounts(const QVariant& feedIdValue);
    Q_INVOKABLE bool removeFeed(const QVariant& feedIdValue, const QVariantMap& expected);
    Q_INVOKABLE void revealCreatedFolder(const QVariant& folderId);
    Q_INVOKABLE bool renameFeed(qint64 feedId, const QString& title);
    Q_INVOKABLE QVariantMap feedDetails(const QVariant& feedIdValue);
    Q_INVOKABLE void openFeedMenuAction(const QVariant& feedIdValue, const QString& action);
    // The article list's context menu for one article: {id, feedId, feedTitle, canGoToFeed, canRefresh, siteUrl,
    // canCopySite, feedUrl, canCopyFeed, canMarkRead, above, below}; empty for an unknown article. above and below
    // count the unread articles before and after it in the list on screen that can be marked read, never the
    // article itself. They are what markReadAround() marks for this article, whatever arrives or changes meanwhile.
    Q_INVOKABLE QVariantMap articleMenu(const QVariant& articleId);
    // Marks those articles read, as one batch Undo restores. Without a menu open on this article it counts them
    // now. Nothing is marked once the list it counted is gone: another view, search or day.
    Q_INVOKABLE int markReadAround(const QVariant& articleId, bool above);
    // Selects the article's feed in the sidebar, revealing it in collapsed folders and lifting an account filter
    // that hides it. Read Later articles go to Read Later. The view mode stays. keep: the article is the open
    // one, so the feed lists it even where the view mode would leave it out.
    Q_INVOKABLE bool showArticleFeed(const QVariant& articleId, bool keep = true);
    // Copies the article's feed address ("feed") or its feed's home page ("site"): web addresses only, without
    // credentials.
    Q_INVOKABLE bool copyFeedAddress(const QVariant& articleId, const QString& which);
    // Refreshes every feed in the folder and its subfolders, each once. The number of feeds asked for.
    Q_INVOKABLE int refreshFolder(const QVariant& folderId);
    // Whether refreshFolder() can fetch anything for the folder's account.
    Q_INVOKABLE bool canRefreshFolder(const QVariant& folderId);
    // FileDialog returns a URL, including drive letters and escaped characters.
    Q_INVOKABLE QString localFilePath(const QUrl& url) const { return url.toLocalFile(); }
    // Imports into Local at once, as the command line and desktop launch do.
    Q_INVOKABLE QString importOpml(const QString& path, bool refreshAfter = true);
    // One account's subscriptions as OPML, Local when accountId is null. Remote accounts leave out
    // credentials in feed addresses; no account names, addresses or server IDs are written.
    Q_INVOKABLE QString exportOpml(const QString& path, const QVariant& accountId = {});
    // The accounts exportOpml can write: Local first, then each remote feed account ({id, name}).
    Q_INVOKABLE QVariantList exportAccounts();
    // Reads the file and plans its import into one account, Local when accountId is null, writing nothing:
    // {ok, error, account, destination, provider, remote, feeds, newFeeds, duplicates, repeated,
    // unsupported, rootFeeds, folders, categories: [{path, category, feeds, existing}]}. Remote accounts
    // get one category per nested folder path. The plan replaces any earlier one that is not running.
    Q_INVOKABLE QVariantMap previewOpmlImport(const QString& path, const QVariant& accountId = {});
    // Writes the previewed plan: one subscription request per new feed for a remote account, in order.
    // Progress and the result arrive as opmlImportProgress and opmlImportFinished. False if there is no
    // plan or it is already running.
    Q_INVOKABLE bool startOpmlImport();
    // Sends the failed and unsent feeds of the last remote import again. False if there are none.
    Q_INVOKABLE bool retryOpmlImport();
    // Discards the plan. A running import sends nothing more; a request already sent still completes.
    Q_INVOKABLE void cancelOpmlImport();
    Q_INVOKABLE QVariantMap articleDetails(const QVariant& id);
    // {url, ownServer} of the image for the article's row, empty without one. ownServer: the person chose
    // the server it is on, which may be in the local network.
    Q_INVOKABLE QVariantMap storyThumbnail(const QVariant& id) const;
    Q_INVOKABLE QString articleHtml(const QVariant& id, bool readerView);
    Q_INVOKABLE QVariantMap articleContent(const QVariant& id, bool readerView);
    Q_INVOKABLE QString renderArticle(const QVariantMap& content, bool loadImagesOnce);
    // A saved page was opened: fetch the images it has no stored copy of (OfflineImageCache).
    Q_INVOKABLE void cacheSavedPage(const QVariant& id);
    // The stored copies the latest renderArticle() put in its document: the only ones that
    // document may load. Text in the page naming others does not count.
    Q_INVOKABLE QStringList renderedCopies() const { return m_renderedCopies; }
    Q_INVOKABLE bool hasReaderHtml(const QVariant& id);
    // `automatic`: started by a feed's Reader default, not by T. readerReady or readerFailed follows.
    Q_INVOKABLE void requestReader(const QVariant& id, bool automatic = false);
    // An extraction for `id` the user asked for with T is still running. A return visit adopts only
    // that one; an automatic one is adopted only while the feed's default is still Reader.
    Q_INVOKABLE bool manualReaderPending(const QVariant& id) const { return m_readerPending.value(id.toLongLong()); }
    Q_INVOKABLE bool addReadLater(const QString& url);
    // True while the models take in a link the user just saved, as opposed to articles a refresh brought.
    Q_INVOKABLE bool savingLink() const { return m_savingLink; }
    // Read Later tags (AppControllerTags.cpp). Writes answer an error, empty on success ({id, error}
    // where they make or find a tag), and are refused while an import holds the library.
    Q_INVOKABLE QVariantList tags();                                    // [{id, label, items}] by name
    Q_INVOKABLE QVariantList articleTags(const QVariant& articleId);    // [{id, label}] by name
    Q_INVOKABLE QVariantMap tagDetails(const QVariant& tagId);          // {id, label, items}; empty when gone
    Q_INVOKABLE QVariantMap createTag(const QString& label);
    // Creates the tag if no tag has the label's name, in any case or spacing. Saved articles only.
    Q_INVOKABLE QVariantMap tagArticle(const QVariant& articleId, const QString& label);
    Q_INVOKABLE QString untagArticle(const QVariant& articleId, const QVariant& tagId);
    // A label naming another tag is refused with {conflictId, conflictLabel}: mergeTags() joins them.
    Q_INVOKABLE QVariantMap renameTag(const QVariant& tagId, const QString& label);
    // An open view of `from` moves to `into`. No article is deleted.
    Q_INVOKABLE QString mergeTags(const QVariant& fromId, const QVariant& intoId);
    // An open view of the tag moves to Read Later. No article is deleted.
    Q_INVOKABLE QString removeTag(const QVariant& tagId);
    // Highlights on saved articles (AppControllerHighlights.cpp). `text` is the shown document's
    // normalized text, as highlightScript() reads it. A row is {id, uid, quote, note, start, end,
    // placed}: placed in that text first, by position, then those not found in it, oldest first.
    // Placing persists each anchor that moved. Writes answer an error, empty on success.
    Q_INVOKABLE QString highlightScript() const;
    // Both answer null when the library cannot be read, never a list that looks empty.
    Q_INVOKABLE QVariant placeHighlights(const QVariant& articleId, const QString& text);
    // As stored, without a text to place them in: `placed` is null.
    Q_INVOKABLE QVariant highlights(const QVariant& articleId);
    // {id, error}: highlights text[start, end) of a saved article.
    Q_INVOKABLE QVariantMap addHighlight(const QVariant& articleId, const QString& text, int start, int end);
    // `shown`: the note the user saw when they began editing or deleting. When another window or sync
    // has changed it since, nothing is written and the message says so.
    Q_INVOKABLE QString setHighlightNote(const QVariant& highlightId, const QString& note, const QString& shown);
    Q_INVOKABLE QString removeHighlight(const QVariant& highlightId, const QString& shown);
    // What deleting a saved article would take with it: {id, title, tags, highlights, notes}. Empty for any other article.
    Q_INVOKABLE QVariantMap savedArticle(const QVariant& articleId) const;
    // Deletes the article with its tags, highlights and stored images. Answers an error, empty on success.
    // With `shown` (savedArticle().shown) it is refused when highlights or notes changed since.
    Q_INVOKABLE QString removeSavedArticle(const QVariant& articleId, const QString& shown = {});
    Q_INVOKABLE void handleInstanceMessage(const QString& line);
    void setMinifluxKeyring(std::shared_ptr<rill::Keyring> keys) { m_minifluxKeys = std::move(keys); }
    // Today follows this clock's calendar day, in the time zone of the times it returns. The day is
    // checked at its end, every interval in between (a resumed machine or a new time zone) and
    // before each Today count or bulk action.
    void setClock(std::function<QDateTime()> clock);
    Q_INVOKABLE qint64 currentTimeMs() const { return m_clock().toMSecsSinceEpoch(); }
    void setDayCheckInterval(int ms);
    // How long Reader View waits on a server's full text before also extracting locally: from
    // when the request reaches the server, and at most `queued` from when it was made.
    void setReaderHeadStart(int ms, int queued = 10000) { m_readerHeadStartMs = ms; m_readerQueueLimitMs = queued; }
    Q_INVOKABLE void setupMiniflux(qint64 accountId, const QString& name, const QString& endpoint,
                                  const QString& key, bool testOnly);
    Q_INVOKABLE void cancelMinifluxSetup();
    Q_INVOKABLE void cancelFreshRssSetup() { ++m_freshRssSession; }
    Q_INVOKABLE void addFreshRssAccount(const QString& name, const QString& endpoint, const QString& email, const QString& password, bool testOnly = false);
    Q_INVOKABLE void reloginAccount(qint64 accountId, const QString& password);
    Q_INVOKABLE bool removeAccount(qint64 accountId);
    Q_INVOKABLE void refreshAccount(qint64 accountId);
    Q_INVOKABLE QVariantMap accountDetails(qint64 accountId);

    QVariantList hideRules() const;
    // Scans the library for a rule that has not been saved, away from the UI
    // thread. Only the latest request reports, with hideRulePreviewReady.
    Q_INVOKABLE void requestHideRulePreview(const QVariantMap& rule);
    Q_INVOKABLE void cancelHideRulePreview() { ++*m_previewGeneration; }
    // An empty string on success, otherwise why the rule was not saved. A missing id adds the rule.
    Q_INVOKABLE QString saveHideRule(const QVariantMap& rule);
    Q_INVOKABLE QString setHideRuleEnabled(const QVariant& id, bool enabled);
    Q_INVOKABLE bool removeHideRule(const QVariant& id);
    // Has macOS ask for permission to notify, or opens its settings once it was refused.
    Q_INVOKABLE void allowNotifications();
    // Where a rule can apply, as a tree in display order: {key, name, kind, suffix, depth, path}. The key is ""
    // for everywhere, otherwise the kind and id, such as "feed:12". The suffix tells kinds apart in a label.
    Q_INVOKABLE QVariantList ruleScopes();
    // Whether a rule without a pattern announces everything new in a feed or folder, given by its scope key, and
    // the switch for it. Off keeps what else such a rule does. An error, empty on success.
    Q_INVOKABLE bool announces(const QString& scope) const;
    Q_INVOKABLE QString setAnnounces(const QString& scope, bool on);
    // How many rules go when this "feed", "folder" or "account" is removed.
    Q_INVOKABLE int rulesLimitedTo(const QString& kind, const QVariant& id);
    // {hidden}: how many articles rules hide now.
    Q_INVOKABLE QVariantMap hideRuleSummary() const;

    // Services for command-line requests (AppControllerCommands.cpp). They answer through their result or
    // callback: none raises the window, shows a toast or reaches a dialog.
    struct SavedLink { qint64 id = 0; bool extracted = false; bool keptEarlier = false; QString error; };
    // All or nothing: one unknown article, one outside accountId (0 for any) or one its account cannot change
    // rejects the batch. The result counts the articles that changed.
    rill::Result<int> setArticleFlags(const QList<qint64>& ids, bool readFlag, bool value, qint64 accountId = 0);
    // The one exception to the rule above (rill open): show an article in the window and bring it forward.
    // It selects the article's feed, revealing it in collapsed folders and lifting an account filter or view
    // mode that would hide the article, marks it read as opening it in the list does, then asks the window to
    // show it. Fails for an unknown article or one outside accountId.
    rill::Result<rill::Unit> openArticle(qint64 id, qint64 accountId = 0);
    // Store-first like addReadLater. done follows extraction; a failure to store the link fails it.
    bool saveReadLater(const QString& url, rill::Callback<SavedLink> done);
    void extractArticle(qint64 id, rill::Callback<rill::Unit> done);
    // A direct feed URL, or a YouTube channel or playlist; no other website. The result is the new feed's ID,
    // or 0 for a remote feed not listed yet.
    void subscribeFeed(const QString& url, qint64 accountId, const QString& title, rill::FeedDiscovery& discovery,
                       std::function<bool()> cancelled, rill::Callback<qint64> done);
    void unsubscribeFeed(qint64 feedId, std::function<bool()> cancelled, rill::Callback<rill::Store::FeedCounts> done);
    std::optional<rill::OpmlImportResult> importOpmlFile(const QString& path, QString* error);
    struct OpmlExport {
        QByteArray xml;
        int feeds = 0;           // in xml
        QList<qint64> skipped;   // feeds left out because login details cannot be removed from their address
    };
    // One account's subscriptions as OPML, by default Local's. Reads only, so a read-only snapshot will do.
    // Fails if any part of the library cannot be read. A remote account's export has no login details.
    static rill::Result<OpmlExport> subscriptionsOpml(const rill::Store& store, qint64 accountId = 0);

signals:
    void syncingChanged();
    void pendingCountChanged();
    void statusMessageChanged();
    void accountFilterChanged();
    void viewChanged();
    void viewModeChanged();
    void canMarkAllReadChanged();
    void showWelcomeChanged();
    void awaitingFirstSyncChanged();
    void articleDetailsChanged();
    void highlightsChanged(const QVariant& articleId);
    void readerReady(const QVariant& articleId);
    void readerFailed(const QVariant& articleId, const QString& error);
    void markReadUndoChanged(int count);
    void markReadUndoFailed();
    void toast(const QString& message);
    void raiseRequested();
    void articleOpenRequested(const QVariant& articleId);   // after openArticle selected its feed: show and focus it
    void subscriptionRequested(const QString& url, const QString& displayUrl);
    void feedChoicesReady(const QVariantList& choices);
    void feedSubscriptionFailed(const QString& error);
    void feedSubscribed(qint64 accountId, const QString& notice = {});   // notice: something the server did differently
    void feedAddressChanged(qint64 accountId);
    void feedEditFinished(const QString& error);
    void feedRemovalRequested(const QVariant& feedId);
    void scrollPreferenceRejected(qint64 accountId, bool on);
    void minifluxSetupFinished(const QString& error, bool serverField = false);
    void accountAlreadyConnected(const QString& kind, qint64 accountId);
    void accountSetupFailed(const QString& message, bool serverField = false);
    void accountStatusChanged(qint64 accountId);
    void freshRssTestSucceeded();
    void accountSetupSucceeded(qint64 accountId);
    void authRequired(qint64 accountId, const QString& name);
    void hideRulesChanged();
    void notificationsChanged();
    void hideRulePreviewReady(const QVariantMap& preview);   // {count, unread, titles, error}
    void opmlImportProgress(int done, int total);
    // {added, duplicates, skipped, failed, notSent, failures and skippedRows: [{title, url, category, error}],
    // notices, message, retryable}. Counts cover the whole plan, including earlier runs of it.
    void opmlImportFinished(const QVariantMap& summary);

private:
    static bool validView(int viewKind, qint64 id);
    qint64 saveFolderInTransaction(qint64 id, const QString& title, qint64 parentId);
    bool validDestination(qint64 accountId, qint64 folderId) const;
    void runRemoteEdit(rill::SubscriptionChange change);
    struct OpmlImport;
    std::shared_ptr<OpmlImport> m_opml;   // the previewed plan, until another preview or a cancel
    void runOpmlImport(const std::shared_ptr<OpmlImport>& run);
    void sendNextOpmlRow(const std::shared_ptr<OpmlImport>& run);
    void sendOpmlRow(const std::shared_ptr<OpmlImport>& run, int index, const rill::FeedFetchResult& checked);
    void nextOpmlRow(const std::shared_ptr<OpmlImport>& run);
    void finishOpmlImport(const std::shared_ptr<OpmlImport>& run);
    void settleOpmlImport(const std::shared_ptr<OpmlImport>& run, const rill::Result<rill::SubscriptionSnapshot>& listed);
    static QVariantMap opmlSummary(const OpmlImport& run);
    void commitSubscription(qint64 accountId, const rill::FeedCandidate& candidate, const QString& title,
                            const QString& fallbackTitle, std::function<bool()> cancelled, rill::Callback<qint64> done);
    bool isEditable(const rill::FeedRecord& feed) const;
    struct ArticleActions { bool read = false, star = false, remote = false; };
    ArticleActions articleActions(const rill::AccountRecord& account) const;
    QSet<qint64> readOnlyAccounts() const;
    void changeFlag(qint64 articleId, bool readFlag, bool value);
    int finishMarkRead(rill::MarkAllReadResult result, const QString& scope, qint64 now);
    int markReadByIds(const QList<qint64>& ids, const QHash<qint64, qint64>& revisions, bool includeHidden);
    void applyShowHidden();
    rill::SearchQuery searchFor(const rill::ViewSelector& view) const;
    void updatePendingCount(const QList<qint64>& removedIds = {});
    void setStatus(const QString& s, bool error);
    QString accountFailure(qint64 except = 0) const;   // the first stored sync error, for the footer
    void applySettings();
    void applyOfflineImages();
    QSet<QString> savedPageImages(qint64 articleId) const;
    void savedPageChanged(qint64 articleId, const QSet<QString>& before);
    rill::ArticleDocumentOptions documentOptions() const;
    rill::ViewSelector scoped(int viewKind, qint64 id) const;
    bool checkDay();                            // moves Today to the clock's current day; true if the open Today view moved
    bool todayMovedUnderAction(int viewKind);   // checkDay for an action on viewKind; says so when Today moved
    void scheduleDayCheck();
    // selectView without the checks; holds the view's sidebar row and lists `keep` whatever the view mode.
    void openView(int viewKind, qint64 id, qint64 keep = 0);
    void leaveRemovedTag();
    void openFeedView(qint64 feedId, qint64 keep = 0);   // openView of a feed the sidebar has, revealed in collapsed folders
    friend class ReadLaterController;
    virtual void copyText(const QString& text);
    QString searchKey() const;
    // The unread articles before (newer) and after (older) the article in the open view and search, by unread
    // revision, in one pass.
    std::optional<rill::Store::UnreadSplit> unreadAround(qint64 articleId) const;
    struct AroundSnapshot { qint64 articleId = 0; rill::ViewSelector view; QString search; QHash<qint64, qint64> above, below; };
    std::optional<AroundSnapshot> m_around;     // what the open article menu counted
    bool m_viewReplaced = false;
    qint64 m_tagSuccessor = 0;                  // during mergeTags: where an open view of the merged tag goes
    void applyViewMode(int mode, bool remember);   // remember: save it as the mode Rill opens in
    QNetworkAccessManager* networkManager();
    std::unique_ptr<class BrowserFocus> m_browserFocus;   // after B on Hyprland, while the browser may still take the keyboard

    void flushImportEdits();
    QList<std::function<void()>> m_importEdits;
    QHash<qint64, bool> m_pendingScroll;
    void forgetMinifluxKey(const rill::AccountRecord& account);
    std::shared_ptr<rill::Keyring> m_minifluxKeys = rill::MinifluxKeyring::platform();
    int m_readerHeadStartMs = 4000;
    int m_readerQueueLimitMs = 10000;
    QHash<qint64, qint64> m_fullTextOfflineUntil;   // account -> when to ask its server for full text again
    quint64 m_freshRssSession = 0;
    quint64 m_minifluxSession = 0;
    qint64 m_rotatingMiniflux = 0;
    rill::Store& m_store;
    rill::SyncEngine& m_engine;
    Settings& m_settings;
    rill::ThemeProvider& m_theme;
    rill::ReaderExtractor* m_extractor;
    rill::OfflineImageCache* m_offline = nullptr;
    Updater* m_updater = nullptr;
    void askToNotify(const rill::FilterRule& rule);
    std::unique_ptr<Announcements> m_announcements;
    WhatsNew m_whatsNew;
    QStringList m_renderedCopies;
    QString readerText(const rill::ArticleRecord& article) const;     // what Reader View shows, if it has it
    QNetworkAccessManager* m_nam = nullptr;
    quint64 m_addGeneration = 0, m_editGeneration = 0;
    rill::FeedDiscovery m_discovery, m_editDiscovery, m_opmlDiscovery;
    rill::SidebarModel m_sidebar;
    rill::ArticleListModel m_articles;
    QSet<qint64> m_seenArticles;
    bool m_savingLink = false;
    rill::AccountsModel m_accounts;
    ReadLaterController m_readLater{m_store, *this};
    bool m_showWelcome = false;
    void updateWelcome();
    void updateCanMarkAllRead();
    void updateFirstSync();
    rill::ViewSelector m_view;
    QHash<qint64, qint64> m_confirmReadIds;
    bool m_confirmIncludesHidden = false;
    bool m_confirmExpired = false;          // Today moved to a new day while a confirmation was open
    // Shared with preview workers, so a superseded request skips its scan.
    std::shared_ptr<std::atomic<quint64>> m_previewGeneration = std::make_shared<std::atomic<quint64>>(0);
    rill::MarkAllReadResult m_lastMarkRead;
    QHash<qint64, qint64> m_readStreams; // account -> queued stream action id
    qint64 m_accountFilter = 0;
    int m_pendingCount = 0;
    qint64 m_refreshingAccount = 0;
    QHash<qint64, int> m_requestedRefreshes;
    qint64 m_pendingAtJobStart = 0;               // largest pending ID when the current account job began
    QHash<qint64, QSet<qint64>> m_survivors;        // account -> pending ids its last finished job left behind
    QString m_status;
    bool m_statusError = false;
    bool m_awaitingFirstSync = false;
    QHash<qint64, bool> m_readerPending;  // true if explicitly requested with T
    QSet<qint64> m_offlineAccounts;                 // accounts whose last sync failed with a "network:" error
    int m_appliedInterval = -1;
    std::function<QDateTime()> m_clock = [] { return QDateTime::currentDateTime(); };
    rill::DayInterval m_today;
    QTimer m_dayTimer;
    QTimer m_markableTimer;
    bool m_canMarkAllRead = false;
    int m_dayCheckMs = 60 * 1000;
    std::optional<QString> m_appliedFont;
};
