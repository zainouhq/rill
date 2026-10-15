#pragma once
#include <QAbstractListModel>
#include <QSet>
#include "store/Store.h"

namespace rill {

class SidebarModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(qint64 accountFilter READ accountFilter WRITE setAccountFilter NOTIFY accountFilterChanged)
public:
    enum Roles { KindRole = Qt::UserRole + 1, TitleRole, UnreadCountRole, DepthRole, ItemIdRole, ViewKindRole,
                 IconPathRole, HasErrorRole, ErrorTextRole, AccountIdRole, ExpandedRole };

    struct Row {
        QString kind, title, iconPath, errorText;
        int unread = 0, depth = 0, viewKind = -1;
        qint64 itemId = 0, accountId = 0, folderId = 0;   // folderId: parent folder for depth-2 feeds
        bool expanded = true;
        bool operator==(const Row&) const = default;
    };

    explicit SidebarModel(Store& store, QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    qint64 accountFilter() const { return m_accountFilter; }
    void setAccountFilter(qint64 accountId);

    Q_INVOKABLE int rowForView(int viewKind, qint64 itemId) const;
    Q_INVOKABLE void toggleFolder(qint64 folderId);
    Q_INVOKABLE bool isCollapsed(qint64 folderId) const { return m_collapsed.contains(folderId); }
    Q_INVOKABLE int nextSelectableRow(int fromRow, int step) const;
    const QList<Row>& rows() const { return m_rows; }

public slots:
    void rebuild();
    void refreshCounts();

signals:
    void accountFilterChanged();

private:
    int countFor(const Row& row, const UnreadCounts& counts) const;
    QList<Row> childRows(const QList<FeedRecord>& feeds, qint64 folderId) const;
    QList<Row> buildRows();
    void onFeedStateChanged(qint64 feedId);

    Store& m_store;
    QList<Row> m_rows;
    QSet<qint64> m_collapsed;
    qint64 m_accountFilter = 0;
    qint64 m_readLaterAccount = 0;
};

}
