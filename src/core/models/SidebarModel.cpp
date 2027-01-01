#include "SidebarModel.h"
#include "FeedTitle.h"
#include <algorithm>

namespace rill {

SidebarModel::SidebarModel(Store& store, ViewFilter mode, DayInterval today, QObject* parent)
    : QAbstractListModel(parent), m_store(store), m_today(today), m_mode(mode) {
    connect(&m_store, &Store::feedsChanged, this, &SidebarModel::rebuild);
    connect(&m_store, &Store::accountsChanged, this, &SidebarModel::rebuild);
    connect(&m_store, &Store::tagsChanged, this, &SidebarModel::rebuild);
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
    case ItemIdRole: return itemKey(r.itemId);
    case ViewKindRole: return r.viewKind;
    case IconPathRole: return r.iconPath;
    case HasErrorRole: return !r.errorText.isEmpty();
    case ErrorTextRole: return r.errorText;
    case LastSyncRole: return r.lastSyncAt;
    case AccountIdRole: return r.accountId;
    case ExpandedRole: return r.expanded;
    }
    return {};
}

QHash<int, QByteArray> SidebarModel::roleNames() const {
    return {{KindRole, "kind"}, {TitleRole, "title"}, {UnreadCountRole, "unreadCount"}, {DepthRole, "depth"},
            {ItemIdRole, "itemId"}, {ViewKindRole, "viewKind"}, {IconPathRole, "iconPath"},
            {HasErrorRole, "hasError"}, {ErrorTextRole, "errorText"}, {AccountIdRole, "accountId"}, {LastSyncRole, "lastSyncAt"},
            {ExpandedRole, "expanded"}};
}

void SidebarModel::setAccountFilter(qint64 accountId) {
    if (accountId == m_accountFilter) return;
    m_accountFilter = accountId;
    emit accountFilterChanged();
    rebuildOther();
}

void SidebarModel::setMode(ViewFilter mode) {
    m_mode = mode;
    m_heldKind = ViewKind::All;
    m_heldId = 0;
    rebuildOther();
}

void SidebarModel::rebuildOther() {
    m_otherList = true;
    rebuild();
    m_otherList = false;
}

void SidebarModel::setHeld(ViewKind kind, qint64 id) {
    if (kind == m_heldKind && id == m_heldId) return;
    m_heldKind = kind;
    m_heldId = id;
    if (shownSetChanged()) { rebuild(); return; }
    updateHeldCount();
    const int row = rowForView(int(kind), id);
    if (row >= 0) setHeldTitle(m_rows.at(row).title);
    else if (kind == ViewKind::Feed && m_feedIds.contains(id)) {
        const auto feed = m_store.feed(id);
        setHeldTitle(feed ? displayTitle(*feed) : QString());
    } else if (kind == ViewKind::Folder && m_folderIds.contains(id)) {
        const auto folder = m_store.folder(id);
        setHeldTitle(folder ? folder->title : QString());
    } else setHeldTitle({});
}

void SidebarModel::setHeldTitle(const QString& title) {
    if (m_heldTitle == title) return;
    m_heldTitle = title;
    emit heldTitleChanged();
}

void SidebarModel::updateHeldCount() {
    Row held;
    held.viewKind = int(m_heldKind);
    held.itemId = m_heldId;
    held.kind = m_heldKind == ViewKind::Feed ? "feed" : m_heldKind == ViewKind::Folder ? "folder"
              : m_heldKind == ViewKind::Tag ? "tag" : "smart";
    const int count = countFor(held, m_counts);
    if (count == m_heldCount) return;
    m_heldCount = count;
    emit heldCountChanged();
}

bool SidebarModel::contains(ViewKind kind, qint64 id) const {
    if (kind == ViewKind::Feed) return m_feedIds.contains(id);
    if (kind == ViewKind::Folder) return m_folderIds.contains(id);
    if (kind == ViewKind::Tag) return m_tagIds.contains(id);
    return true;
}

