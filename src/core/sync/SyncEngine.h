#pragma once
#include <QObject>
#include <QTimer>
#include <functional>
#include <memory>
#include "store/Store.h"
#include "sources/Source.h"
#include "sync/ActionQueue.h"

namespace rill {

class SyncEngine : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool syncing READ isSyncing NOTIFY syncingChanged)
public:
    using SourceFactory = std::function<Source*(const AccountRecord&, QObject* parent)>;

    explicit SyncEngine(Store& store, QObject* parent = nullptr);

    struct Provider { SourceCapabilities capabilities; SourceFactory create; };
    void setProviders(const QHash<QString, Provider>& providers);
    void setSourceFactory(SourceFactory f) { m_factory = std::move(f); m_capabilities.clear(); }
    SourceCapabilities capabilities(const AccountRecord& account) const;
    // Whether a refresh can fetch anything for the account: some provider handles its kind.
    bool refreshes(const AccountRecord& account) const;
    void applySubscriptionChange(SubscriptionChange change, Callback<Unit> done);
    // Fetches a remote account's subscriptions after a batch of changes and stores them, unless edits still
    // wait for the server. The next refresh stores them in that case.
    void listSubscriptions(qint64 accountId, Callback<SubscriptionSnapshot> done);
    // Server-side extraction for a remote article. It runs beside sync jobs, not in their queue,
    // two at a time. `started` runs when the request leaves that queue; returning false
    // withdraws it, and `done` then fails as if the server were unreachable.
    void fetchFullText(qint64 articleId, Callback<QString> done, std::function<bool()> started = {});
    // Reports how this one job ended: its error, empty on success, or nullopt if the account has no source.
    using JobDone = std::function<void(const std::optional<QString>& error)>;
    void refreshAccount(qint64 accountId, JobDone done = {});
    void setIntervalMinutes(int minutes);
    int intervalMinutes() const { return m_intervalMinutes; }
    void setRetentionDays(int days) { m_retentionDays = std::max(0, days); }
    int retentionDays() const { return m_retentionDays; }
    void setClock(std::function<qint64()> now) { m_now = std::move(now); }
    bool isSyncing() const { return m_syncing; }
    ActionQueue& queue() { return m_queue; }
    // Says articlesMatched(). For a day, no cleaning takes these articles, so that they can be opened from there.
    void announce(const QList<RuleNotice>& notices);
    qint64 backoffSeconds(int failCount) const;

public slots:
    void refreshAll(bool force = false);
    void refreshFeed(qint64 feedId, JobDone done = {});
    // Fetches some of an account's feeds; a feed removed meanwhile is skipped. Remote accounts fetch their whole
    // stream either way. A request without done joins the account's queued feed job, so each feed is fetched
    // once, as long as no other job for that account was queued after it: joining never runs a request ahead of
    // work queued before it. A request with done gets a job of its own, whose end only it reports.
    void refreshFeeds(qint64 accountId, const QSet<qint64>& feedIds, JobDone done = {});

signals:
    void syncingChanged();
    void progress(qint64 accountId, int done, int total);
    void refreshStarted(qint64 accountId);  // excludes subscription edits
    void accountStarted(qint64 accountId);
    void accountFinished(qint64 accountId, const QString& error);
    // Emitted when the drain discards actions that hit the poison cap, so the UI can tell the user (spec §17).
    void actionsDropped(qint64 accountId, int count);
    // After a run that asked servers or websites, before finished(): whether any of them answered, if only with a refusal.
    void connectionChecked(bool online);
    // What rules with Notify matched: after each round of the queued accounts, before finished(), in all of them,
    // and when announce() is called.
    void articlesMatched(const QList<rill::RuleNotice>& notices);
    void finished();

private:
    struct Job { qint64 accountId = 0; std::optional<QSet<qint64>> onlyFeedIds; bool force = false; JobDone done; };

    void queueAccounts(bool force);
    // A job for the account was queued: a request after it must not join a feed job queued before it.
    void queuedAfter(qint64 accountId) { m_waitingFeedJobs.remove(accountId); }
    void runNext();
    bool resolveTargets(SubscriptionChange& change) const;
    void runChange(const SubscriptionChange& change, Callback<Unit> done);
    Result<Unit> commitChange(const AccountRecord& account, const SubscriptionChange& change,
                              const SubscriptionSnapshot& snapshot, bool accountWideIds);
    QString pendingConflict(qint64 accountId, const SubscriptionChange& change) const;
    void runAccount(const Job& job);
    void fetchImport(Source* source, const AccountRecord& account, const SubscriptionSnapshot& subs, SyncCursor cursor);
    void finishAccount(Source* source, AccountRecord account, const QString& error, qint64 syncedAt = 0);
    bool reconcile(const AccountRecord& account, const SubscriptionSnapshot& snap, bool accountWideIds, QString& error);
    // `notify`: what to announce once the caller's transaction is committed.
    bool runArrivalRules(const AccountRecord& account, const StateSnapshot& state, QList<RuleNotice>& notify);
    bool applyBatch(const AccountRecord& account, const ItemBatch& batch, bool accountWideIds);
    void setSyncing(bool on);
    void maybePrune();
    void pumpFullText();

    Store& m_store;
    ActionQueue m_queue;
    SourceFactory m_factory;
    QHash<QString, SourceCapabilities> m_capabilities;
    QTimer m_timer{this};
    int m_intervalMinutes = 15;
    int m_retentionDays = 30;
    QHash<qint64, qint64> m_lastPruneAt;
    bool m_syncing = false;
    QList<RuleNotice> m_matched;                        // for articlesMatched()
    QHash<qint64, qint64> m_announced;                  // article to when, within a day
    bool m_asked = false, m_answered = false;           // servers and websites, in this run
    bool m_followUp = false, m_followUpForce = false;   // refreshAll() arrived mid-run: go again once it ends
    QSet<qint64> m_pruneAccounts;
    QList<std::function<void()>> m_jobs;
    struct FullTextRequest { qint64 articleId = 0; Callback<QString> done; std::function<bool()> started; };
    QList<FullTextRequest> m_fullText;
    int m_fullTextRunning = 0;
    std::function<qint64()> m_now;
    JobDone m_jobDone;   // the running account job's, if it asked for one
    QHash<qint64, std::shared_ptr<Job>> m_waitingFeedJobs;   // account -> a queued feed job later requests may join
};

}
