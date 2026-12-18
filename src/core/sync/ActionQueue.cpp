#include "ActionQueue.h"
#include "Log.h"
#include <QFileInfo>
#include <QLockFile>
#include <algorithm>

namespace rill {

// A custom instance socket can let two controllers share one SQLite file.
// Serialize delivery per account without holding a database write lock over I/O.
static std::unique_ptr<QLockFile> deliveryLock(const Store& store, qint64 accountId) {
    const auto path = store.databasePath();
    if (path == ":memory:") return {};
    auto lock = std::make_unique<QLockFile>(QFileInfo(path).canonicalFilePath()
                                           + ".delivery-" + QString::number(accountId) + ".lock");
    lock->setStaleLockTime(0);
    lock->tryLock();
    return lock;
}

struct ActionQueue::Drain {
    std::unique_ptr<QLockFile> lock;
    Source* source = nullptr;
    qint64 accountId = 0;
    QList<qint64> ids;   // snapshot at drain start; each row is re-read before its push
    qsizetype next = 0, singleUntil = 0;
    DrainResult result;
    std::function<void(DrainResult)> done;
    bool pushing = false, completedInPush = false;
    bool rejectedRead = false, deferredStream = false, warnedUnsupported = false;
};

ActionQueue::ActionQueue(Store& store, QObject* parent)
    : QObject(parent), m_store(store), m_recoveredThrough(store.lastPendingActionId()) {}

// Call inside the writer transaction. A new drain cannot snapshot the
// queue until the transaction ends, even after this short probe unlocks.
void ActionQueue::checkDelivery(qint64 accountId) {
    // Our own drain tracks the exact dispatched rows in m_inFlight.
    if (const auto active = m_activeDrain.lock(); active && active->accountId == accountId && active->lock) return;
    // A competing drain may already have dispatched any row in its snapshot.
    // Keep ordered inverses even if this controller never saw the request.
    const auto lock = deliveryLock(m_store, accountId);
    if (lock && !lock->isLocked()) {
        auto& through = m_uncertainThrough[accountId];
        through = std::max(through, m_store.lastPendingActionId());
    }
}

bool ActionQueue::mayHaveReachedServer(const PendingAction& action) const {
    // IDs are monotonic and each account drains in order. A crash can happen
    // after delivery but before local deletion, so treat recovered rows as sent.
    return action.id <= m_recoveredThrough || action.id <= m_uncertainThrough.value(action.accountId)
           || m_inFlight.contains(action.id);
}

QString ActionQueue::opposite(const QString& action) {
    if (action == "read") return "unread";
    if (action == "unread") return "read";
    if (action == "star") return "unstar";
    if (action == "unstar") return "star";
    return {};
}

void ActionQueue::record(qint64 accountId, qint64 articleId, const QString& action, qint64 now) {
    const QString opp = opposite(action);
    std::optional<PendingAction> last;   // the newest queued action on the same axis (read/unread, star/unstar)
    for (const auto& existing : m_store.pendingActionsFor(accountId, articleId))
        if (existing.action == action || existing.action == opp) last = existing;
    // A bulk read in between changes the server state the next edit will see.
    // Keep edits on opposite sides of it in queue order, even within the same second.
    if (last && (action == "read" || action == "unread") && m_store.hasBulkReadAfter(accountId, last->id))
        last.reset();
    if (last && last->action == action) return;
    if (last && !mayHaveReachedServer(*last)) checkDelivery(accountId);
    // Only an unsent pair cancels out. Otherwise queue the new intent after the old one.
    if (last && !mayHaveReachedServer(*last)) { m_store.removeAction(last->id); return; }
    PendingAction p;
    p.accountId = accountId; p.articleId = articleId; p.action = action; p.createdAt = now;
    m_store.enqueueAction(p);
}

bool ActionQueue::recordReads(qint64 accountId, const QList<qint64>& ids, qint64 now, bool read) {
    if (ids.isEmpty()) return true;
    if (!m_store.beginBulk(/*reserveWriter=*/true)) return false;
    // Apply record()'s coalescing rules in one pass. A stream edit separates
    // earlier actions from these reads, even when timestamps are identical.
    QHash<qint64, PendingAction> latest;
    for (const auto& a : m_store.pendingActions(accountId)) {
        if (a.action == "mark_all_read") latest.clear();
        else if (a.articleId && (a.action == "read" || a.action == "unread")) latest.insert(*a.articleId, a);
    }
    if (!latest.isEmpty()) checkDelivery(accountId);
    QList<qint64> fresh, cancel;
    for (auto id : ids) {
        const auto last = latest.constFind(id);
        if (last == latest.cend()) fresh << id;
        else if (last->action == (read ? "unread" : "read")) {
            if (mayHaveReachedServer(*last)) fresh << id;
            else cancel << last->id;
        }
    }
    const bool saved = m_store.removeActions(cancel) && m_store.enqueueReads(accountId, fresh, now, read);
    return m_store.endBulk(saved);
}

bool ActionQueue::undoReads(qint64 accountId, const UndoReadResult& changes, qint64 streamId, qint64 now) {
    if (!m_store.beginBulk(/*reserveWriter=*/true)) return false;
    if (streamId) checkDelivery(accountId);
    const auto stream = streamId ? m_store.pendingAction(streamId) : std::nullopt;
    if (stream && (stream->accountId != accountId || stream->action != "mark_all_read"))
        return m_store.endBulk(false);
    // A later stream may itself be undone. Do not replay an earlier edit
    // across its boundary or consume the reversals belonging to that stream.
    if (stream && !mayHaveReachedServer(*stream) && !m_store.hasBulkReadAfter(accountId, streamId)) {
        // Nothing after this boundary could have pushed a read edit yet.
        // Remove reversals made redundant by cancellation, and replay later
        // unread -> read pairs which previously relied on the stream.
        QList<qint64> cancel{streamId};
        for (const auto& a : m_store.pendingActions(accountId))
            if (a.id > streamId && a.articleId && changes.keptUnread.contains(*a.articleId)
                && (a.action == "read" || a.action == "unread")) cancel << a.id;
        return m_store.endBulk(m_store.removeActions(cancel) && recordReads(accountId, changes.keptRead, now));
    }
    // A delivered or uncertain stream needs ordered corrections. Individual
    // reads still in the queue can coalesce with their inverses as usual.
    return m_store.endBulk(recordReads(accountId, changes.restored, now, false));
}

qint64 ActionQueue::recordMarkAllRead(qint64 accountId, const QString& scope, qint64 cutoff, qint64 now) {
    PendingAction p;
    p.accountId = accountId; p.action = "mark_all_read";
    p.scope = scope + '|' + QString::number(cutoff); p.createdAt = now;
    return m_store.enqueueAction(p);
}

void ActionQueue::drain(Source& source, qint64 accountId, std::function<void(DrainResult)> done) {
    auto d = std::make_shared<Drain>();
    d->source = &source;   // the callbacks may run after this frame is gone, so keep a pointer, not the reference
    d->accountId = accountId;
    d->done = std::move(done);
    d->lock = deliveryLock(m_store, accountId);
    if (d->lock && !d->lock->isLocked()) {
        d->result.stoppedOn = "Cannot acquire action queue lock";
        d->done(d->result);
        return;
    }
    // Wait for an undo that already holds the writer before taking our snapshot.
    if (!m_store.beginBulk(/*reserveWriter=*/true)) {
        d->result.stoppedOn = "Cannot start action delivery";
        d->lock.reset();
        d->done(d->result);
        return;
    }
    d->result.dropped = m_store.dropPoisonedActions(accountId, kMaxAttempts);
    if (d->result.dropped > 0) qCWarning(rillSync) << "dropped" << d->result.dropped << "action(s) after" << kMaxAttempts << "failed attempts";
    for (const auto& a : m_store.pendingActions(accountId)) d->ids << a.id;
    if (!m_store.endBulk()) {
        d->result.stoppedOn = "Cannot start action delivery";
        d->lock.reset();
        d->done(d->result);
        return;
    }
    m_activeDrain = d;
    m_inFlight.clear();
    drainNext(d);
}

bool ActionQueue::recordRejection(const PendingAction& rejected) {
    // A retry can fail after the server applied the original request. If a
    // correction is queued, never retry the rejected edit after that correction.
    if (rejected.articleId) {
        const auto inverse = opposite(rejected.action);
        for (const auto& later : m_store.pendingActionsFor(rejected.accountId, *rejected.articleId)) {
            if (later.id <= rejected.id || later.action != inverse) continue;
            auto& through = m_uncertainThrough[rejected.accountId];
            through = std::max(through, later.id);
            return m_store.removeActions({rejected.id});
        }
    }
    m_store.bumpActionAttempts(rejected.id);
    return true;
}

void ActionQueue::drainNext(const std::shared_ptr<Drain>& d) {
    // A loop rather than recursion: a push that completes synchronously (the Source contract allows
    // it) lets this loop carry on, and only a push completing later re-enters from its callback.
    while (d->next < d->ids.size()) {
        // record() may have coalesced this row away since the snapshot; pushing it anyway would
        // leave the server diverged from local state with nothing left pending.
        const auto start = d->next;
        const auto next = m_store.pendingAction(d->ids[d->next++]);
        if (!next || next->accountId != d->accountId) continue;
        // Keep unsupported intent for a capable provider, including stream ordering.
        const auto caps = d->source->capabilities();
        if (!caps.supportsAction(next->action)) {
            if (!d->warnedUnsupported) {
                qCWarning(rillSync) << "Deferring unsupported edits for account" << d->accountId;
                d->warnedUnsupported = true;
            }
            if (next->action == "mark_all_read") d->deferredStream = true;
            continue;
        }
        // Stream membership can change before retry. Keep read edits in order
        // across any outstanding stream boundary, letting stars drain independently.
        if (next->action == "mark_all_read" && d->rejectedRead) d->deferredStream = true;
        if (d->deferredStream && (next->action == "mark_all_read" || next->action == "read" || next->action == "unread"))
            continue;
        QList<qint64> ids;
        QStringList remoteIds;
        const int limit = d->source->readBatchSize();
        if (caps.accountWideArticleIds && next->action == "read" && limit > 1 && start >= d->singleUntil) {
            const auto reads = m_store.pendingReads(next->accountId, next->id, d->ids.last(), limit);
            if (!reads.isEmpty() && reads.first().first != next->id) continue;
            for (const auto& [id, remoteId] : reads) {
                ids << id;
                remoteIds << remoteId;
            }
            // Some snapshot rows may already have been cancelled.
            while (!ids.isEmpty() && d->next < d->ids.size() && d->ids[d->next] <= ids.last()) ++d->next;
        }
        if (ids.isEmpty()) ids << next->id;
        std::optional<ArticleRecord> article;
        if (remoteIds.size() <= 1 && next->articleId) {
            // Older databases may link a pending action to another account's
            // article. Never send its remote ID via the single-item fallback.
            article = m_store.article(*next->articleId);
            const auto feed = article ? m_store.feed(article->feedId) : std::nullopt;
            if (!feed) {
                d->result.stoppedOn = "Cannot load queued article";
                break;
            }
            if (feed->accountId != d->accountId) {
                if (!m_store.removeActions(ids)) {
                    d->result.stoppedOn = "Cannot discard invalid action";
                    break;
                }
                qCWarning(rillSync) << "discarded queued action with mismatched account";
                ++d->result.dropped;
                continue;
            }
            if (!caps.accountWideArticleIds && feed->remoteId.isEmpty()) {
                // Let the authoritative listing repair a missing mapping.
                // Keep the edit and its order across later stream reads.
                if (next->action == "read" || next->action == "unread") d->rejectedRead = true;
                continue;
            }
            article->feedRemoteId = feed->remoteId;
        }
        m_inFlight = ids;
        d->pushing = true;
        d->completedInPush = false;
        auto complete = [this, d, ids, start, pending = *next](Result<Unit> r) {
            m_inFlight.clear();
            const auto uncertain = [&] {
                auto& through = m_uncertainThrough[d->accountId];
                through = std::max(through, ids.last());
            };
            if (r.ok) {
                if (m_store.removeActions(ids)) d->result.pushed += int(ids.size());
                else {
                    uncertain();
                    d->result.stoppedOn = "Cannot save sync progress";
                    d->next = d->ids.size();
                }
            } else if (r.error.startsWith("auth:") || r.error.startsWith("network:")) {
                if (r.error.startsWith("network:")) uncertain();
                // Leave the entire batch intact for a retry without charging attempts.
                d->result.failed += int(ids.size());
                d->result.stoppedOn = r.error;
                d->next = d->ids.size();
            } else if (ids.size() > 1) {
                uncertain(); // a failed batch may have applied some edits
                // Isolate permanent failures so one bad ID cannot poison its neighbours.
                d->singleUntil = d->next;
                d->next = start;
            } else {
                // A malformed success reply can follow an applied edit. Keep
                // the attempt limit, but never cancel a later correction.
                if (r.error.startsWith("bad response:")) uncertain();
                ++d->result.failed;
                qCWarning(rillSync) << "push failed" << pending.action << r.error;
                if (pending.action == "mark_all_read") d->deferredStream = true;
                if (pending.action == "read" || pending.action == "unread") d->rejectedRead = true;
                if (!recordRejection(pending)) {
                    d->result.stoppedOn = "Cannot save sync progress";
                    d->next = d->ids.size();
                }
            }
            if (d->pushing) d->completedInPush = true;
            else drainNext(d);
        };
        if (remoteIds.size() > 1) {
            d->source->pushReadBatch(remoteIds, std::move(complete));
        } else {
            d->source->pushAction(*next, article, std::move(complete));
        }
        d->pushing = false;
        if (!d->completedInPush) return;   // still on the wire: its callback resumes the drain
    }
    d->lock.reset();
    d->done(d->result);
}

}
