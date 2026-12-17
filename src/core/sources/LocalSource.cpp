#include "LocalSource.h"
#include "Log.h"
#include "Url.h"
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
        fetchOne(feed, QUrl(feed.url), QDeadlineTimer(m_requestTimeoutMs));
    }
}

void LocalSource::fetchOne(const FeedRecord& feed, const QUrl& url, QDeadlineTimer deadline, int hops) {
    auto* reply = FeedRequest::get(m_nam, url, int(deadline.remainingTime()), m_maxResponseBytes, &feed);
    connect(reply, &QNetworkReply::finished, this, [this, reply, feed, deadline, hops] {
        // Qt forwards conditional headers automatically. Rebuild the request
        // at each hop so only the last successful resource can receive them.
        const auto redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
        FeedFetchResult r;
        if (!redirect.isEmpty() && reply->error() == QNetworkReply::NoError) {
            const auto target = reply->url().resolved(redirect);
            if (deadline.hasExpired()) r.error = "Timed out";
            else if (hops >= reply->request().maximumRedirectsAllowed()) r.error = "Too many redirects";
            else if (!isWebUrl(target) || (reply->url().scheme() == u"https" && target.scheme() != u"https"))
                r.error = "Insecure redirect";
            else {
                fetchOne(feed, target, deadline, hops + 1);
                return;
            }
        } else {
            r = FeedRequest::read(reply);
        }
        r.feedId = feed.id;
        // Even a failed or interrupted redirect must be matched to the exact
        // subscription that started it, including legacy URL spellings.
        r.requestedUrl = feed.url;
        r.addressRevision = feed.addressRevision;
        if (!r.error.isEmpty()) qCInfo(rillSync) << "feed" << feed.id << "failed";
        finishOne(std::move(r));
    });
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
