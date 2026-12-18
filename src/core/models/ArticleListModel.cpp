#include "ArticleListModel.h"
#include "FeedTitle.h"
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <algorithm>

namespace rill {

namespace {
// Spec §11: wrap every case-insensitive occurrence of each search term in <b>...</b>. Matches are
// found in the raw title and each piece is escaped on its own, so a term can never land inside
// an entity ("t" in &quot;) and the result stays safe to render with Text.StyledText.
QString highlightTitle(const QString& title, const QString& query) {
    const QStringList terms = query.trimmed().split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
    if (terms.isEmpty()) return title.toHtmlEscaped();
    QStringList patterns;
    for (const QString& t : terms) patterns << QRegularExpression::escape(t);
    const QRegularExpression re(patterns.join('|'), QRegularExpression::CaseInsensitiveOption);
    QString out;
    out.reserve(title.size() + 16);
    int last = 0;
    auto it = re.globalMatch(title);
    while (it.hasNext()) {
        const auto m = it.next();
        out += title.mid(last, m.capturedStart() - last).toHtmlEscaped();
        out += QStringLiteral("<b>") + m.captured().toHtmlEscaped() + QStringLiteral("</b>");
        last = m.capturedEnd();
    }
    out += title.mid(last).toHtmlEscaped();
    return out;
}

ArticleCursor key(const ArticleRecord& row) {
    return {row.publishedAt, row.id};
}
}

ArticleListModel::ArticleListModel(Store& store, QObject* parent) : QAbstractListModel(parent), m_store(store) {
    connect(&m_store, &Store::articlesChanged, this, [this](const QSet<qint64>& markedUnread, const QSet<qint64>& flags) {
        // A cleared row may be revived even while it is outside this page or search.
        // An intermediate unread write can precede a queued read. Reconcile
        // rows cleared during that sequence against the final stored flags.
        m_hidden.subtract(markedUnread - m_clearedPreviews);
        if (!updateFlags(flags)) reload();
    });
    connect(&m_store, &Store::feedsChanged, this, [this] {
        const auto oldTitles = m_feedTitles;
        rebuildFeedTitles();
        reload();
        // reload() only compares article fields; a renamed feed still has to repaint its rows.
        for (int i = 0; i < m_rows.size(); ++i)
            if (oldTitles.value(m_rows[i].feedId) != m_feedTitles.value(m_rows[i].feedId)) emit dataChanged(index(i), index(i), {FeedTitleRole});
    });
    rebuildFeedTitles();
    reload();
}

// Read and star changes keep loaded rows in place. If a batch also changes the
// result set or touches an unloaded row, reconcile the window normally.
bool ArticleListModel::updateFlags(const QSet<qint64>& flags) {
    if (flags.isEmpty() || flags.size() > ArticlePage::size) return false;
    QHash<qint64, int> positions;
    for (int i = 0; i < count() && positions.size() < flags.size(); ++i)
        if (flags.contains(m_rows[i].id)) positions.insert(m_rows[i].id, i);
    if (positions.size() != flags.size()) return false;
    const auto updated = m_store.articlesByIds(flags.values(), Store::Fields::List);
    // A different connection can change even body-only FTS membership without a
    // Store signal. In that case the local flags do not describe the whole change.
    if (updated.size() != flags.size() || !m_dataVersion || m_store.dataVersion() != m_dataVersion) return false;
    for (const auto& a : updated) {
        const int i = positions.value(a.id);
        auto& row = m_rows[i];
        if (row.isRead == a.isRead && row.isStarred == a.isStarred) continue;
        holdStoredRow(row);
        row.isRead = a.isRead;
        row.isStarred = a.isStarred;
        emit dataChanged(index(i), index(i), {IsReadRole, IsStarredRole});
    }
    return true;
}

int ArticleListModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : m_rows.size(); }

