#pragma once
#include <QNetworkAccessManager>
#include "Source.h"

namespace rill {

class LocalSource : public Source {
    Q_OBJECT
public:
    explicit LocalSource(QNetworkAccessManager* nam, QObject* parent = nullptr);
    void setMaxConcurrent(int n) { m_maxConcurrent = n; }

    void fetchSubscriptions(const QList<FeedRecord>& current, Callback<SubscriptionSnapshot> done) override;
    void fetchItems(const QList<FeedRecord>& feeds, const SyncCursor& cursor, Callback<ItemBatch> done) override;
    void fetchStateIds(Callback<StateSnapshot> done) override;
    void pushAction(const PendingAction& action, const std::optional<ArticleRecord>& article, Callback<Unit> done) override;
    bool supportsMarkAllRead() const override { return true; }

private:
    void startNext();
    void finishOne(FeedFetchResult result);

    QNetworkAccessManager* m_nam;
    int m_maxConcurrent = 6;
    QList<FeedRecord> m_queue;
    int m_inFlight = 0, m_total = 0, m_done = 0;
    ItemBatch m_batch;
    Callback<ItemBatch> m_callback;
};

}
