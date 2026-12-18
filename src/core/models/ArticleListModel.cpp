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
    connect(&m_store, &Store::articlesChanged, this, [this](const QSet<qint64>& markedUnread) {
        // A cleared row may be revived even while it is outside this page or search.
        m_hidden.subtract(markedUnread);
        reload();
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
    m_hidden.clear();
    if (!m_query.isEmpty()) { m_query.clear(); emit searchQueryChanged(); }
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
    if (query == m_query) return;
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

bool ArticleListModel::isReadAt(int row) const {
    return (row >= 0 && row < m_rows.size()) ? m_rows[row].isRead : true;
}

qint64 ArticleListModel::accountIdAt(int row) const {
    return (row >= 0 && row < m_rows.size()) ? m_feedAccounts.value(m_rows[row].feedId) : 0;
}

int ArticleListModel::nextUnreadRow(int fromRow) {
    const int loaded = count();
    int i = std::max(0, fromRow + 1);
    for (;;) {
        for (; i < m_rows.size(); ++i) if (!m_rows[i].isRead) return i;
        if (!canFetchMore()) return -1;
        // Probe once before walking a potentially long run of pages with no unread hits.
        if (count() == loaded && !m_store.hasUnreadAfter(m_view, m_query, *m_next, m_hidden, m_sticky)) return -1;
        fetchMore();
        if (count() <= i) return -1;
    }
}

void ArticleListModel::rebuildFeedTitles() {
    m_feedTitles.clear();
    m_feedAccounts.clear();
    for (const auto& f : m_store.feeds()) { m_feedTitles[f.id] = displayTitle(f); m_feedAccounts[f.id] = f.accountId; }
}

void ArticleListModel::resetPages(bool restore) {
    QScopedValueRollback guard(m_changing, true);
    beginResetModel();
    auto page = m_store.articlePage(m_view, m_query, {}, m_hidden, m_sticky);
    m_start.reset();
    m_scrolled = false;
    // Closing search or switching filter can put the open article far from the top.
    // Read a window around its key without walking every intervening page.
    if (restore && m_current && page.next) {
        const auto selected = m_store.articlesByIds({m_current}, Store::Fields::List);
        if (!selected.isEmpty() && key(selected.first()) < *page.next) {
            const auto above = m_store.newerArticles(m_view, m_query, key(selected.first()), m_hidden, m_sticky);
            if (above.ok && !above.rows.isEmpty()) {
                auto around = m_store.articlePage(m_view, m_query, key(above.rows.first()), m_hidden, m_sticky);
                if (std::any_of(around.rows.cbegin(), around.rows.cend(), [this](const auto& a) { return a.id == m_current; })) {
                    m_start = key(above.rows.first());
                    page = std::move(around);
                }
            }
        }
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
    if (m_view.filter != ViewFilter::All)
        for (const auto& r : std::as_const(m_rows))
            if (!m_hidden.contains(r.id)) m_sticky.insert(r.id);
    // Keep at most one page of arrivals above the loaded window. For a large
    // prepend, retain the reading position and page back toward the head on demand.
    const int depth = std::max(count(), ArticlePage::size);
    auto page = m_store.articlePage(m_view, m_query, m_start, m_hidden, m_sticky, depth);
    if (!page.ok) return;
    if (m_start && page.rows.size() < ArticlePage::size) {
        // Clearing or pruning can exhaust the retained window. Refill from the head.
        page = m_store.articlePage(m_view, m_query, {}, m_hidden, m_sticky);
        if (!page.ok) return;
        m_start.reset();
    } else if (!m_rows.isEmpty() && page.next && *page.next > key(m_rows.last())) {
        const auto above = m_store.newerArticles(m_view, m_query, key(m_rows.last()), m_hidden, m_sticky,
                                                 count() + ArticlePage::size - 1);
        if (!above.ok) return;
        if (!above.next || m_scrolled || m_current || m_start) {
            page = m_store.articlePage(m_view, m_query, above.next, m_hidden, m_sticky,
                                       std::max(depth, int(above.rows.size()) + 1));
            if (!page.ok) return;
            m_start = above.next;
        }
    }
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
    for (qsizetype i = 0; i < fresh.size(); ++i) {
        const ArticleRecord& a = fresh[i];
        const ArticleRecord& b = m_rows[i];
        if (a.isRead == b.isRead && a.isStarred == b.isStarred && a.title == b.title && a.summary == b.summary
            && a.author == b.author && a.url == b.url && a.publishedAt == b.publishedAt) continue;
        m_rows[i] = a;
        emit dataChanged(index(int(i)), index(int(i)));
    }
    if (m_rows.size() != before) emit countChanged();
}

}
