#include "OfflineImageCache.h"
#include "ArticleDocument.h"
#include "Url.h"
#include "store/Store.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMimeDatabase>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimer>
#include <QWebEngineUrlRequestJob>
#include <QWebEngineUrlScheme>
#include <QWebEngineUrlSchemeHandler>
#include <algorithm>
#ifdef Q_OS_WIN
#include "WindowsFile.h"
#endif

namespace rill {

using namespace Qt::StringLiterals;

namespace {

constexpr int kParallel = 4;

// The image types a copy may have, with the suffix its file takes. SVG loads as an image, so its
// scripts never run.
struct ImageType { const char* mime; const char* suffix; };
constexpr ImageType kImageTypes[] = {
    {"image/png", "png"}, {"image/jpeg", "jpg"}, {"image/gif", "gif"}, {"image/webp", "webp"}, {"image/avif", "avif"},
    {"image/svg+xml", "svg"}, {"image/bmp", "bmp"}, {"image/vnd.microsoft.icon", "ico"}, {"image/x-icon", "ico"},
};

QString suffixFor(const QString& mime) {
    for (const auto& t : kImageTypes) if (mime == QLatin1String(t.mime)) return QString::fromLatin1(t.suffix);
    return {};
}

QByteArray mimeFor(const QString& suffix) {
    for (const auto& t : kImageTypes) if (suffix == QLatin1String(t.suffix)) return t.mime;
    return {};
}

// What the bytes are, never what the server says: bytes the MIME database does not recognize as
// one of the image types above (or a kind of one, such as animated PNG) are not kept.
QString imageType(const QByteArray& data) {
    const QMimeType sniffed = QMimeDatabase().mimeTypeForData(data);
    for (const auto& t : kImageTypes)
        if (sniffed.inherits(QLatin1String(t.mime))) return QString::fromLatin1(t.mime);
    return {};
}

const QRegularExpression& fileName() {
    static const QRegularExpression re(u"^([0-9a-f]{64})\\.(png|jpg|gif|webp|avif|svg|bmp|ico)$"_s);
    return re;
}

const QRegularExpression& localPath() {
    static const QRegularExpression re(u"^/([1-9][0-9]{0,18})/([0-9a-f]{64})$"_s);
    return re;
}

bool sameOrigin(const QUrl& a, const QUrl& b) {
    const auto port = [](const QUrl& url) { return url.port(url.scheme() == u"https" ? 443 : 80); };
    return a.scheme() == b.scheme() && a.host() == b.host() && port(a) == port(b);
}

qint64 now() { return QDateTime::currentMSecsSinceEpoch(); }

// The images a saved page shows from either of its stored copies (readerHtml is empty when it is
// the same text).
QList<QUrl> pageImages(const Store::SavedPage& page) {
    const QUrl base = isWebUrl(QUrl(page.url)) ? QUrl(page.url) : QUrl();
    QList<QUrl> urls = documentImages(page.contentHtml, base);
    const QSet<QUrl> inContent(urls.cbegin(), urls.cend());   // each list alone has no duplicates
    for (const QUrl& url : documentImages(page.readerHtml, base)) if (!inContent.contains(url)) urls.append(url);
    return urls;
}

class Handler : public QWebEngineUrlSchemeHandler {
public:
    explicit Handler(OfflineImageCache* cache) : QWebEngineUrlSchemeHandler(cache), m_cache(cache) {}
    void requestStarted(QWebEngineUrlRequestJob* job) override {
        auto copy = job->requestMethod() == "GET" ? m_cache->open(job->requestUrl()) : std::nullopt;
        if (!copy) return job->fail(QWebEngineUrlRequestJob::UrlNotFound);
        auto* file = copy->file.release();
        file->setParent(job);
        m_cache->noteServed();
        // Never reused from Chromium's caches: each load passes the article's image policy, so
        // a later document in the same view cannot show a copy it may not load.
        job->setAdditionalResponseHeaders({{"Cache-Control", "no-store"}});
        job->reply(copy->mimeType, file);
    }

private:
    OfflineImageCache* m_cache;
};

}

void OfflineImageCache::registerScheme() {
    if (!QWebEngineUrlScheme::schemeByName(kScheme).name().isEmpty()) return;
    QWebEngineUrlScheme scheme(kScheme);
    scheme.setSyntax(QWebEngineUrlScheme::Syntax::Path);
    // Secure, so an https article's images are not mixed content. Not local: a local scheme
    // could not be loaded from the article's web origin at all.
    scheme.setFlags(QWebEngineUrlScheme::SecureScheme);
    QWebEngineUrlScheme::registerScheme(scheme);
}

QString OfflineImageCache::directoryFor(const QString& cacheRoot, const QString& libraryPath) {
    // A hard link can become the name SQLite uses after a clean restart. Its
    // images still belong to the same library, even when opened offline.
    QString key;
#ifdef Q_OS_WIN
    if (libraryPath != u":memory:") key = windowsFileId(libraryPath);
#endif
    if (key.isEmpty()) {
        const QFileInfo info(libraryPath);
        const QString canonical = info.canonicalFilePath();
        key = libraryPath == u":memory:" ? libraryPath : !canonical.isEmpty() ? canonical : info.absoluteFilePath();
    }
    const QByteArray id = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    return cacheRoot + u"/offline-images/"_s + QString::fromLatin1(id);
}

OfflineImageCache::OfflineImageCache(Store& store, QNetworkAccessManager* nam, const QString& directory, QObject* parent)
    : AddressGuard(parent), m_store(store), m_nam(nam), m_dir(directory) {
    m_handler = new Handler(this);
    scan();
}

OfflineImageCache::~OfflineImageCache() { stopDownloads(); }

QWebEngineUrlSchemeHandler* OfflineImageCache::schemeHandler() const { return m_handler; }

QString OfflineImageCache::keyFor(qint64 accountId, const QUrl& url) {
    const QByteArray hash = QCryptographicHash::hash(url.toString(QUrl::FullyEncoded).toUtf8(), QCryptographicHash::Sha256).toHex();
    return QString::number(accountId) + u'/' + QString::fromLatin1(hash);
}

// The files are the index. Anything else in an account's directory is left over from a write
// that never finished, and goes.
void OfflineImageCache::scan() {
    const QDir root(m_dir);
    for (const QString& account : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool ok = false;
        if (account.toLongLong(&ok) <= 0 || !ok) continue;
        QDir dir(root.filePath(account));
        for (const QFileInfo& info : dir.entryInfoList(QDir::Files | QDir::Hidden | QDir::System)) {
            const auto match = fileName().match(info.fileName());
            if (!match.hasMatch()) { QFile::remove(info.filePath()); continue; }
            const QString key = account + u'/' + match.captured(1);
            if (m_entries.contains(key)) { QFile::remove(info.filePath()); continue; }
            m_entries.insert(key, {info.filePath(), info.size(), info.lastModified().toMSecsSinceEpoch()});
            m_size += info.size();
        }
    }
}

void OfflineImageCache::restore(bool enabled, bool downloadsAllowed, qint64 limit) {
    m_limit = std::max<qint64>(0, limit);
    m_downloadsAllowed = downloadsAllowed;
    m_enabled = enabled;
    if (!enabled) removeAll();
    else if (!downloadsAllowed) stopDownloads();
}

void OfflineImageCache::setEnabled(bool enabled) {
    if (enabled == m_enabled) return;   // every Settings change reapplies it; restore() cleaned up at start
    const bool was = active();
    m_enabled = enabled;
    if (!enabled) removeAll();
    else if (!was && active()) fillSavedPages();
}

void OfflineImageCache::setDownloadsAllowed(bool allowed) {
    const bool was = active();
    m_downloadsAllowed = allowed;
    if (!allowed) stopDownloads();
    else if (!was && active()) fillSavedPages();
}

void OfflineImageCache::setLimit(qint64 bytes) {
    m_limit = std::max<qint64>(0, bytes);
    if (evict()) emit changed();
}

QUrl OfflineImageCache::localUrl(qint64 accountId, const QUrl& url) const {
    if (!m_enabled || url.isEmpty()) return {};
    const QString key = keyFor(accountId, url);
    return m_entries.contains(key) ? QUrl(QString::fromLatin1(kScheme) + u":/"_s + key) : QUrl();
}

std::optional<OfflineImageCache::Copy> OfflineImageCache::open(const QUrl& url) {
    if (!m_enabled || url.scheme() != QLatin1String(kScheme) || !url.host().isEmpty()) return std::nullopt;
    const auto match = localPath().match(url.path());
    if (!match.hasMatch()) return std::nullopt;
    const QString key = match.captured(1) + u'/' + match.captured(2);
    const auto it = m_entries.find(key);
    if (it == m_entries.end()) return std::nullopt;
    auto file = std::make_unique<QFile>(it->path);
    if (!file->open(QIODevice::ReadOnly)) {   // removed behind our back
        remove(key);
        emit changed();
        return std::nullopt;
    }
    // The file's time is the copy's last use, so the order survives a restart.
    it->lastUsed = now();
    const auto used = QDateTime::fromMSecsSinceEpoch(it->lastUsed);
#ifdef Q_OS_WIN
    // SetFileTime needs write access to the attributes. Keep the WebEngine
    // device read-only and never create or truncate a missing copy.
    QFile stamp(it->path);
    if (stamp.open(QIODevice::ReadWrite | QIODevice::ExistingOnly))
        stamp.setFileTime(used, QFileDevice::FileModificationTime);
    // A clear, eviction or orphan sweep can retire a file while WebEngine has it
    // open. Retry removal after the handle closes, unless a new copy took its place.
    connect(file.get(), &QObject::destroyed, this, [this, key, path = it->path] {
        if (m_entries.value(key).path != path) QFile::remove(path);
    });
#else
    file->setFileTime(used, QFileDevice::FileModificationTime);
#endif
    return Copy{std::move(file), mimeFor(QFileInfo(it->path).suffix())};
}

void OfflineImageCache::cachePage(qint64 articleId) { enqueue(articleId, Mode::Evict); }

void OfflineImageCache::fillSavedPages() { enqueue(std::nullopt, Mode::Fill); }

void OfflineImageCache::enqueue(std::optional<qint64> articleId, Mode mode) {
    if (!active() || !m_nam) return;
    if (mode == Mode::Fill && m_size >= m_limit) return;   // a fill never makes room
    const qint64 time = now();
    // A page being read goes before a fill, in its own order. Its jobs are collected here and enter
    // the queue together: moving them one by one takes quadratic time.
    QList<Job> opened;
    QHash<QString, qsizetype> queued;  // key -> place in the queue, of the jobs not collected yet
    qsizetype front = 0;               // the queue is all Evict jobs, then all Fill jobs
    if (mode == Mode::Evict) {
        while (front < m_queue.size() && m_queue[front].mode == Mode::Evict) ++front;
        for (qsizetype i = 0; i < m_queue.size(); ++i) queued.insert(m_queue[i].key, i);
    }
    qint64 rank = 0;
    m_store.savedPages([&](const Store::SavedPage& page) {
        const QList<QUrl> urls = pageImages(page);
        if (urls.isEmpty()) return true;
        auto keys = std::make_shared<QSet<QString>>();
        for (const QUrl& url : urls) keys->insert(keyFor(page.accountId, url));
        // Where the browser would say the request comes from: the page's origin, and nothing
        // from an https page to a plain http host.
        QUrl origin = QUrl(page.url).adjusted(QUrl::RemoveUserInfo | QUrl::RemovePath | QUrl::RemoveQuery | QUrl::RemoveFragment);
        if (!isWebUrl(origin)) origin = QUrl();
        else origin.setPath(u"/"_s);
        for (const QUrl& url : urls) {
            const QUrl referrer = origin.scheme() == u"https" && url.scheme() != u"https" ? QUrl() : origin;
            const QString key = keyFor(page.accountId, url);
            if (m_entries.contains(key)) continue;
            if (m_pending.contains(key)) {
                if (mode != Mode::Evict) continue;
                // Already on its way for a fill or another page: it is now wanted by the page being read.
                const auto want = [&](Job& job) {
                    job.mode = mode;
                    if (!job.openedFrom.contains(origin)) job.openedFrom.append(origin);
                };
                for (auto& job : m_running) if (job.key == key) { want(job); job.page = keys; }
                if (const auto at = queued.constFind(key); at != queued.cend()) {
                    want(m_queue[*at]);
                    if (*at < front) continue;   // keeps its place, for the page opened before
                    m_queue[*at].page = keys;
                    opened.append(m_queue[*at]);
                    queued.erase(at);
                }
                continue;
            }
            const auto failed = m_failedAt.constFind(key);
            if (failed != m_failedAt.cend() && time - *failed < m_retryDelayMs) continue;
            m_pending.insert(key);
            const Job job{page.accountId, url, referrer, key, mode, mode == Mode::Fill ? QList<QUrl>() : QList{origin}, keys,
                          mode == Mode::Fill ? time - ++rank : 0};
            if (mode == Mode::Evict) opened.append(job);
            else m_queue.append(job);
        }
        return true;
    }, articleId);
    if (!opened.isEmpty()) {
        QList<Job> queue = m_queue.first(front) + opened;
        for (qsizetype i = front; i < m_queue.size(); ++i)
            if (queued.contains(m_queue[i].key)) queue.append(m_queue[i]);
        m_queue = queue;
    }
    startNext();
}

QSet<QString> OfflineImageCache::pageKeys(qint64 articleId) const {
    QSet<QString> keys;
    m_store.savedPages([&](const Store::SavedPage& page) {
        for (const QUrl& url : pageImages(page)) keys.insert(keyFor(page.accountId, url));
        return true;
    }, articleId);
    return keys;
}

void OfflineImageCache::pageChanged(qint64 articleId, const QSet<QString>& before) {
    QSet<QString> dropped;   // stored or on their way
    for (const QString& key : before) if (m_entries.contains(key) || m_pending.contains(key)) dropped.insert(key);
    if (!dropped.isEmpty()) removeUnshown(dropped - pageKeys(articleId));
    cachePage(articleId);
}

void OfflineImageCache::startNext() {
    // A fill gives the newest saves first claim on space, whatever the response order.
    // Leave early replies in their slots so at most kParallel images are buffered.
    // Opening a page promotes its jobs, which need not wait for a background fill.
    const bool busy = !m_running.isEmpty();
    for (;;) {
        auto ready = std::find_if(m_running.cbegin(), m_running.cend(), [](const Job& job) {
            return job.mode == Mode::Evict && job.reply && job.reply->isFinished();
        });
        if (ready == m_running.cend())
            ready = std::find_if(m_running.cbegin(), m_running.cend(), [](const Job& job) { return job.mode == Mode::Fill; });
        if (ready == m_running.cend() || !ready->reply || !ready->reply->isFinished()) break;
        finished(m_running.takeAt(ready - m_running.cbegin()));
    }
    while (m_running.size() < kParallel && !m_queue.isEmpty()) {
        // A stalled fill can hold even its completed replies. Leave one slot
        // for the next page the reader opens, within the same memory limit.
        if (m_running.size() == kParallel - 1 && m_queue.first().mode == Mode::Fill) break;
        m_running.append(m_queue.takeFirst());
        ask(m_running.last(), m_running.last().url);
    }
    if (busy && m_running.isEmpty()) emit downloadsFinished();
}

// `url` is the image's address or one it redirects to. A page can name any address, and a fill asks for
// images nobody has looked at, so it goes to public ones only. A page the reader opened may also ask its
// own server, wherever that is. The rule is the one that holds when the lookup answers.
void OfflineImageCache::ask(Job& job, const QUrl& url) {
    job.target = url;
    const auto ownServer = [](const Job& job) {
        return std::any_of(job.openedFrom.cbegin(), job.openedFrom.cend(), [&](const QUrl& page) { return sameOrigin(page, job.target); });
    };
    if (ownServer(job)) return send(job);
    job.lookup = ++m_lastLookup;
    const auto decide = [this, ownServer, lookup = job.lookup](Reach reach) {
        const auto job = std::find_if(m_running.begin(), m_running.end(), [&](const Job& j) { return j.lookup == lookup; });
        if (job == m_running.end()) return;     // stopped, or answered before
        job->lookup = 0;
        if (reach == Reach::Public || ownServer(*job)) send(*job);
        else cancel({job->key});                // not a failed download: opening the page tries again at once
    };
    QTimer::singleShot(m_lookupTimeoutMs, this, [decide] { decide(Reach::Unknown); });
    findReach(url, decide);
}

void OfflineImageCache::send(Job& job) {
    if (job.reply) {                            // waits before a redirect, unless it timed out meanwhile
        if (!job.reply->isFinished()) emit job.reply->redirectAllowed();
        return;
    }
    QNetworkRequest request(job.url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    request.setMaximumRedirectsAllowed(5);
    request.setTransferTimeout(30000);
    // Like the article view: its user agent, the page as referrer and no cookies.
    request.setHeader(QNetworkRequest::UserAgentHeader, u"Rill"_s);
    request.setRawHeader("Accept", "image/avif,image/webp,image/png,image/svg+xml,image/*;q=0.8");
    if (job.referrer.isValid()) request.setRawHeader("Referer", job.referrer.toEncoded());
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AutoDeleteReplyOnFinishAttribute, false);
    QNetworkReply* reply = m_nam->get(request);
    job.reply = reply;
    const auto tooLarge = [this, reply] {
        if (reply->bytesAvailable() > m_maxImageBytes || reply->header(QNetworkRequest::ContentLengthHeader).toLongLong() > m_maxImageBytes)
            reply->abort();
    };
    connect(reply, &QNetworkReply::metaDataChanged, this, tooLarge);
    connect(reply, &QNetworkReply::readyRead, this, tooLarge);
    connect(reply, &QNetworkReply::redirected, this, [this, reply](const QUrl& target) {
        const auto job = std::find_if(m_running.begin(), m_running.end(), [&](const Job& j) { return j.reply == reply; });
        if (job == m_running.end()) return;
        if (isSafeRedirect(job->target, target)) ask(*job, target);
        else reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, &OfflineImageCache::startNext);
}

void OfflineImageCache::finished(const Job& job) {
    QNetworkReply* reply = job.reply;
    reply->deleteLater();
    m_pending.remove(job.key);
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    QByteArray data;
    QString type;
    if (reply->error() == QNetworkReply::NoError && status == 200) {
        data = reply->readAll();
        if (!data.isEmpty() && data.size() <= m_maxImageBytes) type = imageType(data);
    }
    if (type.isEmpty()) {
        if (!job.lookup) m_failedAt.insert(job.key, now());     // or it ended waiting for a redirect's lookup
    }
    else store(job, data, type.toLatin1());
}

void OfflineImageCache::store(const Job& job, const QByteArray& data, const QByteArray& mimeType) {
    const qint64 size = data.size();
    if (size > m_limit) { m_failedAt.insert(job.key, now()); return; }
    if (job.mode == Mode::Fill && m_size + size > m_limit) {
        // Full: a fill never makes room, so the rest of it would only be thrown away.
        for (qsizetype i = m_queue.size() - 1; i >= 0; --i)
            if (m_queue[i].mode == Mode::Fill) m_pending.remove(m_queue.takeAt(i).key);
        return;
    }
    const QString dir = m_dir + u'/' + QString::number(job.account);
    const QString path = dir + u'/' + job.key.section(u'/', 1) + u'.' + suffixFor(QString::fromLatin1(mimeType));
    // Written under a temporary name and renamed when complete: never a partial copy.
    QSaveFile file(path);
    const qint64 usedAt = job.mode == Mode::Fill ? job.usedAt : now();
    // Flushed before the time is set, or the write would set it again.
    if (!QDir().mkpath(dir) || !file.open(QIODevice::WriteOnly) || file.write(data) != size || !file.flush()
        || !file.setFileTime(QDateTime::fromMSecsSinceEpoch(usedAt), QFileDevice::FileModificationTime) || !file.commit()) {
        m_failedAt.insert(job.key, now());
        return;
    }
    m_failedAt.remove(job.key);
    m_entries.insert(job.key, {path, size, usedAt});
    m_size += size;
    evict(&job);
    emit changed();
}

// Least recently used first, down to the limit. The copy just stored stays, and so do the
// other images of the page it was stored for while anything else can go.
bool OfflineImageCache::evict(const Job* keep) {
    if (m_size <= m_limit) return false;
    QList<std::pair<qint64, QString>> order;
    for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) order.append({it->lastUsed, it.key()});
    std::sort(order.begin(), order.end());
    bool removed = false;
    for (const bool protectPage : {true, false}) {
        for (const auto& [lastUsed, key] : order) {
            if (m_size <= m_limit) return removed;
            if (!m_entries.contains(key) || (keep && (key == keep->key || (protectPage && keep->page && keep->page->contains(key)))))
                continue;
            remove(key);
            removed = true;
        }
    }
    return removed;
}

void OfflineImageCache::remove(const QString& key) {
    const auto it = m_entries.find(key);
    if (it == m_entries.end()) return;
    QFile::remove(it->path);
    m_size -= it->size;
    m_entries.erase(it);
}

void OfflineImageCache::removeOrphans() {
    removeUnshown(QSet<QString>(m_entries.keyBegin(), m_entries.keyEnd()));
}

void OfflineImageCache::removeOrphansInSteps(std::function<void()> done) {
    struct Walk { QSet<QString> candidates; qint64 after = 0; int generation = 0; std::function<void()> done; };
    auto walk = std::make_shared<Walk>(Walk{QSet<QString>(m_entries.keyBegin(), m_entries.keyEnd()), 0, m_generation, std::move(done)});
    auto step = std::make_shared<std::function<void()>>();
    *step = [this, walk, weak = std::weak_ptr<std::function<void()>>(step)] {
        constexpr int kPages = 25;
        int seen = 0;
        const bool read = walk->generation == m_generation && !walk->candidates.isEmpty()
            && m_store.savedPagesAfter(walk->after, kPages, [&](const Store::SavedPage& page) {
                   ++seen;
                   walk->after = page.id;
                   for (const QUrl& url : pageImages(page)) walk->candidates.remove(keyFor(page.accountId, url));
                   return !walk->candidates.isEmpty();       // all shown: no need to read further
               });
        if (read && seen == kPages && !walk->candidates.isEmpty()) {
            // The pending call owns the walk; the walk only refers to itself weakly.
            if (const auto next = weak.lock()) QTimer::singleShot(0, this, [next] { (*next)(); });
            return;
        }
        // Done, or ended: copies added meanwhile were never candidates, and a clear or a failed
        // read removes nothing.
        if (read && walk->generation == m_generation) {
            bool removed = false;
            for (const QString& key : std::as_const(walk->candidates))
                if (m_entries.contains(key)) { remove(key); removed = true; }
            if (removed) emit changed();
        }
        if (walk->done) walk->done();
    };
    QTimer::singleShot(0, this, [step] { (*step)(); });
}

// Of `candidates`, the copies no saved page shows. Pages are read one at a time and the walk ends
// once every candidate is shown; a lookup that fails removes nothing.
void OfflineImageCache::removeUnshown(QSet<QString> candidates) {
    if (candidates.isEmpty()) return;
    const bool read = m_store.savedPages([&](const Store::SavedPage& page) {
        for (const QUrl& url : pageImages(page)) candidates.remove(keyFor(page.accountId, url));
        return !candidates.isEmpty();
    });
    if (!read) return;
    bool removed = false;
    for (const QString& key : candidates)
        if (m_entries.contains(key)) { remove(key); removed = true; }
    cancel(candidates);
    if (removed) emit changed();
}

// Downloads of `keys` that are queued or running stop, and nothing they bring is kept.
void OfflineImageCache::cancel(const QSet<QString>& keys) {
    if (keys.isEmpty() || !m_pending.intersects(keys)) return;
    m_queue.removeIf([&](const Job& job) { return keys.contains(job.key); });
    QList<QNetworkReply*> stopped;
    m_running.removeIf([&](const Job& job) {
        if (!keys.contains(job.key)) return false;
        if (job.reply) stopped.append(job.reply);   // none while its address is looked up
        return true;
    });
    m_pending.subtract(keys);
    for (QNetworkReply* reply : stopped) {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();   // a finished fill may still be waiting for its turn
    }
    if (m_queue.isEmpty() && m_running.isEmpty()) emit downloadsFinished();
    else startNext();
}

void OfflineImageCache::stopDownloads() {
    cancel(m_pending);
}

void OfflineImageCache::clear() { removeAll(); }

void OfflineImageCache::removeAll() {
    stopDownloads();
    m_failedAt.clear();
    const bool had = !m_entries.isEmpty();
    for (const QString& key : m_entries.keys()) remove(key);
    m_size = 0;
    // Leftovers the index never held, and the empty directories.
    const QDir root(m_dir);
    for (const QString& account : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool ok = false;
        if (account.toLongLong(&ok) > 0 && ok) QDir(root.filePath(account)).removeRecursively();
    }
    if (!had) return;
    ++m_generation;
    emit changed();
}

}