QVariant ArticleListModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= m_rows.size()) return {};
    const ArticleRecord& a = m_rows[index.row()];
    switch (role) {
    case ArticleIdRole: return a.id;
    case TitleRole: return a.title;
    case FeedTitleRole: return m_feedTitles.value(a.feedId);
    case AuthorRole: return a.author;
    case PublishedAtRole: return a.publishedAt;
    case SummaryRole: return a.summary;
    case IsReadRole: return displayedRead(a);
    case IsStarredRole: return displayedStar(a);
    case UrlRole: return a.url;
    case FeedIdRole: return a.feedId;
    case AccountIdRole: return m_feedAccounts.value(a.feedId);
    case HighlightedTitleRole: return highlightTitle(a.title, m_query);
    }
    return {};
}

QHash<int, QByteArray> ArticleListModel::roleNames() const {
    return {{ArticleIdRole, "articleId"}, {TitleRole, "title"}, {FeedTitleRole, "feedTitle"}, {AuthorRole, "author"},
            {PublishedAtRole, "publishedAt"}, {SummaryRole, "summary"}, {IsReadRole, "isRead"},
            {IsStarredRole, "isStarred"}, {UrlRole, "url"}, {FeedIdRole, "feedId"}, {AccountIdRole, "accountId"},
            {HighlightedTitleRole, "highlightedTitle"}};
}

void ArticleListModel::setView(int viewKind, qint64 id, qint64 accountId) {
    ViewSelector v; v.kind = ViewKind(viewKind); v.id = id; v.accountId = accountId; v.filter = m_view.filter;
    setView(v);
}

void ArticleListModel::setView(const ViewSelector& view) {
    m_view = view;
    m_current = 0;
    m_sticky.clear();
    m_heldPreviews.clear();
    m_hidden.clear();
    m_clearedPreviews.clear();
    if (!m_query.isEmpty()) { m_query.clear(); emit searchQueryChanged(); }
    emit viewChanged();
    resetPages();
}

void ArticleListModel::setFilter(ViewFilter filter) {
    if (filter == m_view.filter) return;
    m_view.filter = filter;
    m_sticky.clear();
    m_heldPreviews.clear();
    m_hidden.clear();
    m_clearedPreviews.clear();
    emit viewChanged();
    resetPages(true);
}

void ArticleListModel::setSearchQuery(const QString& query) {
    if (query == m_query && !m_loadFailed) return;
    m_query = query;
    emit searchQueryChanged();
    resetPages(m_query.trimmed().isEmpty());
}

int ArticleListModel::rowForArticle(qint64 id) const {
    for (int i = 0; i < m_rows.size(); ++i) if (m_rows[i].id == id) return i;
    return -1;
}

qint64 ArticleListModel::articleIdAt(int row) const {
    return (row >= 0 && row < m_rows.size()) ? m_rows[row].id : 0;
}

// A row admitted only by a pending edit must disappear if that edit fails.
void ArticleListModel::holdStoredRow(const ArticleRecord& row) {
    if ((m_view.filter == ViewFilter::Unread && !row.isRead) ||
        (m_view.filter == ViewFilter::Starred && row.isStarred))
        m_sticky.insert(row.id);
}

// Only override the flag predicate. The store still applies account, view,
// search and cursor restrictions, and Clear Read always takes precedence.
ArticleListModel::PageMembership ArticleListModel::pageMembership() const {
    PageMembership page{m_hidden, m_sticky};
    if (m_view.filter == ViewFilter::All) return page;
    page.sticky.unite(m_heldPreviews);
    const bool starred = m_view.filter == ViewFilter::Starred;
    const auto& flags = starred ? m_previews.star : m_previews.read;
    for (auto it = flags.cbegin(); it != flags.cend(); ++it) {
        if (it.value() == starred) page.sticky.insert(it.key());
        else if (!page.sticky.contains(it.key())) page.hidden.insert(it.key());
    }
    return page;
}

void ArticleListModel::previewFlag(qint64 id, bool readFlag, bool value) {
    (readFlag ? m_previews.read : m_previews.star).insert(id, value);
    if (readFlag && !value) ++m_previews.unreadChanges[id];
    const bool revived = readFlag && !value && m_hidden.remove(id);
    const int row = rowForArticle(id);
    const bool affectsFilter = m_view.filter == (readFlag ? ViewFilter::Unread : ViewFilter::Starred);
    if (row >= 0) {
        if (affectsFilter) m_heldPreviews.insert(id);
        emit dataChanged(index(row), index(row), {readFlag ? IsReadRole : IsStarredRole});
    } else if (revived || (affectsFilter && value != readFlag)) reload();
}

