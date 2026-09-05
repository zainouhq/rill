#pragma once
#include <QObject>
#include <QSet>
#include <QVariantMap>
#include "Settings.h"
#include "models/AccountsModel.h"
#include "models/ArticleListModel.h"
#include "models/SidebarModel.h"
#include "reader/ArticleDocument.h"
#include "reader/ReaderExtractor.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"

class QNetworkAccessManager;

class AppController : public QObject {
    Q_OBJECT
    Q_PROPERTY(rill::SidebarModel* sidebar READ sidebar CONSTANT)
    Q_PROPERTY(rill::ArticleListModel* articles READ articles CONSTANT)
    Q_PROPERTY(rill::AccountsModel* accounts READ accounts CONSTANT)
    Q_PROPERTY(Settings* settings READ settings CONSTANT)
    Q_PROPERTY(bool syncing READ syncing NOTIFY syncingChanged)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY pendingCountChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY statusMessageChanged)
    Q_PROPERTY(qint64 accountFilter READ accountFilter WRITE setAccountFilter NOTIFY accountFilterChanged)
    Q_PROPERTY(int viewKind READ viewKind NOTIFY viewChanged)
    Q_PROPERTY(qint64 viewId READ viewId NOTIFY viewChanged)
public:
    AppController(rill::Store& store, rill::SyncEngine& engine, Settings& settings, rill::ThemeProvider& theme,
                  rill::ReaderExtractor* extractor, QNetworkAccessManager* nam = nullptr, QObject* parent = nullptr);

    void ensureDefaultAccounts();

    rill::SidebarModel* sidebar() { return &m_sidebar; }
    rill::ArticleListModel* articles() { return &m_articles; }
    rill::AccountsModel* accounts() { return &m_accounts; }
    Settings* settings() { return &m_settings; }
    bool syncing() const { return m_engine.isSyncing(); }
    int pendingCount() const { return m_pendingCount; }
    QString statusMessage() const { return m_status; }
    qint64 accountFilter() const { return m_accountFilter; }
    void setAccountFilter(qint64 accountId);
    int viewKind() const { return int(m_view.kind); }
    qint64 viewId() const { return m_view.id; }

    Q_INVOKABLE void selectView(int viewKind, qint64 id);
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void refreshFeed(qint64 feedId);
    Q_INVOKABLE void setRead(qint64 articleId, bool read);
    Q_INVOKABLE void setStarred(qint64 articleId, bool starred);
    Q_INVOKABLE int unreadCountInView(int viewKind, qint64 id);
    Q_INVOKABLE int markAllRead(int viewKind, qint64 id);
    Q_INVOKABLE void openInBrowser(const QString& url, bool background);
    Q_INVOKABLE void copyLink(const QString& url);
    Q_INVOKABLE bool markReadOnScroll(qint64 accountId);
    Q_INVOKABLE void setMarkReadOnScroll(qint64 accountId, bool on);
    Q_INVOKABLE bool addFeed(const QString& url, const QString& title = QString());
    Q_INVOKABLE bool removeFeed(qint64 feedId);
    Q_INVOKABLE bool renameFeed(qint64 feedId, const QString& title);
    Q_INVOKABLE QVariantMap feedDetails(qint64 feedId);
    Q_INVOKABLE void setFeedAlwaysReaderView(qint64 feedId, bool on);
    Q_INVOKABLE void openFeedMenuAction(qint64 feedId, const QString& action);
    Q_INVOKABLE QString importOpml(const QString& path);
    Q_INVOKABLE QString exportOpml(const QString& path);
    Q_INVOKABLE QVariantMap articleDetails(qint64 id);
    Q_INVOKABLE QString articleHtml(qint64 id, bool readerView);
    Q_INVOKABLE bool hasReaderHtml(qint64 id);
    Q_INVOKABLE void requestReader(qint64 id);
    Q_INVOKABLE void addReadLater(const QString& url);
    Q_INVOKABLE void handleInstanceMessage(const QString& line);
    Q_INVOKABLE void addFreshRssAccount(const QString& name, const QString& endpoint, const QString& email, const QString& password);
    Q_INVOKABLE void reloginAccount(qint64 accountId, const QString& password);
    Q_INVOKABLE bool removeAccount(qint64 accountId);
    Q_INVOKABLE QVariantMap accountDetails(qint64 accountId);

signals:
    void syncingChanged();
    void pendingCountChanged();
    void statusMessageChanged();
    void accountFilterChanged();
    void viewChanged();
    void readerReady(qint64 articleId);
    void readerFailed(qint64 articleId, const QString& error);
    void toast(const QString& message);
    void raiseRequested();
    void accountSetupFailed(const QString& message);
    void accountSetupSucceeded(qint64 accountId);
    void authRequired(qint64 accountId, const QString& name);

private:
    static bool accountSyncsRemotely(const rill::AccountRecord& a) { return a.kind == "freshrss"; }
    void queueFor(qint64 articleId, const QString& action);
    void updatePendingCount();
    void setStatus(const QString& s);
    void applySettings();
    rill::ArticleDocumentOptions documentOptions() const;
    rill::ViewSelector scoped(int viewKind, qint64 id) const;
    QNetworkAccessManager* networkManager();

    rill::Store& m_store;
    rill::SyncEngine& m_engine;
    Settings& m_settings;
    rill::ThemeProvider& m_theme;
    rill::ReaderExtractor* m_extractor;
    QNetworkAccessManager* m_nam = nullptr;
    rill::SidebarModel m_sidebar;
    rill::ArticleListModel m_articles;
    rill::AccountsModel m_accounts;
    rill::ViewSelector m_view;
    qint64 m_accountFilter = 0;
    int m_pendingCount = 0;
    QString m_status;
    QSet<qint64> m_readerPending;
};
