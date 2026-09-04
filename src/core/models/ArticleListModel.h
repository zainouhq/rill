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
public:
    enum Roles { ArticleIdRole = Qt::UserRole + 1, TitleRole, FeedTitleRole, AuthorRole, PublishedAtRole,
                 SummaryRole, IsReadRole, IsStarredRole, UrlRole, FeedIdRole };

    explicit ArticleListModel(Store& store, QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE void setView(int viewKind, qint64 id);
    void setView(const ViewSelector& view);
    ViewSelector view() const { return m_view; }
    int viewKind() const { return int(m_view.kind); }
    qint64 viewId() const { return m_view.id; }

    QString searchQuery() const { return m_query; }
    void setSearchQuery(const QString& query);

    Q_INVOKABLE int rowForArticle(qint64 id) const;
    Q_INVOKABLE qint64 articleIdAt(int row) const;
    Q_INVOKABLE int nextUnreadRow(int fromRow) const;

public slots:
    void reload();

signals:
    void viewChanged();
    void searchQueryChanged();

private:
    QList<ArticleRecord> fetch() const;
    void rebuildFeedTitles();

    Store& m_store;
    ViewSelector m_view;
    QString m_query;
    QList<ArticleRecord> m_rows;
    QSet<qint64> m_sticky;
    QHash<qint64, QString> m_feedTitles;
};

}
