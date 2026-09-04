#pragma once
#include <QAbstractListModel>
#include "store/Store.h"

namespace rill {

class AccountsModel : public QAbstractListModel {
    Q_OBJECT
public:
    enum Roles { AccountIdRole = Qt::UserRole + 1, NameRole, KindRole, UnreadCountRole };
    struct Row { qint64 accountId = 0; QString name, kind; int unread = 0; };

    explicit AccountsModel(Store& store, QObject* parent = nullptr);
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    Q_INVOKABLE int rowForAccount(qint64 accountId) const;

public slots:
    void rebuild();
    void refreshCounts();

private:
    Store& m_store;
    QList<Row> m_rows;
};

}