bool SidebarModel::shows(ViewKind kind, qint64 id) const {
    if (m_mode == ViewFilter::All) return true;
    if (kind == ViewKind::Feed) return m_shownFeeds.contains(id);
    if (kind == ViewKind::Folder) return m_shownFolders.contains(id);
    if (kind == ViewKind::Tag) return m_shownTags.contains(id);
    return true;
}

QSet<qint64> SidebarModel::withSomethingToShow(const UnreadCounts& counts) const {
    const auto& perFeed = m_mode == ViewFilter::Starred ? counts.starredPerFeed : counts.perFeed;
    QSet<qint64> out;
    for (auto it = perFeed.cbegin(); it != perFeed.cend(); ++it)
        if (it.value() > 0) out.insert(it.key());
    return out;
}

QSet<qint64> SidebarModel::tagsWithSomethingToShow(const UnreadCounts& counts) const {
    QSet<qint64> out;
    for (const auto& [tag, n] : (m_mode == ViewFilter::Starred ? counts.starredPerTag : counts.perTag).asKeyValueRange())
        if (n > 0) out.insert(tag);
    return out;
}

// A feed shows while it has something to show, is failing (so its error, Retry and Remove stay
// reachable) or is held; a folder while one of its feeds shows or it is held itself.
void SidebarModel::computeShown(QSet<qint64>& feeds, QSet<qint64>& folders) const {
    feeds = m_nonEmpty | m_failing;
    if (m_heldKind == ViewKind::Feed) feeds.insert(m_heldId);
    folders.clear();
    const auto showPath = [&](qint64 id) {
        while (id && !folders.contains(id)) {
            folders.insert(id);
            id = m_parentOf.value(id);
        }
    };
    for (const qint64 id : std::as_const(feeds)) showPath(m_folderOf.value(id));
    if (m_heldKind == ViewKind::Folder) showPath(m_heldId);
}

QSet<qint64> SidebarModel::shownTags() const {
    if (m_mode == ViewFilter::All) return m_tagIds;
    auto tags = m_nonEmptyTags;
    if (m_heldKind == ViewKind::Tag) tags.insert(m_heldId);
    return tags & m_tagIds;
}

bool SidebarModel::shownSetChanged() const {
    if (m_mode == ViewFilter::All) return false;
    QSet<qint64> feeds, folders;
    computeShown(feeds, folders);
    return feeds != m_shownFeeds || folders != m_shownFolders || shownTags() != m_shownTags;
}

int SidebarModel::rowForView(int viewKind, const QVariant& itemIdValue) const {
    const auto itemId = itemIdValue.toLongLong();
    for (int i = 0; i < m_rows.size(); ++i)
        if (m_rows[i].viewKind == viewKind && (m_rows[i].kind == "smart" || m_rows[i].itemId == itemId)) return i;
    return -1;
}

int SidebarModel::hiddenParentRow(int viewKind, const QVariant& itemIdValue) const {
    const auto itemId = itemIdValue.toLongLong();
    if (viewKind != int(ViewKind::Feed) && viewKind != int(ViewKind::Folder)) return -1;
    auto id = viewKind == int(ViewKind::Feed) ? m_folderOf.value(itemId) : m_parentOf.value(itemId);
    // Several collapsed ancestors can be hiding the selection. Only the outermost is visible.
    qint64 visible = 0;
    for (int depth = 0; id && depth < kMaxFolderDepth; ++depth) {
        if (m_collapsed.contains(id)) visible = id;
        id = m_parentOf.value(id);
    }
    return visible ? rowForView(int(ViewKind::Folder), visible) : -1;
}

bool SidebarModel::canDrag(int row) const {
    if (row < 0 || row >= m_rows.size()) return false;
    const auto& r = m_rows[row];
    return (r.kind == "feed" || r.kind == "folder") && m_localAccounts.contains(r.accountId);
}

