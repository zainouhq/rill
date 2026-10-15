#include "SidebarModel.h"
#include "FeedTitle.h"
#include <algorithm>

namespace rill {

SidebarModel::SidebarModel(Store& store, QObject* parent) : QAbstractListModel(parent), m_store(store) {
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
    case ItemIdRole: return r.itemId;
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

int SidebarModel::rowForView(int viewKind, qint64 itemId) const {
    for (int i = 0; i < m_rows.size(); ++i)
        if (m_rows[i].viewKind == viewKind && (viewKind < int(ViewKind::Folder) || m_rows[i].itemId == itemId)) return i;
    return -1;
}

int SidebarModel::nextSelectableRow(int fromRow, int step) const {
    for (int i = fromRow + step; i >= 0 && i < m_rows.size(); i += step)
        if (m_rows[i].viewKind >= 0) return i;
    return -1;
}

int SidebarModel::countFor(const Row& row, const UnreadCounts& counts) const {
    if (row.kind == "smart") {
        switch (ViewKind(row.viewKind)) {
        case ViewKind::Unread: case ViewKind::All:
            return m_accountFilter ? counts.perAccount.value(m_accountFilter) : counts.total;
        case ViewKind::Starred: return m_accountFilter ? counts.starredPerAccount.value(m_accountFilter) : counts.starred;
        // Read Later rows belong to their own account, so any other filter leaves the view empty.
        case ViewKind::ReadLater: return m_accountFilter == 0 || m_accountFilter == m_readLaterAccount ? counts.readLater : 0;
        default: return 0;
        }
    }
    if (row.kind == "folder") return counts.perFolder.value(row.itemId);
    if (row.kind == "feed") return counts.perFeed.value(row.itemId);
    if (row.kind == "account") return counts.perAccount.value(row.accountId);
    return 0;
}

QList<SidebarModel::Row> SidebarModel::childRows(const QList<FeedRecord>& feeds, qint64 folderId) const {
    QList<Row> out;
    for (const auto& f : feeds) {
        if (!f.folderId || *f.folderId != folderId) continue;
        Row r; r.kind = "feed"; r.title = displayTitle(f); r.depth = 2; r.itemId = f.id; r.viewKind = int(ViewKind::Feed);
        r.iconPath = f.iconPath; r.errorText = f.lastError; r.accountId = f.accountId; r.folderId = folderId;
        out << r;
    }
    return out;
}

QList<SidebarModel::Row> SidebarModel::buildRows() {
    QList<Row> rows;
    const auto smart = [](const QString& title, ViewKind k) { Row r; r.kind = "smart"; r.title = title; r.viewKind = int(k); return r; };
    rows << smart("Unread", ViewKind::Unread) << smart("Starred", ViewKind::Starred)
         << smart("Read Later", ViewKind::ReadLater) << smart("All", ViewKind::All);

    m_readLaterAccount = 0;
    for (const auto& acc : m_store.accounts()) {
        if (acc.kind == "readlater") { m_readLaterAccount = acc.id; continue; }
        if (m_accountFilter != 0 && acc.id != m_accountFilter) continue;
        Row header; header.kind = "account"; header.title = acc.name; header.accountId = acc.id;
        rows << header;
        const auto feeds = m_store.feeds(acc.id);
        for (const auto& folder : m_store.folders(acc.id)) {
            Row fr; fr.kind = "folder"; fr.title = folder.title; fr.depth = 1; fr.itemId = folder.id;
            fr.viewKind = int(ViewKind::Folder); fr.accountId = acc.id; fr.expanded = !m_collapsed.contains(folder.id);
            rows << fr;
            if (fr.expanded) rows << childRows(feeds, folder.id);
        }
        for (const auto& f : feeds) {
            if (f.folderId) continue;
            Row r; r.kind = "feed"; r.title = displayTitle(f); r.depth = 1; r.itemId = f.id; r.viewKind = int(ViewKind::Feed);
            r.iconPath = f.iconPath; r.errorText = f.lastError; r.accountId = f.accountId;
            rows << r;
        }
    }
    const auto counts = m_store.unreadCounts();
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

void SidebarModel::toggleFolder(qint64 folderId) {
    int folderRow = -1;
    for (int i = 0; i < m_rows.size(); ++i)
        if (m_rows[i].kind == "folder" && m_rows[i].itemId == folderId) { folderRow = i; break; }
    if (folderRow < 0) return;
    Row& folder = m_rows[folderRow];
    if (folder.expanded) {
        int last = folderRow;
        while (last + 1 < m_rows.size() && m_rows[last + 1].kind == "feed" && m_rows[last + 1].folderId == folderId) ++last;
        if (last > folderRow) {
            beginRemoveRows({}, folderRow + 1, last);
            m_rows.remove(folderRow + 1, last - folderRow);
            endRemoveRows();
        }
        m_collapsed.insert(folderId);
        m_rows[folderRow].expanded = false;
    } else {
        QList<Row> children = childRows(m_store.feeds(folder.accountId), folderId);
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
