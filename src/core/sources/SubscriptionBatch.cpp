#include "SubscriptionBatch.h"
#include "Url.h"
#include <algorithm>

namespace rill {
namespace {
QByteArray requested(const SubscriptionChange& change) { return subscriptionHash(subscriptionUrl(change.url)); }

// The address asked for, then where it led.
QList<QByteArray> addresses(const SubscriptionChange& change) {
    QList<QByteArray> hashes{requested(change)};
    hashes += change.redirectHashes;
    if (!change.resolvedUrlHash.isEmpty()) hashes << change.resolvedUrlHash;
    return hashes;
}

QByteArray address(const FeedRecord& feed) { return subscriptionHash(subscriptionUrl(feed.url)); }
}

void SubscriptionBatch::Ways::insert(const SubscriptionChange& change) {
    const auto way = addresses(change);
    asked.insert(way.first());
    ends.insert(way.last());
    for (const auto& hash : way) stops.insert(hash);
}

bool SubscriptionBatch::Ways::meet(const SubscriptionChange& change) const {
    const auto way = addresses(change);
    return stops.contains(way.first()) || ends.contains(way.last())
        || std::any_of(way.cbegin(), way.cend(), [this](const QByteArray& hash) { return asked.contains(hash); });
}

void SubscriptionBatch::start() {
    m_listing.reset();
    m_listed.clear();
    m_before.reset();
    m_added.clear();
    m_ways = {};
    m_lost.clear();
}

void SubscriptionBatch::setListing(SubscriptionSnapshot listing) {
    if (!m_before) {
        m_before.emplace();
        for (const auto& feed : std::as_const(listing.feeds)) m_before->insert(feed.remoteId);
    }
    m_listed.clear();
    for (const auto& feed : std::as_const(listing.feeds)) m_listed.insert(address(feed));
    m_listing = std::move(listing);
}

bool SubscriptionBatch::covers(const QSet<QString>& remoteIds) const {
    if (!m_listing) return false;
    auto missing = remoteIds;
    for (const auto& feed : m_listing->feeds) missing.remove(feed.remoteId);
    return missing.isEmpty();
}

bool SubscriptionBatch::lists(const SubscriptionChange& change) const {
    const auto way = addresses(change);
    return m_ways.meet(change)
        || std::any_of(way.cbegin(), way.cend(), [this](const QByteArray& hash) { return m_listed.contains(hash); });
}

void SubscriptionBatch::add(const SubscriptionChange& change, const QString& remoteId, const QString& folderRemoteId) {
    m_added.insert(requested(change), remoteId);
    m_ways.insert(change);
    if (!folderRemoteId.isEmpty()) m_filled.insert(folderRemoteId);
    if (!m_listing || remoteId.isEmpty() || covers({remoteId})) return;
    FeedRecord feed;
    feed.remoteId = remoteId;
    feed.url = change.url;
    m_listing->feeds << feed;
    if (!folderRemoteId.isEmpty()) m_listing->feedFolderRemoteIds.insert(remoteId, folderRemoteId);
}

bool SubscriptionBatch::added(const SubscriptionChange& change) const { return m_added.contains(requested(change)); }

void SubscriptionBatch::lost(const SubscriptionChange& change) { m_lost.insert(requested(change)); }

void SubscriptionBatch::addCategory(const QString& remoteId, const QString& title) {
    m_categories.insert(remoteId, title);
    if (!m_listing) return;
    for (const auto& folder : std::as_const(m_listing->folders))
        if (folder.remoteId == remoteId) return;
    FolderRecord folder;
    folder.remoteId = remoteId;
    folder.title = title;
    m_listing->folders << folder;
}

QList<SubscriptionBatch::Outcome> SubscriptionBatch::settle(const QList<SubscriptionChange>& sent,
                                                            const SubscriptionSnapshot& now) const {
    using State = Outcome::State;
    QHash<QString, const FeedRecord*> byId;
    QHash<QByteArray, const FeedRecord*> byAddress;
    for (const auto& feed : now.feeds) {
        byId.insert(feed.remoteId, &feed);
        byAddress.insert(address(feed), &feed);
    }
    QHash<QString, const FolderRecord*> folders;
    for (const auto& folder : now.folders) folders.insert(folder.remoteId, &folder);
    const auto elsewhere = [&](const SubscriptionChange& change, const FeedRecord& feed) -> std::optional<QString> {
        const auto name = change.category.trimmed();
        if (name.isEmpty()) return {};
        const auto* folder = folders.value(now.feedFolderRemoteIds.value(feed.remoteId));
        const auto same = [](const QString& a, const QString& b) { return a.compare(b, Qt::CaseInsensitive) == 0; };
        if (folder && (same(folder->title, name) || same(folder->remoteId, "user/-/label/" + name))) return {};
        return folder ? folder->title : QStringLiteral("");
    };

    QList<Outcome> outcomes(sent.size());
    QSet<QString> claimed;
    Ways known;
    for (qsizetype i = 0; i < sent.size(); ++i) {
        const auto way = addresses(sent[i]);
        const FeedRecord* feed = byId.value(m_added.value(way.first()));
        for (qsizetype hop = 0; !feed && hop < way.size(); ++hop) feed = byAddress.value(way[hop]);
        if (!feed) continue;
        claimed.insert(feed->remoteId);
        known.insert(sent[i]);
        const bool ours = added(sent[i]) || m_lost.contains(way.first());
        if (!ours || (m_before && m_before->contains(feed->remoteId))) outcomes[i].state = State::Existing;
        else outcomes[i] = {State::Added, elsewhere(sent[i], *feed), feed->title};
    }

    // FreshRSS does not name the feed it made. It may keep a redirect target Rill never saw, so a
    // request it confirmed is one of the new feeds no other request explains.
    QList<qsizetype> unexplained;
    for (qsizetype i = 0; i < sent.size(); ++i)
        if (outcomes[i].state == State::Missing && added(sent[i]) && m_added.value(requested(sent[i])).isEmpty()) unexplained << i;
    QList<const FeedRecord*> strangers;
    for (const auto& feed : now.feeds)
        if (!claimed.contains(feed.remoteId) && !(m_before && m_before->contains(feed.remoteId))) strangers << &feed;
    if (strangers.size() >= unexplained.size()) {
        for (const auto i : std::as_const(unexplained)) {
            known.insert(sent[i]);
            outcomes[i].state = State::Added;
            if (unexplained.size() == 1 && strangers.size() == 1) outcomes[i].elsewhere = elsewhere(sent[i], *strangers.first());
        }
    }
    // An alias of one of these feeds, which the server keeps under an address the alias does not pass.
    for (qsizetype i = 0; i < sent.size(); ++i)
        if (outcomes[i].state == State::Missing && !added(sent[i]) && known.meet(sent[i])) outcomes[i].state = State::Existing;
    return outcomes;
}

QStringList SubscriptionBatch::emptyCategories(const SubscriptionSnapshot& now) const {
    const QSet<QString> used(now.feedFolderRemoteIds.cbegin(), now.feedFolderRemoteIds.cend());
    QStringList titles;
    for (const auto& folder : now.folders)
        if (m_categories.contains(folder.remoteId) && !used.contains(folder.remoteId)) titles << folder.title;
    return titles;
}

QStringList SubscriptionBatch::unfilledCategories() const {
    QStringList titles;
    for (auto it = m_categories.cbegin(); it != m_categories.cend(); ++it)
        if (!m_filled.contains(it.key())) titles << it.value();
    titles.sort();
    return titles;
}

}