int SidebarModel::nextDropRow(int source, int from, int step) const {
    if (!canDrag(source)) return -1;
    const auto& item = m_rows[source];
    if (!step) {
        while (source > 0 && m_rows[source].kind != "account") --source;
        return source;
    }
    // A folder and its visible descendants form one contiguous, invalid target.
    int end = source + 1;
    while (end < m_rows.size() && m_rows[end].depth > item.depth) ++end;
    if (from < 0 || from >= m_rows.size() || m_rows[from].accountId != item.accountId) from = source;
    int row = from + step;
    if (row >= source && row < end) row = step > 0 ? end : source - 1;
    return row >= 0 && row < m_rows.size() && m_rows[row].accountId == item.accountId ? row : -1;
}

std::optional<SubscriptionMove> SidebarModel::dropMove(int source, int target, const QString& placement) const {
    if (!canDrag(source) || source == target || target < 0 || target >= m_rows.size()) return {};
    const auto& from = m_rows[source];
    const auto& to = m_rows[target];
    if (from.accountId != to.accountId) return {};
    SubscriptionMove move{from.accountId, {ViewKind(from.viewKind), from.itemId}, 0, {}};
    if (placement == "root" && to.kind == "account") return move;
    if (placement == "inside" && to.kind == "folder") {
        move.parentId = to.itemId;
    } else if ((placement == "before" || placement == "after") && canDrag(target)) {
        move.parentId = to.folderId;
        move.anchor = SubscriptionKey{ViewKind(to.viewKind), to.itemId};
        move.after = placement == "after";
    } else return {};
    return move;
}

bool SidebarModel::canExpandDuringMove(int source, int target) const {
    // A duplicate sibling name disallows placement here, but the folder can
    // still contain valid destinations. Never browse into the moving subtree.
    if (!dropMove(source, target, "inside") || m_rows[target].expanded) return false;
    for (int row = target; row > source; --row)
        if (m_rows[row].depth <= m_rows[source].depth) return true;
    return target < source;
}

bool SidebarModel::canDrop(int source, int target, const QString& placement) const {
    const auto move = dropMove(source, target, placement);
    return move && m_store.canReparent(*move);
}

bool SidebarModel::reorder(int source, int target, const QString& placement) {
    const auto move = dropMove(source, target, placement);
    if (!move || !m_store.reorderSubscription(*move)) return false;
    if (m_collapsed.contains(move->parentId)) toggleFolder(move->parentId);
    return true;
}

int SidebarModel::nextSelectableRow(int fromRow, int step) const {
    if (!step) return -1;
    for (int i = fromRow + step; i >= 0 && i < m_rows.size(); i += step)
        if (m_rows[i].viewKind >= 0) return i;
    return -1;
}

// Starred mode badges count starred articles, read or not; Unread and All count unread.
int SidebarModel::countFor(const Row& row, const UnreadCounts& counts) const {
    const bool starred = m_mode == ViewFilter::Starred;
    const auto& perAccount = starred ? counts.starredPerAccount : counts.perAccount;
    if (row.kind == "smart") {
        switch (ViewKind(row.viewKind)) {
        case ViewKind::All:
            return m_accountFilter ? perAccount.value(m_accountFilter) : starred ? counts.starred : counts.total;
        case ViewKind::Today:
            if (m_accountFilter) return (starred ? counts.todayStarredPerAccount : counts.todayPerAccount).value(m_accountFilter);
            return starred ? counts.todayStarred : counts.today;
        // Read Later rows belong to their own account, so any other filter leaves the view empty.
        case ViewKind::ReadLater:
            if (m_accountFilter != 0 && m_accountFilter != m_readLaterAccount) return 0;
            return starred ? counts.readLaterStarred : counts.readLater;
        default: return 0;
        }
    }
    if (row.kind == "folder") return (starred ? counts.starredPerFolder : counts.perFolder).value(row.itemId);
    if (row.kind == "feed") return (starred ? counts.starredPerFeed : counts.perFeed).value(row.itemId);
    if (row.kind == "tag") return (starred ? counts.starredPerTag : counts.perTag).value(row.itemId);
    if (row.kind == "account") return perAccount.value(row.accountId);
    return 0;
}

