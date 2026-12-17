#include "ArticleListModel.h"
#include "FeedTitle.h"
#include <QRegularExpression>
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

bool newestFirst(const ArticleRecord& x, const ArticleRecord& y) {
    return x.publishedAt != y.publishedAt ? x.publishedAt > y.publishedAt : x.id > y.id;
}
}

ArticleListModel::ArticleListModel(Store& store, QObject* parent) : QAbstractListModel(parent), m_store(store) {
    connect(&m_store, &Store::articlesChanged, this, &ArticleListModel::reload);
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
    m_sticky.clear();
    m_hidden.clear();
    if (!m_query.isEmpty()) { m_query.clear(); emit searchQueryChanged(); }
    emit viewChanged();
    beginResetModel();
    m_rows = fetch();
    endResetModel();
    emit countChanged();
}

void ArticleListModel::setFilter(ViewFilter filter) {
    if (filter == m_view.filter) return;
    m_view.filter = filter;
    m_sticky.clear();
    m_hidden.clear();
    emit viewChanged();
    beginResetModel();
    m_rows = fetch();
    endResetModel();
    emit countChanged();
}

void ArticleListModel::setSearchQuery(const QString& query) {
    if (query == m_query) return;
    m_query = query;
    emit searchQueryChanged();
    beginResetModel();
    m_rows = fetch();
    endResetModel();
    emit countChanged();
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

int ArticleListModel::nextUnreadRow(int fromRow) const {
    for (int i = std::max(0, fromRow + 1); i < m_rows.size(); ++i) if (!m_rows[i].isRead) return i;
    return -1;
}

void ArticleListModel::rebuildFeedTitles() {
    m_feedTitles.clear();
    m_feedAccounts.clear();
    for (const auto& f : m_store.feeds()) { m_feedTitles[f.id] = displayTitle(f); m_feedAccounts[f.id] = f.accountId; }
}

QList<ArticleRecord> ArticleListModel::fetch() const {
    const bool searching = !m_query.trimmed().isEmpty();
    constexpr auto fields = Store::Fields::List;
    // Cleared rows must not consume the visible page, including on later reloads.
    const int limit = kRowLimit + int(m_hidden.size());
    auto rows = searching ? m_store.search(m_view, m_query, limit, fields)
                          : m_store.articles(m_view, limit, 0, fields);
    rows.removeIf([this](const ArticleRecord& row) { return m_hidden.contains(row.id); });
    if (rows.size() > kRowLimit) rows.resize(kRowLimit);
    // Keep previously visible hits in place when reading or unstarring an item.
    // Moving the next row up would mark an unseen article read on scroll.
    if (!m_sticky.isEmpty()) {
        auto missing = m_sticky;
        for (const auto& row : rows) missing.remove(row.id);
        if (!missing.isEmpty()) {
            const auto ids = missing.values();
            auto kept = searching ? m_store.searchAmong(ids, m_query, fields) : m_store.articlesByIds(ids, fields);
            // Reading an article may keep it visible, but moving its branch out of this folder cannot.
            if (m_view.kind == ViewKind::Folder) {
                const auto feeds = m_store.folderFeedIds(m_view.id);
                kept.removeIf([&](const auto& article) { return !feeds.contains(article.feedId); });
            }
            rows += kept;
            std::sort(rows.begin(), rows.end(), newestFirst);
        }
    }
    return rows;
}

void ArticleListModel::clearRead() {
    const bool fullPage = m_rows.size() >= kRowLimit;
    int i = m_rows.size() - 1;
    while (i >= 0) {
        if (!m_rows[i].isRead) { --i; continue; }
        int first = i;
        while (first - 1 >= 0 && m_rows[first - 1].isRead) --first;
        beginRemoveRows({}, first, i);
        for (int k = first; k <= i; ++k) { m_hidden.insert(m_rows[k].id); m_sticky.remove(m_rows[k].id); }
        m_rows.remove(first, i - first + 1);
        endRemoveRows();
        i = first - 1;
    }
    emit countChanged();
    if (fullPage && m_rows.size() < kRowLimit) reload();
}

void ArticleListModel::reload() {
    if (m_view.filter != ViewFilter::All) for (const auto& r : m_rows) m_sticky.insert(r.id);
    QList<ArticleRecord> fresh = fetch();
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
