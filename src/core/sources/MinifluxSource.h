#pragma once
#include "MinifluxClient.h"
#include "MinifluxKeyring.h"
#include <QFile>
#include <cstdio>

namespace rill {

class Store;

class MinifluxSource final : public Source {
public:
    MinifluxSource(const Store& store, AccountRecord account, std::shared_ptr<MinifluxKeyring> keys, QObject* parent);
    static SourceCapabilities providerCapabilities() { return {.accountWideArticleIds = true}; }
    SourceCapabilities capabilities() const override { return providerCapabilities(); }
    void setDeadline(int ms) { m_client.setDeadline(ms); m_lookupDeadline = ms; }
    bool isCurrent() const override;
    void fetchSubscriptions(const QList<FeedRecord>&, Callback<SubscriptionSnapshot> done) override;
    void fetchItems(const QList<FeedRecord>&, const SyncCursor& cursor, Callback<ItemBatch> done) override;
    void fetchStateIds(Callback<StateSnapshot> done) override;
    void pushAction(const PendingAction&, const std::optional<ArticleRecord>&, Callback<Unit> done) override {
        done(Result<Unit>::failure("Miniflux changes unsupported"));
    }

private:
    enum class Stream { Unread, Starred, Recent };
    int m_lookupDeadline = 30000;
    void listSubscriptions(Callback<SubscriptionSnapshot> done);
    void page(Stream stream, int offset, int expected, qint64 previousId, Callback<ItemBatch> done, bool single = false);
    bool append(const QJsonObject& entry, Stream stream);

    const Store& m_store;
    std::optional<qint64> m_version;
    AccountRecord m_account;
    std::shared_ptr<MinifluxKeyring> m_keys;
    MinifluxClient m_client;
    QSet<QString> m_feeds;
    struct Identity {
        qint64 feed, published;
        QByteArray urlHash;
        bool read, starred;
    };
    QHash<qint64, Identity> m_seen;
    std::shared_ptr<std::FILE> m_file;
    QFile m_output;
    int m_pageSize = 100;
    bool m_idsOnly = false;
    bool m_retried = false;
    qint64 m_checkpoint = 0;
    void startEntries(Callback<ItemBatch> done);
    void drift(Callback<ItemBatch> done);
    void finishEntries(Callback<ItemBatch> done);
    StateSnapshot m_state;
    qint64 m_since = 0;
};

}
