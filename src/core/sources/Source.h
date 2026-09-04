#pragma once
#include <QHash>
#include <QObject>
#include <QSet>
#include <functional>
#include <optional>
#include "Types.h"

namespace rill {

template <class T>
struct Result {
    bool ok = false;
    T value{};
    QString error;
    static Result success(T v) { Result r; r.ok = true; r.value = std::move(v); return r; }
    static Result failure(QString e) { Result r; r.error = std::move(e); return r; }
};

struct Unit {};

template <class T>
using Callback = std::function<void(Result<T>)>;

struct SubscriptionSnapshot {
    QList<FolderRecord> folders;
    QList<FeedRecord> feeds;
    QHash<QString, QString> feedFolderRemoteIds;   // feed remoteId -> folder remoteId
    bool authoritative = false;   // true: reconcile local subscriptions to this snapshot (FreshRSS)
};

struct FeedFetchResult {
    qint64 feedId = 0;
    bool notModified = false;
    QString etag, lastModified, error;
    ParsedFeed feed;
};

struct SyncCursor {
    qint64 lastSyncAt = 0;
};

struct ItemBatch {
    QList<FeedFetchResult> results;          // local feeds
    QList<ArticleRecord> remoteArticles;     // FreshRSS items (feedId resolved by the source)
};

struct StateSnapshot {
    bool available = false;
    QSet<QString> unreadRemoteIds, starredRemoteIds;
};

class Source : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual void fetchSubscriptions(const QList<FeedRecord>& current, Callback<SubscriptionSnapshot> done) = 0;
    virtual void fetchItems(const QList<FeedRecord>& feeds, const SyncCursor& cursor, Callback<ItemBatch> done) = 0;
    virtual void fetchStateIds(Callback<StateSnapshot> done) = 0;
    virtual void pushAction(const PendingAction& action, const std::optional<ArticleRecord>& article, Callback<Unit> done) = 0;
    virtual bool supportsMarkAllRead() const = 0;

signals:
    void feedFetched(qint64 feedId, int done, int total);
};

}
