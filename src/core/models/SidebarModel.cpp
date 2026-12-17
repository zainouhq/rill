#include "SidebarModel.h"
#include "FeedTitle.h"
#include <algorithm>

namespace rill {

SidebarModel::SidebarModel(Store& store, ViewFilter mode, QObject* parent)
    : QAbstractListModel(parent), m_store(store), m_mode(mode) {
    connect(&m_store, &Store::feedsChanged, this, &SidebarModel::rebuild);
    connect(&m_store, &Store::accountsChanged, this, &SidebarModel::rebuild);
    connect(&m_store, &Store::articlesChanged, this, &SidebarModel::refreshCounts);
    connect(&m_store, &Store::feedStateChanged, this, &SidebarModel::onFeedStateChanged);
    rebuild();
}

int SidebarModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : m_rows.size(); }

QVariant SidebarModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= m_rows.size()) return {};
    const Row& r = m_rows[index.row()];
    switch (role) {
    case KindRole: return r.kind;
    case TitleRole: return r.title;
    case UnreadCountRole: return r.unread;
    case DepthRole: return r.depth;
    case ItemIdRole: return itemKey(r.itemId);
    case ViewKindRole: return r.viewKind;
    case IconPathRole: return r.iconPath;
    case HasErrorRole: return !r.errorText.isEmpty();
    case ErrorTextRole: return r.errorText;
    case AccountIdRole: return r.accountId;
    case ExpandedRole: return r.expanded;
    }
    return {};
}

QHash<int, QByteArray> SidebarModel::roleNames() const {
    return {{KindRole, "kind"}, {TitleRole, "title"}, {UnreadCountRole, "unreadCount"}, {DepthRole, "depth"},
            {ItemIdRole, "itemId"}, {ViewKindRole, "viewKind"}, {IconPathRole, "iconPath"},
            {HasErrorRole, "hasError"}, {ErrorTextRole, "errorText"}, {AccountIdRole, "accountId"},
            {ExpandedRole, "expanded"}};
}

void SidebarModel::setAccountFilter(qint64 accountId) {
    if (accountId == m_accountFilter) return;
    m_accountFilter = accountId;
    emit accountFilterChanged();
    rebuild();
}

void SidebarModel::setMode(ViewFilter mode) {
    m_mode = mode;
    m_heldKind = ViewKind::All;
    m_heldId = 0;
    rebuild();
}

void SidebarModel::setHeld(ViewKind kind, qint64 id) {
    if (kind == m_heldKind && id == m_heldId) return;
    m_heldKind = kind;
    m_heldId = id;
    if (shownSetChanged()) rebuild();
}

bool SidebarModel::contains(ViewKind kind, qint64 id) const {
    if (kind == ViewKind::Feed) return m_feedIds.contains(id);
    if (kind == ViewKind::Folder) return m_folderIds.contains(id);
    return true;
}

bool SidebarModel::shows(ViewKind kind, qint64 id) const {
    if (m_mode == ViewFilter::All) return true;
    if (kind == ViewKind::Feed) return m_shownFeeds.contains(id);
    if (kind == ViewKind::Folder) return m_shownFolders.contains(id);
    return true;
}

QSet<qint64> SidebarModel::withSomethingToShow(const UnreadCounts& counts) const {
    const auto& perFeed = m_mode == ViewFilter::Starred ? counts.starredPerFeed : counts.perFeed;
    QSet<qint64> out;
    for (auto it = perFeed.cbegin(); it != perFeed.cend(); ++it)
        if (it.value() > 0) out.insert(it.key());
    return out;
}

// A feed shows while it has something to show, is failing (so its error, Retry and Remove stay
// reachable) or is held; a folder while one of its feeds shows or it is held itself.
void SidebarModel::computeShown(QSet<qint64>& feeds, QSet<qint64>& folders) const {
    feeds = m_nonEmpty | m_failing;
    if (m_heldKind == ViewKind::Feed) feeds.insert(m_heldId);
    folders.clear();
    const auto showPath = [&](qint64 id) {
        while (id && !folders.contains(id)) {
            folders.insert(id);
            id = m_parentOf.value(id);
        }
    };
    for (const qint64 id : std::as_const(feeds)) showPath(m_folderOf.value(id));
    if (m_heldKind == ViewKind::Folder) showPath(m_heldId);
}

bool SidebarModel::shownSetChanged() const {
    if (m_mode == ViewFilter::All) return false;
    QSet<qint64> feeds, folders;
    computeShown(feeds, folders);
    return feeds != m_shownFeeds || folders != m_shownFolders;
}

int SidebarModel::rowForView(int viewKind, const QVariant& itemIdValue) const {
    const auto itemId = itemIdValue.toLongLong();
    for (int i = 0; i < m_rows.size(); ++i)
        if (m_rows[i].viewKind == viewKind && (viewKind < int(ViewKind::Folder) || m_rows[i].itemId == itemId)) return i;
    return -1;
}

