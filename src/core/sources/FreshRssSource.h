#pragma once
#include <QHash>
#include <functional>
#include "FreshRssClient.h"
#include "Source.h"

namespace rill {

class FreshRssSource : public Source {
    Q_OBJECT
public:
    FreshRssSource(QNetworkAccessManager* nam, const AccountRecord& account,
                   const QList<FeedRecord>& feeds, const QList<FolderRecord>& folders, QObject* parent = nullptr);
    void setClock(std::function<qint64()> now) { m_now = std::move(now); }

    void fetchSubscriptions(const QList<FeedRecord>& current, Callback<SubscriptionSnapshot> done) override;
    void fetchItems(const QList<FeedRecord>& feeds, const SyncCursor& cursor, Callback<ItemBatch> done) override;
    void fetchStateIds(Callback<StateSnapshot> done) override;
    void pushAction(const PendingAction& action, const std::optional<ArticleRecord>& article, Callback<Unit> done) override;
    bool supportsMarkAllRead() const override { return true; }

    static ArticleRecord toArticle(const GReaderItem& item, qint64 now);

private:
    void fetchInitial(Callback<ItemBatch> done);
    void fetchIncremental(qint64 since, Callback<ItemBatch> done);
    void fetchPages(qint64 since, const QString& continuation, int page, std::shared_ptr<QList<GReaderItem>> acc, Callback<ItemBatch> done);
    static ItemBatch batchFrom(const QList<GReaderItem>& items, qint64 now);

    FreshRssClient m_client;
    QHash<qint64, QString> m_feedStreams, m_folderStreams;
    std::function<qint64()> m_now;
};

}
