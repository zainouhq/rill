#include "ArticleListModel.h"
#include "FeedTitle.h"
#include <QScopedValueRollback>
#include <algorithm>
#include <limits>
#include <utility>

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
        // An intermediate unread write can precede a queued read. Reconcile
        // rows cleared during that sequence against the final stored flags.
        m_hidden.subtract(markedUnread - m_clearedPreviews);
        if (!updateFlags(flags)) reload();
    });
    connect(&m_store, &Store::feedsChanged, this, [this] {
        const auto oldTitles = m_feedTitles, oldIcons = m_feedIcons;
        rebuildFeeds();
        reload();
        // reload() only compares article fields; a renamed feed or a new icon still has to repaint its rows.
        for (int i = 0; i < m_rows.size(); ++i) {
            const qint64 feed = m_rows[i].feedId;
            if (oldTitles.value(feed) != m_feedTitles.value(feed) || oldIcons.value(feed) != m_feedIcons.value(feed))
                emit dataChanged(index(i), index(i), {FeedTitleRole, IconPathRole});
        }
    });
    connect(&m_store, &Store::feedStateChanged, this, &ArticleListModel::onFeedStateChanged);
    rebuildFeeds();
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
    // Losing a star exposes a row to the rules again. Let the query decide,
    // except for the open article: it stays until the next reload, and J and K
    // continue from its place after that (navigationRow).
    if (!m_view.includeHidden && std::any_of(updated.cbegin(), updated.cend(),
                                             [this](const auto& a) { return a.hiddenByRule() && a.id != m_current; }))
        return false;
    for (const auto& a : updated) {
        const int i = positions.value(a.id);
        auto& row = m_rows[i];
        if (row.isRead == a.isRead && row.isStarred == a.isStarred) continue;
        holdStoredRow(row, m_sticky);
        row.isRead = a.isRead;
        row.isStarred = a.isStarred;
        emit dataChanged(index(i), index(i), {IsReadRole, IsStarredRole, HiddenByRuleRole});
    }
    return true;
}

int ArticleListModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : m_rows.size(); }

QVariant ArticleListModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= m_rows.size()) return {};
    const ArticleRecord& a = m_rows[index.row()];
    switch (role) {
    case ArticleIdRole: return itemKey(a.id);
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
    case HighlightedTitleRole: return highlightTitle(a);
    case HiddenByRuleRole: return a.filtered && !displayedStar(a);
    case IconPathRole: return m_feedIcons.value(a.feedId);
    }
    return {};
}

QHash<int, QByteArray> ArticleListModel::roleNames() const {
    return {{ArticleIdRole, "articleId"}, {TitleRole, "title"}, {FeedTitleRole, "feedTitle"}, {AuthorRole, "author"},
            {PublishedAtRole, "publishedAt"}, {SummaryRole, "summary"}, {IsReadRole, "isRead"},
            {IsStarredRole, "isStarred"}, {UrlRole, "url"}, {FeedIdRole, "feedId"}, {AccountIdRole, "accountId"},
            {HighlightedTitleRole, "highlightedTitle"}, {HiddenByRuleRole, "hiddenByRule"},
            {IconPathRole, "iconPath"}};
}

void ArticleListModel::setView(int viewKind, qint64 id, qint64 accountId) {
    ViewSelector v; v.kind = ViewKind(viewKind); v.id = id; v.accountId = accountId; v.filter = m_view.filter;
    v.includeHidden = m_view.includeHidden;
    setView(v);
}

void ArticleListModel::setView(const ViewSelector& view, qint64 keep) {
    changeView(view, keep);
    resetPages();
}

void ArticleListModel::changeView(const ViewSelector& view, qint64 keep) {
    m_view = view;
    m_current = keep;
    setStop(0);
    m_sticky.clear();
    if (keep) m_sticky.insert(keep);
    m_heldPreviews.clear();
    m_hidden.clear();
    m_clearedPreviews.clear();
    if (!searchQuery().isEmpty()) { m_query = SearchQuery(QString(), m_query.mode()); emit searchQueryChanged(); }
    emit viewChanged();
}

