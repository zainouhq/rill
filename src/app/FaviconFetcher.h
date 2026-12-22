#pragma once
#include <QNetworkAccessManager>
#include <QObject>
#include <QHash>
#include <QSet>
#include <QUrl>
#include <memory>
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
    // The icons a page names, the most suitable first.
    static QList<QUrl> pageIcons(const QString& html, const QUrl& pageUrl);
    // Channels share YouTube's /favicon.ico. Their own picture is on the channel's page.
    static bool isYouTubeChannel(const QUrl& site);

signals:
    void fetched(qint64 feedId, const QString& path);

private:
    // One search for a feed's icon. A newer one for the feed replaces it, even for the same site.
    struct Attempt { QString site; quint64 id = 0; };
    struct Search {
        qint64 feedId = 0, accountId = 0;
        Attempt attempt;
        QList<QUrl> icons{};     // still to try
        bool pageRead = false;
        bool channel = false;    // the page comes first and /favicon.ico is the fallback
        bool hasIcon = false;    // the fallback is already in place
        std::shared_ptr<void> slot{};   // held while the search runs, released with its last copy
    };
    // A downloaded icon for one search's feed.
    struct Icon { Attempt attempt; QString path; bool fallback = false; };
    QString cachePath(const QUrl& icon) const;
    QNetworkReply* get(const QUrl& url, const QByteArray& accept);
    bool current(const Search& search) const { return m_attempted.value(search.feedId).id == search.attempt.id; }
    void start(Search search);
    void tryNext(Search search);
    void fetchIcon(const Search& search, const QUrl& url);
    void readPage(const Search& search);
    void saveIcon(const rill::FeedRecord& feed, const Icon& icon);
    void endWithoutIcon(const Search& search);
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
    // Accounts checked during another account's trial. If that trial fails, they get their own.
    QSet<qint64> m_waitingAccounts;
    QHash<qint64, quint64> m_failedAttempts;   // each feed's last attempt whose file could not be saved
    QHash<qint64, Icon> m_unsaved;             // on disk, but the library did not take the path
    // A large import would otherwise ask one host for hundreds of pages at once, and the requests
    // that had to wait for the connection would run into their deadlines.
    int m_running = 0;
    QList<Search> m_queued;
    int m_deadlineMs = 30000;
};
