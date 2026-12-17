#include "FeedRequest.h"
#include "Url.h"
#include "Version.h"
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

QNetworkReply* get(QNetworkAccessManager* nam, const FeedRecord& feed, int timeoutMs, qint64 limit) {
    QNetworkRequest req{QUrl(feed.url)};
    req.setTransferTimeout(20000);
    const bool conditional = !feed.etag.isEmpty() || !feed.lastModified.isEmpty();
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, conditional ? QNetworkRequest::ManualRedirectPolicy
                                                                        : QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
    if (!feed.etag.isEmpty()) req.setRawHeader("If-None-Match", feed.etag.toLatin1());
    if (!feed.lastModified.isEmpty()) req.setRawHeader("If-Modified-Since", feed.lastModified.toLatin1());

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

FeedFetchResult read(QNetworkReply* reply, const QUrl& selectedUrl, std::optional<QString>* nonFeed) {
    FeedFetchResult r;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 304) {
        r.notModified = true;
    } else if (status >= 300 || reply->error() != QNetworkReply::NoError || !reply->property(kAbortReason).isNull()) {
        r.error = fetchError(reply);
    } else {
        // Validators belong to a resource. The selected URL may redirect to a
        // different resource with an identical ETag on the very next refresh.
        const auto finalUrl = canonicalFeedUrl(reply->url());
        if (finalUrl == canonicalFeedUrl(selectedUrl)) {
            r.etag = QString::fromLatin1(reply->rawHeader("ETag"));
            r.lastModified = QString::fromLatin1(reply->rawHeader("Last-Modified"));
        } else {
            r.redirectKey = feedUrlKey(finalUrl);
        }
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
    return r;
}

}
