#include "AccountsModel.h"
#include <algorithm>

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
    case LastErrorRole: return r.lastError;
    case LastSyncAtRole: return r.lastSyncAt;
    }
    return {};
}

QHash<int, QByteArray> AccountsModel::roleNames() const {
    return {{AccountIdRole, "accountId"}, {NameRole, "name"}, {KindRole, "kind"}, {UnreadCountRole, "unreadCount"},
            {LastErrorRole, "lastError"}, {LastSyncAtRole, "lastSyncAt"}};
}

int AccountsModel::rowForAccount(qint64 accountId) const {
    for (int i = 0; i < m_rows.size(); ++i) if (m_rows[i].accountId == accountId) return i;
    return -1;
}

// Keep Settings delegates (and keyboard focus) alive across unread and sync updates.
QVariantList AccountsModel::settingsRows(bool remote) const {
    QVariantList rows;
    for (const auto& r : m_rows) {
        const bool local = r.kind == "local" || r.kind == "readlater";
        if (!r.accountId || local == remote) continue;
        rows.append(QVariantMap{{"accountId", r.accountId}, {"kind", r.kind}, {"name", r.name}});
    }
    return rows;
}

void AccountsModel::rebuild() {
    QList<Row> rows;
    Row all; all.name = "All accounts"; all.kind = "all";
    rows << all;
    for (const auto& acc : m_store.accounts()) {
        Row r; r.accountId = acc.id; r.name = acc.name; r.kind = acc.kind; r.lastError = acc.lastError; r.lastSyncAt = acc.lastSyncAt;
        rows << r;
    }
    const auto counts = m_store.unreadCounts(m_includeHidden);
    for (auto& r : rows) r.unread = r.accountId == 0 ? counts.total : counts.perAccount.value(r.accountId);
    // Sync ends and settings toggles rewrite account rows without adding or removing any: update
    // those in place so the list doesn't flicker and its highlight stays put. A sync result still
    // changes the row (lastError/lastSyncAt), which is what tells delegates to re-read details.
    const auto sameId = [](const Row& a, const Row& b) { return a.accountId == b.accountId; };
    if (rows.size() != m_rows.size() || !std::equal(rows.cbegin(), rows.cend(), m_rows.cbegin(), sameId)) {
        beginResetModel();
        m_rows = std::move(rows);
        endResetModel();
        emit accountsChanged();
        return;
    }
    bool renamed = false;
    for (int i = 0; i < rows.size(); ++i) {
        if (rows[i] == m_rows[i]) continue;
        renamed |= rows[i].name != m_rows[i].name || rows[i].kind != m_rows[i].kind;
        m_rows[i] = rows[i];
        emit dataChanged(index(i), index(i));
    }
    if (renamed) emit accountsChanged();
}

void AccountsModel::refreshCounts() {
    const auto counts = m_store.unreadCounts(m_includeHidden);
    for (int i = 0; i < m_rows.size(); ++i) {
        const int n = m_rows[i].accountId == 0 ? counts.total : counts.perAccount.value(m_rows[i].accountId);
        if (n == m_rows[i].unread) continue;
        m_rows[i].unread = n;
        emit dataChanged(index(i), index(i), {UnreadCountRole});
    }
}

void AccountsModel::setIncludeHidden(bool include) {
    if (include == m_includeHidden) return;
    m_includeHidden = include;
    rebuild();
}

}