void ArticleListModel::previewReads(const QList<qint64>& ids) {
    for (auto id : ids) m_previews.read.insert(id, true);
    if (m_view.filter == ViewFilter::Unread)
        for (const auto& row : std::as_const(m_rows))
            if (m_previews.read.contains(row.id)) m_heldPreviews.insert(row.id);
    if (count()) emit dataChanged(index(0), index(count() - 1), {IsReadRole});
}

void ArticleListModel::clearFlagPreviews() {
    if (m_previews.read.isEmpty() && m_previews.star.isEmpty()) return;
    const bool refresh = !m_clearedPreviews.isEmpty() ||
                         (m_view.filter == ViewFilter::Unread && !m_previews.read.isEmpty()) ||
                         (m_view.filter == ViewFilter::Starred && !m_previews.star.isEmpty());
    m_previews = {};
    m_heldPreviews.clear();
    if (!m_clearedPreviews.isEmpty()) {
        // Clear Read hid provisional rows. Undo that hiding on rollback.
        for (const auto& a : m_store.articlesByIds(m_clearedPreviews.values(), Store::Fields::List))
            if (!a.isRead) m_hidden.remove(a.id);
        m_clearedPreviews.clear();
    }
    if (refresh) reload();
    if (count()) emit dataChanged(index(0), index(count() - 1), {IsReadRole, IsStarredRole});
}

bool ArticleListModel::isReadAt(int row) const {
    return (row >= 0 && row < m_rows.size()) ? displayedRead(m_rows[row]) : true;
}

qint64 ArticleListModel::accountIdAt(int row) const {
    return (row >= 0 && row < m_rows.size()) ? m_feedAccounts.value(m_rows[row].feedId) : 0;
}

int ArticleListModel::nextUnreadRow(int fromRow) {
    for (int i = std::max(0, fromRow + 1); i < count(); ++i)
        if (!isReadAt(i)) return i;
    if (!canFetchMore()) return -1;
    auto [hidden, sticky] = pageMembership();
    QList<qint64> alsoUnread;
    for (auto it = m_previews.read.cbegin(); it != m_previews.read.cend(); ++it) {
        if (it.value()) hidden.insert(it.key());
        else alsoUnread.append(it.key());
    }
    const auto hit = m_store.nextUnreadAfter(m_view, m_query, *m_next, hidden, sticky, alsoUnread);
    if (!hit) return -1;
    // Keep adjacent navigation incremental. A distant hit uses the same window as
    // restoring a selection, without walking every intervening page on the UI thread.
    const auto query = m_query;
    const int before = count();
    fetchMore();
    if (m_query != query || count() <= before) return -1;
    const int row = rowForArticle(hit->id);
    if (row >= 0) return row;
    return showPageAt(*hit);
}

// A backfill or a re-saved link can put the open article far from the viewport.
// Keep the viewport on refresh and restore the open article only for navigation.
int ArticleListModel::navigationRow(int currentIndex) {
    if (!m_current || m_changing) return -1;
    if (articleIdAt(currentIndex) == m_current) return currentIndex;
    const int row = rowForArticle(m_current);
    if (row >= 0) return row;
    const auto selected = m_store.articlesByIds({m_current}, Store::Fields::List);
    return selected.isEmpty() ? -1 : showPageAt(selected.first());
}

int ArticleListModel::showPageAt(const ArticleRecord& target) {
    ArticlePage page;
    if (!pageAt(target, page)) return -1;
    QScopedValueRollback guard(m_changing, true);
    beginResetModel();
    m_rows = std::move(page.rows);
    m_next = page.next;
    endResetModel();
    emit countChanged();
    return rowForArticle(target.id);
}

void ArticleListModel::rebuildFeedTitles() {
    m_feedTitles.clear();
    m_feedAccounts.clear();
    for (const auto& f : m_store.feeds()) { m_feedTitles[f.id] = displayTitle(f); m_feedAccounts[f.id] = f.accountId; }
}

