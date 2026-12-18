#include "Store.h"
#include "Url.h"
#include "parse/Opml.h"
#include <algorithm>
#include <map>
#include <tuple>
#include <utility>

namespace rill {
namespace {

// OPML gives folders no IDs. Assign equal subtrees the same key regardless of
// sibling order. Child keys keep comparisons local even for deeply nested trees.
class BranchKeys {
    using Branch = std::tuple<QString, QStringList, QList<int>>;
    std::map<Branch, int> keys;

    QHash<int, int> shapes;
    // The map owns the keys and keeps their addresses stable across insertions.
    QList<const Branch*> branches;

    int intern(const QString& title, QStringList urls, QList<int> children) {
        std::sort(children.begin(), children.end());
        const auto [it, added] = keys.try_emplace(Branch{title, std::move(urls), std::move(children)}, int(keys.size()));
        if (added) branches.append(&it->first);
        return it->second;
    }

    int key(const QString& title, QStringList urls, const QList<int>& children) {
        urls.removeAll(QString());
        urls.removeDuplicates();
        urls.sort();
        const int id = intern(title, std::move(urls), children);
        if (!shapes.contains(id)) {
            QList<int> childShapes;
            for (int child : children) childShapes << shapes.value(child);
            shapes.insert(id, intern(title, {}, std::move(childShapes)));
        }
        return id;
    }

    template<class Visit>
    void visitUrls(int key, const Visit& visit) const {
        const auto& [title, urls, children] = *branches.at(key);
        for (const auto& url : urls) visit(url);
        for (int child : children) visitUrls(child, visit);
    }

    // OPML edits can change both content and order. Only claim a sibling when
    // the shared URLs point to a unique match in both directions.
    void matchEdited(const QList<FolderRecord>& existing, const QList<OpmlFolder>& folders,
                     QList<qint64>& ids, QSet<qint64>& matched) const {
        struct Occurrence { qint64 owner; qsizetype incomingIndex = -1; };
        QHash<QPair<QString, QString>, Occurrence> owners;
        for (const auto& f : existing) {
            if (matched.contains(f.id)) continue;
            visitUrls(stored.value(f.id), [&](const QString& url) {
                auto [it, added] = owners.tryEmplace({f.title, url}, Occurrence{f.id});
                if (!added && it->owner != f.id) it->owner = 0;
            });
        }
        for (qsizetype i = 0; i < folders.size(); ++i) {
            if (ids[i]) continue;
            visitUrls(incoming.value(&folders[i]), [&](const QString& url) {
                auto it = owners.find({folders[i].title, url});
                if (it == owners.end()) return;
                // The importer keeps a shared subscription in only one branch.
                // Its location cannot distinguish the siblings on reimport.
                if (it->incomingIndex >= 0 && it->incomingIndex != i) it->owner = 0;
                it->incomingIndex = i;
            });
        }
        QHash<qint64, qsizetype> claims;
        QList<qint64> candidates(folders.size(), 0);
        for (const auto& [owner, i] : std::as_const(owners)) {
            if (!owner || i < 0) continue;
            auto [it, added] = claims.tryEmplace(owner, i);
            if (!added && it.value() != i) it.value() = -1;
            if (!candidates[i]) candidates[i] = owner;
            else if (candidates[i] != owner) candidates[i] = -1;
        }
        for (qsizetype i = 0; i < folders.size(); ++i) {
            if (candidates[i] > 0 && claims.value(candidates[i]) == i) {
                ids[i] = candidates[i];
                matched.insert(ids[i]);
            }
        }
    }

public:
    QHash<qint64, int> stored;
    QHash<const OpmlFolder*, int> incoming;

    int index(const SubscriptionTree& tree, const FolderRecord& folder) {
        QStringList urls;
        for (const auto& feed : tree.feeds.value(folder.id)) urls << subscriptionUrl(feed.url).toString();
        QList<int> children;
        for (const auto& child : tree.folders.value(folder.id)) children << index(tree, child);
        const int id = key(folder.title, std::move(urls), children);
        stored.insert(folder.id, id);
        return id;
    }

    int index(const OpmlFolder& folder, int depth = 1) {
        if (depth > kMaxFolderDepth) return -1;
        QStringList urls;
        for (const auto& feed : folder.feeds) urls << subscriptionUrl(feed.xmlUrl).toString();
        QList<int> children;
        for (const auto& child : folder.children) {
            const int childKey = index(child, depth + 1);
            if (childKey < 0) return -1;
            children << childKey;
        }
        const int id = key(folder.title, std::move(urls), children);
        incoming.insert(&folder, id);
        return id;
    }

