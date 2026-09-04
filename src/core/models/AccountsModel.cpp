#include "AccountsModel.h"

namespace rill {

AccountsModel::AccountsModel(Store& store, QObject* parent) : QAbstractListModel(parent), m_store(store) {
    connect(&m_store, &Store::accountsChanged, this, &AccountsModel::rebuild);
    connect(&m_store, &Store::feedsChanged, this, &AccountsModel::rebuild);
    connect(&m_store, &Store::articlesChanged, this, &AccountsModel::refreshCounts);
    rebuild();
}

int AccountsModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : m_rows.size(); }

QVariant AccountsModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= m_rows.size()) return {};
    const Row& r = m_rows[index.row()];
    switch (role) {
    case AccountIdRole: return r.accountId;
    case NameRole: return r.name;
    case KindRole: return r.kind;
    case UnreadCountRole: return r.unread;
    }
    return {};
}

QHash<int, QByteArray> AccountsModel::roleNames() const {
    return {{AccountIdRole, "accountId"}, {NameRole, "name"}, {KindRole, "kind"}, {UnreadCountRole, "unreadCount"}};
}

int AccountsModel::rowForAccount(qint64 accountId) const {
    for (int i = 0; i < m_rows.size(); ++i) if (m_rows[i].accountId == accountId) return i;
    return -1;
}

void AccountsModel::rebuild() {
    beginResetModel();
    m_rows.clear();
    Row all; all.name = "All accounts"; all.kind = "all";
    m_rows << all;
    for (const auto& acc : m_store.accounts()) {
        Row r; r.accountId = acc.id; r.name = acc.name; r.kind = acc.kind;
        m_rows << r;
    }
    const auto counts = m_store.unreadCounts();
    for (auto& r : m_rows) r.unread = r.accountId == 0 ? counts.total : counts.perAccount.value(r.accountId);
    endResetModel();
}

void AccountsModel::refreshCounts() {
    const auto counts = m_store.unreadCounts();
    for (int i = 0; i < m_rows.size(); ++i) {
        const int n = m_rows[i].accountId == 0 ? counts.total : counts.perAccount.value(m_rows[i].accountId);
        if (n == m_rows[i].unread) continue;
        m_rows[i].unread = n;
        emit dataChanged(index(i), index(i), {UnreadCountRole});
    }
}

}
