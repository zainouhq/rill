#pragma once
#include <QAbstractListModel>
#include <QSet>
#include "store/Store.h"
#include "ItemKey.h"

namespace rill {

class ArticleListModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int viewKind READ viewKind NOTIFY viewChanged)
    Q_PROPERTY(qint64 viewId READ viewId NOTIFY viewChanged)
    Q_PROPERTY(QString searchQuery READ searchQuery WRITE setSearchQuery NOTIFY searchQueryChanged)
    Q_PROPERTY(bool exactSearch READ exactSearch WRITE setExactSearch NOTIFY exactSearchChanged)
    Q_PROPERTY(bool loadFailed READ loadFailed NOTIFY countChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int stop READ stop NOTIFY stopChanged)
public:
    enum Roles { ArticleIdRole = Qt::UserRole + 1, TitleRole, FeedTitleRole, AuthorRole, PublishedAtRole,
                 SummaryRole, IsReadRole, IsStarredRole, UrlRole, FeedIdRole, AccountIdRole, HighlightedTitleRole,
                 HiddenByRuleRole, IconPathRole };

    explicit ArticleListModel(Store& store, QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = {}) const override;
    bool canFetchMore(const QModelIndex& parent = {}) const override;
    void fetchMore(const QModelIndex& parent = {}) override;
    Q_INVOKABLE void ensureRow(int row);
    Q_INVOKABLE int fetchNewer();
    // Whether J (forward) or K leaves this view: from its last or first article, or from the stop there.
    bool atViewEdge(bool forward) const;
    enum class EdgeResult { Opened, Empty, Failed };
    // Opens a view stepped into and stops there with no article open.
    EdgeResult openViewEdge(const ViewSelector& view, bool forward);
    // The pause between two views: 1 before the first article, -1 after the last one, 0 when not at it.
    int stop() const { return m_stop; }
    // The open article's row for J (forward) or K. When the article left the
    // list, the row before (J) or after (K) the place it had. At a stop, the row before (J) or after (K) the
    // one to open.
    Q_INVOKABLE int navigationRow(int currentIndex, bool forward = true);
    Q_INVOKABLE void setCurrentArticle(const QVariant& id) { m_current = id.toLongLong(); if (m_current) setStop(0); }
    Q_INVOKABLE void setScrollAnchor(int row) { m_anchor = articleIdAt(row); }
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    bool loadFailed() const { return m_loadFailed; }
    int count() const { return rowCount(); }

    Q_INVOKABLE void setView(int viewKind, qint64 id, qint64 accountId = 0);
    // keep: an article of the view to list and treat as open even where Unread or Starred would leave it out.
    void setView(const ViewSelector& view, qint64 keep = 0);
    // Same view, another filter: the search stays; rows kept only by stickiness go.
    void setFilter(ViewFilter filter);
    // Today moved to another local day: the search stays and the list starts at the day's newest
    // article, keeping the open one only if it belongs to the new day.
    void setDay(DayInterval day);
    // Also list articles a rule hides, marked by hiddenByRule. Survives view changes.
    void setIncludeHidden(bool include);
    ViewSelector view() const { return m_view; }
    int viewKind() const { return int(m_view.kind); }
    qint64 viewId() const { return m_view.id; }

    QString searchQuery() const { return m_query.text(); }
    SearchQuery search() const { return m_query; }
    bool exactSearch() const { return m_query.mode() == SearchMode::Exact; }
    void setExactSearch(bool exact);
    void setSearchQuery(const QString& query);

    Q_INVOKABLE int rowForArticle(const QVariant& id) const { return rowForArticle(id.toLongLong()); }
    Q_INVOKABLE QVariant articleIdAt(const QVariant& row) const { return itemKey(articleIdAt(row.toInt())); }
    int rowForArticle(qint64 id) const;
    qint64 articleIdAt(int row) const;
    Q_INVOKABLE bool isReadAt(int row) const;
    // Show pending edits while an import holds the database writer. Keep the
    // stored rows unchanged so a failed write can restore their original flags.
    const ArticleFlagPreviews& previews() const { return m_previews; }
    bool displayedRead(const ArticleRecord& a) const { return m_previews.read.value(a.id, a.isRead); }
    bool displayedStar(const ArticleRecord& a) const { return m_previews.star.value(a.id, a.isStarred); }
    void previewFlag(qint64 id, bool readFlag, bool value);
    void previewReads(const QList<qint64>& ids);
    void clearFlagPreviews();
    Q_INVOKABLE qint64 accountIdAt(int row) const;
    Q_INVOKABLE int nextUnreadRow(int fromRow);
    Q_INVOKABLE void clearRead();
    const QList<ArticleRecord>& rows() const { return m_rows; }

public slots:
    void reload();

signals:
    void viewChanged();
    void searchQueryChanged();
    void exactSearchChanged();
    void countChanged();
    void stopChanged();

private:
    struct PageMembership { QSet<qint64> hidden, sticky; };
    PageMembership pageMembership() const { return pageMembership({m_hidden, m_sticky}); }
    PageMembership pageMembership(PageMembership page) const;
    void holdStoredRow(const ArticleRecord& row, QSet<qint64>& sticky) const;
    bool updateFlags(const QSet<qint64>& flags);
    void changeView(const ViewSelector& view, qint64 keep);
    void setStop(int stop);
    bool fitsFilter(const ArticleRecord& row) const;
    int rowFromStop(bool forward);
    void resetPages(bool restore = false);
    void finishReset(ArticlePage page, bool restore);
    int showPageAt(const ArticleRecord& target);
    enum class Load { First, Restore, Refresh };
    struct Window {
        SearchQuery query;
        QSet<qint64> hidden, sticky;
        std::optional<ArticleCursor> start;
        ArticlePage page;
    };
    ArticlePage readWindow(Load load);
    bool refreshPage(Window& window) const;
    bool pageAt(const ArticleRecord& target, Window& window) const;
    void rebuildFeeds();
    void onFeedStateChanged(qint64 feedId);

    Store& m_store;
    ViewSelector m_view;
    SearchQuery m_query;
    QList<ArticleRecord> m_rows;
    std::optional<ArticleCursor> m_next, m_start;
    qint64 m_current = 0;
    qint64 m_anchor = 0;
    int m_stop = 0;
    bool m_changing = false;
    bool m_loadFailed = false;
    bool m_retryRestore = false;
    std::optional<qint64> m_dataVersion;
    ArticleFlagPreviews m_previews;
    QSet<qint64> m_clearedPreviews, m_heldPreviews;
    QSet<qint64> m_previewHidden;   // rows a pending unstar exposes to a rule
    QSet<qint64> m_sticky;
    QHash<qint64, QString> m_feedTitles, m_feedIcons;
    QSet<qint64> m_hidden;
    QHash<qint64, qint64> m_feedAccounts;
};

}
