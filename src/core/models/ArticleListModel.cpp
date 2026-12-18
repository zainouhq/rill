#include "ArticleListModel.h"
#include "FeedTitle.h"
#include <QScopedValueRollback>
#include <algorithm>

namespace rill {

namespace {
// Only SQLite knows which title tokens matched (including folds and prefixes).
// Escape publisher text first. Never interpret a delimiter supplied by the feed.
QString highlightTitle(const ArticleRecord& row) {
    if (row.markedTitle.isEmpty() || row.title.contains(QChar(1)) || row.title.contains(QChar(2)))
        return row.title.toHtmlEscaped();
    return row.markedTitle.toHtmlEscaped().replace(QChar(1), "<b>").replace(QChar(2), "</b>");
}

ArticleCursor key(const ArticleRecord& row) {
    return {row.publishedAt, row.id};
}
}

ArticleListModel::ArticleListModel(Store& store, QObject* parent) : QAbstractListModel(parent), m_store(store) {
    connect(&m_store, &Store::articlesChanged, this, [this](const QSet<qint64>& markedUnread, const QSet<qint64>& flags) {
        // A cleared row may be revived even while it is outside this page or search.
        m_hidden.subtract(markedUnread);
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
        row.isRead = a.isRead;
        row.isStarred = a.isStarred;
        if (m_view.filter != ViewFilter::All) m_sticky.insert(a.id);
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
    case IsReadRole: return a.isRead;
    case IsStarredRole: return a.isStarred;
    case UrlRole: return a.url;
    case FeedIdRole: return a.feedId;
    case AccountIdRole: return m_feedAccounts.value(a.feedId);
    case HighlightedTitleRole: return highlightTitle(a);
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
    m_hidden.clear();
    if (!searchQuery().isEmpty()) { m_query = SearchQuery(QString(), m_query.mode()); emit searchQueryChanged(); }
    emit viewChanged();
    resetPages();
}

void ArticleListModel::setFilter(ViewFilter filter) {
    if (filter == m_view.filter) return;
    m_view.filter = filter;
    m_sticky.clear();
    m_hidden.clear();
    emit viewChanged();
    resetPages(true);
}

void ArticleListModel::setSearchQuery(const QString& query) {
    if (query == m_query.text() && !m_loadFailed) return;
    m_query = SearchQuery(query, m_query.mode());
    emit searchQueryChanged();
    resetPages(m_query.isEmpty());
}

void ArticleListModel::setExactSearch(bool exact) {
    if (exact == exactSearch()) return;
    m_query = SearchQuery(searchQuery(), exact ? SearchMode::Exact : SearchMode::Expanded);
    emit exactSearchChanged();
    if (!m_query.isEmpty()) {
        emit searchQueryChanged();
        resetPages();
    }
}

int ArticleListModel::rowForArticle(qint64 id) const {
    for (int i = 0; i < m_rows.size(); ++i) if (m_rows[i].id == id) return i;
    return -1;
}

qint64 ArticleListModel::articleIdAt(int row) const {
    return (row >= 0 && row < m_rows.size()) ? m_rows[row].id : 0;
}

bool ArticleListModel::isReadAt(int row) const {
    return (row >= 0 && row < m_rows.size()) ? m_rows[row].isRead : true;
}

qint64 ArticleListModel::accountIdAt(int row) const {
    return (row >= 0 && row < m_rows.size()) ? m_feedAccounts.value(m_rows[row].feedId) : 0;
}

int ArticleListModel::nextUnreadRow(int fromRow) {
    for (int i = std::max(0, fromRow + 1); i < count(); ++i)
        if (!m_rows[i].isRead) return i;
    if (!canFetchMore()) return -1;
    const auto hit = m_store.nextUnreadAfter(m_view, m_query, *m_next, m_hidden, m_sticky);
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
    const auto above = m_store.newerArticles(m_view, m_query, key(target), m_hidden, m_sticky, ArticlePage::size - 1);
    if (!above.ok) return false;
    auto around = m_store.articlePage(m_view, m_query, above.next, m_hidden, m_sticky);
    if (!std::any_of(around.rows.cbegin(), around.rows.cend(), [&](const auto& a) { return a.id == target.id; })) return false;
    m_start = above.next;
    page = std::move(around);
    return true;
}

void ArticleListModel::resetPages(bool restore) {
    QScopedValueRollback guard(m_changing, true);
    beginResetModel();
    m_dataVersion = m_store.dataVersion();
    m_query = m_store.resolveSearch(m_view, m_query, m_hidden, m_sticky);
    auto page = m_store.articlePage(m_view, m_query, {}, m_hidden, m_sticky);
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
    auto page = m_store.articlePage(m_view, m_query, m_next, m_hidden, m_sticky);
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
    auto page = m_store.newerArticles(m_view, m_query, key(m_rows.first()), m_hidden, m_sticky);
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
        if (!row.isRead) continue;
        m_hidden.insert(row.id);
        m_sticky.remove(row.id);
    }
    reload();
}

void ArticleListModel::reload() {
    if (m_loadFailed && m_rows.isEmpty()) { resetPages(m_retryRestore); return; }
    const auto failed = [this] {
        if (m_loadFailed) return;
        m_loadFailed = true;
        emit countChanged();
    };
    const auto version = m_store.dataVersion();
    // Publish a fresh expression only with its matching window. On a failed
    // reload, pagination and read actions must still use the displayed search.
    auto sticky = m_sticky;
    if (m_view.filter != ViewFilter::All)
        for (const auto& r : std::as_const(m_rows))
            if (!m_hidden.contains(r.id)) sticky.insert(r.id);
    const auto query = m_store.resolveSearch(m_view, m_query, m_hidden, sticky);
    // Keep at most one page of arrivals above the loaded window. For a large
    // prepend, retain the reading position and page back toward the head on demand.
    const int depth = std::max(count(), ArticlePage::size);
    auto page = m_store.articlePage(m_view, query, m_start, m_hidden, sticky, depth);
    if (!page.ok) return failed();
    if (m_start && page.rows.size() < ArticlePage::size) {
        // Refill from the nearest newer neighbours, keeping surviving rows in place.
        if (page.rows.isEmpty()) {
            page = m_store.articlePage(m_view, query, {}, m_hidden, sticky);
            if (!page.ok) return failed();
            m_start.reset();
        } else {
            auto above = m_store.newerArticles(m_view, query, key(page.rows.first()), m_hidden, sticky,
                                               ArticlePage::size - int(page.rows.size()));
            if (!above.ok) return failed();
            m_start = above.next;
            above.rows.append(std::move(page.rows));
            page.rows = std::move(above.rows);
        }
    } else if (!m_rows.isEmpty() && page.next && *page.next > key(m_rows.last())) {
        const auto above = m_store.newerArticles(m_view, query, key(m_rows.last()), m_hidden, sticky,
                                                 count() + ArticlePage::size - 1);
        if (!above.ok) return failed();
        int anchor = rowForArticle(m_anchor);
        if (anchor < 0) anchor = rowForArticle(m_current);
        if (!above.next || anchor >= 0 || m_start) {
            auto start = above.next;
            if (start && anchor >= 0 && key(m_rows[anchor]) >= *start) {
                // Backfilled stories can split the old window. Retain the viewport,
                // even when the previous tail is no longer nearby.
                const auto prior = m_store.newerArticles(m_view, query, key(m_rows[anchor]), m_hidden, sticky, anchor + 1);
                if (!prior.ok) return failed();
                start = prior.next;
            }
            page = m_store.articlePage(m_view, query, start, m_hidden, sticky,
                                       std::max(depth, int(above.rows.size()) + 1));
            if (!page.ok) return failed();
            m_start = start;
        }
    }
    const bool recovered = m_loadFailed;
    m_loadFailed = false;
    m_sticky = std::move(sticky);
    m_query = query;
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
        if (a.isRead == b.isRead && a.isStarred == b.isStarred && a.title == b.title && a.markedTitle == b.markedTitle
            && a.summary == b.summary
            && a.author == b.author && a.url == b.url && a.publishedAt == b.publishedAt) continue;
        m_rows[i] = a;
        if (firstChanged < 0) firstChanged = int(i);
        lastChanged = int(i);
    }
    if (firstChanged >= 0) emit dataChanged(index(firstChanged), index(lastChanged));
    if (recovered || m_rows.size() != before) emit countChanged();
}

}
