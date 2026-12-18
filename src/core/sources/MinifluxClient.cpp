#include "MinifluxClient.h"
#include "Url.h"
#include <QHostAddress>
#include <QJsonObject>
#include <QNetworkReply>
#include <QTimer>
#include <QRegularExpression>
#include <algorithm>

namespace rill {

void MinifluxClient::authenticate(const QString& endpoint, const QByteArray& key, Callback<QString> done) {
    QUrl url(endpoint.trimmed(), QUrl::StrictMode);
    if (!isWebUrl(url) || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()
        || (url.scheme() != "https" && !QHostAddress(url.host()).isLoopback() && url.host() != "localhost")) {
        done(Result<QString>::failure("Enter the HTTPS base URL of your Miniflux server."));
        return;
    }
    if (key.isEmpty() || !std::all_of(key.begin(), key.end(), [](uchar c) { return c > 32 && c < 127; })) {
        done(Result<QString>::failure("Enter a valid Miniflux API key."));
        return;
    }
    m_endpoint = url.toString(QUrl::StripTrailingSlash | QUrl::FullyEncoded);
    m_key = key;
    get("me", {}, [done](Result<QJsonDocument> response) {
        if (!response.ok) return done(Result<QString>::failure(response.error));
        const auto id = response.value.object().value("id").toInteger();
        if (id <= 0) return done(Result<QString>::failure("Invalid Miniflux user response."));
        done(Result<QString>::success(QString::number(id)));
    });
}

void MinifluxClient::cancel() {
    m_key.clear();
    if (m_active) m_active->abort();
}

void MinifluxClient::get(const QString& path, const QUrlQuery& query, Callback<QJsonDocument> done) {
    m_replyTooLarge = false;
    m_lastStatus = 0;
    if (m_current && !m_current())
        return done(Result<QJsonDocument>::failure("Account changed during import. Refresh again."));
    QUrl url(m_endpoint + "/v1/" + path);
    url.setQuery(query);
    QNetworkRequest req(url);
    req.setRawHeader("X-Auth-Token", m_key);
    req.setRawHeader("Accept", "application/json");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setTransferTimeout(30000);
    auto* reply = m_network.get(req);
    m_active = reply;
    // The transfer timeout only covers inactivity, not an endless trickle.
    QTimer::singleShot(m_deadlineMs, reply, [reply] { if (reply->isRunning()) reply->abort(); });
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
        const auto size = reply->bytesAvailable();
        if (size > std::min<qint64>(m_remaining, 64 * 1024 * 1024)) {
            m_remaining -= size;
            m_replyTooLarge = m_remaining >= 0;
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, done] {
        m_active.clear();
        reply->deleteLater();
        using Response = Result<QJsonDocument>;
        if (m_remaining < 0) return done(Response::failure("Miniflux import too large. Reduce server history or article sizes and refresh."));
        if (m_replyTooLarge) return done(Response::failure("Miniflux response exceeds 64 MiB."));
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        m_lastStatus = status;
        // Neither the response body nor network diagnostics are safe to display.
        if (status == 401)
            return done(Response::failure("auth: Miniflux rejected the API key."));
        if (status == 403)
            return done(Response::failure("network: Access forbidden. Check server or proxy permissions."));
        if (reply->error() != QNetworkReply::NoError || status != 200)
            return done(Response::failure("network: Miniflux request failed."));
        // A proxy may add preload or canonical links independently of pagination.
        static const QRegularExpression pageLink(
            R"re(;\s*rel\s*=\s*(?:"[^"]*\b(?:next|prev|previous|first|last)\b[^"]*"|(?:next|prev|previous|first|last)\b))re",
            QRegularExpression::CaseInsensitiveOption);
        if (reply->hasRawHeader("Content-Range") || pageLink.match(QString::fromLatin1(reply->rawHeader("Link"))).hasMatch())
            return done(Response::failure("Incomplete Miniflux response."));
        if (!m_serverTime) {
            auto stamp = reply->rawHeader("Date");
            if (stamp.endsWith(" GMT")) stamp.replace(stamp.size() - 3, 3, "+0000");
            const auto date = QDateTime::fromString(QString::fromLatin1(stamp), Qt::RFC2822Date);
            if (date.isValid() && date.toSecsSinceEpoch() > 0) m_serverTime = date.toSecsSinceEpoch();
        }
        m_remaining -= reply->bytesAvailable();
        if (m_remaining < 0) return done(Response::failure("Miniflux import too large. Reduce server history or article sizes and refresh."));
        const auto doc = QJsonDocument::fromJson(reply->readAll());
        if (doc.isNull()) return done(Response::failure("Invalid Miniflux response."));
        done(Response::success(doc));
    });
}

}
