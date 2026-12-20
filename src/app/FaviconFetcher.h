#pragma once
#include <QNetworkAccessManager>
#include <QObject>
#include <QHash>
#include <QUrl>
#include "store/Store.h"

class FaviconFetcher : public QObject {
    Q_OBJECT
public:
    FaviconFetcher(rill::Store& store, QNetworkAccessManager* nam, const QString& cacheDir, QObject* parent = nullptr);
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
    bool cacheWritable();
    void cacheFailed(const QString& path, const QString& error);

    rill::Store& m_store;
    QNetworkAccessManager* m_nam;
    QString m_cacheDir;
    QHash<qint64, Attempt> m_attempted;
    quint64 m_lastAttempt = 0;
    // Set by a failed save and cleared by a successful one. While set, one download runs at a time.
    bool m_cacheFailing = false;
    quint64 m_trial = 0;
    int m_deadlineMs = 30000;
};