void ArticleListModel::setStop(int stop) {
    if (stop == m_stop) return;
    m_stop = stop;
    emit stopChanged();
}

bool ArticleListModel::atViewEdge(bool forward) const {
    // A failed page fetch leaves its cursor intact. Never skip that page.
    if (m_changing || m_loadFailed || !m_query.isEmpty() || (forward ? m_next : m_start)) return false;
    if (m_current) return !m_rows.isEmpty() && m_current == (forward ? m_rows.last() : m_rows.first()).id;
    // A sync can leave nothing to open while the reader is at the stop. Then it leads on as well as back.
    return m_stop && (m_stop == (forward ? -1 : 1)
                      || std::none_of(m_rows.cbegin(), m_rows.cend(), [this](const auto& row) { return fitsFilter(row); }));
}

bool ArticleListModel::fitsFilter(const ArticleRecord& row) const {
    return m_view.filter == ViewFilter::All || (m_view.filter == ViewFilter::Unread ? !displayedRead(row) : displayedStar(row));
}

// Rows on screen stay when they are read or unstarred elsewhere, but the reader has opened none of these yet:
// pass over them. A row before the first or after the last one leaves the view (see atViewEdge).
int ArticleListModel::rowFromStop(bool forward) {
    if (m_stop < 0 && m_next) {
        // A backfill added older articles than the page the reader was stopped at the end of.
        const auto view = m_view;
        if (openViewEdge(view, false) == EdgeResult::Failed) return forward ? count() : -1;
    }
    if (forward != (m_stop > 0)) return forward ? count() : -1;
    const int step = forward ? 1 : -1;
    int row = forward ? 0 : count() - 1;
    for (;; row += step) {
        if (forward && row == count()) fetchMore();
        if (!forward && row < 0) row += fetchNewer();
        if (row < 0 || row >= count() || fitsFilter(m_rows[row])) return row - step;
    }
}

ArticleListModel::EdgeResult ArticleListModel::openViewEdge(const ViewSelector& view, bool forward) {
    // Probe without publishing empty views. Pending edits apply across views,
    // but rows held or cleared in the current one do not.
    const auto [hidden, sticky] = pageMembership({});
    ArticlePage page;
    const auto version = m_store.readConsistently([&](qint64) {
        constexpr ArticleCursor oldest{std::numeric_limits<qint64>::min(), 0};
        page = forward ? m_store.articlePage(view, {}, {}, hidden, sticky)
                       : m_store.newerArticles(view, {}, oldest, hidden, sticky);
        return page.ok;
    });
    if (!version) return EdgeResult::Failed;
    if (page.rows.isEmpty()) return EdgeResult::Empty;

    QScopedValueRollback guard(m_changing, true);
    changeView(view, 0);
    beginResetModel();
    m_dataVersion = version;
    m_start = forward ? std::nullopt : std::exchange(page.next, std::nullopt);
    finishReset(std::move(page), false);
    setStop(forward ? 1 : -1);
    return EdgeResult::Opened;
}

void ArticleListModel::setFilter(ViewFilter filter) {
    if (filter == m_view.filter) return;
    setStop(0);
    m_view.filter = filter;
    m_sticky.clear();
    m_heldPreviews.clear();
    m_hidden.clear();
    m_clearedPreviews.clear();
    emit viewChanged();
    resetPages(true);
}

void ArticleListModel::setDay(DayInterval day) {
    if (day == m_view.day) return;
    setStop(0);
    // Every loaded row left with the old day. Start the new one from its newest article, as
    // another filter does, rather than at the old window's place.
    m_view.day = day;
    m_sticky.clear();
    m_heldPreviews.clear();
    m_hidden.clear();
    m_clearedPreviews.clear();
    // An open article from another day sits outside every row of this one. J and K start from
    // the top instead of continuing from its place. One still in the day keeps its place, even
    // when a filter or search leaves it out of the list.
    if (m_current) {
        const auto open = m_store.articlesByIds({m_current}, Store::Fields::List);
        if (open.isEmpty() || open.first().publishedAt < day.start || open.first().publishedAt >= day.end) m_current = 0;
    }
    resetPages(true);
}

