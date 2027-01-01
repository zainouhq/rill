#pragma once
#include <QAbstractListModel>
#include <QSet>
#include "store/Store.h"
#include "ItemKey.h"

namespace rill {

class SidebarModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(qint64 accountFilter READ accountFilter WRITE setAccountFilter NOTIFY accountFilterChanged)
    Q_PROPERTY(QString heldTitle READ heldTitle NOTIFY heldTitleChanged)
    Q_PROPERTY(int heldCount READ heldCount NOTIFY heldCountChanged)
public:
    enum Roles { KindRole = Qt::UserRole + 1, TitleRole, UnreadCountRole, DepthRole, ItemIdRole, ViewKindRole,
                 IconPathRole, HasErrorRole, ErrorTextRole, AccountIdRole, ExpandedRole, LastSyncRole };

    struct Row {
        QString kind, title, iconPath, errorText;
        int unread = 0, depth = 0, viewKind = -1;
        qint64 itemId = 0, accountId = 0, folderId = 0;   // folderId: immediate parent, or 0 at the root
        qint64 lastSyncAt = 0;
        bool expanded = true;
        bool operator==(const Row&) const = default;
    };

    // Starts in mode, with nothing held, counting today for the Today row.
    explicit SidebarModel(Store& store, ViewFilter mode = ViewFilter::All, DayInterval today = {}, QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    qint64 accountFilter() const { return m_accountFilter; }
    void setAccountFilter(qint64 accountId);
    // From the full subscription snapshot, before filtering or collapsing rows.
    bool hasSubscriptions() const { return m_hasSubscriptions; }

    // The Starred / Unread / All switch: retitles the top row, picks the badge counts and, outside
    // All, leaves out feeds with nothing to show (no unread / no starred) unless they are failing or
    // held, and folders and account headers with no feed shown under them. Drops the held view: the
    // caller holds it again (setHeld) if the new mode still shows it.
    void setMode(ViewFilter mode);
    ViewFilter mode() const { return m_mode; }
    // The view open in the article list. Its row stays while it is held, so a feed (or folder) read
    // or unstarred down to nothing doesn't vanish under the cursor; holding another view lets it go.
    // A held folder keeps only its own row: its feeds follow the mode. Rebuilds only when that
    // changes which rows are shown.
    void setHeld(ViewKind kind, qint64 id);
    QString heldTitle() const { return m_heldTitle; }
    // What its badge counts, also when a collapsed folder hides the row.
    int heldCount() const { return m_heldCount; }
    // Read Later's tags are rows under it, by name, shown with the Read Later account (or no account
    // filter). Outside All, like feeds, a tag shows while it has something to show or is held.
    // Whether a feed, folder or tag belongs to the filtered account, even when collapsed.
    bool contains(ViewKind kind, qint64 id) const;
    // Whether the mode shows this view's row (independent of collapsed folders and the account filter).
    bool shows(ViewKind kind, qint64 id) const;

    Q_INVOKABLE int rowForView(int viewKind, const QVariant& itemIdValue) const;
    Q_INVOKABLE int hiddenParentRow(int viewKind, const QVariant& itemIdValue) const;
    Q_INVOKABLE void toggleFolder(const QVariant& folderIdValue);
    Q_INVOKABLE bool isCollapsed(qint64 folderId) const { return m_collapsed.contains(folderId); }
    Q_INVOKABLE bool canDrag(int row) const;
    Q_INVOKABLE int nextDropRow(int source, int from, int step) const; // zero jumps to the account root
    Q_INVOKABLE bool canExpandDuringMove(int source, int target) const;
    Q_INVOKABLE bool canDrop(int source, int target, const QString& placement) const;
    Q_INVOKABLE bool reorder(int source, int target, const QString& placement);
    Q_INVOKABLE int nextSelectableRow(int fromRow, int step) const;
    const QList<Row>& rows() const { return m_rows; }

    // Count articles that rules hide too, as the list does while it shows them.
    void setIncludeHidden(bool include);
    // The local day the Today row counts. A new day updates the badge in place.
    void setToday(DayInterval day);
    DayInterval today() const { return m_today; }

public slots:
    void rebuild();
    void refreshCounts();

signals:
    void accountFilterChanged();
    void heldTitleChanged();
    void heldCountChanged();
    // Rows are about to come, go or move. folding: only because a folder folds or unfolds. otherList:
    // another mode or account is shown, rather than the same list with some rows changed.
    void structureAboutToChange(bool otherList, bool folding);
    // Rows came, went or moved, and every view of the model knows.
    void structureChanged();

private:
    void applyRows(const QList<Row>& rows);
    void rebuildOther();                        // for another mode or account
    void setHeldTitle(const QString& title);
    void updateHeldCount();
    std::optional<SubscriptionMove> dropMove(int source, int target, const QString& placement) const;
    int countFor(const Row& row, const UnreadCounts& counts) const;
    void appendChildren(QList<Row>& rows, const SubscriptionTree& tree, qint64 parent, int depth) const;
    QSet<qint64> withSomethingToShow(const UnreadCounts& counts) const;
    QSet<qint64> tagsWithSomethingToShow(const UnreadCounts& counts) const;
    // Feeds and folders the mode shows, from m_nonEmpty, m_failing and the held view.
    void computeShown(QSet<qint64>& feeds, QSet<qint64>& folders) const;
    bool shownSetChanged() const;               // whether computeShown no longer matches the rows built
    QSet<qint64> shownTags() const;             // tags the mode shows, from m_nonEmptyTags and the held view
    bool feedShown(qint64 feedId) const { return m_mode == ViewFilter::All || m_shownFeeds.contains(feedId); }
    void onFeedStateChanged(qint64 feedId);

    Store& m_store;
    bool m_hasSubscriptions = false;
    bool m_includeHidden = false;
    bool m_otherList = false;                   // during rebuildOther()
    DayInterval m_today;
    QList<Row> m_rows;
    QSet<qint64> m_collapsed, m_localAccounts;
    qint64 m_accountFilter = 0;
    qint64 m_readLaterAccount = 0;
    ViewFilter m_mode = ViewFilter::All;
    ViewKind m_heldKind = ViewKind::All;
    qint64 m_heldId = 0;
    QString m_heldTitle;
    int m_heldCount = 0;
    UnreadCounts m_counts;                      // as of the last build
    // As of the last build, count refresh or feed state change (only consulted outside All mode):
    QSet<qint64> m_feedIds, m_folderIds, m_tagIds;
    QSet<qint64> m_nonEmptyTags;                // tags with unread (Unread) or starred (Starred) articles
    QSet<qint64> m_shownTags;
    QSet<qint64> m_nonEmpty;                    // feeds with unread (Unread) or starred (Starred) articles
    QSet<qint64> m_failing;                     // feeds whose last fetch failed
    QHash<qint64, qint64> m_folderOf;           // feed -> its folder, for feeds in one
    QHash<qint64, qint64> m_parentOf;           // folder -> parent folder
    QSet<qint64> m_shownFeeds;                  // what the current rows show
    QSet<qint64> m_shownFolders;
};

}
