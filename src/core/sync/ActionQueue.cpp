#include "ActionQueue.h"
#include "Log.h"

namespace rill {

namespace { constexpr int kMaxAttempts = 10; }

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
    for (const auto& existing : m_store.pendingActionsFor(accountId, articleId)) {
        if (existing.action == opp) { m_store.removeAction(existing.id); return; }
        if (existing.action == action) return;
    }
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
    drainNext(source, m_store.pendingActions(accountId), DrainResult{}, std::move(done));
}

void ActionQueue::drainNext(Source& source, QList<PendingAction> remaining, DrainResult acc, std::function<void(DrainResult)> done) {
    if (remaining.isEmpty()) { done(acc); return; }
    const PendingAction next = remaining.takeFirst();
    if (next.attempts >= kMaxAttempts) {
        qCWarning(rillSync) << "dropping action after" << next.attempts << "attempts:" << next.action << next.scope;
        m_store.removeAction(next.id);
        drainNext(source, std::move(remaining), acc, std::move(done));
        return;
    }
    const std::optional<ArticleRecord> article = next.articleId ? m_store.article(*next.articleId) : std::nullopt;
    Source* src = &source;   // the callback may run after this frame is gone, so capture a pointer, not the reference
    src->pushAction(next, article, [this, src, remaining = std::move(remaining), acc, done, next](Result<Unit> r) mutable {
        if (r.ok) { m_store.removeAction(next.id); ++acc.pushed; }
        else {
            ++acc.failed;
            qCWarning(rillSync) << "push failed" << next.action << r.error;
            // An auth failure means the token is bad, not that this action is malformed: don't
            // count it against the poison-cap attempts, and stop before touching anything else.
            if (r.error.startsWith("auth:")) { acc.stoppedOn = r.error; done(acc); return; }
            m_store.bumpActionAttempts(next.id);
        }
        drainNext(*src, std::move(remaining), acc, std::move(done));
    });
}

}