void SidebarModel::appendChildren(QList<Row>& rows, const SubscriptionTree& tree, qint64 parent, int depth) const {
    // Merge the two sorted ranges before descending into each folder. Equal
    // positions keep the legacy folder-first order of untouched libraries.
    const auto folders = tree.folders.value(parent);
    const auto feeds = tree.feeds.value(parent);
    const bool local = !folders.isEmpty() && m_localAccounts.contains(folders.first().accountId);
    auto folder = folders.cbegin();
    auto feed = feeds.cbegin();
    while (folder != folders.cend() || feed != feeds.cend()) {
        Row r; r.depth = depth; r.folderId = parent;
        if (folder != folders.cend() && (!local || feed == feeds.cend() || folder->sortOrder <= feed->sortOrder)) {
            const auto& f = *folder++;
            if (!shows(ViewKind::Folder, f.id)) continue;
            r.kind = "folder"; r.title = f.title; r.itemId = f.id;
            r.viewKind = int(ViewKind::Folder); r.accountId = f.accountId;
            r.expanded = !m_collapsed.contains(f.id);
            rows << r;
            if (r.expanded) appendChildren(rows, tree, f.id, depth + 1);
        } else {
            const auto& f = *feed++;
            if (!feedShown(f.id)) continue;
            r.kind = "feed"; r.title = displayTitle(f); r.itemId = f.id; r.viewKind = int(ViewKind::Feed);
            r.iconPath = f.iconPath; r.errorText = f.lastError; r.accountId = f.accountId;
            rows << r;
        }
    }
}

void SidebarModel::rebuild() {
    // Read counts and membership from one snapshot. Leave the current rows
    // and lookup sets together if any part of the read fails.
    if (!m_store.beginBulk()) return;
    const auto counts = m_store.unreadCounts(m_includeHidden, m_today);
    const auto accounts = m_store.accounts();
    const auto tags = m_store.tags();
    QHash<qint64, SubscriptionTree> trees;
    for (const auto& acc : accounts)
        if (acc.kind != "readlater") trees.insert(acc.id, m_store.subscriptions(acc.id));
    if (!m_store.endBulk() || !tags) return;

    QList<Row> rows;
    // A collapsed ancestor removes the row. Its title can still change during
    // sync, so read it from the same snapshot as the visible subscriptions.
    QString heldTitle;
    const auto smart = [](const QString& title, ViewKind k) { Row r; r.kind = "smart"; r.title = title; r.viewKind = int(k); return r; };
    const QString top = m_mode == ViewFilter::Unread ? "All Unread" : m_mode == ViewFilter::Starred ? "All Starred" : "All Articles";
    rows << smart(top, ViewKind::All) << smart("Today", ViewKind::Today) << smart("Read Later", ViewKind::ReadLater);

    m_nonEmpty = withSomethingToShow(counts);
    m_nonEmptyTags = tagsWithSomethingToShow(counts);
    m_failing.clear();
    m_folderOf.clear();
    m_parentOf.clear();
    m_feedIds.clear();
    m_hasSubscriptions = false;
    m_folderIds.clear();
    m_localAccounts.clear();
    m_readLaterAccount = 0;
    for (const auto& acc : accounts)
        if (acc.kind == "readlater") m_readLaterAccount = acc.id;
    m_tagIds.clear();
    if (m_readLaterAccount && (!m_accountFilter || m_accountFilter == m_readLaterAccount))
        for (const auto& tag : *tags) m_tagIds.insert(tag.id);
    m_shownTags = shownTags();
    for (const auto& tag : *tags) {
        if (!m_shownTags.contains(tag.id)) continue;
        Row r; r.kind = "tag"; r.title = tag.label; r.itemId = tag.id; r.viewKind = int(ViewKind::Tag);
        r.accountId = m_readLaterAccount; r.depth = 1;
        rows << r;
    }
    for (const auto& acc : accounts) {
        if (acc.kind == "readlater") continue;
        if (acc.kind == "local") m_localAccounts.insert(acc.id);
        const bool included = !m_accountFilter || acc.id == m_accountFilter;
        const auto tree = trees.value(acc.id);
        for (auto [parent, children] : tree.folders.asKeyValueRange()) {
            for (const auto& folder : children) {
                if (included) m_folderIds.insert(folder.id);
                if (included && m_heldKind == ViewKind::Folder && m_heldId == folder.id) heldTitle = folder.title;
                if (parent) m_parentOf.insert(folder.id, parent);
            }
        }
        for (auto [parent, feeds] : tree.feeds.asKeyValueRange()) {
            for (const auto& f : feeds) {
                m_hasSubscriptions = true;
                if (included) m_feedIds.insert(f.id);
                if (included && m_heldKind == ViewKind::Feed && m_heldId == f.id) heldTitle = displayTitle(f);
                if (!f.lastError.isEmpty()) m_failing.insert(f.id);
                if (parent) m_folderOf.insert(f.id, parent);
            }
        }
        if (!included) trees.remove(acc.id);
    }
    computeShown(m_shownFeeds, m_shownFolders);

    for (const auto& acc : accounts) {
        const auto tree = trees.constFind(acc.id);
        if (tree == trees.cend()) continue;
        QList<Row> body;
        appendChildren(body, *tree, 0, 1);
        if (body.isEmpty() && m_mode != ViewFilter::All) continue;   // no header over nothing
        Row header; header.kind = "account"; header.title = acc.name; header.accountId = acc.id;
        header.lastSyncAt = acc.lastSyncAt;
        rows << header << body;
    }
    for (auto& r : rows) {
        r.unread = countFor(r, counts);
        if (r.viewKind == int(m_heldKind) && (r.kind == "smart" || r.itemId == m_heldId)) heldTitle = r.title;
    }
    setHeldTitle(heldTitle);
    m_counts = counts;
    updateHeldCount();

    applyRows(rows);
}

