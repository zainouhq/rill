#include "FaviconFetcher.h"
#include "Log.h"
#include "Url.h"
#include "Version.h"
#include "parse/HtmlText.h"
#include <QCryptographicHash>
#include <QDir>
#include <QImage>
#include <QFileInfo>
#include <QNetworkReply>
#include <QSaveFile>
#include <QTemporaryFile>
#include <QTimer>
#include <algorithm>
#include <memory>

using namespace rill;

namespace {
constexpr qint64 kMaxIconBytes = 512 * 1024;
// Icons are named in a page's head. Some sites inline styles before them.
constexpr qint64 kMaxPageBytes = 1024 * 1024;
constexpr qsizetype kMaxPageIcons = 3;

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
    bool checkedCache = false;
    for (const auto& feed : m_store.feeds(accountId)) {
        if ((!feed.iconPath.isEmpty() && QFileInfo::exists(feed.iconPath)) || feed.siteUrl.isEmpty()) continue;
        const QUrl url = faviconUrl(feed.siteUrl);
        if (!url.isValid() || m_attempted.value(feed.id).site == feed.siteUrl) continue;
        // While saves keep failing, one download at a time tests the cache. Unless its save fails
        // too, it resumes its own check and the ones skipped meanwhile when it ends.
        // Download nothing that could not be saved. The skipped icons stay missing until then.
        if (m_trial || (!checkedCache && !cacheWritable())) {
            m_skippedAccounts.insert(accountId);
            return;
        }
        checkedCache = true;
        const Attempt attempt{feed.siteUrl, ++m_lastAttempt};
        if (m_cacheFailing) m_trial = attempt.id;
        m_attempted.insert(feed.id, attempt);
        tryNext({feed.id, feed.accountId, attempt, {url}});
    }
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
    struct Page { QByteArray data; bool enough = false; };
    auto page = std::make_shared<Page>();
    connect(reply, &QNetworkReply::readyRead, reply, [reply, page] {
        if (page->enough) return;
        // The end of the head can be split between two reads.
        const qsizetype from = std::max<qsizetype>(0, page->data.size() - 6);
        page->data += reply->read(kMaxPageBytes - page->data.size());
        page->enough = page->data.size() >= kMaxPageBytes || page->data.mid(from).toLower().contains("</head");
        if (page->enough) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, page, search = Search(search)]() mutable {
        reply->deleteLater();
        if (!page->enough) page->data += reply->read(kMaxPageBytes - page->data.size());
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status >= 200 && status < 300 && (page->enough || reply->error() == QNetworkReply::NoError)) {
            const auto type = reply->header(QNetworkRequest::ContentTypeHeader).toString();
            const auto charset = type.section("charset=", 1, 1, QString::SectionCaseInsensitiveSeps).section(';', 0, 0).remove('"').trimmed();
            search.icons = pageIcons(HtmlText::decode(page->data, charset.toLatin1()), reply->url());
            search.icons.removeAll(faviconUrl(search.attempt.site));      // already tried
        } else qCInfo(rillSync) << "favicon page request failed, HTTP status" << status;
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
        const auto& [feedId, accountId, attempt, icons, pageRead] = search;
        if (reply->error() != QNetworkReply::NoError) {
            // Qt's errorString can contain the complete redirect URL, including signed queries.
            qCInfo(rillSync) << "favicon request failed, HTTP status" << reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            return tryNext(search);
        }
        // A soft 404 page saved as the icon would never be fetched again.
        const QByteArray data = reply->readAll();
        if (QImage image; !image.loadFromData(data)) {
            qCInfo(rillSync) << "favicon is not an image";
            return tryNext(search);
        }
        // A newer search for this feed decides what happens next, even for the same site.
        if (!current(search)) return endWithoutIcon(search);
        auto record = m_store.feed(feedId);
        if (!record || record->siteUrl != attempt.site) {
            m_attempted.remove(feedId);
            return endWithoutIcon(search);
        }
        const bool trial = m_trial == attempt.id;
        if (trial) m_trial = 0;
        // Independent --db instances share this directory and can reuse feed IDs.
        // Feeds on one host can name different icons, so the icon's own address is the key.
        const auto key = QCryptographicHash::hash(url.toEncoded(), QCryptographicHash::Sha256).toHex();
        const QString path = m_cacheDir + "/" + QString::fromLatin1(key) + ".ico";
        QDir().mkpath(m_cacheDir);
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
            m_attempted.remove(feedId);
            cacheFailed(path, file.errorString());
            return;
        }
        if (m_cacheFailing) {
            m_cacheFailing = false;
            qCInfo(rillSync) << "favicon cache is writable again";
        }
        // Before this icon's own save, so the resumed check skips it even if that save fails.
        if (trial) resumeChecks(accountId);
        // The import owns SQLite's writer. Keep the downloaded file and let
        // setFeedIcon check the original address revision and site on release.
        auto save = [this, feed = *record, attempt, path] {
            if (m_attempted.value(feed.id).id != attempt.id) return;
            m_attempted.remove(feed.id);
            if (QFileInfo::exists(path) && m_store.setFeedIcon(feed, path)) emit fetched(feed.id, path);
        };
        if (m_store.publishingImport())
            connect(&m_store, &Store::importReleased, this, save, Qt::SingleShotConnection);
        else save();
    });
}
