#include "SyncEngine.h"
#include "Log.h"
#include <QDateTime>
#include <algorithm>

namespace rill {

SyncEngine::SyncEngine(Store& store, QObject* parent)
    : QObject(parent), m_store(store), m_queue(store) {
    m_now = [] { return QDateTime::currentSecsSinceEpoch(); };
    connect(&m_timer, &QTimer::timeout, this, [this] { refreshAll(false); });
}

void SyncEngine::setIntervalMinutes(int minutes) {
    m_intervalMinutes = std::max(0, minutes);
    m_timer.stop();
    if (m_intervalMinutes > 0) m_timer.start(m_intervalMinutes * 60 * 1000);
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
    if (m_syncing) return;
    for (const auto& acc : m_store.accounts()) {
        // Signed-out accounts stay quiet until re-login (or a forced refresh) clears the error:
        // otherwise every cycle re-derives the same auth failure and burns a toast for nothing.
        if (!force && acc.lastError.startsWith("auth:")) continue;
        m_jobs.append(Job{acc.id, std::nullopt, force});
    }
    setSyncing(true);
    runNext();                                          // no accounts: still emits finished
}

void SyncEngine::refreshFeed(qint64 feedId) {
    const auto feed = m_store.feed(feedId);
    if (!feed) return;
    m_jobs.append(Job{feed->accountId, feedId, true});
    if (!m_syncing) { setSyncing(true); runNext(); }
}

void SyncEngine::runNext() {
    if (m_jobs.isEmpty()) {
        setSyncing(false);
        maybePrune();
        emit finished();
        return;
    }
    const Job job = m_jobs.takeFirst();
    runAccount(job);
}

void SyncEngine::maybePrune() {
    if (m_retentionDays <= 0) return;
    const qint64 now = m_now();
    if (m_lastPruneAt != 0 && now - m_lastPruneAt < 86400) return;
    m_lastPruneAt = now;
    const int n = m_store.prune(m_retentionDays, now);
    if (n > 0) qCInfo(rillSync) << "pruned" << n << "article(s) older than" << m_retentionDays << "days";
}

void SyncEngine::runAccount(const Job& job) {
    const auto accountOpt = m_store.account(job.accountId);
    Source* source = (accountOpt && m_factory) ? m_factory(*accountOpt, this) : nullptr;
    if (!source) { runNext(); return; }
    const AccountRecord account = *accountOpt;
    const qint64 now = m_now();

    connect(source, &Source::feedFetched, this, [this, id = account.id](qint64, int done, int total) {
        emit progress(id, done, total);
    });

    m_queue.drain(*source, account.id, [this, source, account, job, now](ActionQueue::DrainResult result) {
        if (!result.stoppedOn.isEmpty()) { finishAccount(source, account, result.stoppedOn); return; }
        source->fetchSubscriptions(m_store.feeds(account.id), [this, source, account, job, now](Result<SubscriptionSnapshot> subs) {
            if (!subs.ok) { finishAccount(source, account, subs.error); return; }
            if (subs.value.authoritative) reconcile(account, subs.value);

            QList<FeedRecord> due;
            for (const auto& f : m_store.feeds(account.id)) {
                if (job.onlyFeedId) { if (f.id == *job.onlyFeedId) due << f; continue; }
                if (job.force || f.nextRefreshAt <= now) due << f;
            }
            SyncCursor cursor; cursor.lastSyncAt = account.lastSyncAt;
            source->fetchItems(due, cursor, [this, source, account](Result<ItemBatch> batch) {
                if (!batch.ok) { finishAccount(source, account, batch.error); return; }
                applyBatch(account, batch.value);
                source->fetchStateIds([this, source, account](Result<StateSnapshot> state) {
                    if (state.ok && state.value.available && m_store.account(account.id)) {
                        const auto r = m_store.applyRemoteState(account.id, state.value.unreadRemoteIds, state.value.starredRemoteIds);
                        qCInfo(rillSync) << "reconciled" << account.name << "read" << r.readChanged << "star" << r.starChanged;
                    }
                    finishAccount(source, account, QString());
                });
            });
        });
    });
}

void SyncEngine::finishAccount(Source* source, AccountRecord account, const QString& error) {
    if (!m_store.account(account.id)) {
        // The account was removed while this sync was in flight: finish the chain cleanly
        // without writing a sync result to a row that no longer exists.
        qCInfo(rillSync) << "account" << account.id << "removed mid-sync; skipping result write";
        emit accountFinished(account.id, QString());
        source->deleteLater();
        runNext();
        return;
    }
    if (!error.isEmpty()) qCWarning(rillSync) << "account" << account.name << "failed:" << error;
    m_store.setAccountSyncResult(account.id, error.isEmpty() ? m_now() : account.lastSyncAt, error);
    emit accountFinished(account.id, error);
    source->deleteLater();
    runNext();
}

void SyncEngine::reconcile(const AccountRecord& account, const SubscriptionSnapshot& snap) {
    if (!m_store.account(account.id)) return;   // account removed mid-sync: nothing to reconcile against
    QHash<QString, qint64> folderIds;
    for (auto folder : snap.folders) {
        folder.accountId = account.id;
        folderIds[folder.remoteId] = m_store.upsertFolder(folder);
    }
    QSet<QString> seenUrls;
    for (auto feed : snap.feeds) {
        feed.accountId = account.id;
        const QString folderRemote = snap.feedFolderRemoteIds.value(feed.remoteId);
        if (!folderRemote.isEmpty() && folderIds.contains(folderRemote)) feed.folderId = folderIds[folderRemote];
        else feed.folderId.reset();
        m_store.upsertFeed(feed);
        seenUrls.insert(feed.url);
    }
    for (const auto& existing : m_store.feeds(account.id))
        if (!seenUrls.contains(existing.url)) m_store.removeFeed(existing.id);
    for (const auto& folder : m_store.folders(account.id))
        if (!folder.remoteId.isEmpty() && !folderIds.contains(folder.remoteId)) m_store.removeFolder(folder.id);
}

void SyncEngine::applyBatch(const AccountRecord& account, const ItemBatch& batch) {
    if (!m_store.account(account.id)) return;   // account removed mid-sync: nothing to write
    m_store.beginBulk();
    const qint64 now = m_now();
    for (const auto& r : batch.results) {
        auto feedOpt = m_store.feed(r.feedId);
        if (!feedOpt) continue;
        FeedRecord feed = *feedOpt;
        if (!r.error.isEmpty()) {
            feed.failCount += 1;
            feed.lastError = r.error;
            feed.nextRefreshAt = now + backoffSeconds(feed.failCount);
        } else {
            if (!r.notModified) {
                m_store.upsertArticles(feed.id, r.feed.items, now);
                if (!r.etag.isEmpty()) feed.etag = r.etag;
                if (!r.lastModified.isEmpty()) feed.lastModified = r.lastModified;
                if (feed.siteUrl.isEmpty()) feed.siteUrl = r.feed.siteUrl;
                if (feed.title.isEmpty()) feed.title = r.feed.title;
            }
            feed.failCount = 0;
            feed.lastError.clear();
            // Due at the very next tick, not one interval from now: the timer already fires
            // every `interval`, so adding another interval here doubles the effective cadence.
            feed.nextRefreshAt = now;
        }
        const bool structural = feed.title != feedOpt->title || feed.siteUrl != feedOpt->siteUrl;
        if (structural) m_store.updateFeed(feed);
        else m_store.updateFeedState(feed);
    }
    if (!batch.remoteArticles.isEmpty()) {
        QHash<QString, qint64> feedByRemote;
        for (const auto& f : m_store.feeds(account.id)) feedByRemote[f.remoteId] = f.id;
        for (auto art : batch.remoteArticles) {
            if (art.feedId == 0) art.feedId = feedByRemote.value(art.feedRemoteId, 0);
            if (art.feedId == 0) { qCWarning(rillSync) << "remote article without feed" << art.remoteId; continue; }
            if (art.fetchedAt == 0) art.fetchedAt = now;
            m_store.insertRemoteArticle(art);
        }
    }
    m_store.endBulk();
}

}
