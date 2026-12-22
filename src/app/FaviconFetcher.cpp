#include "FaviconFetcher.h"
#include "Log.h"
#include "Url.h"
#include "Version.h"
#include "parse/HtmlText.h"
#include <QCryptographicHash>
#include <QDir>
#include <QBuffer>
#include <QImage>
#include <QImageReader>
#include <QFileInfo>
#include <QNetworkReply>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTemporaryFile>
#include <QTimer>
#include <algorithm>
#include <memory>
#include <utility>

using namespace rill;

namespace {
constexpr qint64 kMaxIconBytes = 512 * 1024;
// Icons are named in a page's head. Some sites inline styles before them.
constexpr qint64 kMaxPageBytes = 1024 * 1024;
constexpr qsizetype kMaxPageIcons = 3;
// A channel's page names its picture after about 900 KB of scripts.
constexpr qint64 kMaxChannelPageBytes = 2 * 1024 * 1024;
constexpr int kMaxSearches = 6;
constexpr int kMaxIconSide = 2048;

// The channel's picture, in a size that suits the box.
QList<QUrl> channelPicture(const QString& html, const QUrl& pageUrl) {
    QList<QUrl> out;
    HtmlText::visitLinks(html, [&](const HtmlText::Link& link) {
        if (link.rel.compare("image_src", Qt::CaseInsensitive) != 0) return true;
        static const QRegularExpression size("=s\\d+-");
        const QUrl url = pageUrl.resolved(QUrl(QString(link.href).replace(size, "=s176-")));
        if (isWebUrl(url) && (pageUrl.scheme() != "https" || url.scheme() == "https")) out.append(url);
        return false;
    });
    return out;
}

// The file itself decides: a server can send SVG or PDF, which run a renderer on whatever the page's
// author wrote, under any name, and a small file can hold a picture that takes gigabytes to decode.
bool isIcon(QByteArray data) {
    QBuffer buffer(&data);
    QImageReader reader(&buffer);
    static const QSet<QByteArray> pictures{"png", "ico", "jpeg", "jpg", "gif", "webp", "bmp"};
    if (!pictures.contains(reader.format())) return false;
    const auto fits = [](const QSize& size) { return size.width() <= kMaxIconSide && size.height() <= kMaxIconSide; };
    if (!fits(reader.size())) return false;
    // An ICO's directory can call the PNG inside it smaller than it is.
    const QImage image = reader.read();
    return !image.isNull() && fits(image.size());
}

// The width of a declared icon. A page may leave it out.
int iconSize(const HtmlText::Link& link, bool touch) {
    int size = 0;
    for (const auto& part : link.sizes.toLower().split(' ', Qt::SkipEmptyParts))
        size = std::max(size, part.section('x', 0, 0).toInt());
    return size > 0 ? size : touch ? 180 : 32;
}
}

FaviconFetcher::FaviconFetcher(Store& store, QNetworkAccessManager* nam, const QString& cacheDir, QObject* parent)
    : QObject(parent), m_store(store), m_nam(nam), m_cacheDir(cacheDir) {
    QDir().mkpath(m_cacheDir);
}

QUrl FaviconFetcher::faviconUrl(const QString& siteUrl) {
    const QUrl site(siteUrl);
    if (!isWebUrl(site)) return {};
    QUrl out;
    out.setScheme(site.scheme());
    out.setHost(site.host());
    if (site.port() > 0) out.setPort(site.port());
    out.setPath("/favicon.ico");
    return out;
}

bool FaviconFetcher::isYouTubeChannel(const QUrl& site) {
    static const QSet<QString> hosts{"youtube.com", "www.youtube.com", "m.youtube.com"};
    static const QSet<QString> kinds{"channel", "c", "user"};
    if (!isWebUrl(site) || !hosts.contains(site.host())) return false;
    const auto parts = site.path().split('/', Qt::SkipEmptyParts);
    return !parts.isEmpty() && (parts[0].startsWith('@') || (parts.size() > 1 && kinds.contains(parts[0])));
}

// Independent --db instances share this directory and can reuse feed IDs.
// Feeds on one host can name different icons, so the icon's own address is the key.
QString FaviconFetcher::cachePath(const QUrl& icon) const {
    const auto key = QCryptographicHash::hash(icon.toEncoded(), QCryptographicHash::Sha256).toHex();
    return m_cacheDir + "/" + QString::fromLatin1(key) + ".ico";
}

