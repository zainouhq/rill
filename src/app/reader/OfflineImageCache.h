#pragma once
#include "AddressGuard.h"
#include <QFile>
#include <QHash>
#include <QSet>
#include <QUrl>
#include <functional>
#include <memory>
#include <optional>

class QNetworkAccessManager;
class QNetworkReply;
class QWebEngineUrlSchemeHandler;

namespace rill {

class Store;

// Copies of the images on Read Later pages, so a saved page keeps its pictures offline (opt-in).
//
// Each copy is a file named after its account and the image's normalized address (see
// normalizedImageUrl), under a directory of its own for one library. The files are the whole
// index: a copy's size is its file's size and its last use the file's modification time, so
// nothing else can disagree with what is on disk. A download is kept only once it is complete
// and an image, so a failed or interrupted one leaves no file behind.
//
// Downloads happen only while the cache is on and remote images load automatically. A saved
// page's images are fetched when it is saved or opened, making room by evicting the least
// recently used copies. Turning the cache on fetches every saved page's images until the limit,
// newest save first, without evicting. Copies that no saved page shows any more are removed.
// Only public addresses are asked (AddressGuard), except that a page being saved or opened may ask
// its own server. An image skipped for its address is tried again when its page is opened.
class OfflineImageCache : public AddressGuard {
    Q_OBJECT
    Q_PROPERTY(qint64 sizeBytes READ sizeBytes NOTIFY changed)
    Q_PROPERTY(int imageCount READ imageCount NOTIFY changed)
    // Moves on when the copies go (clear, or the cache turned off): a page showing them re-renders.
    Q_PROPERTY(int generation READ generation NOTIFY changed)
public:
    static constexpr const char* kScheme = "rill-image";
    // Before QtWebEngine starts. Articles load copies as rill-image:/<account>/<key>.
    static void registerScheme();
    // The directory for the library at `libraryPath` under the application's cache directory.
    static QString directoryFor(const QString& cacheRoot, const QString& libraryPath);
    static constexpr qint64 kMaxImageBytes = 16 * 1024 * 1024;

    OfflineImageCache(Store& store, QNetworkAccessManager* nam, const QString& directory, QObject* parent = nullptr);
    ~OfflineImageCache() override;

    QString directory() const { return m_dir; }
    // The settings at startup: like the setters, but turning on does not fill the cache, and a
    // limit already exceeded evicts nothing by itself: setLimit() does that (after removing
    // orphans, say). A download meanwhile still makes room under this limit.
    void restore(bool enabled, bool downloadsAllowed, qint64 limit);
    // Off deletes every copy and stops downloads; on (with downloads allowed) fills the cache.
    void setEnabled(bool enabled);
    bool enabled() const { return m_enabled; }
    // Whether remote images load automatically. Without that nothing is fetched.
    void setDownloadsAllowed(bool allowed);
    bool downloadsAllowed() const { return m_downloadsAllowed; }
    // Over the new limit, the least recently used copies go at once.
    void setLimit(qint64 bytes);
    qint64 limit() const { return m_limit; }
    qint64 sizeBytes() const { return m_size; }
    int imageCount() const { return int(m_entries.size()); }
    int generation() const { return m_generation; }

    // The local address of the copy of `url` (normalized) for `accountId`, or empty.
    QUrl localUrl(qint64 accountId, const QUrl& url) const;
    // Downloads the missing images of one saved page, evicting least-recently-used copies.
    void cachePage(qint64 articleId);
    // Every saved page's missing images, newest save first, until the limit. Never evicts.
    void fillSavedPages();
    // Copies no saved page shows any more. Nothing goes when the library cannot be read.
    void removeOrphans();
    // The same, a few pages per turn of the event loop so a large library does not hold up the
    // window, then `done`. A clear meanwhile ends it early; `done` still follows.
    void removeOrphansInSteps(std::function<void()> done);
    // The copies a saved page's stored text names now (cached or not), for pageChanged().
    QSet<QString> pageKeys(qint64 articleId) const;
    // A save replaced the page's stored text, which named `before`: forget the copies it dropped
    // that no other page shows, then fetch its missing images. A first save drops nothing, so it
    // reads no other page.
    void pageChanged(qint64 articleId, const QSet<QString>& before);
    Q_INVOKABLE void clear();

    struct Copy { std::unique_ptr<QFile> file; QByteArray mimeType; };
    // The copy a local address names, marked as used. Empty for anything else.
    std::optional<Copy> open(const QUrl& localUrl);
    QWebEngineUrlSchemeHandler* schemeHandler() const;
    // How many copies the scheme handler has answered with (a test seam), and noting one.
    int servedCount() const { return m_served; }
    void noteServed() { ++m_served; }
    int pendingDownloads() const { return int(m_queue.size() + m_running.size()); }

    // How long a failed address waits before it is tried again, and the largest image kept.
    void setRetryDelay(qint64 ms) { m_retryDelayMs = ms; }
    void setMaxImageBytes(qint64 bytes) { m_maxImageBytes = bytes; }
    // How long a name lookup may take before its image is skipped.
    void setLookupTimeout(int ms) { m_lookupTimeoutMs = ms; }

signals:
    void changed();
    void downloadsFinished();   // the queue ran empty

private:
    struct Entry { QString path; qint64 size = 0, lastUsed = 0; };
    enum class Mode { Fill, Evict };
    struct Job {
        qint64 account = 0;
        QUrl url, referrer;
        QString key;
        Mode mode = Mode::Fill;
        QList<QUrl> openedFrom;   // the origins of the opened pages that show it; none for a fill
        std::shared_ptr<const QSet<QString>> page;   // the keys of the page it was queued for
        qint64 usedAt = 0;   // a fill's copy: older for older saves, so eviction takes those first
        QUrl target = {};         // running: the address asked last, or the one being looked up
        quint64 lookup = 0;       // the lookup it waits for, before its request or a redirect
        QNetworkReply* reply = nullptr;   // set when the download starts, after the first lookup
    };

    static QString keyFor(qint64 accountId, const QUrl& url);
    void scan();
    bool active() const { return m_enabled && m_downloadsAllowed; }
    void enqueue(std::optional<qint64> articleId, Mode mode);
    void removeUnshown(QSet<QString> candidates);
    void cancel(const QSet<QString>& keys);
    void startNext();
    void ask(Job& job, const QUrl& url);
    void send(Job& job);
    void finished(const Job& job);
    void store(const Job& job, const QByteArray& data, const QByteArray& mimeType);
    bool evict(const Job* keep = nullptr);
    void remove(const QString& key);
    void stopDownloads();
    void removeAll();

    Store& m_store;
    QNetworkAccessManager* m_nam;
    QString m_dir;
    bool m_enabled = false, m_downloadsAllowed = false;
    qint64 m_limit = 250ll * 1024 * 1024;
    qint64 m_size = 0;
    int m_generation = 0;
    QHash<QString, Entry> m_entries;            // "<account>/<hash>"
    QList<Job> m_queue;
    QList<Job> m_running;                     // in request order, including finished replies waiting for space
    QSet<QString> m_pending;                    // keys queued or running
    QHash<QString, qint64> m_failedAt;          // key -> when its download last failed
    qint64 m_retryDelayMs = 10 * 60 * 1000;
    qint64 m_maxImageBytes = kMaxImageBytes;
    int m_lookupTimeoutMs = 30000;
    quint64 m_lastLookup = 0;
    QWebEngineUrlSchemeHandler* m_handler = nullptr;
    int m_served = 0;
};

}
