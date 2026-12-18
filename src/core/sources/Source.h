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
    QString requestedUrl;   // initial subscription URL, before redirects
    qint64 addressRevision = 0;
    QByteArray resolvedUrlHash;
    QByteArray legacyRootHash;  // Transient alternate digest of the same destination.
    bool resetValidators = false;  // Retry unconditionally after an unsolicited 304.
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

// Ownership: a Source is created by SyncEngine's factory, parented to the SyncEngine, and lives
// only for the duration of one account's sync job; SyncEngine calls deleteLater() on it once its
// full callback chain (drain -> fetchSubscriptions -> fetchItems) has completed. Implementations
// must bind every asynchronous completion (network replies, timers, etc.) with `this` as the
// QObject context, so that if the Source is destroyed early no queued callback can outlive it.
// Callers must not assume completion is asynchronous: a callback may be invoked synchronously,
// from within the call that started the operation, or asynchronously, from a later event-loop turn.
// Failure text is classified by prefix: "auth: …" means the credentials were rejected; "network: …"
// is transient (no HTTP response, timeout, abort, HTTP 5xx or 429, an unfollowed 3xx). Neither
// counts against a queued action's poison cap, and both end the account's run. Anything else is
// permanent.
class Source : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual void fetchSubscriptions(const QList<FeedRecord>& current, Callback<SubscriptionSnapshot> done) = 0;
    virtual void fetchItems(const QList<FeedRecord>& feeds, const SyncCursor& cursor, Callback<ItemBatch> done) = 0;
    virtual void fetchStateIds(Callback<StateSnapshot> done) = 0;
    virtual void pushAction(const PendingAction& action, const std::optional<ArticleRecord>& article, Callback<Unit> done) = 0;
    // Sources that accept multiple explicit read IDs can opt in. Never widen
    // these edits to a whole stream, which could include newer arrivals.
    virtual int readBatchSize() const { return 1; }
    virtual void pushReadBatch(const QStringList&, Callback<Unit> done) {
        done(Result<Unit>::failure("Read batches unsupported"));
    }
    virtual bool supportsMarkAllRead() const = 0;

signals:
    void feedFetched(qint64 feedId, int done, int total);
};

}
