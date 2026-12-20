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
#include <QScopeGuard>
#include <QTemporaryFile>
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
    bool checkedCache = false;
    for (const auto& feed : m_store.feeds(accountId)) {
        if ((!feed.iconPath.isEmpty() && QFileInfo::exists(feed.iconPath)) || feed.siteUrl.isEmpty()) continue;
        const QUrl url = faviconUrl(feed.siteUrl);
        if (!url.isValid() || m_attempted.value(feed.id).url == url) continue;
        // While saves keep failing, one download at a time tests the cache. Unless its save fails
        // too, it resumes its own check and the ones skipped meanwhile when it ends.
        // Download nothing that could not be saved. The skipped icons stay missing until then.
        if (m_trial || (!checkedCache && !cacheWritable())) {
            m_skippedAccounts.insert(accountId);
            return;
        }
        checkedCache = true;
        const Attempt attempt{url, ++m_lastAttempt};
        if (m_cacheFailing) m_trial = attempt.id;
        m_attempted.insert(feed.id, attempt);
        fetchOne(feed, attempt);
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

void FaviconFetcher::fetchOne(const FeedRecord& feed, const Attempt& attempt) {
    QNetworkRequest req(attempt.url);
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
    connect(reply, &QNetworkReply::finished, this, [this, reply, feedId = feed.id, accountId = feed.accountId, attempt] {
        reply->deleteLater();
        const bool trial = m_trial == attempt.id;
        if (trial) m_trial = 0;
        // A download that ends without saving or failing to save says nothing about the cache:
        // its check goes on with the next missing icon. Each feed is still downloaded once.
        auto resumeCheck = qScopeGuard([this, trial, accountId] { if (trial) resumeChecks(accountId); });
        if (reply->error() != QNetworkReply::NoError) {
            // Qt's errorString can contain the complete redirect URL, including signed queries.
            qCInfo(rillSync) << "favicon request failed, HTTP status" << reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            return;
        }
        // A soft 404 page saved as the icon would never be fetched again.
        const QByteArray data = reply->readAll();
        if (QImage image; !image.loadFromData(data)) { qCInfo(rillSync) << "favicon is not an image"; return; }
        // A newer download for this feed decides what happens next, even for the same URL.
        if (m_attempted.value(feedId).id != attempt.id) return;
        auto record = m_store.feed(feedId);
        if (!record || faviconUrl(record->siteUrl) != attempt.url) {
            m_attempted.remove(feedId);
            return;
        }
        // Independent --db instances share this directory and can reuse feed IDs.
        const auto key = QCryptographicHash::hash(attempt.url.toEncoded(), QCryptographicHash::Sha256).toHex();
        const QString path = m_cacheDir + "/" + QString::fromLatin1(key) + ".ico";
        QDir().mkpath(m_cacheDir);
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
            resumeCheck.dismiss();
            m_attempted.remove(feedId);
            cacheFailed(path, file.errorString());
            return;
        }
        if (m_cacheFailing) {
            m_cacheFailing = false;
            qCInfo(rillSync) << "favicon cache is writable again";
        }
        // Before this icon's own save, so the resumed check skips it even if that save fails.
        resumeCheck.dismiss();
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
