#pragma once
#include <QObject>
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

signals:
    void feedsChanged();
    void articlesChanged();
    void feedStateChanged(qint64 feedId);
    void accountsChanged();

private:
    bool migrate(QString* error);
    QString viewWhere(const ViewSelector& view, QVariantList& binds) const;

    QSqlDatabase m_db;
    QString m_connectionName;
};

}