// Every sync end and account toggle lands here. Takes out and puts in only the rows that come, go or
// move, and updates the rest in place: a reset scrolls the sidebar to the top and drops the highlight.
void SidebarModel::applyRows(const QList<Row>& rows) {
    using Slot = std::pair<std::pair<int, int>, qint64>;
    const auto slot = [](const Row& r) { return Slot{{r.viewKind, r.depth}, r.kind == "account" ? r.accountId : r.itemId}; };
    const auto sameSlot = [&](const Row& a, const Row& b) { return slot(a) == slot(b); };
    const auto insert = [&](int first, int last) {
        beginInsertRows({}, first, last);
        m_rows.insert(first, last - first + 1, Row{});
        std::copy(rows.cbegin() + first, rows.cbegin() + last + 1, m_rows.begin() + first);
        endInsertRows();
    };
    bool changed = false;
    // Keep an ordinary expansion incremental if the rows outside the folder still line up.
    // A feed moved in from elsewhere must disappear from its old slot in the same update.
    const int added = rows.size() - m_rows.size();
    if (added > 0) {
        for (int i = 0; i < m_rows.size() && sameSlot(rows[i], m_rows[i]); ++i) {
            if (m_rows[i].expanded || !rows[i].expanded) continue;
            const int first = i + 1;
            if (!std::equal(m_rows.cbegin() + first, m_rows.cend(), rows.cbegin() + first + added, sameSlot)) break;
            emit structureAboutToChange(false, true);
            insert(first, first + added - 1);
            changed = true;
            break;
        }
    }
    if (!std::equal(rows.cbegin(), rows.cend(), m_rows.cbegin(), m_rows.cend(), sameSlot)) {
        emit structureAboutToChange(m_otherList, false);
        changed = true;
        // The most rows that are in both lists in the same order stay (longest increasing subsequence).
        QHash<Slot, int> was;
        for (int i = 0; i < m_rows.size(); ++i) was.insert(slot(m_rows[i]), i);
        QList<int> from(rows.size()), previous(rows.size(), -1), ends;   // ends[n]: where the best run of n + 1 rows ends
        for (int i = 0; i < rows.size(); ++i) {
            from[i] = was.value(slot(rows[i]), -1);
            if (from[i] < 0) continue;
            const auto end = std::lower_bound(ends.begin(), ends.end(), from[i], [&](int row, int old) { return from[row] < old; });
            if (end != ends.begin()) previous[i] = *(end - 1);
            if (end == ends.end()) ends << i; else *end = i;
        }
        QList<bool> stays(m_rows.size()), here(rows.size());
        for (int i = ends.isEmpty() ? -1 : ends.last(); i >= 0; i = previous[i]) stays[from[i]] = here[i] = true;

        for (int last = m_rows.size() - 1; last >= 0; --last) {
            if (stays[last]) continue;
            int first = last;
            while (first > 0 && !stays[first - 1]) --first;
            beginRemoveRows({}, first, last);
            m_rows.remove(first, last - first + 1);
            endRemoveRows();
            last = first;
        }
        for (int first = 0; first < rows.size(); ++first) {
            if (here[first]) continue;
            int last = first;
            while (last + 1 < rows.size() && !here[last + 1]) ++last;
            insert(first, last);
            first = last;
        }
    }
    for (int i = 0; i < rows.size(); ++i) {
        if (rows[i] == m_rows[i]) continue;
        m_rows[i] = rows[i];
        emit dataChanged(index(i), index(i));
    }
    if (changed) emit structureChanged();
}

