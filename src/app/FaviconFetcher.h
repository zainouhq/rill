#pragma once
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QUrl>
#include "store/Store.h"

class FaviconFetcher : public QObject {
    Q_OBJECT
public:
    FaviconFetcher(rill::Store& store, QNetworkAccessManager* nam, const QString& cacheDir, QObject* parent = nullptr);
    void fetchMissing(qint64 accountId);
    static QUrl faviconUrl(const QString& siteUrl);

signals:
    void fetched(qint64 feedId, const QString& path);

private:
    void fetchOne(const rill::FeedRecord& feed);

    rill::Store& m_store;
    QNetworkAccessManager* m_nam;
    QString m_cacheDir;
    QSet<qint64> m_attempted;
};
