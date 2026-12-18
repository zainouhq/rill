#pragma once
#include <QAbstractListModel>
#include <QSet>
#include "store/Store.h"

namespace rill {

class ArticleListModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int viewKind READ viewKind NOTIFY viewChanged)
    Q_PROPERTY(qint64 viewId READ viewId NOTIFY viewChanged)
    Q_PROPERTY(QString searchQuery READ searchQuery WRITE setSearchQuery NOTIFY searchQueryChanged)
    Q_PROPERTY(bool loadFailed READ loadFailed NOTIFY countChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Roles { ArticleIdRole = Qt::UserRole + 1, TitleRole, FeedTitleRole, AuthorRole, PublishedAtRole,
                 SummaryRole, IsReadRole, IsStarredRole, UrlRole, FeedIdRole, AccountIdRole, HighlightedTitleRole };

    explicit ArticleListModel(Store& store, QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = {}) const override;
    bool canFetchMore(const QModelIndex& parent = {}) const override;
    void fetchMore(const QModelIndex& parent = {}) override;
    Q_INVOKABLE void ensureRow(int row);
    Q_INVOKABLE int fetchNewer();
    Q_INVOKABLE int navigationRow(int currentIndex);
    Q_INVOKABLE void setCurrentArticle(qint64 id) { m_current = id; }
    Q_INVOKABLE void setScrollAnchor(int row) { m_anchor = articleIdAt(row); }
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    bool loadFailed() const { return m_loadFailed; }
    int count() const { return rowCount(); }

    Q_INVOKABLE void setView(int viewKind, qint64 id, qint64 accountId = 0);
    void setView(const ViewSelector& view);
    // Same view, another filter: the search stays; rows kept only by stickiness go.
    void setFilter(ViewFilter filter);
    ViewSelector view() const { return m_view; }
    int viewKind() const { return int(m_view.kind); }
    qint64 viewId() const { return m_view.id; }

    QString searchQuery() const { return m_query; }
    void setSearchQuery(const QString& query);

    Q_INVOKABLE int rowForArticle(qint64 id) const;
    Q_INVOKABLE qint64 articleIdAt(int row) const;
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
    void countChanged();

private:
    struct PageMembership { QSet<qint64> hidden, sticky; };
    PageMembership pageMembership() const;
    void holdStoredRow(const ArticleRecord& row);
    bool updateFlags(const QSet<qint64>& flags);
    void resetPages(bool restore = false);
    int showPageAt(const ArticleRecord& target);
    bool pageAt(const ArticleRecord& target, ArticlePage& page);
    void rebuildFeedTitles();

    Store& m_store;
    ViewSelector m_view;
    QString m_query;
    QList<ArticleRecord> m_rows;
    std::optional<ArticleCursor> m_next, m_start;
    qint64 m_current = 0;
    qint64 m_anchor = 0;
    bool m_changing = false;
    bool m_loadFailed = false;
    bool m_retryRestore = false;
    std::optional<qint64> m_dataVersion;
    ArticleFlagPreviews m_previews;
    QSet<qint64> m_clearedPreviews, m_heldPreviews;
    QSet<qint64> m_sticky;
    QHash<qint64, QString> m_feedTitles;
    QSet<qint64> m_hidden;
    QHash<qint64, qint64> m_feedAccounts;
};

}