// A write through another connection to the same library (a Rill older than the library lock, or
// another tool) emits no feedsChanged here, so fresh counts alone could land on old folders.
// rebuild() reads the subscriptions with the counts from one snapshot and, when the rows keep
// their places, as after an ordinary read, updates the badges in place.
void SidebarModel::refreshCounts() { rebuild(); }

void SidebarModel::onFeedStateChanged(qint64 feedId) {
    const auto feed = m_store.feed(feedId);
    if (!feed) return;
    if (feed->lastError.isEmpty()) m_failing.remove(feedId); else m_failing.insert(feedId);
    if (shownSetChanged()) { rebuild(); return; }   // failing, it shows; fixed, it may go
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

void SidebarModel::toggleFolder(const QVariant& folderIdValue) {
    const auto folderId = folderIdValue.toLongLong();
    int folderRow = -1;
    bool changed = false;
    for (int i = 0; i < m_rows.size(); ++i)
        if (m_rows[i].kind == "folder" && m_rows[i].itemId == folderId) { folderRow = i; break; }
    if (folderRow < 0) return;
    Row& folder = m_rows[folderRow];
    if (folder.expanded) {
        int last = folderRow;
        while (last + 1 < m_rows.size() && m_rows[last + 1].depth > folder.depth) ++last;
        changed = last > folderRow;
        if (changed) {
            emit structureAboutToChange(false, true);
            beginRemoveRows({}, folderRow + 1, last);
            m_rows.remove(folderRow + 1, last - folderRow);
            endRemoveRows();
        }
        m_collapsed.insert(folderId);
        m_rows[folderRow].expanded = false;
    } else {
        // Read the whole tree and its counts together, including any external moves.
        m_collapsed.remove(folderId);
        rebuild();
        const int row = rowForView(int(ViewKind::Folder), folderId);
        if (row >= 0 && !m_rows[row].expanded) m_collapsed.insert(folderId); // read failed
        return;
    }
    emit dataChanged(index(folderRow), index(folderRow), {ExpandedRole});
    if (changed) emit structureChanged();
}

void SidebarModel::setToday(DayInterval day) {
    if (day == m_today) return;
    m_today = day;
    refreshCounts();
}

void SidebarModel::setIncludeHidden(bool include) {
    if (include == m_includeHidden) return;
    m_includeHidden = include;
    rebuild();
}

}