    QList<qint64> match(const QList<FolderRecord>& existing, const QList<OpmlFolder>& folders) const {
        QList<qint64> ids(folders.size(), 0);
        if (existing.isEmpty()) return ids;
        QSet<qint64> matched;
        enum class Pass { Exact, UniqueShape, Shape };
        const auto matchBranches = [&](Pass pass) {
            const auto signature = [&](int id) { return pass == Pass::Exact ? id : shapes.value(id); };
            QHash<int, int> counts;
            if (pass == Pass::UniqueShape) {
                for (qsizetype i = 0; i < folders.size(); ++i)
                    if (!ids[i]) ++counts[signature(incoming.value(&folders[i]))];
            }
            QHash<int, QList<qint64>> byBranch;
            for (const auto& f : existing)
                if (!matched.contains(f.id)) byBranch[signature(stored.value(f.id))].append(f.id);
            for (qsizetype i = 0; i < folders.size(); ++i) {
                if (ids[i]) continue;
                const auto key = signature(incoming.value(&folders[i]));
                auto& available = byBranch[key];
                if (pass == Pass::UniqueShape && (counts.value(key) != 1 || available.size() != 1)) continue;
                if (!available.isEmpty()) {
                    ids[i] = available.takeFirst();
                    matched.insert(ids[i]);
                }
            }
        };
        matchBranches(Pass::Exact);
        // A shared URL may have been stored under only one sibling. Preserve
        // distinct child trees before using URLs to tell similar trees apart.
        matchBranches(Pass::UniqueShape);
        matchEdited(existing, folders, ids, matched);
        matchBranches(Pass::Shape);
        QHash<QString, QList<qint64>> byTitle;
        for (const auto& f : existing)
            if (!matched.contains(f.id)) byTitle[f.title].append(f.id);
        for (qsizetype i = 0; i < folders.size(); ++i) {
            auto& available = byTitle[folders[i].title];
            if (!ids[i] && !available.isEmpty()) ids[i] = available.takeFirst();
        }
        return ids;
    }
};

} // namespace

std::optional<OpmlImportResult> Store::importOpml(qint64 accountId, const OpmlDocument& doc) {
    const auto owner = account(accountId);
    if (!owner || owner->kind != "local" || m_bulkDepth) return std::nullopt;
    BranchKeys keys;
    for (const auto& folder : doc.folders)
        if (keys.index(folder) < 0) return std::nullopt;

    if (!beginBulk()) return std::nullopt;
    const auto tree = subscriptions(accountId);
    QSet<QByteArray> existing;
    for (const auto& feeds : tree.feeds) {
        for (const auto& f : feeds) {
            existing.insert(subscriptionHash(subscriptionUrl(f.url)));
            if (!f.resolvedUrlHash.isEmpty()) existing.insert(f.resolvedUrlHash);
        }
    }

    for (const auto& folder : tree.folders.value(0)) keys.index(tree, folder);

    OpmlImportResult result;
    const auto add = [&](auto& self, qint64 parent, const QList<OpmlFeed>& feeds,
                         const QList<OpmlFolder>& folders) -> bool {
        for (const auto& feed : feeds) {
            const auto url = subscriptionUrl(feed.xmlUrl);
            const auto identity = subscriptionHash(url);
            const auto legacy = legacyRootHash(url);
            if (url.isEmpty() || existing.contains(identity) || (!legacy.isEmpty() && existing.contains(legacy))) {
                ++result.skipped;
                continue;
            }
            FeedRecord f; f.accountId = accountId; f.url = url.toString(); f.siteUrl = feed.htmlUrl; f.title = feed.title;
            if (parent) f.folderId = parent;
            if (!upsertFeed(f)) return false;
            existing.insert(identity);
            ++result.imported;
        }
        if (folders.isEmpty()) return true;
        const auto ids = keys.match(tree.folders.value(parent), folders);
        for (qsizetype i = 0; i < folders.size(); ++i) {
            const auto& folder = folders[i];
            auto id = ids[i];
            if (!id) {
                FolderRecord f; f.accountId = accountId; f.title = folder.title;
                if (parent) f.parentId = parent;
                id = insertFolder(f);
                if (!id) return false;
            }
            ++result.folders;
            if (!self(self, id, folder.feeds, folder.children)) return false;
        }
        return true;
    };
    const bool saved = add(add, 0, doc.rootFeeds, doc.folders);
    if (!endBulk(saved)) return std::nullopt;
    return result;
}

}
