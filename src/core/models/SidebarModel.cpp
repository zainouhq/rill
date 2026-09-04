#include "SidebarModel.h"
#include "FeedTitle.h"

namespace rill {

SidebarModel::SidebarModel(Store& store, QObject* parent) : QAbstractListModel(parent), m_store(store) {
    connect(&m_store, &Store::feedsChanged, this, &SidebarModel::rebuild);
    connect(&m_store, &Store::articlesChanged, this, &SidebarModel::refreshCounts);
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
    }
    return {};
}

QHash<int, QByteArray> SidebarModel::roleNames() const {
    return {{KindRole, "kind"}, {TitleRole, "title"}, {UnreadCountRole, "unreadCount"}, {DepthRole, "depth"},
            {ItemIdRole, "itemId"}, {ViewKindRole, "viewKind"}, {IconPathRole, "iconPath"},
            {HasErrorRole, "hasError"}, {ErrorTextRole, "errorText"}, {AccountIdRole, "accountId"}};
}

int SidebarModel::rowForView(int viewKind, qint64 itemId) const {
    for (int i = 0; i < m_rows.size(); ++i)
        if (m_rows[i].viewKind == viewKind && (viewKind < int(ViewKind::Folder) || m_rows[i].itemId == itemId)) return i;
    return -1;
}

int SidebarModel::countFor(const Row& row, const UnreadCounts& counts) const {
    if (row.kind == "smart") {
        switch (ViewKind(row.viewKind)) {
        case ViewKind::Unread: case ViewKind::All: return counts.total;
        case ViewKind::Starred: return counts.starred;
        case ViewKind::ReadLater: return counts.readLater;
        default: return 0;
        }
    }
    if (row.kind == "folder") return counts.perFolder.value(row.itemId);
    if (row.kind == "feed") return counts.perFeed.value(row.itemId);
    if (row.kind == "account") {
        int sum = 0;
        for (const auto& f : m_store.feeds(row.accountId)) sum += counts.perFeed.value(f.id);
        return sum;
    }
    return 0;
}

void SidebarModel::rebuild() {
    beginResetModel();
    m_rows.clear();
    const auto smart = [](const QString& title, ViewKind k) { Row r; r.kind = "smart"; r.title = title; r.viewKind = int(k); return r; };
    m_rows << smart("Unread", ViewKind::Unread) << smart("Starred", ViewKind::Starred)
           << smart("Read Later", ViewKind::ReadLater) << smart("All", ViewKind::All);

    const auto feedRow = [](const FeedRecord& f, int depth) {
        Row r; r.kind = "feed"; r.title = displayTitle(f); r.depth = depth; r.itemId = f.id; r.viewKind = int(ViewKind::Feed);
        r.iconPath = f.iconPath; r.errorText = f.lastError; r.accountId = f.accountId; return r;
    };
    for (const auto& acc : m_store.accounts()) {
        if (acc.kind == "readlater") continue;
        Row header; header.kind = "account"; header.title = acc.name; header.accountId = acc.id;
        m_rows << header;
        const auto feeds = m_store.feeds(acc.id);
        for (const auto& folder : m_store.folders(acc.id)) {
            Row fr; fr.kind = "folder"; fr.title = folder.title; fr.depth = 1; fr.itemId = folder.id;
            fr.viewKind = int(ViewKind::Folder); fr.accountId = acc.id;
            m_rows << fr;
            for (const auto& f : feeds) if (f.folderId && *f.folderId == folder.id) m_rows << feedRow(f, 2);
        }
        for (const auto& f : feeds) if (!f.folderId) m_rows << feedRow(f, 1);
    }
    const auto counts = m_store.unreadCounts();
    for (auto& r : m_rows) r.unread = countFor(r, counts);
    endResetModel();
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

}
