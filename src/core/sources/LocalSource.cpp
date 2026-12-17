#include "LocalSource.h"
#include "Log.h"
#include <QNetworkReply>

namespace rill {

LocalSource::LocalSource(QNetworkAccessManager* nam, QObject* parent) : Source(parent), m_nam(nam) {}

void LocalSource::fetchSubscriptions(const QList<FeedRecord>& current, Callback<SubscriptionSnapshot> done) {
    SubscriptionSnapshot s;
    s.feeds = current;
    done(Result<SubscriptionSnapshot>::success(s));
}

void LocalSource::fetchStateIds(Callback<StateSnapshot> done) {
    done(Result<StateSnapshot>::success(StateSnapshot{}));
}

void LocalSource::pushAction(const PendingAction&, const std::optional<ArticleRecord>&, Callback<Unit> done) {
    done(Result<Unit>::success(Unit{}));
}

void LocalSource::fetchItems(const QList<FeedRecord>& feeds, const SyncCursor&, Callback<ItemBatch> done) {
    if (feeds.isEmpty()) { done(Result<ItemBatch>::success(ItemBatch{})); return; }
    m_queue = feeds;
    m_total = feeds.size();
    m_done = 0;
    m_inFlight = 0;
    m_batch = ItemBatch{};
    m_callback = std::move(done);
    startNext();
}

void LocalSource::startNext() {
    while (m_inFlight < m_maxConcurrent && !m_queue.isEmpty()) {
        const FeedRecord feed = m_queue.takeFirst();
        ++m_inFlight;
        auto* reply = FeedRequest::get(m_nam, feed, m_requestTimeoutMs, m_maxResponseBytes);
        connect(reply, &QNetworkReply::finished, this, [this, reply, feed] {
            auto r = FeedRequest::read(reply);
            r.feedId = feed.id;
            r.requestedUrl = feed.url;
            r.addressRevision = feed.addressRevision;
            if (!r.error.isEmpty())
                qCInfo(rillSync) << "feed" << QUrl(feed.url).toDisplayString(QUrl::RemoveUserInfo | QUrl::RemoveQuery) << "failed:" << r.error;
            finishOne(std::move(r));
        });
    }
}

void LocalSource::finishOne(FeedFetchResult result) {
    --m_inFlight;
    ++m_done;
    const qint64 feedId = result.feedId;
    m_batch.results.append(std::move(result));
    emit feedFetched(feedId, m_done, m_total);
    if (m_done == m_total) {
        auto cb = std::move(m_callback);
        m_callback = nullptr;
        cb(Result<ItemBatch>::success(std::move(m_batch)));
        return;
    }
    startNext();
}

}