QList<QUrl> FaviconFetcher::pageIcons(const QString& html, const QUrl& pageUrl) {
    const auto declared = pageUrl.resolved(QUrl(HtmlText::baseHref(html)));
    const auto base = isWebUrl(declared) ? declared : pageUrl;
    struct Icon { QUrl url; int size; };
    QList<Icon> icons;
    HtmlText::visitLinks(html, [&](const HtmlText::Link& link) {
        const auto rel = link.rel.toLower().simplified().split(' ');
        const bool touch = rel.contains("apple-touch-icon") || rel.contains("apple-touch-icon-precomposed");
        if (!touch && !rel.contains("icon")) return true;
        const auto url = base.resolved(QUrl(link.href)).adjusted(QUrl::RemoveFragment);
        // Like redirects, a page cannot step down from https. SVG needs a renderer, not a decoder.
        if (!isWebUrl(url) || (pageUrl.scheme() == "https" && url.scheme() != "https")
            || link.type.contains("svg", Qt::CaseInsensitive) || url.path().endsWith(".svg", Qt::CaseInsensitive)) return true;
        if (std::none_of(icons.cbegin(), icons.cend(), [&](const Icon& i) { return i.url == url; }))
            icons.append({url, iconSize(link, touch)});
        return icons.size() < 50;
    });
    // The smallest that fills the box on a high-resolution display, otherwise the largest.
    std::stable_sort(icons.begin(), icons.end(), [](const Icon& a, const Icon& b) {
        constexpr int enough = 48;
        if ((a.size >= enough) != (b.size >= enough)) return a.size >= enough;
        return a.size >= enough ? a.size < b.size : a.size > b.size;
    });
    QList<QUrl> out;
    for (const auto& icon : icons.first(std::min(icons.size(), kMaxPageIcons))) out.append(icon.url);
    return out;
}

void FaviconFetcher::fetchMissing(qint64 accountId) {
    const bool othersTrial = m_trial;
    bool checkedCache = false;
    auto feeds = m_store.feeds(accountId);
    // A website that comes back is searched again: its icon went when it changed.
    for (const auto& feed : feeds)
        if (const auto last = m_attempted.constFind(feed.id); last != m_attempted.cend() && last->site != feed.siteUrl)
            m_attempted.erase(last);
    // One icon that cannot be saved must not take every trial.
    if (m_cacheFailing)
        std::stable_sort(feeds.begin(), feeds.end(), [this](const FeedRecord& a, const FeedRecord& b) {
            return m_failedAttempts.value(a.id) < m_failedAttempts.value(b.id);
        });
    for (const auto& feed : feeds) {
        if (feed.siteUrl.isEmpty()) continue;
        const QUrl url = faviconUrl(feed.siteUrl);
        const bool hasIcon = !feed.iconPath.isEmpty() && QFileInfo::exists(feed.iconPath);
        const bool channel = isYouTubeChannel(QUrl(feed.siteUrl));
        // A channel that still shows YouTube's logo is looked up again. The logo stays until then.
        if (hasIcon && !(channel && QFileInfo(feed.iconPath).fileName() == QFileInfo(cachePath(url)).fileName())) continue;
        if (!url.isValid() || m_attempted.value(feed.id).site == feed.siteUrl) continue;
        if (const Icon icon = m_unsaved.value(feed.id); icon.attempt.site == feed.siteUrl && QFileInfo(icon.path).isFile()) {
            if (!m_store.publishingImport()) saveIcon(feed, icon);
            continue;
        }
        // While saves keep failing, one download at a time tests the cache. Unless its save fails
        // too, it resumes its own check and the ones skipped meanwhile when it ends.
        // Download nothing that could not be saved. The skipped icons stay missing until then.
        if (m_trial || (!checkedCache && !cacheWritable())) {
            m_skippedAccounts.insert(accountId);
            if (othersTrial) m_waitingAccounts.insert(accountId);
            return;
        }
        checkedCache = true;
        const Attempt attempt{feed.siteUrl, ++m_lastAttempt};
        if (m_cacheFailing) m_trial = attempt.id;
        m_attempted.insert(feed.id, attempt);
        Search search{feed.id, feed.accountId, attempt};
        search.channel = channel;
        search.hasIcon = hasIcon;
        if (!channel) search.icons.append(url);
        start(std::move(search));
    }
}

