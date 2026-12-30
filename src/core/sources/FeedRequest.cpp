#include "FeedRequest.h"
#include "Url.h"
#include "Version.h"
#include "YouTube.h"
#include "parse/FeedParser.h"
#include "parse/HtmlText.h"
#include <QMetaEnum>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTimer>

namespace rill::FeedRequest {

namespace {

constexpr char kAbortReason[] = "rillAbortReason";

// errorString() embeds the full URL, user:password and query included, and it ends up in logs
// and on the feed's lastError tooltip: describe the failure from the status or error code.
QString fetchError(const QNetworkReply* reply) {
    if (const QString reason = reply->property(kAbortReason).toString(); !reason.isEmpty()) return reason;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status >= 300) return QStringLiteral("HTTP %1").arg(status);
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

QNetworkReply* get(QNetworkAccessManager* nam, const QUrl& url, int timeoutMs, qint64 limit, const FeedRecord* cached) {
    QNetworkRequest req{url};
    req.setTransferTimeout(20000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    if (isYouTube(url)) {
        req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    }
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
    if (cached) {
        const bool sameResource = cached->resolvedUrlHash.isEmpty()
            ? canonicalFeedUrl(url) == subscriptionUrl(cached->url)
            : subscriptionHash(url) == cached->resolvedUrlHash || legacyRootHash(url) == cached->resolvedUrlHash;
        if (sameResource) {
            if (!cached->etag.isEmpty()) req.setRawHeader("If-None-Match", cached->etag.toLatin1());
            if (!cached->lastModified.isEmpty()) req.setRawHeader("If-Modified-Since", cached->lastModified.toLatin1());
        }
    }

    QNetworkReply* reply = nam->get(req);
    // The transfer timeout only fires on inactivity and replies are buffered whole, so a URL
    // that streams forever (internet radio) would hold the sync open indefinitely. Both limits
    // abort into an ordinary per-feed error. The deadline is bound to the reply, not to this
    // source, so it still cuts the stream if the source goes away first.
    QTimer::singleShot(timeoutMs, reply, [reply] { abortWith(reply, QStringLiteral("Timed out")); });
    QObject::connect(reply, &QNetworkReply::readyRead, reply, [reply, limit] {
        if (reply->bytesAvailable() > limit) abortWith(reply, QStringLiteral("Response too large"));
    });
    QObject::connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    return reply;
}

std::optional<Redirect> redirect(const QNetworkReply* reply, int hops, const QDeadlineTimer& deadline) {
    const auto location = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
    if (location.isEmpty() || reply->error() != QNetworkReply::NoError) return {};
    const auto target = reply->url().resolved(location);
    if (deadline.hasExpired()) return Redirect{{}, "Timed out"};
    if (hops >= reply->request().maximumRedirectsAllowed()) return Redirect{{}, "Too many redirects"};
    if (!isWebUrl(target) || (reply->url().scheme() == u"https" && target.scheme() != u"https")) return Redirect{{}, "Insecure redirect"};
    return Redirect{target, {}};
}

FeedFetchResult read(QNetworkReply* reply, std::optional<QString>* nonFeed) {
    FeedFetchResult r;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 206 || reply->hasRawHeader("Content-Range")) {
        r.error = QStringLiteral("Unexpected partial feed response");
    } else if (status == 304) {
        if (reply->request().hasRawHeader("If-None-Match") || reply->request().hasRawHeader("If-Modified-Since")) {
            r.notModified = true;
        } else {
            r.error = QStringLiteral("HTTP 304");
            r.resetValidators = true;
        }
    } else if (status >= 300 || reply->error() != QNetworkReply::NoError || !reply->property(kAbortReason).isNull()) {
        r.error = fetchError(reply);
    } else {
        r.etag = QString::fromLatin1(reply->rawHeader("ETag"));
        r.lastModified = QString::fromLatin1(reply->rawHeader("Last-Modified"));
        // Relative links resolve against where the feed ended up, after redirects.
        const QByteArray body = reply->readAll();
        const auto charset = charsetOf(reply);
        const auto mode = nonFeed ? FeedParser::Mode::Validate : FeedParser::Mode::Refresh;
        auto parsed = FeedParser::parse(body, reply->url(), charset, mode);
        if (parsed.ok) r.feed = std::move(parsed.feed);
        else {
            if (nonFeed && parsed.mayBeHtml) *nonFeed = HtmlText::decode(body, charset);
            r.error = parsed.error;
        }
    }
    if (r.error.isEmpty()) {
        r.resolvedUrlHash = subscriptionHash(reply->url());
        r.legacyRootHash = legacyRootHash(reply->url());
    }
    return r;
}

}
