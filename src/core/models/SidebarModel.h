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

    // Starts in mode, pinned as setMode(mode) would.
    explicit SidebarModel(Store& store, ViewFilter mode = ViewFilter::All, QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    qint64 accountFilter() const { return m_accountFilter; }
    void setAccountFilter(qint64 accountId);

    // The Starred / Unread / All switch: retitles the top row, picks the badge counts and, outside
    // All, leaves out feeds (and the folders and accounts around them) with nothing to show. Every
    // call re-pins: rows shown are those with something to show now, and from then on any row that
    // has had something to show, so a feed read down to zero keeps its row until the next call.
    void setMode(ViewFilter mode);
    ViewFilter mode() const { return m_mode; }
    // Whether the mode shows this view's row (independent of collapsed folders and the account filter).
    bool shows(ViewKind kind, qint64 id) const;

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
    bool pin(const UnreadCounts& counts);       // adds feeds with something to show; true if any was new
    bool feedShown(qint64 feedId) const { return m_mode == ViewFilter::All || m_pinned.contains(feedId); }
    void onFeedStateChanged(qint64 feedId);

    Store& m_store;
    QList<Row> m_rows;
    QSet<qint64> m_collapsed;
    qint64 m_accountFilter = 0;
    qint64 m_readLaterAccount = 0;
    ViewFilter m_mode = ViewFilter::All;
    QSet<qint64> m_pinned;                      // feeds shown outside All mode
    QSet<qint64> m_shownFolders;                // folders with a pinned feed
};

}