bool ArticleListModel::pageAt(const ArticleRecord& target, ArticlePage& page) {
    const auto [hidden, sticky] = pageMembership();
    const auto above = m_store.newerArticles(m_view, m_query, key(target), hidden, sticky, ArticlePage::size - 1);
    if (!above.ok) return false;
    auto around = m_store.articlePage(m_view, m_query, above.next, hidden, sticky);
    if (!std::any_of(around.rows.cbegin(), around.rows.cend(), [&](const auto& a) { return a.id == target.id; })) return false;
    m_start = above.next;
    page = std::move(around);
    return true;
}

void ArticleListModel::resetPages(bool restore) {
    QScopedValueRollback guard(m_changing, true);
    beginResetModel();
    m_dataVersion = m_store.dataVersion();
    const auto [hidden, sticky] = pageMembership();
    auto page = m_store.articlePage(m_view, m_query, {}, hidden, sticky);
    m_start.reset();
    m_loadFailed = !page.ok;
    m_retryRestore = m_loadFailed && restore;
    m_anchor = 0;
    // Closing search or switching filter can put the open article far from the top.
    // Read a window around its key without walking every intervening page.
    if (restore && m_current && page.next) {
        const auto selected = m_store.articlesByIds({m_current}, Store::Fields::List);
        if (!selected.isEmpty() && key(selected.first()) < *page.next) pageAt(selected.first(), page);
    }
    m_rows = std::move(page.rows);
    m_next = page.next;
    endResetModel();
    emit countChanged();
}

bool ArticleListModel::canFetchMore(const QModelIndex& parent) const {
    return !parent.isValid() && !m_changing && m_next.has_value();
}

void ArticleListModel::fetchMore(const QModelIndex& parent) {
    if (!canFetchMore(parent)) return;
    const auto [hidden, sticky] = pageMembership();
    auto page = m_store.articlePage(m_view, m_query, m_next, hidden, sticky);
    if (!page.ok) return;
    QScopedValueRollback guard(m_changing, true);
    m_next = page.next;
    if (page.rows.isEmpty()) return;
    beginInsertRows({}, count(), count() + int(page.rows.size()) - 1);
    m_rows.append(std::move(page.rows));
    endInsertRows();
    emit countChanged();
}

int ArticleListModel::fetchNewer() {
    if (!m_start || m_rows.isEmpty() || m_changing) return 0;
    const auto [hidden, sticky] = pageMembership();
    auto page = m_store.newerArticles(m_view, m_query, key(m_rows.first()), hidden, sticky);
    if (!page.ok) return 0;
    m_start = page.next;
    const int added = int(page.rows.size());
    if (!added) return 0;
    QScopedValueRollback guard(m_changing, true);
    beginInsertRows({}, 0, added - 1);
    page.rows.append(std::move(m_rows));
    m_rows = std::move(page.rows);
    endInsertRows();
    emit countChanged();
    return added;
}

void ArticleListModel::ensureRow(int row) {
    if (row == count()) fetchMore();
}

void ArticleListModel::clearRead() {
    for (const auto& row : std::as_const(m_rows)) {
        if (!displayedRead(row)) continue;
        if (m_previews.read.contains(row.id)) m_clearedPreviews.insert(row.id);
        m_hidden.insert(row.id);
        m_sticky.remove(row.id);
        m_heldPreviews.remove(row.id);
    }
    reload();
}

