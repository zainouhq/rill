#pragma once
#include <QObject>
#include <QVariantMap>
#include "models/ArticleListModel.h"
#include "models/SidebarModel.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"

class AppController : public QObject {
    Q_OBJECT
    Q_PROPERTY(rill::SidebarModel* sidebar READ sidebar CONSTANT)
    Q_PROPERTY(rill::ArticleListModel* articles READ articles CONSTANT)
    Q_PROPERTY(bool syncing READ syncing NOTIFY syncingChanged)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY pendingCountChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY statusMessageChanged)
public:
    AppController(rill::Store& store, rill::SyncEngine& engine, QObject* parent = nullptr);

    void ensureDefaultAccounts();

    rill::SidebarModel* sidebar() { return &m_sidebar; }
    rill::ArticleListModel* articles() { return &m_articles; }
    bool syncing() const { return m_engine.isSyncing(); }
    int pendingCount() const { return m_pendingCount; }
    QString statusMessage() const { return m_status; }

    Q_INVOKABLE void selectView(int viewKind, qint64 id);
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void setRead(qint64 articleId, bool read);
    Q_INVOKABLE void setStarred(qint64 articleId, bool starred);
    Q_INVOKABLE bool addFeed(const QString& url, const QString& title = QString());
    Q_INVOKABLE QString importOpml(const QString& path);
    Q_INVOKABLE QVariantMap articleDetails(qint64 id);

signals:
    void syncingChanged();
    void pendingCountChanged();
    void statusMessageChanged();

private:
    void queueFor(qint64 articleId, const QString& action);
    void updatePendingCount();
    void setStatus(const QString& s);

    rill::Store& m_store;
    rill::SyncEngine& m_engine;
    rill::SidebarModel m_sidebar;
    rill::ArticleListModel m_articles;
    int m_pendingCount = 0;
    QString m_status;
};