int SidebarModel::hiddenParentRow(int viewKind, const QVariant& itemIdValue) const {
    const auto itemId = itemIdValue.toLongLong();
    if (viewKind != int(ViewKind::Feed) && viewKind != int(ViewKind::Folder)) return -1;
    auto id = viewKind == int(ViewKind::Feed) ? m_folderOf.value(itemId) : m_parentOf.value(itemId);
    // Several collapsed ancestors can be hiding the selection. Only the outermost is visible.
    qint64 visible = 0;
    for (int depth = 0; id && depth < kMaxFolderDepth; ++depth) {
        if (m_collapsed.contains(id)) visible = id;
        id = m_parentOf.value(id);
    }
    return visible ? rowForView(int(ViewKind::Folder), visible) : -1;
}

int SidebarModel::nextSelectableRow(int fromRow, int step) const {
    if (!step) return -1;
    for (int i = fromRow + step; i >= 0 && i < m_rows.size(); i += step)
        if (m_rows[i].viewKind >= 0) return i;
    return -1;
}

// Starred mode badges count starred articles, read or not; Unread and All count unread.
int SidebarModel::countFor(const Row& row, const UnreadCounts& counts) const {
    const bool starred = m_mode == ViewFilter::Starred;
    const auto& perAccount = starred ? counts.starredPerAccount : counts.perAccount;
    if (row.kind == "smart") {
        switch (ViewKind(row.viewKind)) {
        case ViewKind::All:
            return m_accountFilter ? perAccount.value(m_accountFilter) : starred ? counts.starred : counts.total;
        // Read Later rows belong to their own account, so any other filter leaves the view empty.
        case ViewKind::ReadLater:
            if (m_accountFilter != 0 && m_accountFilter != m_readLaterAccount) return 0;
            return starred ? counts.readLaterStarred : counts.readLater;
        default: return 0;
        }
    }
    if (row.kind == "folder") return (starred ? counts.starredPerFolder : counts.perFolder).value(row.itemId);
    if (row.kind == "feed") return (starred ? counts.starredPerFeed : counts.perFeed).value(row.itemId);
    if (row.kind == "account") return perAccount.value(row.accountId);
    return 0;
}

void SidebarModel::appendChildren(QList<Row>& rows, const SubscriptionTree& tree, qint64 parent, int depth) const {
    for (const auto& folder : tree.folders.value(parent)) {
        if (!shows(ViewKind::Folder, folder.id)) continue;
        Row r; r.kind = "folder"; r.title = folder.title; r.depth = depth; r.itemId = folder.id;
        r.viewKind = int(ViewKind::Folder); r.accountId = folder.accountId; r.folderId = parent;
        r.expanded = !m_collapsed.contains(folder.id);
        rows << r;
        if (r.expanded) appendChildren(rows, tree, folder.id, depth + 1);
    }
    for (const auto& f : tree.feeds.value(parent)) {
        if (!feedShown(f.id)) continue;
        Row r; r.kind = "feed"; r.title = displayTitle(f); r.depth = depth; r.itemId = f.id; r.viewKind = int(ViewKind::Feed);
        r.iconPath = f.iconPath; r.errorText = f.lastError; r.accountId = f.accountId; r.folderId = parent;
        rows << r;
    }
}

QList<SidebarModel::Row> SidebarModel::buildRows() {
    QList<Row> rows;
    const auto smart = [](const QString& title, ViewKind k) { Row r; r.kind = "smart"; r.title = title; r.viewKind = int(k); return r; };
    const QString top = m_mode == ViewFilter::Unread ? "All Unread" : m_mode == ViewFilter::Starred ? "All Starred" : "All Articles";
    rows << smart(top, ViewKind::All) << smart("Read Later", ViewKind::ReadLater);

    const auto counts = m_store.unreadCounts();
    m_nonEmpty = withSomethingToShow(counts);
    m_failing.clear();
    m_folderOf.clear();
    m_parentOf.clear();
    m_feedIds.clear();
    m_folderIds.clear();
    m_readLaterAccount = 0;
    const auto accounts = m_store.accounts();
    QHash<qint64, SubscriptionTree> trees;
    for (const auto& acc : accounts) {
        if (acc.kind == "readlater") { m_readLaterAccount = acc.id; continue; }
        const bool included = !m_accountFilter || acc.id == m_accountFilter;
        const auto tree = m_store.subscriptions(acc.id);
        for (auto [parent, children] : tree.folders.asKeyValueRange()) {
            for (const auto& folder : children) {
                if (included) m_folderIds.insert(folder.id);
                if (parent) m_parentOf.insert(folder.id, parent);
            }
        }
        for (auto [parent, feeds] : tree.feeds.asKeyValueRange()) {
            for (const auto& f : feeds) {
                if (included) m_feedIds.insert(f.id);
                if (!f.lastError.isEmpty()) m_failing.insert(f.id);
                if (parent) m_folderOf.insert(f.id, parent);
            }
        }
        if (included) trees.insert(acc.id, tree);
    }
    computeShown(m_shownFeeds, m_shownFolders);

    for (const auto& acc : accounts) {
        const auto tree = trees.constFind(acc.id);
        if (tree == trees.cend()) continue;
        QList<Row> body;
        appendChildren(body, *tree, 0, 1);
        if (body.isEmpty() && m_mode != ViewFilter::All) continue;   // no header over nothing
        Row header; header.kind = "account"; header.title = acc.name; header.accountId = acc.id;
        rows << header << body;
    }
    for (auto& r : rows) r.unread = countFor(r, counts);
    return rows;
}

