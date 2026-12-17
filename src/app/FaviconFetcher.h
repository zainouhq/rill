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
    void fetchOne(const rill::FeedRecord& feed);

    rill::Store& m_store;
    QNetworkAccessManager* m_nam;
    QString m_cacheDir;
    QHash<qint64, QUrl> m_attempted;
    int m_deadlineMs = 30000;
};