void FaviconFetcher::saveIcon(const FeedRecord& feed, const Icon& icon) {
    if (!QFileInfo::exists(icon.path)) return;
    if (!m_store.setFeedIcon(feed, icon.path)) { m_unsaved.insert(feed.id, icon); return; }
    m_unsaved.remove(feed.id);
    // A channel left with YouTube's logo is not looked up again until the next start.
    if (icon.fallback) m_attempted.insert(feed.id, icon.attempt);
    emit fetched(feed.id, icon.path);
}

// Writes a scratch file, so a cache that cannot be created or written is found before any download.
bool FaviconFetcher::cacheWritable() {
    QDir().mkpath(m_cacheDir);
    QTemporaryFile probe(m_cacheDir + "/.write-test-XXXXXX");
    if (probe.open() && probe.write("icon") == 4 && probe.flush()) return true;
    cacheFailed(m_cacheDir, probe.errorString());
    return false;
}

void FaviconFetcher::resumeChecks(qint64 accountId) {
    const QSet<qint64> skipped = std::exchange(m_skippedAccounts, {});
    m_waitingAccounts.clear();
    fetchMissing(accountId);
    for (const qint64 id : skipped)
        if (id != accountId) fetchMissing(id);
}

// Warns once, until a save succeeds again.
void FaviconFetcher::cacheFailed(const QString& path, const QString& error) {
    if (m_cacheFailing) return;
    m_cacheFailing = true;
    qCWarning(rillSync) << "cannot save favicon" << path << error;
}

QNetworkReply* FaviconFetcher::get(const QUrl& url, const QByteArray& accept) {
    QNetworkRequest req(url);
    req.setTransferTimeout(10000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
    req.setRawHeader("Accept", accept);
    QNetworkReply* reply = m_nam->get(req);
    QTimer::singleShot(m_deadlineMs, reply, &QNetworkReply::abort);
    return reply;
}

// The slot is freed when the last reply handler holding the search is gone, however it ended.
void FaviconFetcher::start(Search search) {
    if (m_running >= kMaxSearches) { m_queued.append(std::move(search)); return; }
    ++m_running;
    search.slot = std::shared_ptr<void>(nullptr, [self = QPointer(this)](void*) {
        if (self) QMetaObject::invokeMethod(self, [self] {
            --self->m_running;
            while (!self->m_queued.isEmpty()) {
                Search next = self->m_queued.takeFirst();
                if (self->m_store.feed(next.feedId)) return self->start(std::move(next));
                self->endWithoutIcon(next);      // removed while it waited: its site is not asked
            }
        }, Qt::QueuedConnection);
    });
    tryNext(std::move(search));
}

// The site's /favicon.ico first. Only without one is its page read for the icons it names.
void FaviconFetcher::tryNext(Search search) {
    if (!current(search)) return endWithoutIcon(search);
    if (!search.icons.isEmpty()) {
        const QUrl url = search.icons.takeFirst();
        return fetchIcon(search, url);
    }
    if (search.pageRead) return endWithoutIcon(search);
    search.pageRead = true;
    readPage(search);
}

// A search that ends without saving or failing to save says nothing about the cache:
// its check goes on with the next missing icon. Each feed is still searched once.
void FaviconFetcher::endWithoutIcon(const Search& search) {
    if (m_trial != search.attempt.id) return;
    m_trial = 0;
    resumeChecks(search.accountId);
}

void FaviconFetcher::readPage(const Search& search) {
    QNetworkReply* reply = get(QUrl(search.attempt.site), "text/html,application/xhtml+xml;q=0.9,*/*;q=0.5");
    struct Page { QByteArray data; qsizetype marker = -1; bool enough = false; };
    auto page = std::make_shared<Page>();
    const qint64 limit = search.channel ? kMaxChannelPageBytes : kMaxPageBytes;
    connect(reply, &QNetworkReply::readyRead, reply, [reply, page, limit, channel = search.channel] {
        if (page->enough) return;
        // What ends the useful part can be split between two reads.
        const QByteArray marker = channel ? "\"image_src\"" : "</head";
        const qsizetype from = std::max<qsizetype>(0, page->data.size() - marker.size());
        page->data += reply->read(limit - page->data.size());
        if (page->marker < 0)
            if (const auto at = page->data.mid(from).toLower().indexOf(marker); at >= 0) page->marker = from + at;
        const bool found = page->marker >= 0 && (!channel || page->data.indexOf('>', page->marker) >= 0);
        page->enough = found || page->data.size() >= limit;
        if (page->enough) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, page, limit, search = Search(search)]() mutable {
        reply->deleteLater();
        if (!page->enough) page->data += reply->read(limit - page->data.size());
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status >= 200 && status < 300 && (page->enough || reply->error() == QNetworkReply::NoError)) {
            const auto type = reply->header(QNetworkRequest::ContentTypeHeader).toString();
            const auto charset = type.section("charset=", 1, 1, QString::SectionCaseInsensitiveSeps).section(';', 0, 0).remove('"').trimmed();
            // Only the one link matters on a channel's page, not the scripts before it.
            if (search.channel) page->data = page->marker < 0 ? QByteArray() : page->data.mid(page->data.lastIndexOf('<', page->marker));
            const QString html = HtmlText::decode(page->data, charset.toLatin1());
            search.icons = search.channel ? channelPicture(html, reply->url()) : pageIcons(html, reply->url());
            search.icons.removeAll(faviconUrl(search.attempt.site));      // already tried
        } else qCInfo(rillSync) << "favicon page request failed, HTTP status" << status;
        if (search.channel && !search.hasIcon) search.icons.append(faviconUrl(search.attempt.site));
        tryNext(std::move(search));
    });
}