void SidebarModel::rebuild() {
    QList<Row> rows = buildRows();
    // Every sync end and account toggle lands here. When the same rows come back in the same
    // order, update them in place: a reset scrolls the sidebar to the top and drops the highlight.
    const auto sameSlot = [](const Row& a, const Row& b) {
        return a.kind == b.kind && a.itemId == b.itemId && a.accountId == b.accountId && a.viewKind == b.viewKind && a.depth == b.depth;
    };
    if (rows.size() != m_rows.size() || !std::equal(rows.cbegin(), rows.cend(), m_rows.cbegin(), sameSlot)) {
        beginResetModel();
        m_rows = std::move(rows);
        endResetModel();
        return;
    }
    for (int i = 0; i < rows.size(); ++i) {
        if (rows[i] == m_rows[i]) continue;
        m_rows[i] = rows[i];
        emit dataChanged(index(i), index(i));
    }
}

void SidebarModel::refreshCounts() {
    const auto counts = m_store.unreadCounts();
    m_nonEmpty = withSomethingToShow(counts);
    if (shownSetChanged()) { rebuild(); return; }   // a feed gained or lost its last article to show
    for (int i = 0; i < m_rows.size(); ++i) {
        const int n = countFor(m_rows[i], counts);
        if (n == m_rows[i].unread) continue;
        m_rows[i].unread = n;
        emit dataChanged(index(i), index(i), {UnreadCountRole});
    }
}

void SidebarModel::onFeedStateChanged(qint64 feedId) {
    const auto feed = m_store.feed(feedId);
    if (!feed) return;
    if (feed->lastError.isEmpty()) m_failing.remove(feedId); else m_failing.insert(feedId);
    if (shownSetChanged()) { rebuild(); return; }   // failing, it shows; fixed, it may go
    for (int i = 0; i < m_rows.size(); ++i) {
        Row& r = m_rows[i];
        if (r.kind != "feed" || r.itemId != feedId) continue;
        if (r.errorText == feed->lastError && r.iconPath == feed->iconPath) return;
        r.errorText = feed->lastError;
        r.iconPath = feed->iconPath;
        emit dataChanged(index(i), index(i), {HasErrorRole, ErrorTextRole, IconPathRole});
        return;
    }
}

void SidebarModel::toggleFolder(const QVariant& folderIdValue) {
    const auto folderId = folderIdValue.toLongLong();
    int folderRow = -1;
    for (int i = 0; i < m_rows.size(); ++i)
        if (m_rows[i].kind == "folder" && m_rows[i].itemId == folderId) { folderRow = i; break; }
    if (folderRow < 0) return;
    Row& folder = m_rows[folderRow];
    if (folder.expanded) {
        int last = folderRow;
        while (last + 1 < m_rows.size() && m_rows[last + 1].depth > folder.depth) ++last;
        if (last > folderRow) {
            beginRemoveRows({}, folderRow + 1, last);
            m_rows.remove(folderRow + 1, last - folderRow);
            endRemoveRows();
        }
        m_collapsed.insert(folderId);
        m_rows[folderRow].expanded = false;
    } else {
        QList<Row> children;
        appendChildren(children, m_store.subscriptions(folder.accountId), folderId, folder.depth + 1);
        const auto counts = m_store.unreadCounts();
        for (auto& r : children) r.unread = countFor(r, counts);
        if (!children.isEmpty()) {
            beginInsertRows({}, folderRow + 1, folderRow + children.size());
            for (int i = 0; i < children.size(); ++i) m_rows.insert(folderRow + 1 + i, children[i]);
            endInsertRows();
        }
        m_collapsed.remove(folderId);
        m_rows[folderRow].expanded = true;
    }
    emit dataChanged(index(folderRow), index(folderRow), {ExpandedRole});
}

}
