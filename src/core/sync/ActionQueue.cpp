#include "ActionQueue.h"
#include "Log.h"

namespace rill {

struct ActionQueue::Drain {
    Source* source = nullptr;
    QList<qint64> ids;   // snapshot at drain start; each row is re-read before its push
    qsizetype next = 0;
    DrainResult result;
    std::function<void(DrainResult)> done;
    bool pushing = false, completedInPush = false;
};

ActionQueue::ActionQueue(Store& store, QObject* parent) : QObject(parent), m_store(store) {}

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
    // Cancelling the queued opposite nets out, unless that push is already on the wire: then the
    // server will apply it regardless, so queue this action to land after it.
    if (last && last->id != m_inFlight) { m_store.removeAction(last->id); return; }
    PendingAction p;
    p.accountId = accountId; p.articleId = articleId; p.action = action; p.createdAt = now;
    m_store.enqueueAction(p);
}

void ActionQueue::recordMarkAllRead(qint64 accountId, const QString& scope, qint64 cutoff, qint64 now) {
    PendingAction p;
    p.accountId = accountId; p.action = "mark_all_read";
    p.scope = scope + '|' + QString::number(cutoff); p.createdAt = now;
    m_store.enqueueAction(p);
}

void ActionQueue::drain(Source& source, qint64 accountId, std::function<void(DrainResult)> done) {
    auto d = std::make_shared<Drain>();
    d->source = &source;   // the callbacks may run after this frame is gone, so keep a pointer, not the reference
    d->done = std::move(done);
    d->result.dropped = m_store.dropPoisonedActions(accountId, kMaxAttempts);
    if (d->result.dropped > 0) qCWarning(rillSync) << "dropped" << d->result.dropped << "action(s) after" << kMaxAttempts << "failed attempts";
    for (const auto& a : m_store.pendingActions(accountId)) d->ids << a.id;
    m_inFlight = 0;
    drainNext(d);
}

void ActionQueue::drainNext(const std::shared_ptr<Drain>& d) {
    // A loop rather than recursion: a push that completes synchronously (the Source contract allows
    // it) lets this loop carry on, and only a push completing later re-enters from its callback.
    while (d->next < d->ids.size()) {
        // record() may have coalesced this row away since the snapshot; pushing it anyway would
        // leave the server diverged from local state with nothing left pending.
        const std::optional<PendingAction> next = m_store.pendingAction(d->ids[d->next++]);
        if (!next) continue;
        const std::optional<ArticleRecord> article = next->articleId ? m_store.article(*next->articleId) : std::nullopt;
        m_inFlight = next->id;
        d->pushing = true;
        d->completedInPush = false;
        d->source->pushAction(*next, article, [this, d, id = next->id, action = next->action](Result<Unit> r) {
            m_inFlight = 0;
            if (r.ok) { m_store.removeAction(id); ++d->result.pushed; }
            else {
                ++d->result.failed;
                qCWarning(rillSync) << "push failed" << action << r.error;
                // Rejected credentials or no connectivity say nothing about this action: don't count
                // them against the poison cap, and stop before pushing anything else.
                if (r.error.startsWith("auth:") || r.error.startsWith("network:")) { d->result.stoppedOn = r.error; d->next = d->ids.size(); }
                else m_store.bumpActionAttempts(id);
            }
            if (d->pushing) d->completedInPush = true;
            else drainNext(d);
        });
        d->pushing = false;
        if (!d->completedInPush) return;   // still on the wire: its callback resumes the drain
    }
    d->done(d->result);
}

}
