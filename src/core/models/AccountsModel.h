#pragma once
#include <QAbstractListModel>
#include "store/Store.h"

namespace rill {

class AccountsModel : public QAbstractListModel {
    Q_OBJECT
public:
    enum Roles { AccountIdRole = Qt::UserRole + 1, NameRole, KindRole, UnreadCountRole, LastErrorRole, LastSyncAtRole };
    struct Row {
        qint64 accountId = 0, lastSyncAt = 0;
        QString name, kind, lastError;
        int unread = 0;
        bool operator==(const Row&) const = default;
    };

    explicit AccountsModel(Store& store, QObject* parent = nullptr);
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    Q_INVOKABLE int rowForAccount(qint64 accountId) const;

    // Count articles that rules hide too, as the list does while it shows them.
    void setIncludeHidden(bool include);

public slots:
    void rebuild();
    void refreshCounts();

private:
    Store& m_store;
    bool m_includeHidden = false;
    QList<Row> m_rows;
};

}