void ArticleListModel::setIncludeHidden(bool include) {
    if (include == m_view.includeHidden) return;
    setStop(0);
    m_view.includeHidden = include;
    m_sticky.clear();
    m_heldPreviews.clear();
    m_hidden.clear();
    m_clearedPreviews.clear();
    emit viewChanged();
    resetPages(true);
}

void ArticleListModel::setSearchQuery(const QString& query) {
    if (query == m_query.text() && !m_loadFailed) return;
    m_query = SearchQuery(query, m_query.mode());
    setStop(0);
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

// A row admitted only by a pending edit must disappear if that edit fails.
void ArticleListModel::holdStoredRow(const ArticleRecord& row, QSet<qint64>& sticky) const {
    if ((m_view.filter == ViewFilter::Unread && !row.isRead) ||
        (m_view.filter == ViewFilter::Starred && row.isStarred))
        sticky.insert(row.id);
}

// Only override the flag predicate. The store still applies account, view,
// search and cursor restrictions, and Clear Read always takes precedence.
ArticleListModel::PageMembership ArticleListModel::pageMembership(PageMembership page) const {
    if (!m_view.includeHidden) {
        auto pending = m_previewHidden;
        pending.remove(m_current);   // the open article stays until the reader moves on
        page.hidden.unite(pending);
    }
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
    // Until the import commits, the stored star still protects a row a rule
    // matches. Hide it as the store will, except the open article.
    // Recorded while hidden articles are shown too: it applies once they are
    // not. The open article is recorded but kept until the reader moves on.
    if (!readFlag) {
        const bool hides = !value && row >= 0 && m_rows[row].filtered;
        if ((hides ? (m_previewHidden.insert(id), true) : m_previewHidden.remove(id)) && !m_view.includeHidden
            && id != m_current)
            return reload();
    }
    const bool affectsFilter = m_view.filter == (readFlag ? ViewFilter::Unread : ViewFilter::Starred);
    if (row >= 0) {
        if (affectsFilter) m_heldPreviews.insert(id);
        emit dataChanged(index(row), index(row), {readFlag ? IsReadRole : IsStarredRole, HiddenByRuleRole});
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
    const bool refresh = !m_clearedPreviews.isEmpty() || !m_previewHidden.isEmpty() ||
                         (m_view.filter == ViewFilter::Unread && !m_previews.read.isEmpty()) ||
                         (m_view.filter == ViewFilter::Starred && !m_previews.star.isEmpty());
    m_previews = {};
    m_heldPreviews.clear();
    m_previewHidden.clear();
    if (!m_clearedPreviews.isEmpty()) {
        // Clear Read hid provisional rows. Undo that hiding on rollback.
        for (const auto& a : m_store.articlesByIds(m_clearedPreviews.values(), Store::Fields::List))
            if (!a.isRead) m_hidden.remove(a.id);
        m_clearedPreviews.clear();
    }
    if (refresh) reload();
    if (count()) emit dataChanged(index(0), index(count() - 1), {IsReadRole, IsStarredRole, HiddenByRuleRole});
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
int ArticleListModel::navigationRow(int currentIndex, bool forward) {
    if (m_changing) return -1;
    if (!m_current) return m_stop ? rowFromStop(forward) : -1;
    if (articleIdAt(currentIndex) == m_current) return currentIndex;
    const int row = rowForArticle(m_current);
    if (row >= 0) return row;
    const auto selected = m_store.articlesByIds({m_current}, Store::Fields::List);
    if (selected.isEmpty()) return -1;
    if (const int shown = showPageAt(selected.first()); shown >= 0) return shown;
    // The list no longer has the open article, for example after a rule hid
    // it. Within the loaded rows, continue from the place it had.
    const auto at = key(selected.first());
    if (m_rows.isEmpty() || (m_next && at < key(m_rows.last()))) return -1;
    const auto older = std::find_if(m_rows.cbegin(), m_rows.cend(), [&](const auto& a) { return key(a) < at; });
    const int place = int(older - m_rows.cbegin());
    return forward ? place - 1 : place;
}

int ArticleListModel::showPageAt(const ArticleRecord& target) {
    const auto [hidden, sticky] = pageMembership();
    Window window{m_query, hidden, sticky, {}, {}};
    if (!pageAt(target, window)) return -1;
    auto& page = window.page;
    m_start = window.start;
    QScopedValueRollback guard(m_changing, true);
    beginResetModel();
    m_rows = std::move(page.rows);
    m_next = page.next;
    endResetModel();
    emit countChanged();
    return rowForArticle(target.id);
}

void ArticleListModel::rebuildFeeds() {
    m_feedTitles.clear();
    m_feedIcons.clear();
    m_feedAccounts.clear();
    for (const auto& f : m_store.feeds()) {
        m_feedTitles[f.id] = displayTitle(f);
        m_feedIcons[f.id] = f.iconPath;
        m_feedAccounts[f.id] = f.accountId;
    }
}

// Every refresh reports its feed. Only a new icon shows in the list.
void ArticleListModel::onFeedStateChanged(qint64 feedId) {
    const auto feed = m_store.feed(feedId);
    if (!feed || m_feedIcons.value(feedId) == feed->iconPath) return;
    m_feedIcons[feedId] = feed->iconPath;
    for (int i = 0; i < m_rows.size(); ++i)
        if (m_rows[i].feedId == feedId) emit dataChanged(index(i), index(i), {IconPathRole});
}

bool ArticleListModel::pageAt(const ArticleRecord& target, Window& window) const {
    const auto above = m_store.newerArticles(m_view, window.query, key(target), window.hidden, window.sticky,
                                              ArticlePage::size - 1);
    if (!above.ok) return window.page.ok = false;
    auto around = m_store.articlePage(m_view, window.query, above.next, window.hidden, window.sticky);
    if (!around.ok) return window.page.ok = false;
    if (!std::any_of(around.rows.cbegin(), around.rows.cend(), [&](const auto& a) { return a.id == target.id; })) return false;
    window.start = above.next;
    window.page = std::move(around);
    return true;
}

ArticlePage ArticleListModel::readWindow(Load load) {
    Window window;
    PageMembership stored;
    const auto version = m_store.readConsistently([&](qint64 current) {
        stored = {m_hidden, m_sticky};
        if (current != m_dataVersion && !stored.hidden.isEmpty()) {
            if (!m_store.retainRead(stored.hidden)) return false;
            stored.hidden.unite(m_hidden & m_clearedPreviews);
        }
        if (load == Load::Refresh && m_view.filter != ViewFilter::All)
            for (const auto& row : m_rows)
                if (!stored.hidden.contains(row.id)) holdStoredRow(row, stored.sticky);
        // Resolve and page with pending edits, but never commit provisional membership.
        const auto [hidden, sticky] = pageMembership(stored);
        window = {m_query, hidden, sticky, {}, {}};
        window.query = m_store.resolveSearch(m_view, m_query, window.hidden, window.sticky);
        if (load == Load::Refresh && window.query == m_query) return refreshPage(window);

        // A new expression has its own ordering. Keep a reading position only
        // if the row still belongs to this result, otherwise start at the head.
        window.page = m_store.articlePage(m_view, window.query, {}, window.hidden, window.sticky);
        if (!window.page.ok || !window.page.next || load == Load::First) return window.page.ok;
        for (const auto id : {load == Load::Refresh ? m_anchor : 0, m_current}) {
            if (!id || window.hidden.contains(id)) continue;
            const auto selected = m_store.articlesByIds({id}, Store::Fields::List);
            if (selected.isEmpty()) continue;
            if (key(selected.first()) >= *window.page.next) {
                if (std::any_of(window.page.rows.cbegin(), window.page.rows.cend(),
                                [id](const auto& row) { return row.id == id; })) break;
            } else if (pageAt(selected.first(), window) || !window.page.ok) break;
        }
        return window.page.ok;
    });
    if (!version) return {{}, {}, false};
    m_dataVersion = version;
    m_query = std::move(window.query);
    m_hidden = std::move(stored.hidden);
    m_sticky = std::move(stored.sticky);
    m_start = window.start;
    return std::move(window.page);
}

void ArticleListModel::resetPages(bool restore) {
    QScopedValueRollback guard(m_changing, true);
    beginResetModel();
    finishReset(readWindow(restore ? Load::Restore : Load::First), restore);
}

void ArticleListModel::finishReset(ArticlePage page, bool restore) {
    m_loadFailed = !page.ok;
    if (m_loadFailed) {
        m_start.reset();
        m_dataVersion.reset();
        m_query = m_query.failedFor(m_view);
    }
    m_retryRestore = m_loadFailed && restore;
    m_anchor = 0;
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

bool ArticleListModel::refreshPage(Window& window) const {
    window.start = m_start;
    auto& [query, hidden, sticky, cursor, page] = window;
    // Keep at most one page of arrivals above the loaded window. For a large
    // prepend, retain the reading position and page back toward the head on demand.
    const int depth = std::max(count(), ArticlePage::size);
    page = m_store.articlePage(m_view, query, cursor, hidden, sticky, depth);
    if (!page.ok) return false;
    if (cursor && page.rows.size() < ArticlePage::size) {
        // Refill from the nearest newer neighbours, keeping surviving rows in place.
        if (page.rows.isEmpty()) {
            page = m_store.articlePage(m_view, query, {}, hidden, sticky);
            if (!page.ok) return false;
            cursor.reset();
        } else {
            auto above = m_store.newerArticles(m_view, query, key(page.rows.first()), hidden, sticky,
                                               ArticlePage::size - int(page.rows.size()));
            if (!above.ok) return false;
            cursor = above.next;
            above.rows.append(std::move(page.rows));
            page.rows = std::move(above.rows);
        }
    } else if (!m_rows.isEmpty() && page.next && *page.next > key(m_rows.last())) {
        const auto above = m_store.newerArticles(m_view, query, key(m_rows.last()), hidden, sticky,
                                                 count() + ArticlePage::size - 1);
        if (!above.ok) return false;
        int anchor = rowForArticle(m_anchor);
        if (anchor < 0) anchor = rowForArticle(m_current);
        if (!above.next || anchor >= 0 || cursor) {
            auto start = above.next;
            if (start && anchor >= 0 && key(m_rows[anchor]) >= *start) {
                // Backfilled stories can split the old window. Retain the viewport,
                // even when the previous tail is no longer nearby.
                const auto prior = m_store.newerArticles(m_view, query, key(m_rows[anchor]), hidden, sticky, anchor + 1);
                if (!prior.ok) return false;
                start = prior.next;
            }
            page = m_store.articlePage(m_view, query, start, hidden, sticky,
                                       std::max(depth, int(above.rows.size()) + 1));
            if (!page.ok) return false;
            cursor = start;
        }
    }
    return true;
}

void ArticleListModel::reload() {
    if (m_loadFailed && m_rows.isEmpty()) { resetPages(m_retryRestore); return; }
    // A failed refresh keeps both the previous window and its read scope.
    auto page = readWindow(Load::Refresh);
    if (!page.ok) {
        if (!m_loadFailed) {
            m_loadFailed = true;
            emit countChanged();
        }
        return;
    }
    const bool recovered = m_loadFailed;
    m_loadFailed = false;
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
        if (a.isRead == b.isRead && a.isStarred == b.isStarred && a.filtered == b.filtered && a.title == b.title && a.markedTitle == b.markedTitle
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
