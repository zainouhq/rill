#include "MinifluxSource.h"
#include "Url.h"
#include "store/Store.h"
#include "parse/HtmlText.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QtConcurrentRun>

namespace rill {
namespace {
QString remoteId(const QJsonValue& value) {
    const auto id = value.toInteger();
    return id > 0 ? QString::number(id) : QString();
}

bool completeList(const QJsonDocument& document) {
    if (!document.isArray()) return false;
    QSet<QString> ids;
    for (const auto& value : document.array()) {
        const auto row = value.toObject();
        const auto id = remoteId(row.value("id"));
        if (id.isEmpty() || ids.contains(id) || row.value("title").toString().trimmed().isEmpty()) return false;
        ids.insert(id);
    }
    return true;
}
}

MinifluxSource::MinifluxSource(const Store& store, AccountRecord account, std::shared_ptr<MinifluxKeyring> keys, QObject* parent)
    : Source(parent), m_store(store), m_version(store.dataVersion()), m_account(std::move(account)), m_keys(std::move(keys)) {
    m_client.setRequestGuard([this] { return isCurrent(); });
    connect(&store, &Store::accountsChanged, this, [this] {
        if (!isCurrent()) m_client.cancel();
    });
}

bool MinifluxSource::isCurrent() const {
    // PRAGMA data_version changes only for other connections, even when two
    // refreshes commit during the same clock second. Also check local rotations.
    const auto row = m_store.account(m_account.id);
    return row && row->kind == m_account.kind && row->authToken == m_account.authToken
        && row->endpoint == m_account.endpoint && row->username == m_account.username
        && m_version && m_store.dataVersion() == m_version;
}

void MinifluxSource::fetchSubscriptions(const QList<FeedRecord>&, Callback<SubscriptionSnapshot> done) {
    using Response = Result<SubscriptionSnapshot>;
    QtConcurrent::run([keys = m_keys, slot = MinifluxKeyring::slotFor(m_account)] {
        return keys->read(slot);
    }).then(this, [this, done](const QByteArray& key) {
        if (key.isEmpty()) return done(Response::failure("keyring: Unlock the keyring or sign in again."));
        m_client.authenticate(m_account.endpoint, key, [this, done](Result<QString> result) {
            if (!result.ok) return done(Response::failure(result.error));
            if (result.value != m_account.username)
                return done(Response::failure("auth: This key belongs to a different Miniflux user."));
            listSubscriptions(done);
        });
    });
}

void MinifluxSource::listSubscriptions(Callback<SubscriptionSnapshot> done) {
    // Miniflux returns whole arrays for these endpoints. Cross-check category
    // counts before considering a missing subscription a deletion.
    using Response = Result<SubscriptionSnapshot>;
    m_client.get("categories", QUrlQuery("counts=true"), [this, done](Result<QJsonDocument> categories) {
        if (!categories.ok) return done(Response::failure(categories.error));
        if (!completeList(categories.value)) return done(Response::failure("Invalid Miniflux categories."));
        m_client.get("feeds", {}, [this, done, categories](Result<QJsonDocument> feeds) {
            if (!feeds.ok) return done(Response::failure(feeds.error));
            if (!completeList(feeds.value)) return done(Response::failure("Invalid Miniflux feeds."));
            SubscriptionSnapshot snap;
            snap.authoritative = true;
            snap.atomicImport = true;
            QHash<QString, qint64> counts;
            for (const auto& value : categories.value.array()) {
                const auto row = value.toObject();
                FolderRecord folder;
                folder.remoteId = remoteId(row.value("id"));
                folder.title = row.value("title").toString();
                const auto count = row.value("feed_count").toInteger(-1);
                if (count < 0) return done(Response::failure("Invalid Miniflux feed count."));
                counts.insert(folder.remoteId, count);
                snap.folders << folder;
            }
            for (const auto& value : feeds.value.array()) {
                const auto row = value.toObject();
                const auto folder = remoteId(row.value("category").toObject().value("id"));
                FeedRecord feed;
                feed.remoteId = remoteId(row.value("id"));
                feed.url = row.value("feed_url").toString();
                feed.siteUrl = row.value("site_url").toString();
                feed.title = row.value("title").toString();
                if (counts.value(folder) <= 0 || !isWebUrl(QUrl(feed.url)))
                    return done(Response::failure("Invalid Miniflux subscription."));
                --counts[folder];
                m_feeds.insert(feed.remoteId);
                snap.feedFolderRemoteIds.insert(feed.remoteId, folder);
                snap.feeds << feed;
            }
            for (const auto remaining : std::as_const(counts))
                if (remaining != 0) return done(Response::failure("Incomplete Miniflux subscriptions."));
            done(Response::success(std::move(snap)));
        });
    });
}

void MinifluxSource::fetchItems(const QList<FeedRecord>&, const SyncCursor& cursor, Callback<ItemBatch> done) {
    m_since = cursor.lastSyncAt > 0 ? std::max<qint64>(0, cursor.lastSyncAt - 300)
                                   : cursor.startedAt - 30 * 86400;
    page(Stream::Unread, 0, -1, 0, std::move(done));
}

void MinifluxSource::page(Stream stream, int offset, int expected, qint64 previousId, Callback<ItemBatch> done) {
    QUrlQuery query;
    query.addQueryItem("order", "id");
    query.addQueryItem("direction", "asc");
    query.addQueryItem("limit", "100");
    query.addQueryItem("offset", QString::number(offset));
    if (stream == Stream::Unread) query.addQueryItem("status", "unread");
    if (stream == Stream::Starred) query.addQueryItem("starred", "true");
    if (stream == Stream::Recent) query.addQueryItem("changed_after", QString::number(m_since));
    m_client.get("entries", query, [this, stream, offset, expected, previousId, done](Result<QJsonDocument> response) {
        using Response = Result<ItemBatch>;
        if (!response.ok) return done(Response::failure(response.error));
        const auto body = response.value.object();
        const auto total = body.value("total").toInteger(-1);
        const auto entries = body.value("entries");
        const auto rows = entries.toArray();
        const auto next = offset + rows.size();
        if (total > 100000) return done(Response::failure("Miniflux import too large."));
        if (!entries.isArray() || total < next || (expected >= 0 && total != expected)
            || (rows.isEmpty() && next < total))
            return done(Response::failure("Incomplete Miniflux entry list."));
        auto last = previousId;
        for (const auto& value : rows) {
            const auto row = value.toObject();
            const auto id = row.value("id").toInteger();
            if (id <= last || !append(row, stream))
                return done(Response::failure("Invalid or inconsistent Miniflux entry."));
            last = id;
        }
        if (next < total) return page(stream, next, total, last, done);
        if (stream == Stream::Unread) return page(Stream::Starred, 0, -1, 0, done);
        if (stream == Stream::Starred) return page(Stream::Recent, 0, -1, 0, done);
        // A state change between streams can make a complete-looking list
        // contradict the other responses. Do not clear flags on that evidence.
        for (const auto& item : std::as_const(m_items.remoteArticles)) {
            if (item.isRead == m_state.unreadRemoteIds.contains(item.remoteId)
                || item.isStarred != m_state.starredRemoteIds.contains(item.remoteId))
                return done(Response::failure("Miniflux state changed during import. Refresh again."));
        }
        m_state.available = true;
        done(Response::success(std::move(m_items)));
    });
}

bool MinifluxSource::append(const QJsonObject& entry, Stream stream) {
    ArticleRecord a;
    a.remoteId = a.guid = remoteId(entry.value("id"));
    a.feedRemoteId = remoteId(entry.value("feed_id"));
    a.url = entry.value("url").toString();
    if (!isWebUrl(QUrl(a.url))) return false;
    const auto status = entry.value("status").toString();
    if (!m_feeds.contains(a.feedRemoteId) || (status != "read" && status != "unread")
        || !entry.value("starred").isBool()) return false;
    a.isRead = status == "read";
    a.isStarred = entry.value("starred").toBool();
    if (stream == Stream::Unread && a.isRead) return false;
    if (stream == Stream::Starred && !a.isStarred) return false;
    if (stream == Stream::Unread) m_state.unreadRemoteIds.insert(a.remoteId);
    if (stream == Stream::Starred) m_state.starredRemoteIds.insert(a.remoteId);
    const auto published = QDateTime::fromString(entry.value("published_at").toString(), Qt::ISODate);
    if (!published.isValid() || published.timeSpec() == Qt::LocalTime || !entry.value("title").isString()
        || !entry.value("content").isString()) return false;
    a.publishedAt = published.toSecsSinceEpoch();
    const auto prior = m_seen.constFind(a.remoteId);
    if (prior != m_seen.cend()) {
        const auto& existing = m_items.remoteArticles.at(*prior);
        return existing.feedRemoteId == a.feedRemoteId && existing.url == a.url
            && existing.publishedAt == a.publishedAt && existing.isRead == a.isRead && existing.isStarred == a.isStarred;
    }
    a.title = HtmlText::titleText(entry.value("title").toString());
    a.author = entry.value("author").toString();
    a.contentHtml = entry.value("content").toString();
    a.summary = HtmlText::summary(a.contentHtml);
    m_seen.insert(a.remoteId, m_items.remoteArticles.size());
    m_items.remoteArticles.append(std::move(a));
    return true;
}

void MinifluxSource::fetchStateIds(Callback<StateSnapshot> done) {
    done(Result<StateSnapshot>::success(std::move(m_state)));
}

}
