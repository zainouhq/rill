#include "FaviconFetcher.h"
#include "Log.h"
#include "Version.h"
#include <QDir>
#include <QFile>
#include <QNetworkReply>

using namespace rill;

FaviconFetcher::FaviconFetcher(Store& store, QNetworkAccessManager* nam, const QString& cacheDir, QObject* parent)
    : QObject(parent), m_store(store), m_nam(nam), m_cacheDir(cacheDir) {
    QDir().mkpath(m_cacheDir);
}

QUrl FaviconFetcher::faviconUrl(const QString& siteUrl) {
    const QUrl site(siteUrl);
    if (!site.isValid() || site.host().isEmpty()) return {};
    QUrl out;
    out.setScheme(site.scheme());
    out.setHost(site.host());
    if (site.port() > 0) out.setPort(site.port());
    out.setPath("/favicon.ico");
    return out;
}

void FaviconFetcher::fetchMissing(qint64 accountId) {
    for (const auto& feed : m_store.feeds(accountId)) {
        if (!feed.iconPath.isEmpty() || feed.siteUrl.isEmpty() || m_attempted.contains(feed.id)) continue;
        const QUrl url = faviconUrl(feed.siteUrl);
        if (!url.isValid()) continue;
        m_attempted.insert(feed.id);
        fetchOne(feed);
    }
}

void FaviconFetcher::fetchOne(const FeedRecord& feed) {
    QNetworkRequest req(faviconUrl(feed.siteUrl));
    req.setTransferTimeout(10000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
    QNetworkReply* reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, feedId = feed.id] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) { qCInfo(rillSync) << "favicon" << reply->url() << reply->errorString(); return; }
        const QByteArray data = reply->readAll();
        if (data.size() < 16 || data.size() > 512 * 1024) return;
        const QString path = m_cacheDir + "/" + QString::number(feedId) + ".ico";
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
        file.write(data);
        file.close();
        auto feed = m_store.feed(feedId);
        if (!feed) return;
        feed->iconPath = path;
        m_store.updateFeedState(*feed);
        emit fetched(feedId, path);
    });
}
