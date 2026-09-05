#pragma once
#include <QObject>
#include <QSet>
#include <QSqlDatabase>
#include <QHash>
#include "Types.h"

namespace rill {

struct UnreadCounts {
    QHash<qint64, int> perFeed;
    QHash<qint64, int> perFolder;
    QHash<qint64, int> perAccount;
    int total = 0;
    int starred = 0;      // number of starred articles (read or not)
    int readLater = 0;    // unread in the readlater account
};

struct UpsertResult { int inserted = 0; int updated = 0; };
struct RemoteStateResult { int readChanged = 0; int starChanged = 0; };

class Store : public QObject {
    Q_OBJECT
public:
    explicit Store(QObject* parent = nullptr);
    ~Store() override;

    bool open(const QString& path, QString* error = nullptr);
    bool isOpen() const;
    int schemaVersion() const;

    // accounts
    qint64 addAccount(const AccountRecord& a);
    QList<AccountRecord> accounts() const;
    std::optional<AccountRecord> account(qint64 id) const;
    std::optional<AccountRecord> accountByKind(const QString& kind) const;
    void updateAccount(const AccountRecord& a);
    void removeAccount(qint64 id);
    void setAccountSyncResult(qint64 id, qint64 lastSyncAt, const QString& error);
    void setAccountAuthToken(qint64 id, const QString& token);
    void setAccountMarkReadOnScroll(qint64 id, bool on);

    // folders
    qint64 upsertFolder(const FolderRecord& f);
    QList<FolderRecord> folders(qint64 accountId) const;
    void removeFolder(qint64 id);

    // feeds
    qint64 upsertFeed(const FeedRecord& f);
    QList<FeedRecord> feeds(std::optional<qint64> accountId = std::nullopt) const;
    std::optional<FeedRecord> feed(qint64 id) const;
    void updateFeed(const FeedRecord& f);
    void updateFeedState(const FeedRecord& f);
    void removeFeed(qint64 id);

    // articles (Task 6)
    UpsertResult upsertArticles(qint64 feedId, const QList<ParsedItem>& items, qint64 fetchedAt);
    qint64 insertRemoteArticle(const ArticleRecord& a);      // FreshRSS/read-later rows; upsert on (feed_id, guid)
    QList<ArticleRecord> articles(const ViewSelector& view, int limit = 500, int offset = 0) const;
    std::optional<ArticleRecord> article(qint64 id) const;
    std::optional<ArticleRecord> articleByRemoteId(const QString& remoteId) const;
    void setRead(qint64 articleId, bool read);
    void setStarred(qint64 articleId, bool starred);
    void setReaderHtml(qint64 articleId, const QString& html);
    int markAllRead(const ViewSelector& view, qint64 cutoffPublishedAt);
    QSet<QString> remoteIdsForAccount(qint64 accountId) const;
    RemoteStateResult applyRemoteState(qint64 accountId, const QSet<QString>& unreadRemoteIds, const QSet<QString>& starredRemoteIds);
    int unreadCount(const ViewSelector& view) const;
    QList<qint64> unreadAccountIds(const ViewSelector& view) const;      // distinct accounts with an unread article in view
    QList<ArticleRecord> search(const ViewSelector& view, const QString& query, int limit = 200) const;
    UnreadCounts unreadCounts() const;
    int prune(int retentionDays, qint64 now);

    // pending actions (Task 6)
    qint64 enqueueAction(const PendingAction& a);
    QList<PendingAction> pendingActions(qint64 accountId) const;
    QList<PendingAction> pendingActionsFor(qint64 accountId, qint64 articleId) const;
    int pendingActionCount() const;
    void removeAction(qint64 id);
    void bumpActionAttempts(qint64 id);

    // Wraps a run of writes in one transaction and coalesces articlesChanged/feedStateChanged/
    // feedsChanged into a single emission each when the outermost endBulk() runs. Calls nest via
    // m_bulkDepth (only the outermost begin/endBulk pair touches the database transaction — Qt's
    // SQLite driver does not support nested transaction()/commit() calls), so a Store method that
    // runs its own transaction internally (e.g. upsertArticles) skips that when already inside a
    // bulk. Callers doing many writes in a loop (e.g. SyncEngine::applyBatch) should wrap the loop
    // in begin/endBulk so that models listening for these signals re-read once instead of once per
    // row.
    void beginBulk();
    void endBulk();

signals:
    void feedsChanged();
    void articlesChanged();
    void feedStateChanged(qint64 feedId);
    void accountsChanged();

private:
    bool migrate(QString* error);
    QString viewWhere(const ViewSelector& view, QVariantList& binds) const;
    void signalFeedsChanged();
    void signalArticlesChanged();
    void signalFeedStateChanged(qint64 feedId);

    QSqlDatabase m_db;
    QString m_connectionName;
    int m_bulkDepth = 0;
    bool m_pendingFeedsChanged = false;
    bool m_pendingArticlesChanged = false;
    QSet<qint64> m_pendingFeedStateChanged;
};

}