void FaviconFetcher::fetchIcon(const Search& search, const QUrl& url) {
    // Prefer a format every build can decode over the WebP some image servers pick themselves.
    QNetworkReply* reply = get(url, "image/png,image/x-icon,image/*;q=0.8,*/*;q=0.5");
    connect(reply, &QNetworkReply::readyRead, reply, [reply] {
        if (reply->header(QNetworkRequest::ContentLengthHeader).toLongLong() > kMaxIconBytes || reply->bytesAvailable() > kMaxIconBytes) {
            qCInfo(rillSync) << "favicon is too large";
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, search, url] {
        reply->deleteLater();
        const auto& attempt = search.attempt;
        if (reply->error() != QNetworkReply::NoError) {
            // Qt's errorString can contain the complete redirect URL, including signed queries.
            qCInfo(rillSync) << "favicon request failed, HTTP status" << reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            return tryNext(search);
        }
        // A soft 404 page saved as the icon would never be fetched again.
        const QByteArray data = reply->readAll();
        if (!isIcon(data)) {
            qCInfo(rillSync) << "favicon is not an image";
            return tryNext(search);
        }
        // A newer search for this feed decides what happens next, even for the same site.
        if (!current(search)) return endWithoutIcon(search);
        auto record = m_store.feed(search.feedId);
        if (!record || record->siteUrl != attempt.site) {
            m_attempted.remove(search.feedId);
            return endWithoutIcon(search);
        }
        const bool trial = m_trial == attempt.id;
        if (trial) m_trial = 0;
        const QString path = cachePath(url);
        QDir().mkpath(m_cacheDir);
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
            m_attempted.remove(search.feedId);
            m_failedAttempts.insert(search.feedId, attempt.id);
            cacheFailed(path, file.errorString());
            if (!trial) return;
            m_waitingAccounts.remove(search.accountId);   // this was its turn
            while (!m_trial && !m_waitingAccounts.isEmpty()) {
                const qint64 next = *m_waitingAccounts.cbegin();
                m_waitingAccounts.remove(next);
                fetchMissing(next);
            }
            return;
        }
        m_failedAttempts.remove(search.feedId);
        if (m_cacheFailing) {
            m_cacheFailing = false;
            qCInfo(rillSync) << "favicon cache is writable again";
        }
        // Before this icon's own save, so the resumed check skips it even if that save fails.
        if (trial) resumeChecks(search.accountId);
        // The import owns SQLite's writer. Keep the downloaded file and let
        // setFeedIcon check the original address revision and site on release.
        auto save = [this, feed = *record, icon = Icon{attempt, path, search.channel && url == faviconUrl(attempt.site)}] {
            if (m_attempted.value(feed.id).id != icon.attempt.id) return;
            m_attempted.remove(feed.id);
            saveIcon(feed, icon);
        };
        if (m_store.publishingImport())
            connect(&m_store, &Store::importReleased, this, save, Qt::SingleShotConnection);
        else save();
    });
}
