#include "FaviconFetcher.h"
#include "Log.h"
#include "Url.h"
#include "Version.h"
#include <QCryptographicHash>
#include <QDir>
#include <QImage>
#include <QFileInfo>
#include <QNetworkReply>
#include <QSaveFile>
#include <QTimer>

using namespace rill;

namespace {
constexpr qint64 kMaxIconBytes = 512 * 1024;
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

void FaviconFetcher::fetchMissing(qint64 accountId) {
    for (const auto& feed : m_store.feeds(accountId)) {
        if ((!feed.iconPath.isEmpty() && QFileInfo::exists(feed.iconPath)) || feed.siteUrl.isEmpty()) continue;
        const QUrl url = faviconUrl(feed.siteUrl);
        if (!url.isValid() || m_attempted.value(feed.id) == url) continue;
        m_attempted.insert(feed.id, url);
        fetchOne(feed);
    }
}

void FaviconFetcher::fetchOne(const FeedRecord& feed) {
    QNetworkRequest req(faviconUrl(feed.siteUrl));
    req.setTransferTimeout(10000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
    QNetworkReply* reply = m_nam->get(req);
    QTimer::singleShot(m_deadlineMs, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::readyRead, reply, [reply] {
        if (reply->header(QNetworkRequest::ContentLengthHeader).toLongLong() > kMaxIconBytes || reply->bytesAvailable() > kMaxIconBytes) {
            qCInfo(rillSync) << "favicon is too large";
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, feedId = feed.id, url = req.url()] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            // Qt's errorString can contain the complete redirect URL, including signed queries.
            qCInfo(rillSync) << "favicon request failed, HTTP status" << reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            return;
        }
        // A soft 404 page saved as the icon would never be fetched again.
        const QByteArray data = reply->readAll();
        if (QImage image; !image.loadFromData(data)) { qCInfo(rillSync) << "favicon is not an image"; return; }
        auto record = m_store.feed(feedId);
        if (m_attempted.value(feedId) != url) return;
        if (!record || faviconUrl(record->siteUrl) != url) {
            m_attempted.remove(feedId);
            return;
        }
        // Independent --db instances share this directory and can reuse feed IDs.
        const auto key = QCryptographicHash::hash(url.toEncoded(), QCryptographicHash::Sha256).toHex();
        const QString path = m_cacheDir + "/" + QString::fromLatin1(key) + ".ico";
        QDir().mkpath(m_cacheDir);
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
            m_attempted.remove(feedId);
            qCWarning(rillSync) << "cannot save favicon" << path << file.errorString();
            return;
        }
        // The import owns SQLite's writer. Keep the downloaded file and let
        // setFeedIcon check the original address revision and site on release.
        auto save = [this, feed = *record, url, path] {
            if (m_attempted.value(feed.id) != url) return;
            m_attempted.remove(feed.id);
            if (QFileInfo::exists(path) && m_store.setFeedIcon(feed, path)) emit fetched(feed.id, path);
        };
        if (m_store.publishingImport())
            connect(&m_store, &Store::importReleased, this, save, Qt::SingleShotConnection);
        else save();
    });
}
