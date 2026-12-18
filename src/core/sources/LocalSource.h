#pragma once
#include <QDeadlineTimer>
#include <QNetworkAccessManager>
#include "FeedRequest.h"

namespace rill {

class LocalSource : public Source {
    Q_OBJECT
public:
    explicit LocalSource(QNetworkAccessManager* nam, QObject* parent = nullptr);
    void setMaxConcurrent(int n) { m_maxConcurrent = n; }
    // Hard per-request limits; either one ends that feed's fetch with an error.
    void setRequestTimeout(int ms) { m_requestTimeoutMs = ms; }
    void setMaxResponseBytes(qint64 bytes) { m_maxResponseBytes = bytes; }

    void fetchSubscriptions(const QList<FeedRecord>& current, Callback<SubscriptionSnapshot> done) override;
    void fetchItems(const QList<FeedRecord>& feeds, const SyncCursor& cursor, Callback<ItemBatch> done) override;
    void fetchStateIds(Callback<StateSnapshot> done) override;
    void pushAction(const PendingAction& action, const std::optional<ArticleRecord>& article, Callback<Unit> done) override;
    static SourceCapabilities providerCapabilities() { return {.markAllRead = true}; }
    SourceCapabilities capabilities() const override { return providerCapabilities(); }

private:
    void startNext();
    void fetchOne(const FeedRecord& feed, const QUrl& url, QDeadlineTimer deadline, int hops = 0);
    void finishOne(FeedFetchResult result);

    QNetworkAccessManager* m_nam;
    int m_maxConcurrent = 6;
    int m_requestTimeoutMs = 30000;
    qint64 m_maxResponseBytes = FeedRequest::maxBytes;
    QList<FeedRecord> m_queue;
    int m_inFlight = 0, m_total = 0, m_done = 0;
    ItemBatch m_batch;
    Callback<ItemBatch> m_callback;
};

}
