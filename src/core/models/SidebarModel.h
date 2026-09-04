#pragma once
#include <QAbstractListModel>
#include "store/Store.h"

namespace rill {

class SidebarModel : public QAbstractListModel {
    Q_OBJECT
public:
    enum Roles { KindRole = Qt::UserRole + 1, TitleRole, UnreadCountRole, DepthRole, ItemIdRole, ViewKindRole,
                 IconPathRole, HasErrorRole, ErrorTextRole, AccountIdRole };

    struct Row {
        QString kind, title, iconPath, errorText;
        int unread = 0, depth = 0, viewKind = -1;
        qint64 itemId = 0, accountId = 0;
    };

    explicit SidebarModel(Store& store, QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE int rowForView(int viewKind, qint64 itemId) const;
    const QList<Row>& rows() const { return m_rows; }

public slots:
    void rebuild();
    void refreshCounts();

private:
    int countFor(const Row& row, const UnreadCounts& counts) const;

    Store& m_store;
    QList<Row> m_rows;
};

}
