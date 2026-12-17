#include "Store.h"
#include "Url.h"
#include "parse/Opml.h"
#include <algorithm>
#include <map>
#include <tuple>

namespace rill {
namespace {

// OPML gives folders no IDs. Assign equal subtrees the same key regardless of
// sibling order. Child keys keep comparisons local even for deeply nested trees.
class BranchKeys {
    using Branch = std::tuple<QString, QStringList, QList<int>>;
    std::map<Branch, int> keys;

    QHash<int, int> shapes;

    int intern(const QString& title, QStringList urls, QList<int> children) {
        std::sort(children.begin(), children.end());
        return keys.try_emplace(Branch{title, std::move(urls), std::move(children)}, int(keys.size())).first->second;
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

public:
    QHash<qint64, int> stored;
    QHash<const OpmlFolder*, int> incoming;

    int index(const SubscriptionTree& tree, const FolderRecord& folder) {
        QStringList urls;
        for (const auto& feed : tree.feeds.value(folder.id)) urls << normalizeWebUrl(feed.url).toString();
        QList<int> children;
        for (const auto& child : tree.folders.value(folder.id)) children << index(tree, child);
        const int id = key(folder.title, std::move(urls), children);
        stored.insert(folder.id, id);
        return id;
    }

    int index(const OpmlFolder& folder, int depth = 1) {
        if (depth > kMaxFolderDepth) return -1;
        QStringList urls;
        for (const auto& feed : folder.feeds) urls << normalizeWebUrl(feed.xmlUrl).toString();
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
        // Reserve exact matches first. A feed already subscribed elsewhere stays
        // there, so match the remaining folder trees without URLs before using titles.
        QSet<qint64> matched;
        for (bool structureOnly : {false, true}) {
            const auto signature = [&](int id) { return structureOnly ? shapes.value(id) : id; };
            QHash<int, QList<qint64>> byBranch;
            for (const auto& f : existing)
                if (!matched.contains(f.id)) byBranch[signature(stored.value(f.id))].append(f.id);
            for (qsizetype i = 0; i < folders.size(); ++i) {
                if (ids[i]) continue;
                auto& available = byBranch[signature(incoming.value(&folders[i]))];
                if (!available.isEmpty()) {
                    ids[i] = available.takeFirst();
                    matched.insert(ids[i]);
                }
            }
        }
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
    QSet<QString> existing;
    for (const auto& feeds : tree.feeds)
        for (const auto& f : feeds) existing.insert(normalizeWebUrl(f.url).toString());

    for (const auto& folder : tree.folders.value(0)) keys.index(tree, folder);

    OpmlImportResult result;
    const auto add = [&](auto& self, qint64 parent, const QList<OpmlFeed>& feeds,
                         const QList<OpmlFolder>& folders) -> bool {
        for (const auto& feed : feeds) {
            const QString url = normalizeWebUrl(feed.xmlUrl).toString();
            if (url.isEmpty() || existing.contains(url)) { ++result.skipped; continue; }
            FeedRecord f; f.accountId = accountId; f.url = url; f.siteUrl = feed.htmlUrl; f.title = feed.title;
            if (parent) f.folderId = parent;
            if (!upsertFeed(f)) return false;
            existing.insert(url);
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
