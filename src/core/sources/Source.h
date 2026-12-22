#pragma once
#include <QHash>
#include <QObject>
#include <QSet>
#include <functional>
#include <memory>
#include <optional>
#include "Types.h"

namespace rill {

template <class T>
struct Result {
    bool ok = false;
    T value{};
    QString error;
    QString notice;   // a success the user should hear more about, such as a part the server did not apply
    static Result success(T v, QString notice = {}) {
        Result r; r.ok = true; r.value = std::move(v); r.notice = std::move(notice); return r;
    }
    static Result failure(QString e) { Result r; r.error = std::move(e); return r; }
};

struct Unit {};

template <class T>
using Callback = std::function<void(Result<T>)>;

class SubscriptionBatch;

struct SubscriptionChange {
    enum class Kind { Subscribe, RenameFeed, MoveFeed, Unsubscribe, CreateFolder, RenameFolder, RemoveFolder };
    explicit SubscriptionChange(Kind operation) : kind(operation) {}
    Kind kind;
    qint64 accountId = 0, feedId = 0, folderId = 0; // local selection, 0 folder means unfiled
    QString title, url, category;
    QByteArray resolvedUrlHash; // validated destination of url after redirects, if known
    QList<QByteArray> redirectHashes; // each address on the way there. A server may keep any of them.
    std::shared_ptr<SubscriptionBatch> batch; // set when a Subscribe is one of many in a run
    QString feedRemoteId, folderRemoteId; // resolved by SyncEngine for the selected account
    // Checked before a write is sent. Once sent, the change is always confirmed.
    std::function<bool()> cancelled;
};

struct SourceCapabilities {
    bool syncRead = false;
    bool syncStar = false;
    bool markAllRead = false;
    // Only providers guaranteeing uniqueness across the whole server account
    // may use bare article IDs for state snapshots and batched edits.
    bool accountWideArticleIds = false;
    QSet<SubscriptionChange::Kind> subscriptionChanges{};
    // The server deletes a folder's feeds and their articles along with it, so
    // RemoveFolder applies only to an empty folder.
    bool folderRemovalDeletesFeeds = false;
    // fetchFullText asks the server to extract the article's web page.
    bool fullText = false;

    bool operator==(const SourceCapabilities&) const = default;
    bool supportsAction(const QString& action) const {
        if (action == "read" || action == "unread") return syncRead;
        if (action == "star" || action == "unstar") return syncStar;
        return action == "mark_all_read" && syncRead && markAllRead;
    }
};

struct SubscriptionSnapshot {
    QList<FolderRecord> folders;
    QList<FeedRecord> feeds;
    QHash<QString, QString> feedFolderRemoteIds;   // feed remoteId -> folder remoteId
    bool atomicImport = false;    // defer reconciliation until all items and account-wide state arrive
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
    QList<QByteArray> redirectHashes;  // Addresses discovery was redirected to, in order.
    QByteArray legacyRootHash;  // Transient alternate digest of the same destination.
    bool resetValidators = false;  // Retry unconditionally after an unsolicited 304.
};

struct SyncCursor {
    qint64 lastSyncAt = 0;
    qint64 startedAt = 0;
    bool refreshContent = false;
};

struct ItemBatch {
    // Large atomic providers can replay private staging data one row at a time.
    using Visitor = std::function<bool(ArticleRecord)>;
    std::function<bool(const Visitor&)> replay;
    std::optional<qint64> checkpoint;  // provider clock when available
    QList<FeedFetchResult> results;          // local feeds
    QList<ArticleRecord> remoteArticles;     // account-scoped items, resolved by feedRemoteId or owned feedId
};

struct StateSnapshot : RemoteStateIds {
    bool available = false;
    // Feed-local providers supply a complete set per remote feed (including
    // empty sets). An engaged empty map omits all feeds. Only an absent map
    // selects the account-wide IDs used by FreshRSS.
    std::optional<QHash<QString, RemoteStateIds>> byFeed;
};

// Ownership: a Source is created by SyncEngine's factory, parented to the SyncEngine, and lives
// only for the duration of one account's sync job or one full-text request; SyncEngine calls deleteLater() on it once its
// full callback chain (drain -> fetchSubscriptions -> fetchItems) has completed. Implementations
// must bind every asynchronous completion (network replies, timers, etc.) with `this` as the
// QObject context, so that if the Source is destroyed early no queued callback can outlive it.
// Callers must not assume completion is asynchronous: a callback may be invoked synchronously,
// from within the call that started the operation, or asynchronously, from a later event-loop turn.
// Failure text is classified by prefix: "auth: …" means the credentials were rejected; "network: …"
// is transient (no HTTP response, timeout, abort, HTTP 5xx or 429, an unfollowed 3xx); "keyring: …"
// means the stored credentials could not be read. None of them counts against a queued action's
// poison cap, and each ends the account's run, as does any failure after isCurrent() turns false.
// "bad response: …" may follow an applied write. Anything else is permanent.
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
    // The same for unread edits, such as the corrections an undo queues.
    virtual int unreadBatchSize() const { return 1; }
    virtual void pushUnreadBatch(const QStringList&, Callback<Unit> done) {
        done(Result<Unit>::failure("Unread batches unsupported"));
    }
    // A superseded job must not publish an import or overwrite a newer sync result.
    virtual bool isCurrent() const { return true; }
    virtual SourceCapabilities capabilities() const { return {}; }
    virtual void applySubscriptionChange(const SubscriptionChange&, Callback<Unit> done) {
        done(Result<Unit>::failure("Subscription change unsupported"));
    }
    // Article HTML extracted by the server from the article's page. It must not
    // change server state. A failure lets Rill fall back to its own extractor; its
    // value may hold an unverified server copy to show only if that fails too.
    virtual void fetchFullText(const ArticleRecord&, Callback<QString> done) {
        done(Result<QString>::failure("Full text unsupported"));
    }

    const std::optional<SubscriptionSnapshot>& confirmedSubscriptions() const { return m_confirmedSubscriptions; }

protected:
    std::optional<SubscriptionSnapshot> m_confirmedSubscriptions;

signals:
    void feedFetched(qint64 feedId, int done, int total);
};

}
