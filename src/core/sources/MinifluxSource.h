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
    // Miniflux marks whole streams read without a cutoff, so mark-all-read
    // queues the explicit entry IDs the user saw instead.
    static SourceCapabilities providerCapabilities() {
        using Kind = SubscriptionChange::Kind;
        return {.syncRead = true, .syncStar = true, .markAllRead = false, .accountWideArticleIds = true,
                .subscriptionChanges = {Kind::Subscribe, Kind::RenameFeed, Kind::MoveFeed, Kind::Unsubscribe,
                                        Kind::RenameFolder, Kind::RemoveFolder},
                .folderRemovalDeletesFeeds = true, .fullText = true};
    }
    SourceCapabilities capabilities() const override { return providerCapabilities(); }
    void setDeadline(int ms) { m_client.setDeadline(ms); m_lookupDeadline = ms; }
    bool isCurrent() const override;
    void fetchSubscriptions(const QList<FeedRecord>&, Callback<SubscriptionSnapshot> done) override;
    void fetchItems(const QList<FeedRecord>&, const SyncCursor& cursor, Callback<ItemBatch> done) override;
    void fetchStateIds(Callback<StateSnapshot> done) override;
    void pushAction(const PendingAction& action, const std::optional<ArticleRecord>& article, Callback<Unit> done) override;
    int readBatchSize() const override { return 100; }
    void pushReadBatch(const QStringList& remoteIds, Callback<Unit> done) override { pushStatus(remoteIds, "read", std::move(done)); }
    int unreadBatchSize() const override { return 100; }
    void pushUnreadBatch(const QStringList& remoteIds, Callback<Unit> done) override { pushStatus(remoteIds, "unread", std::move(done)); }
    void applySubscriptionChange(const SubscriptionChange& change, Callback<Unit> done) override;
    void fetchFullText(const ArticleRecord& article, Callback<QString> done) override;

private:
    enum class Stream { Unread, Starred, Recent };
    int m_lookupDeadline = 30000;
    bool m_connected = false;
    // Reads the key and checks it still belongs to the account's user, once per source.
    void connectAccount(Callback<Unit> done);
    void setStatus(const QList<qint64>& entries, const QString& status, Callback<Unit> done);
    void pushStatus(const QStringList& remoteIds, const QString& status, Callback<Unit> done);
    void setStarred(qint64 entry, bool starred, Callback<Unit> done);
    struct Edit;
    // Lists the subscriptions, also for the edit's batch.
    void listForEdit(const std::shared_ptr<Edit>& edit, Callback<SubscriptionSnapshot> done);
    void planChange(const std::shared_ptr<Edit>& edit, const SubscriptionSnapshot& before, Callback<Unit> done);
    void moveFeed(const std::shared_ptr<Edit>& edit, const SubscriptionSnapshot& before, Callback<Unit> done);
    // Creates the category the change names, then continues with a listing that shows it.
    void createCategory(const std::shared_ptr<Edit>& edit, std::function<void(const SubscriptionSnapshot&)> next,
                        Callback<Unit> done);
    void writeChange(const std::shared_ptr<Edit>& edit, const QByteArray& verb, const QString& path,
                     const QJsonObject& body, Callback<Unit> done);
    void confirmChange(const std::shared_ptr<Edit>& edit, const SubscriptionSnapshot& snapshot,
                       const QString& writeError, Callback<Unit> done);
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