void ArticleListModel::reload() {
    if (m_loadFailed) { resetPages(m_retryRestore); return; }
    const auto version = m_store.dataVersion();
    if (m_view.filter != ViewFilter::All)
        for (const auto& r : std::as_const(m_rows))
            if (!m_hidden.contains(r.id)) holdStoredRow(r);
    // Keep at most one page of arrivals above the loaded window. For a large
    // prepend, retain the reading position and page back toward the head on demand.
    const auto [hidden, sticky] = pageMembership();
    const int depth = std::max(count(), ArticlePage::size);
    auto page = m_store.articlePage(m_view, m_query, m_start, hidden, sticky, depth);
    if (!page.ok) return;
    if (m_start && page.rows.size() < ArticlePage::size) {
        // Refill from the nearest newer neighbours, keeping surviving rows in place.
        if (page.rows.isEmpty()) {
            page = m_store.articlePage(m_view, m_query, {}, hidden, sticky);
            if (!page.ok) return;
            m_start.reset();
        } else {
            auto above = m_store.newerArticles(m_view, m_query, key(page.rows.first()), hidden, sticky,
                                               ArticlePage::size - int(page.rows.size()));
            if (!above.ok) return;
            m_start = above.next;
            above.rows.append(std::move(page.rows));
            page.rows = std::move(above.rows);
        }
    } else if (!m_rows.isEmpty() && page.next && *page.next > key(m_rows.last())) {
        const auto above = m_store.newerArticles(m_view, m_query, key(m_rows.last()), hidden, sticky,
                                                 count() + ArticlePage::size - 1);
        if (!above.ok) return;
        int anchor = rowForArticle(m_anchor);
        if (anchor < 0) anchor = rowForArticle(m_current);
        if (!above.next || anchor >= 0 || m_start) {
            auto start = above.next;
            if (start && anchor >= 0 && key(m_rows[anchor]) >= *start) {
                // Backfilled stories can split the old window. Retain the viewport,
                // even when the previous tail is no longer nearby.
                const auto prior = m_store.newerArticles(m_view, m_query, key(m_rows[anchor]), hidden, sticky, anchor + 1);
                if (!prior.ok) return;
                start = prior.next;
            }
            page = m_store.articlePage(m_view, m_query, start, hidden, sticky,
                                       std::max(depth, int(above.rows.size()) + 1));
            if (!page.ok) return;
            m_start = start;
        }
    }
    m_dataVersion = version;
    auto& fresh = page.rows;
    QScopedValueRollback guard(m_changing, true);
    m_next = page.next;
    // A background sync mostly adds rows on top or drops pruned ones. Publish those as row
    // inserts/removes so the list keeps its scroll position and current item; only a reorder of
    // the surviving rows (a re-added Read Later link jumps to the top) still needs a reset.
    QSet<qint64> oldIds, freshIds;
    for (const auto& a : m_rows) oldIds.insert(a.id);
    for (const auto& a : fresh) freshIds.insert(a.id);
    QList<qint64> keptOld, keptFresh;
    for (const auto& a : m_rows) if (freshIds.contains(a.id)) keptOld << a.id;
    for (const auto& a : fresh) if (oldIds.contains(a.id)) keptFresh << a.id;
    if (keptOld != keptFresh) {
        beginResetModel();
        m_rows = std::move(fresh);
        endResetModel();
        emit countChanged();
        return;
    }
    const qsizetype before = m_rows.size();
    for (qsizetype i = m_rows.size() - 1; i >= 0; --i) {
        if (freshIds.contains(m_rows[i].id)) continue;
        qsizetype first = i;
        while (first > 0 && !freshIds.contains(m_rows[first - 1].id)) --first;
        beginRemoveRows({}, int(first), int(i));
        m_rows.remove(first, i - first + 1);
        endRemoveRows();
        i = first;
    }
    // m_rows is now the kept rows, in fresh's order: each run of new rows goes in where fresh has it.
    for (qsizetype i = 0; i < fresh.size(); ++i) {
        if (oldIds.contains(fresh[i].id)) continue;
        qsizetype last = i;
        while (last + 1 < fresh.size() && !oldIds.contains(fresh[last + 1].id)) ++last;
        beginInsertRows({}, int(i), int(last));
        for (qsizetype k = i; k <= last; ++k) m_rows.insert(k, fresh[k]);
        endInsertRows();
        i = last;
    }
    // A reader mirrors these changes. Publish one range per refresh so a bulk
    // read does not reload the same open article once per changed row.
    int firstChanged = -1, lastChanged = -1;
    for (qsizetype i = 0; i < fresh.size(); ++i) {
        const ArticleRecord& a = fresh[i];
        const ArticleRecord& b = m_rows[i];
        if (a.isRead == b.isRead && a.isStarred == b.isStarred && a.title == b.title && a.summary == b.summary
            && a.author == b.author && a.url == b.url && a.publishedAt == b.publishedAt) continue;
        m_rows[i] = a;
        if (firstChanged < 0) firstChanged = int(i);
        lastChanged = int(i);
    }
    if (firstChanged >= 0) emit dataChanged(index(firstChanged), index(lastChanged));
    if (m_rows.size() != before) emit countChanged();
}

}
