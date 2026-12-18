#pragma once
#include "MinifluxClient.h"
#include "MinifluxKeyring.h"

namespace rill {

class Store;

class MinifluxSource final : public Source {
public:
    MinifluxSource(const Store& store, AccountRecord account, std::shared_ptr<MinifluxKeyring> keys, QObject* parent);
    static SourceCapabilities providerCapabilities() { return {.accountWideArticleIds = true}; }
    SourceCapabilities capabilities() const override { return providerCapabilities(); }
    void setDeadline(int ms) { m_client.setDeadline(ms); }
    bool isCurrent() const override;
    void fetchSubscriptions(const QList<FeedRecord>&, Callback<SubscriptionSnapshot> done) override;
    void fetchItems(const QList<FeedRecord>&, const SyncCursor& cursor, Callback<ItemBatch> done) override;
    void fetchStateIds(Callback<StateSnapshot> done) override;
    void pushAction(const PendingAction&, const std::optional<ArticleRecord>&, Callback<Unit> done) override {
        done(Result<Unit>::failure("Miniflux changes unsupported"));
    }

private:
    enum class Stream { Unread, Starred, Recent };
    void listSubscriptions(Callback<SubscriptionSnapshot> done);
    void page(Stream stream, int offset, int expected, qint64 previousId, Callback<ItemBatch> done);
    bool append(const QJsonObject& entry, Stream stream);

    const Store& m_store;
    std::optional<qint64> m_version;
    AccountRecord m_account;
    std::shared_ptr<MinifluxKeyring> m_keys;
    MinifluxClient m_client;
    QSet<QString> m_feeds;
    QHash<QString, qsizetype> m_seen;
    ItemBatch m_items;
    StateSnapshot m_state;
    qint64 m_since = 0;
};

}
