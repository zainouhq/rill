#include "SyncEngine.h"
#include "Log.h"
#include "Url.h"
#include <QDateTime>
#include <QRegularExpression>
#include <algorithm>
#include <chrono>
#include <limits>

namespace rill {
namespace {
const QString kDiscardedImport = QStringLiteral("Library changed during import. Refresh again.");
}

SyncEngine::SyncEngine(Store& store, QObject* parent)
    : QObject(parent), m_store(store), m_queue(store) {
    m_now = [] { return QDateTime::currentSecsSinceEpoch(); };
    connect(&m_timer, &QTimer::timeout, this, [this] { refreshAll(false); });
}

void SyncEngine::setProviders(const QHash<QString, Provider>& providers) {
    setSourceFactory([providers](const AccountRecord& account, QObject* parent) -> Source* {
        const auto provider = providers.constFind(account.kind);
        if (provider == providers.cend() || !provider->create) return nullptr;
        auto* source = provider->create(account, parent);
        Q_ASSERT(!source || source->capabilities() == provider->capabilities);
        return source;
    });
    // Avoid constructing a source and loading all subscriptions for each article click.
    for (auto it = providers.cbegin(); it != providers.cend(); ++it)
        m_capabilities.insert(it.key(), it->capabilities);
}

SourceCapabilities SyncEngine::capabilities(const AccountRecord& account) const {
    if (!m_capabilities.isEmpty()) return m_capabilities.value(account.kind);
    std::unique_ptr<Source> source(m_factory ? m_factory(account, nullptr) : nullptr);
    return source ? source->capabilities() : SourceCapabilities{};
}

bool SyncEngine::refreshes(const AccountRecord& account) const {
    if (!m_capabilities.isEmpty()) return m_capabilities.contains(account.kind);
    std::unique_ptr<Source> source(m_factory ? m_factory(account, nullptr) : nullptr);
    return source != nullptr;
}

void SyncEngine::setIntervalMinutes(int minutes) {
    minutes = std::max(0, minutes);
    // AppController re-applies every setting on any settings change; restarting the timer each time
    // would keep pushing the next tick out and starve auto-refresh.
    if (minutes == m_intervalMinutes && m_timer.isActive() == (minutes > 0)) return;
    m_intervalMinutes = minutes;
    if (minutes == 0) { m_timer.stop(); return; }
    // QTimer counts int milliseconds: compute wide and clamp (~24.8 days) rather than overflow past 35,791 minutes.
    m_timer.start(std::chrono::milliseconds(std::min<qint64>(qint64(minutes) * 60'000, std::numeric_limits<int>::max())));
}

qint64 SyncEngine::backoffSeconds(int failCount) const {
    const qint64 base = qint64(m_intervalMinutes > 0 ? m_intervalMinutes : 15) * 60;
    const int shift = std::min(failCount, 10);
    return std::min<qint64>(86400, base * (qint64(1) << shift));
}

void SyncEngine::setSyncing(bool on) {
    if (m_syncing == on) return;
    m_syncing = on;
    emit syncingChanged();
}

void SyncEngine::refreshAll(bool force) {
    if (m_syncing) {
        // Ctrl+R, a timer tick, a re-login or an import arriving mid-run: run again once this run
        // ends instead of dropping the request; forced if any of the coalesced requests was.
        m_followUp = true;
        m_followUpForce = m_followUpForce || force;
        return;
    }
    queueAccounts(force);
    setSyncing(true);
    runNext();                                          // no accounts: still emits finished
}

void SyncEngine::queueAccounts(bool force) {
    for (const auto& acc : m_store.accounts()) {
        // Signed-out accounts stay quiet until re-login (or a forced refresh) clears the error:
        // otherwise every cycle re-derives the same auth failure and burns a toast for nothing.
        if (!force && acc.lastError.startsWith("auth:")) {
            if (acc.kind == "miniflux") m_pruneAccounts.remove(acc.id);
            continue;
        }
        m_jobs.append([this, id = acc.id, force] { runAccount({id, std::nullopt, force, {}}); });
        queuedAfter(acc.id);
    }
}

void SyncEngine::refreshFeed(qint64 feedId, JobDone done) {
    const auto feed = m_store.feed(feedId);
    if (!feed) {
        if (done) done(std::nullopt);
        return;
    }
    refreshFeeds(feed->accountId, {feedId}, std::move(done));
}

void SyncEngine::refreshFeeds(qint64 accountId, const QSet<qint64>& feedIds, JobDone done) {
    if (feedIds.isEmpty()) {
        if (done) done(QString());
        return;
    }
    if (!done) {
        if (const auto waiting = m_waitingFeedJobs.value(accountId)) {
            waiting->onlyFeedIds->unite(feedIds);
            return;
        }
    }
    // A caller waiting for its answer (the command line) must not wait for feeds others asked for, nor take
    // their outcome: its job is its own, and nothing joins it.
    const bool joinable = !done;
    auto job = std::make_shared<Job>(Job{accountId, feedIds, true, std::move(done)});
    queuedAfter(accountId);
    if (joinable) m_waitingFeedJobs.insert(accountId, job);
    m_jobs.append([this, job] {
        // From here on the job's feeds are fixed: a later request waits for a job of its own.
        if (m_waitingFeedJobs.value(job->accountId) == job) m_waitingFeedJobs.remove(job->accountId);
        runAccount(*job);
    });
    if (!m_syncing) { setSyncing(true); runNext(); }
}

void SyncEngine::refreshAccount(qint64 accountId, JobDone done) {
    m_jobs.append([this, accountId, done = std::move(done)] { runAccount({accountId, std::nullopt, true, done}); });
    queuedAfter(accountId);
    if (!m_syncing) { setSyncing(true); runNext(); }
}

bool SyncEngine::resolveTargets(SubscriptionChange& change) const {
    using Kind = SubscriptionChange::Kind;
    const auto kind = change.kind;
    const bool feedRequired = kind == Kind::RenameFeed || kind == Kind::MoveFeed || kind == Kind::Unsubscribe;
    const bool folderRequired = kind == Kind::RenameFolder || kind == Kind::RemoveFolder;
    if (feedRequired != (change.feedId != 0)) return false;
    if (folderRequired && !change.folderId) return false;
    if (change.folderId && !folderRequired && kind != Kind::Subscribe && kind != Kind::MoveFeed) return false;

    // Bind the selection before waiting in the queue. A listing may reuse the same
    // local row for a different remote stream while the edit waits.
    const auto bind = [&](const auto& row, QString& remoteId) {
        if (!row || row->accountId != change.accountId || row->remoteId.isEmpty()) return false;
        if (remoteId.isEmpty()) remoteId = row->remoteId;
        return remoteId == row->remoteId;
    };
    if (change.feedId && !bind(m_store.feed(change.feedId), change.feedRemoteId)) return false;
    if (change.folderId && !bind(m_store.folder(change.folderId), change.folderRemoteId)) return false;
    return (change.feedId || change.feedRemoteId.isEmpty()) && (change.folderId || change.folderRemoteId.isEmpty());
}

void SyncEngine::applySubscriptionChange(SubscriptionChange change, Callback<Unit> done) {
    const auto account = m_store.account(change.accountId);
    if (!account || account->kind == "local" || account->kind == "readlater" || !resolveTargets(change)) {
        done(Result<Unit>::failure("Invalid subscription target"));
        return;
    }
    m_jobs.append([this, change, done = std::move(done)] { runChange(change, done); });
    queuedAfter(change.accountId);
    if (!m_syncing) { setSyncing(true); runNext(); }
}

void SyncEngine::listSubscriptions(qint64 accountId, Callback<SubscriptionSnapshot> done) {
    m_jobs.append([this, accountId, done = std::move(done)] {
        using Response = Result<SubscriptionSnapshot>;
        const auto account = m_store.account(accountId);
        auto* source = account && m_factory ? m_factory(*account, this) : nullptr;
        if (!source) {
            done(Response::failure("Account no longer exists"));
            runNext();
            return;
        }
        source->fetchSubscriptions(m_store.feeds(accountId), [this, source, account = *account, done](Response listed) {
            if (!m_store.account(account.id)) listed = Response::failure("Account no longer exists");
            // A listing that cannot be stored yet is left to the refresh after it.
            if (listed.ok && m_store.pendingActions(account.id).isEmpty())
                commitChange(account, SubscriptionChange{SubscriptionChange::Kind::Subscribe}, listed.value,
                             source->capabilities().accountWideArticleIds);
            done(listed);
            if (listed.error.startsWith("auth:")) { finishAccount(source, account, listed.error); return; }
            source->deleteLater();
            runNext();
        });
    });
    queuedAfter(accountId);
    if (!m_syncing) { setSyncing(true); runNext(); }
}

void SyncEngine::fetchFullText(qint64 articleId, Callback<QString> done, std::function<bool()> started) {
    m_fullText.append({articleId, std::move(done), std::move(started)});
    pumpFullText();
}

void SyncEngine::pumpFullText() {
    // Like local extraction: two at a time and newest first, so holding J in an
    // always-Reader feed favours the article on screen over ones already passed.
    while (m_fullTextRunning < 2 && !m_fullText.isEmpty()) {
        auto request = m_fullText.takeLast();
        const auto article = m_store.article(request.articleId);
        const auto feed = article ? m_store.feed(article->feedId) : std::nullopt;
        const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
        auto* source = account && !article->remoteId.isEmpty() && capabilities(*account).fullText && m_factory
            ? m_factory(*account, this) : nullptr;
        if (!source) {
            request.done(Result<QString>::failure("Full text unavailable"));
            continue;
        }
        if (request.started && !request.started()) {
            source->deleteLater();
            request.done(Result<QString>::failure("network: Server unreachable"));
            continue;
        }
        ++m_fullTextRunning;
        source->fetchFullText(*article, [this, source, done = std::move(request.done)](Result<QString> result) {
            source->deleteLater();
            --m_fullTextRunning;
            done(std::move(result));
            pumpFullText();
        });
    }
}

void SyncEngine::runChange(const SubscriptionChange& change, Callback<Unit> done) {
    const auto account = m_store.account(change.accountId);
    auto request = change;
    const bool enabled = account && (m_capabilities.isEmpty()
        || m_capabilities.value(account->kind).subscriptionChanges.contains(change.kind));
    auto* source = enabled && m_factory && resolveTargets(request) ? m_factory(*account, this) : nullptr;
    const auto fail = [this, source, &done](const QString& error) {
        if (source) source->deleteLater();
        done(Result<Unit>::failure(error));
        runNext();
    };
    if (!source || !source->capabilities().subscriptionChanges.contains(change.kind)) {
        fail("Subscription change unavailable");
        return;
    }
    if (change.cancelled && change.cancelled()) {
        fail("Subscription change cancelled");
        return;
    }
    // The account can be removed, or a conflicting edit queued, while a listing is in flight.
    // Never write in either case.
    request.cancelled = [this, id = account->id, change] {
        return (change.cancelled && change.cancelled()) || !m_store.account(id) || !pendingConflict(id, change).isEmpty();
    };
    // Queued edits name feeds and folders whose membership this change can alter.
    // Deliver them first, as a refresh would, so they apply to the articles the user saw.
    emit accountStarted(account->id);
    m_queue.drain(*source, account->id, [this, source, account = *account, request, done = std::move(done)](ActionQueue::DrainResult drained) mutable {
        if (drained.dropped > 0) emit actionsDropped(account.id, drained.dropped);
        if (!drained.stoppedOn.isEmpty()) {
            done(Result<Unit>::failure(drained.stoppedOn));
            if (drained.stoppedOn.startsWith("auth:")) { finishAccount(source, account, drained.stoppedOn); return; }
            source->deleteLater();
            runNext();
            return;
        }
        if (const auto error = pendingConflict(account.id, request); !error.isEmpty()) {
            source->deleteLater();
            done(Result<Unit>::failure(error));
            runNext();
            return;
        }
        source->applySubscriptionChange(request, [this, source, account, request, done = std::move(done)](Result<Unit> result) {
            if (!m_store.account(account.id)) result = Result<Unit>::failure("Account no longer exists");
            else if (!result.ok && result.error == "Subscription change cancelled")
                if (const auto conflict = pendingConflict(account.id, request); !conflict.isEmpty())
                    result = Result<Unit>::failure(conflict);
            if (result.ok && source->confirmedSubscriptions()) {
                auto notice = std::move(result.notice);
                result = commitChange(account, request, *source->confirmedSubscriptions(),
                                      source->capabilities().accountWideArticleIds);
                if (result.ok) result.notice = std::move(notice);
            }
            done(result);
            // Let an expired session reach the same sign-in recovery as a refresh.
            if (result.error.startsWith("auth:")) { finishAccount(source, account, result.error); return; }
            source->deleteLater();
            runNext();
        });
    });
}

Result<Unit> SyncEngine::commitChange(const AccountRecord& account, const SubscriptionChange& change,
                                      const SubscriptionSnapshot& snapshot, bool accountWideIds) {
    const auto removing = change.kind == SubscriptionChange::Kind::Unsubscribe ? change.feedId : 0;
    // Another connection may have synced since the listing was requested.
    // Reconcile only if the listing still covers every feed except the one removed.
    if (!m_store.beginBulk(/*reserveWriter=*/true)) return Result<Unit>::failure("Cannot save subscriptions. Refresh and retry.");
    QSet<QString> listed;
    for (const auto& feed : snapshot.feeds) listed.insert(feed.remoteId);
    QString error;
    for (const auto& feed : m_store.feeds(account.id))
        if (feed.id != removing && !feed.remoteId.isEmpty() && !listed.contains(feed.remoteId))
            error = QStringLiteral("Subscriptions changed during the edit. Refresh to reconcile.");
    // The server has the change by now. An edit queued meanwhile must not lose its
    // feed or folder locally before it is sent, so leave the snapshot to a refresh.
    if (error.isEmpty() && !pendingConflict(account.id, change).isEmpty())
        error = QStringLiteral("%1 saved the change. Refresh to update Rill after queued edits are sent.")
                    .arg(account.kind == "miniflux" ? QStringLiteral("Miniflux") : QStringLiteral("FreshRSS"));
    if (error.isEmpty() && change.kind == SubscriptionChange::Kind::RenameFolder) {
        // Carry the folder over to its new stream instead of replacing it.
        const auto dest = QStringLiteral("user/-/label/") + change.title.trimmed();
        for (const auto& folder : snapshot.folders) {
            if (folder.remoteId.compare(dest, Qt::CaseInsensitive) != 0 || folder.remoteId == change.folderRemoteId) continue;
            // A row left over from a category deleted elsewhere may still hold the new stream.
            for (const auto& stale : m_store.folders(account.id))
                if (stale.id != change.folderId && stale.remoteId == folder.remoteId && !m_store.removeFolder(stale.id))
                    error = QStringLiteral("Cannot save subscriptions. Refresh and retry.");
            if (error.isEmpty() && !m_store.setFolderRemoteId(change.folderId, folder.remoteId))
                error = QStringLiteral("Cannot save subscriptions. Refresh and retry.");
        }
    }
    if (error.isEmpty()) {
        error = QStringLiteral("Cannot save subscriptions. Refresh and retry.");
        if (reconcile(account, snapshot, accountWideIds, error)) error.clear();
    }
    if (!m_store.endBulk(error.isEmpty()) && error.isEmpty()) error = QStringLiteral("Cannot save subscriptions. Refresh and retry.");
    return error.isEmpty() ? Result<Unit>::success({}) : Result<Unit>::failure(error);
}

// Queued edits that this change would apply to other articles or delete with their feed or folder.
QString SyncEngine::pendingConflict(qint64 accountId, const SubscriptionChange& change) const {
    using Kind = SubscriptionChange::Kind;
    if (change.kind != Kind::Unsubscribe && change.kind != Kind::MoveFeed
        && change.kind != Kind::RenameFolder && change.kind != Kind::RemoveFolder) return {};
    if (change.kind == Kind::Unsubscribe && m_store.pendingFeedIds(accountId, true).contains(change.feedId))
        return QStringLiteral("Sync pending changes before unsubscribing.");
    for (const auto& action : m_store.pendingActions(accountId))
        if (action.action == "mark_all_read" && action.scope.startsWith("folder:"))
            return QStringLiteral("Sync pending folder changes first.");
    return {};
}

void SyncEngine::announce(const QList<RuleNotice>& notices) {
    for (const auto& notice : notices) m_announced.insert(notice.article, m_now());
    emit articlesMatched(notices);
}

void SyncEngine::runNext() {
    // Also when another round follows: on a slow connection one may always.
    if (const auto matched = m_jobs.isEmpty() ? std::exchange(m_matched, {}) : QList<RuleNotice>(); !matched.isEmpty())
        announce(matched);
    if (m_jobs.isEmpty() && m_followUp) {
        m_followUp = false;
        queueAccounts(std::exchange(m_followUpForce, false));   // syncing stays on: one run, as far as listeners can tell
    }
    if (m_jobs.isEmpty()) {
        setSyncing(false);
        maybePrune();
        const bool asked = std::exchange(m_asked, false), answered = std::exchange(m_answered, false);
        if (asked) emit connectionChecked(answered);
        emit finished();
        return;
    }
    auto run = m_jobs.takeFirst();
    run();
}

void SyncEngine::maybePrune() {
    const qint64 now = m_now();
    m_announced.removeIf([now](const auto& article) { return now - article.value() >= 86400; });
    const auto refreshed = std::exchange(m_pruneAccounts, {});
    if (m_retentionDays <= 0 || refreshed.isEmpty()) return;
    QList<qint64> due;
    for (auto id : refreshed) {
        if (m_lastPruneAt.contains(id) && now - m_lastPruneAt.value(id) < 86400) continue;
        m_lastPruneAt.insert(id, now);
        due << id;
    }
    if (due.isEmpty()) return;
    const int n = m_store.prune(m_retentionDays, now, due, m_announced.keys());
    if (n > 0) qCInfo(rillSync) << "pruned" << n << "article(s) older than" << m_retentionDays << "days";
}

void SyncEngine::runAccount(const Job& job) {
    const auto accountOpt = m_store.account(job.accountId);
    // Local flags are authoritative. For a remote account only the latest
    // successful state check can tell us which old articles are safe to prune.
    if (accountOpt && accountOpt->kind == "local") m_pruneAccounts.insert(job.accountId);
    else m_pruneAccounts.remove(job.accountId);
    Source* source = (accountOpt && m_factory) ? m_factory(*accountOpt, this) : nullptr;
    if (!source) {
        if (job.done) job.done(std::nullopt);
        runNext();
        return;
    }
    // Account jobs run one at a time, and each ends by reporting accountFinished. A callback still set here
    // belongs to a job that ended some other way: never let it take this job's outcome.
    if (const auto stale = std::exchange(m_jobDone, job.done)) stale(QStringLiteral("Refresh ended without a result"));
    const AccountRecord account = *accountOpt;
    if (account.kind != "local") m_asked = true;
    // Keep the last complete snapshot until the new server flags commit.
    if (account.kind == "miniflux") m_pruneAccounts.remove(account.id);
    const qint64 now = m_now();

    connect(source, &Source::feedFetched, this, [this, id = account.id](qint64, int done, int total) {
        emit progress(id, done, total);
    });

    emit refreshStarted(account.id);
    emit accountStarted(account.id);
    m_queue.drain(*source, account.id, [this, source, account, job, now](ActionQueue::DrainResult result) {
        if (result.dropped > 0) emit actionsDropped(account.id, result.dropped);
        if (!result.stoppedOn.isEmpty()) { finishAccount(source, account, result.stoppedOn); return; }
        if (!m_store.account(account.id)) { finishAccount(source, account, {}); return; }
        source->fetchSubscriptions(m_store.feeds(account.id), [this, source, account, job, now](Result<SubscriptionSnapshot> subs) {
            if (!subs.ok) { finishAccount(source, account, subs.error); return; }
            if (subs.value.atomicImport) {
                fetchImport(source, account, subs.value, {account.lastSyncAt, now, job.force});
                return;
            }
            QString error = QStringLiteral("Cannot save subscriptions");
            if (subs.value.authoritative && !reconcile(account, subs.value, source->capabilities().accountWideArticleIds, error)) {
                finishAccount(source, account, error);
                return;
            }

            if (!m_store.account(account.id)) { finishAccount(source, account, {}); return; }
            QList<FeedRecord> due;
            for (const auto& f : m_store.feeds(account.id)) {
                if (job.onlyFeedIds) { if (job.onlyFeedIds->contains(f.id)) due << f; continue; }
                if (job.force || f.nextRefreshAt <= now) due << f;
            }
            SyncCursor cursor; cursor.lastSyncAt = account.lastSyncAt;
            // The next incremental window (ot = lastSyncAt - 300) starts from here, not from when this
            // run finishes: items crawled while the fetch is under way must fall inside it.
            const qint64 fetchStartedAt = m_now();
            source->fetchItems(due, cursor, [this, source, account, fetchStartedAt](Result<ItemBatch> batch) {
                if (!batch.ok) { finishAccount(source, account, batch.error); return; }
                // A server answered. For local feeds the batch says so of each website.
                if (account.kind != "local") m_answered = true;
                for (const auto& r : std::as_const(batch.value.results)) { m_asked = true; m_answered |= r.error.isEmpty() || r.error.startsWith("HTTP "); }
                if (!applyBatch(account, batch.value, source->capabilities().accountWideArticleIds)) {
                    finishAccount(source, account, "Cannot save articles");
                    return;
                }
                if (!m_store.account(account.id)) { finishAccount(source, account, {}); return; }
                const auto version = m_store.dataVersion();
                source->fetchStateIds([this, source, account, fetchStartedAt, version](Result<StateSnapshot> state) {
                    if (!state.ok && state.error.startsWith("auth:")) {
                        finishAccount(source, account, state.error);
                        return;
                    }
                    QList<RuleNotice> notify;
                    // Without the flags, rules for new articles wait for a refresh that brings them.
                    if (!state.ok) qCWarning(rillSync) << "fetching read/starred state for" << account.name << "failed:" << state.error;
                    else if (state.value.available && m_store.account(account.id)) {
                        if (!state.value.byFeed && !source->capabilities().accountWideArticleIds) {
                            finishAccount(source, account, "Missing feed scope for article state");
                            return;
                        }
                        // Another controller can deliver an undo and clear its queue
                        // while these IDs are in flight. Validate under the writer lock.
                        if (!version || !m_store.beginBulk(/*reserveWriter=*/true)) {
                            finishAccount(source, account, "Cannot verify article state");
                            return;
                        }
                        if (m_store.dataVersion() != version) {
                            m_store.endBulk(false);
                            finishAccount(source, account, "Article state changed during refresh. Refresh again.");
                            return;
                        }
                        const auto r = m_store.applyRemoteState(account.id, state.value.unreadRemoteIds, state.value.starredRemoteIds, state.value.byFeed);
                        // Rules act last: applying these flags after them would undo what they changed.
                        if (!m_store.endBulk(r.ok && runArrivalRules(account, state.value, notify))) {
                            finishAccount(source, account, "Cannot save article state");
                            return;
                        }
                        qCInfo(rillSync) << "reconciled" << account.name << "read" << r.readChanged << "star" << r.starChanged;
                    }
                    else if (!runArrivalRules(account, state.value, notify)) {   // no flags to wait for, as with local feeds
                        finishAccount(source, account, "Cannot save article state");
                        return;
                    }
                    m_matched += notify;
                    if (state.ok) m_pruneAccounts.insert(account.id);
                    finishAccount(source, account, QString(), fetchStartedAt);
                });
            });
        });
    });
}

void SyncEngine::fetchImport(Source* source, const AccountRecord& account, const SubscriptionSnapshot& subs, SyncCursor cursor) {
    source->fetchItems(subs.feeds, cursor,
        [this, source, account, subs, startedAt = cursor.startedAt](Result<ItemBatch> items) {
        if (!items.ok) return finishAccount(source, account, items.error);
        m_answered = true;
        source->fetchStateIds([this, source, account, subs, startedAt, batch = std::move(items.value)](Result<StateSnapshot> state) {
            if (!state.ok) return finishAccount(source, account, state.error);
            if (!state.value.available || state.value.byFeed || !source->capabilities().accountWideArticleIds
                || !subs.authoritative)
                return finishAccount(source, account, "Cannot start account import");

            auto current = [this, source, &account] {
                const auto row = m_store.account(account.id);
                return row && row->lastSyncAt == account.lastSyncAt && source->isCurrent();
            };
            const auto notify = std::make_shared<QList<RuleNotice>>();
            auto write = [account, subs, startedAt, batch, notify, flags = std::move(state.value)](Store& db) {
                SyncEngine importer(db);
                importer.setClock([startedAt] { return startedAt; });
                QString error = QStringLiteral("Cannot save account import");
                const bool saved = importer.reconcile(account, subs, true, error)
                    && importer.applyBatch(account, batch, true)
                    && db.applyRemoteState(account.id, flags.unreadRemoteIds, flags.starredRemoteIds).ok
                    && importer.runArrivalRules(account, flags, *notify)
                    && db.setAccountSyncResult(account.id, batch.checkpoint.value_or(startedAt), {});
                return saved ? QString() : error;
            };
            m_store.publishImport(this, current, std::move(write), [this, source, account, notify](const QString& error) {
                if (!error.isEmpty()) return finishAccount(source, account, error);
                m_matched += *notify;
                m_pruneAccounts.insert(account.id);
                if (const auto done = std::exchange(m_jobDone, {})) done(QString());
                emit accountFinished(account.id, {});
                source->deleteLater();
                runNext();
            });
        });
    });
}

void SyncEngine::finishAccount(Source* source, AccountRecord account, const QString& error, qint64 syncedAt) {
    // A delayed failure must not park a newly authenticated account or
    // overwrite its checkpoint. Reserve the writer before testing freshness.
    QString report = error;
    // Which failures come from an answer of the server (see Source.h). The others may be this computer's own.
    static const QRegularExpression answer(QStringLiteral("^(auth:|http |network: http |bad response:)"));
    if (account.kind != "local" && (error.isEmpty() || answer.match(error).hasMatch())) m_answered = true;
    if (error.isEmpty()) {
        if (m_store.account(account.id) && !m_store.setAccountSyncResult(account.id, syncedAt, {}))
            report = QStringLiteral("Cannot save sync checkpoint");
    } else if (m_store.beginBulk(true)) {
        const auto current = m_store.account(account.id);
        if (!current) report.clear();
        else if (!source->isCurrent()) report = kDiscardedImport;
        else if (error.startsWith("auth:") && current->authToken != account.authToken) report.clear();
        else if (!m_store.setAccountSyncResult(account.id, std::nullopt, error))
            report = QStringLiteral("Cannot save sync error. Refresh again.");
        if (!m_store.endBulk()) report = QStringLiteral("Cannot save sync error. Refresh again.");
    } else {
        report = QStringLiteral("Cannot save sync error. Refresh again.");
    }
    if (!report.isEmpty()) qCWarning(rillSync) << "account" << account.name << "failed:" << report;
    if (const auto done = std::exchange(m_jobDone, {})) done(report);
    emit accountFinished(account.id, report);
    source->deleteLater();
    runNext();
}

bool SyncEngine::reconcile(const AccountRecord& account, const SubscriptionSnapshot& snap, bool accountWideIds, QString& error) {
    if (!m_store.account(account.id)) return true;   // account removed mid-sync: nothing to reconcile against
    if (!m_store.beginBulk()) return false;   // one transaction and one round of model resets per snapshot, not one per row
    QHash<QString, qint64> folderIds;
    for (auto folder : snap.folders) {
        folder.accountId = account.id;
        const auto id = m_store.upsertFolder(folder);
        if (!id) return m_store.endBulk(false);
        folderIds[folder.remoteId] = id;
    }
    // Reserve existing feed identities before upsertFeed can fall back to a
    // URL that is changing hands. A move can form a cycle (e.g. two URLs
    // swapping), so vacate conflicting URLs inside this transaction first.
    const auto current = m_store.feeds(account.id);
    QSet<QString> existingIds, incomingIds, occupied;
    QHash<QString, QString> destination;
    for (const auto& feed : current) {
        if (!feed.remoteId.isEmpty()) existingIds.insert(feed.remoteId);
        occupied.insert(feed.url);
    }
    for (const auto& feed : snap.feeds) {
        // An authoritative listing must identify each destination exactly once.
        if (feed.remoteId.isEmpty() || incomingIds.contains(feed.remoteId)
            || feed.url.isEmpty() || destination.contains(feed.url))
            return m_store.endBulk(false);
        incomingIds.insert(feed.remoteId);
        destination.insert(feed.url, feed.remoteId);
        occupied.insert(feed.url);
    }
    const auto pending = m_store.pendingFeedIds(account.id, !accountWideIds);
    for (auto feed : current) {
        const auto next = destination.constFind(feed.url);
        if (next == destination.cend() || *next == feed.remoteId) continue;
        if (!incomingIds.contains(feed.remoteId) && !existingIds.contains(*next)) {
            // A legacy row without an ID can acquire its first mapping by URL.
            if (feed.remoteId.isEmpty()) continue;
            if (pending.contains(feed.id)) {
                error = QStringLiteral("Waiting for pending edits before replacing a subscription");
                return m_store.endBulk(false);
            }
            // Only account-wide articles can follow a replacement stream.
            // Otherwise stage the outgoing row like a move, so the incoming
            // stream gets a new identity and cannot inherit article flags.
            if (accountWideIds) continue;
        }
        feed.url = QStringLiteral("rill:staging/%1").arg(feed.id);
        while (occupied.contains(feed.url)) feed.url += '_';
        if (!m_store.updateFeed(feed)) return m_store.endBulk(false);
    }
    QSet<qint64> kept;
    for (auto feed : snap.feeds) {
        feed.accountId = account.id;
        const QString folderRemote = snap.feedFolderRemoteIds.value(feed.remoteId);
        if (!folderRemote.isEmpty() && folderIds.contains(folderRemote)) feed.folderId = folderIds[folderRemote];
        else feed.folderId.reset();
        const auto id = m_store.upsertFeed(feed);
        if (!id) return m_store.endBulk(false);
        kept.insert(id);
    }
    for (const auto& existing : current)
        if (!kept.contains(existing.id) && !m_store.removeFeed(existing.id)) return m_store.endBulk(false);
    for (const auto& folder : m_store.folders(account.id))
        if (!folder.remoteId.isEmpty() && !folderIds.contains(folder.remoteId) && !m_store.removeFolder(folder.id))
            return m_store.endBulk(false);
    return m_store.endBulk();
}

// What rules mark or star reaches a server the same way as an edit made by hand.
bool SyncEngine::runArrivalRules(const AccountRecord& account, const StateSnapshot& state, QList<RuleNotice>& notify) {
    if (!m_store.hasArrivedArticles(account.id)) return true;
    if (!m_store.beginBulk(/*reserveWriter=*/true)) return false;
    std::optional<QSet<QString>> covered;
    if (state.byFeed) covered = QSet<QString>(state.byFeed->keyBegin(), state.byFeed->keyEnd());
    const auto done = m_store.runArrivalRules(account.id, covered);
    bool queued = done.has_value();
    if (queued && account.kind != "local") {
        const qint64 now = m_now();
        queued = m_queue.recordReads(account.id, done->read, now);
        for (auto id : done->starred) m_queue.record(account.id, id, "star", now);
    }
    if (done) notify = done->notify;
    // Read on the server meanwhile, although an edit that waits here left it unread.
    if (state.available) notify.removeIf([&](const RuleNotice& notice) {
        const auto article = m_store.article(notice.article);
        const auto feed = article && state.byFeed ? m_store.feed(article->feedId) : std::nullopt;
        const auto& unread = feed ? state.byFeed->value(feed->remoteId).unreadRemoteIds : state.unreadRemoteIds;
        return !article || (!article->remoteId.isEmpty() && !unread.contains(article->remoteId));
    });
    return m_store.endBulk(queued);
}

bool SyncEngine::applyBatch(const AccountRecord& account, const ItemBatch& batch, bool accountWideIds) {
    if (!m_store.account(account.id)) return true;   // account removed mid-sync: nothing to write
    if (!m_store.beginBulk(/*reserveWriter=*/true)) return false;
    const qint64 now = m_now();
    // Import knows only requested URLs. Reserve those before processing any
    // redirects so network completion order cannot displace a direct owner.
    QHash<QByteArray, qint64> requested, resolved;
    if (account.kind == "local" && !batch.results.isEmpty()) {
        for (const auto& f : m_store.feeds(account.id)) {
            requested.insert(subscriptionHash(subscriptionUrl(f.url)), f.id);
            if (!f.resolvedUrlHash.isEmpty()) resolved.insert(f.resolvedUrlHash, f.id);
        }
    }
    for (const auto& r : batch.results) {
        auto feedOpt = m_store.feed(r.feedId);
        // A correction keeps the feed ID. Never apply the old URL's response
        // (including validators and backoff) to its replacement.
        if (!feedOpt || feedOpt->accountId != account.id || feedOpt->url != r.requestedUrl
            || feedOpt->addressRevision != r.addressRevision) continue;
        FeedRecord feed = *feedOpt;
        QString error = r.error;
        const auto& target = r.resolvedUrlHash;
        const bool legacyRoot = !r.legacyRootHash.isEmpty() && feed.resolvedUrlHash == r.legacyRootHash;
        const bool changed = !target.isEmpty() && target != feed.resolvedUrlHash && !legacyRoot;
        if (error.isEmpty() && !target.isEmpty()) {
            const auto owner = requested.value(target, resolved.value(target));
            const auto legacyOwner = resolved.value(r.legacyRootHash);
            if ((owner && owner != feed.id) || (legacyOwner && legacyOwner != feed.id)) {
                error = QStringLiteral("Another subscription already uses this feed destination.");
            } else if (changed && r.notModified && !feed.resolvedUrlHash.isEmpty()) {
                // A validator for a previous destination cannot validate this one.
                error = QStringLiteral("Feed destination changed. Retry to fetch the full feed.");
            }
        }
        if (!error.isEmpty()) {
            if (r.resetValidators || (changed && r.notModified)) {
                feed.etag.clear();
                feed.lastModified.clear();
            }
            feed.failCount += 1;
            feed.lastError = error;
            feed.nextRefreshAt = now + backoffSeconds(feed.failCount);
            m_store.updateFeedState(feed);
            continue;
        }
        if (changed || legacyRoot) {
            if (resolved.value(feed.resolvedUrlHash) == feed.id) resolved.remove(feed.resolvedUrlHash);
            resolved.insert(target, feed.id);
            feed.resolvedUrlHash = target;
        }
        if (!r.notModified) {
            feed.etag = r.etag;
            feed.lastModified = r.lastModified;
            if (feed.siteUrl.isEmpty()) feed.siteUrl = r.feed.siteUrl;
            if (feed.title.isEmpty()) feed.title = r.feed.title;
        }
        feed.failCount = 0;
        feed.lastError.clear();
        feed.nextRefreshAt = now; // the timer already supplies the interval
        // Advance the publisher revision before matching GUIDs. Both the
        // metadata and all article writes roll back if any operation fails.
        const bool newPublisher = changed && !feedOpt->resolvedUrlHash.isEmpty();
        if (newPublisher || feed.title != feedOpt->title || feed.siteUrl != feedOpt->siteUrl) {
            // Upgrade the equivalent digest before a metadata write checks for publisher changes.
            if (legacyRoot) m_store.updateFeedState(feed);
            if (!m_store.updateFeed(feed)) return m_store.endBulk(false);
        } else m_store.updateFeedState(feed);
        if (!r.notModified && !m_store.upsertArticles(feed.id, r.feed.items, now, !r.feed.skippedItems).ok)
            return m_store.endBulk(false);
    }
    if (batch.replay || !batch.remoteArticles.isEmpty()) {
        QHash<QString, qint64> feedByRemote;
        QSet<qint64> owned;
        for (const auto& f : m_store.feeds(account.id)) {
            owned.insert(f.id);
            if (!f.remoteId.isEmpty()) feedByRemote.insert(f.remoteId, f.id);
        }
        auto save = [&](ArticleRecord art) {
            if (art.feedId == 0) art.feedId = feedByRemote.value(art.feedRemoteId, 0);
            if (art.feedId == 0) { qCWarning(rillSync) << "remote article without feed" << art.remoteId; return !batch.replay; }
            // A pre-resolved ID must agree with both the owner and any supplied stream.
            if (!owned.contains(art.feedId) || (!art.feedRemoteId.isEmpty() && feedByRemote.value(art.feedRemoteId) != art.feedId)) {
                qCWarning(rillSync) << "Article feed mismatch for account" << account.id << "feed" << art.feedId;
                return false;
            }
            if (art.fetchedAt == 0) art.fetchedAt = now;
            return m_store.insertRemoteArticle(art, accountWideIds ? account.id : 0, account.kind == "miniflux") != 0;
        };
        for (const auto& art : batch.remoteArticles)
            if (!save(art)) return m_store.endBulk(false);
        if (batch.replay && !batch.replay(save)) return m_store.endBulk(false);
    }
    return m_store.endBulk();
}

}
