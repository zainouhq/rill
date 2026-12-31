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
    m_invalidInput = InvalidInput::None;
    QUrl url(endpoint.trimmed(), QUrl::StrictMode);
    if (!isWebUrl(url) || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()
        || (url.scheme() != "https" && !QHostAddress(url.host()).isLoopback() && url.host() != "localhost")) {
        m_invalidInput = InvalidInput::Endpoint;
        done(Result<QString>::failure("Enter the HTTPS base URL of your Miniflux server."));
        return;
    }
    if (key.isEmpty() || !std::all_of(key.begin(), key.end(), [](uchar c) { return c > 32 && c < 127; })) {
        m_invalidInput = InvalidInput::Key;
        done(Result<QString>::failure("Enter a valid Miniflux API key."));
        return;
    }
    m_endpoint = accountEndpoint(endpoint, false);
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
    request("GET", path, query, {}, std::move(done));
}

void MinifluxClient::send(const QByteArray& verb, const QString& path, const QJsonObject& body, Callback<QJsonDocument> done) {
    request(verb, path, {}, verb == "DELETE" ? QByteArray() : QJsonDocument(body).toJson(QJsonDocument::Compact), std::move(done));
}

void MinifluxClient::request(const QByteArray& verb, const QString& path, const QUrlQuery& query, const QByteArray& body,
                             Callback<QJsonDocument> done) {
    m_replyTooLarge = false;
    m_lastStatus = 0;
    m_lastErrorMessage.clear();
    if (m_current && !m_current())
        return done(Result<QJsonDocument>::failure("Account changed during import. Refresh again."));
    const bool write = verb != "GET";
    QUrl url(m_endpoint + "/v1/" + path);
    url.setQuery(query);
    QNetworkRequest req(url);
    req.setRawHeader("X-Auth-Token", m_key);
    req.setRawHeader("Accept", "application/json");
    if (write && verb != "DELETE") req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setTransferTimeout(30000);
    auto* reply = write ? m_network.sendCustomRequest(req, verb, body) : m_network.get(req);
    m_active = reply;
    // The transfer timeout only covers inactivity, not an endless trickle.
    QTimer::singleShot(m_deadlineMs, reply, [reply] {
        if (!reply->isRunning()) return;
        reply->setProperty("deadlineExpired", true);
        reply->abort();
    });
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
        const auto size = reply->bytesAvailable();
        if (size > std::min<qint64>(m_remaining, 64 * 1024 * 1024)) {
            m_remaining -= size;
            m_replyTooLarge = m_remaining >= 0;
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, write, done] {
        m_active.clear();
        reply->deleteLater();
        using Response = Result<QJsonDocument>;
        if (m_remaining < 0) return done(Response::failure("Miniflux import too large. Reduce server history or article sizes and refresh."));
        if (m_replyTooLarge) return done(Response::failure("Miniflux response exceeds 64 MiB."));
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        m_lastStatus = status;
        m_timedOut = reply->error() == QNetworkReply::TimeoutError || reply->property("deadlineExpired").toBool();
        // Neither the response body nor network diagnostics are safe to display.
        if (status == 401)
            return done(Response::failure("auth: Miniflux rejected the API key."));
        if (status == 403)
            return done(Response::failure("network: http 403: access forbidden. Check server or proxy permissions."));
        const bool succeeded = status == 200 || (write && (status == 201 || status == 204));
        if (!succeeded && status >= 400 && reply->error() != QNetworkReply::OperationCanceledError) {
            // Miniflux explains validation errors in English JSON. Keep one short line of it.
            const auto error = QJsonDocument::fromJson(reply->read(64 * 1024)).object().value("error_message");
            if (error.isString()) m_lastErrorMessage = error.toString().simplified().left(200);
            if (write && status < 500 && status != 408 && status != 429) {
                const auto reason = m_lastErrorMessage.isEmpty() ? QString() : ": " + m_lastErrorMessage;
                return done(Response::failure("Miniflux rejected the change" + reason));
            }
        }
        if (!succeeded || reply->error() != QNetworkReply::NoError)
            return done(Response::failure(status >= 400 ? QStringLiteral("network: http %1: Miniflux request failed.").arg(status)
                                                        : QStringLiteral("network: Miniflux request failed.")));
        // A proxy may add preload or canonical links independently of pagination.
        static const QRegularExpression pageLink(
            R"re(;\s*rel\s*=\s*(?:"[^"]*\b(?:next|prev|previous|first|last)\b[^"]*"|(?:next|prev|previous|first|last)\b))re",
            QRegularExpression::CaseInsensitiveOption);
        if (!write && (reply->hasRawHeader("Content-Range") || pageLink.match(QString::fromLatin1(reply->rawHeader("Link"))).hasMatch()))
            return done(Response::failure("Incomplete Miniflux response."));
        if (!m_serverTime) {
            auto stamp = reply->rawHeader("Date");
            if (stamp.endsWith(" GMT")) stamp.replace(stamp.size() - 3, 3, "+0000");
            const auto date = QDateTime::fromString(QString::fromLatin1(stamp), Qt::RFC2822Date);
            if (date.isValid() && date.toSecsSinceEpoch() > 0) m_serverTime = date.toSecsSinceEpoch();
        }
        m_remaining -= reply->bytesAvailable();
        if (m_remaining < 0) return done(Response::failure("Miniflux import too large. Reduce server history or article sizes and refresh."));
        const auto content = reply->readAll();
        if (write && status == 204) return done(Response::success({}));
        const auto doc = QJsonDocument::fromJson(content);
        // A write may already have been applied when its reply is unreadable.
        if (doc.isNull()) return done(Response::failure(write ? "bad response: Invalid Miniflux response." : "Invalid Miniflux response."));
        done(Response::success(doc));
    });
}

}
