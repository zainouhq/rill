#include "LocalSource.h"
#include "Log.h"
#include "Version.h"
#include "parse/FeedParser.h"
#include <QMetaEnum>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTimer>

namespace rill {

namespace {

constexpr char kAbortReason[] = "rillAbortReason";

// errorString() embeds the full URL, user:password and query included, and it ends up in logs
// and on the feed's lastError tooltip: describe the failure from the status or error code.
QString fetchError(const QNetworkReply* reply) {
    if (const QString reason = reply->property(kAbortReason).toString(); !reason.isEmpty()) return reason;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status >= 400) return QStringLiteral("HTTP %1").arg(status);
    switch (reply->error()) {
    case QNetworkReply::ConnectionRefusedError: return QStringLiteral("Connection refused");
    case QNetworkReply::RemoteHostClosedError: return QStringLiteral("Connection closed");
    case QNetworkReply::HostNotFoundError: return QStringLiteral("Host not found");
    case QNetworkReply::TimeoutError:
    case QNetworkReply::OperationCanceledError: return QStringLiteral("Timed out");
    case QNetworkReply::SslHandshakeFailedError: return QStringLiteral("TLS handshake failed");
    case QNetworkReply::TooManyRedirectsError: return QStringLiteral("Too many redirects");
    case QNetworkReply::InsecureRedirectError: return QStringLiteral("Insecure redirect");
    default: return QString::fromLatin1(QMetaEnum::fromType<QNetworkReply::NetworkError>().valueToKey(reply->error()));
    }
}

QByteArray charsetOf(const QNetworkReply* reply) {
    static const QRegularExpression re(R"(;\s*charset\s*=\s*"?([^";\s]+))", QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(reply->header(QNetworkRequest::ContentTypeHeader).toString());
    return m.hasMatch() ? m.captured(1).toLatin1() : QByteArray();
}

void abortWith(QNetworkReply* reply, const QString& reason) {
    if (!reply->isRunning()) return;
    reply->setProperty(kAbortReason, reason);
    reply->abort();
}

}

LocalSource::LocalSource(QNetworkAccessManager* nam, QObject* parent) : Source(parent), m_nam(nam) {}

void LocalSource::fetchSubscriptions(const QList<FeedRecord>& current, Callback<SubscriptionSnapshot> done) {
    SubscriptionSnapshot s;
    s.feeds = current;
    done(Result<SubscriptionSnapshot>::success(s));
}

void LocalSource::fetchStateIds(Callback<StateSnapshot> done) {
    done(Result<StateSnapshot>::success(StateSnapshot{}));
}

void LocalSource::pushAction(const PendingAction&, const std::optional<ArticleRecord>&, Callback<Unit> done) {
    done(Result<Unit>::success(Unit{}));
}

void LocalSource::fetchItems(const QList<FeedRecord>& feeds, const SyncCursor&, Callback<ItemBatch> done) {
    if (feeds.isEmpty()) { done(Result<ItemBatch>::success(ItemBatch{})); return; }
    m_queue = feeds;
    m_total = feeds.size();
    m_done = 0;
    m_inFlight = 0;
    m_batch = ItemBatch{};
    m_callback = std::move(done);
    startNext();
}

void LocalSource::startNext() {
    while (m_inFlight < m_maxConcurrent && !m_queue.isEmpty()) {
        const FeedRecord feed = m_queue.takeFirst();
        QNetworkRequest req{QUrl(feed.url)};
        req.setTransferTimeout(20000);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
        if (!feed.etag.isEmpty()) req.setRawHeader("If-None-Match", feed.etag.toLatin1());
        if (!feed.lastModified.isEmpty()) req.setRawHeader("If-Modified-Since", feed.lastModified.toLatin1());

        ++m_inFlight;
        QNetworkReply* reply = m_nam->get(req);
        // The transfer timeout only fires on inactivity and replies are buffered whole, so a URL
        // that streams forever (internet radio) would hold the sync open indefinitely. Both limits
        // abort into an ordinary per-feed error. The deadline is bound to the reply, not to this
        // source, so it still cuts the stream if the source goes away first.
        QTimer::singleShot(m_requestTimeoutMs, reply, [reply] { abortWith(reply, QStringLiteral("Timed out")); });
        connect(reply, &QNetworkReply::readyRead, reply, [reply, max = m_maxResponseBytes] {
            if (reply->bytesAvailable() > max) abortWith(reply, QStringLiteral("Response too large"));
        });
        connect(reply, &QNetworkReply::finished, this, [this, reply, feed] {
            reply->deleteLater();
            FeedFetchResult r;
            r.feedId = feed.id;
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status == 304) {
                r.notModified = true;
            } else if (reply->error() != QNetworkReply::NoError || !reply->property(kAbortReason).isNull()) {
                r.error = fetchError(reply);
            } else {
                r.etag = QString::fromLatin1(reply->rawHeader("ETag"));
                r.lastModified = QString::fromLatin1(reply->rawHeader("Last-Modified"));
                // Relative links resolve against where the feed ended up, after redirects.
                const ParseResult parsed = FeedParser::parse(reply->readAll(), reply->url(), charsetOf(reply));
                if (parsed.ok) r.feed = parsed.feed;
                else r.error = parsed.error;
            }
            if (!r.error.isEmpty())
                qCInfo(rillSync) << "feed" << QUrl(feed.url).toDisplayString(QUrl::RemoveUserInfo | QUrl::RemoveQuery) << "failed:" << r.error;
            finishOne(std::move(r));
        });
    }
}

void LocalSource::finishOne(FeedFetchResult result) {
    --m_inFlight;
    ++m_done;
    const qint64 feedId = result.feedId;
    m_batch.results.append(std::move(result));
    emit feedFetched(feedId, m_done, m_total);
    if (m_done == m_total) {
        auto cb = std::move(m_callback);
        m_callback = nullptr;
        cb(Result<ItemBatch>::success(std::move(m_batch)));
        return;
    }
    startNext();
}

}
