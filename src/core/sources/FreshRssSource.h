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
    void setIdPageSize(int n) { m_idPageSize = n; }   // tests page with a handful of ids

    void fetchSubscriptions(const QList<FeedRecord>& current, Callback<SubscriptionSnapshot> done) override;
    void fetchItems(const QList<FeedRecord>& feeds, const SyncCursor& cursor, Callback<ItemBatch> done) override;
    void fetchStateIds(Callback<StateSnapshot> done) override;
    void pushAction(const PendingAction& action, const std::optional<ArticleRecord>& article, Callback<Unit> done) override;
    int readBatchSize() const override { return 100; }
    void pushReadBatch(const QStringList& remoteIds, Callback<Unit> done) override;
    int unreadBatchSize() const override { return 100; }
    void pushUnreadBatch(const QStringList& remoteIds, Callback<Unit> done) override;
    void applySubscriptionChange(const SubscriptionChange& change, Callback<Unit> done) override;
    static SourceCapabilities providerCapabilities() {
        using Kind = SubscriptionChange::Kind;
        return {.syncRead = true, .syncStar = true, .markAllRead = true, .accountWideArticleIds = true,
                .subscriptionChanges = {Kind::Subscribe, Kind::RenameFeed, Kind::MoveFeed, Kind::Unsubscribe,
                                        Kind::RenameFolder, Kind::RemoveFolder}};
    }
    SourceCapabilities capabilities() const override { return providerCapabilities(); }

    static ArticleRecord toArticle(const GReaderItem& item, qint64 now);

private:
    void subscribeInBatch(const SubscriptionChange& change, Callback<Unit> done);
    void fetchInitial(Callback<ItemBatch> done);
    void fetchIncremental(qint64 since, Callback<ItemBatch> done);
    void fetchPages(qint64 since, const QString& continuation, int page, std::shared_ptr<QList<GReaderItem>> acc, Callback<ItemBatch> done);
    void fetchAllIds(const QString& stream, const QString& excludeTag, const QString& continuation, int page,
                     std::shared_ptr<QStringList> acc, Callback<QStringList> done);
    static ItemBatch batchFrom(const QList<GReaderItem>& items, qint64 now);

    FreshRssClient m_client;
    QHash<qint64, QString> m_feedStreams, m_folderStreams;
    QHash<qint64, QStringList> m_folderFeeds;   // local folder id -> streams of the feeds Rill has in it
    std::function<qint64()> m_now;
    int m_idPageSize = 10000;
};

}
