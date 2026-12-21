#pragma once
#include <QNetworkAccessManager>
#include <QObject>
#include <QHash>
#include <QSet>
#include <QUrl>
#include "store/Store.h"

class FaviconFetcher : public QObject {
    Q_OBJECT
public:
    FaviconFetcher(rill::Store& store, QNetworkAccessManager* nam, const QString& cacheDir, QObject* parent = nullptr);
    // Gives each feed its current site's icon: from the cache if it is there, otherwise by download.
    // An icon left from a feed's previous site is dropped first.
    void fetchMissing(qint64 accountId);
    // Bounds each download; the transfer timeout alone misses a server that trickles.
    void setDeadline(int ms) { m_deadlineMs = ms; }
    // `siteUrl`'s /favicon.ico, or an empty URL unless the site is http(s).
    static QUrl faviconUrl(const QString& siteUrl);

signals:
    void fetched(qint64 feedId, const QString& path);

private:
    // One download of a feed's icon. A newer download for the feed replaces it, even for the same URL.
    struct Attempt { QUrl url; quint64 id = 0; };
    void fetchOne(const rill::FeedRecord& feed, const Attempt& attempt);
    QString iconPath(const QUrl& url) const;
    bool cacheWritable();
    void resumeChecks(qint64 accountId);
    void cacheFailed(const QString& path, const QString& error);

    rill::Store& m_store;
    QNetworkAccessManager* m_nam;
    QString m_cacheDir;
    QHash<qint64, Attempt> m_attempted;
    quint64 m_lastAttempt = 0;
    // Set when the scratch file or a save fails, cleared by a successful save. While set, one
    // download at a time tests the cache, and checks that skip downloading wait for it.
    bool m_cacheFailing = false;
    quint64 m_trial = 0;
    QSet<qint64> m_skippedAccounts;
    // Accounts checked during another check's trial. If that trial fails, they get their own.
    QSet<qint64> m_waitingAccounts;
    QSet<qint64> m_importDeferred;             // checked again once the import releases the database
    QHash<qint64, quint64> m_failedAttempts;   // each feed's last attempt that could not be saved
    int m_deadlineMs = 30000;
};
