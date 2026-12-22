#include "WebDavClient.h"
#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHostAddress>
#include <QNetworkCookieJar>
#include <QNetworkReply>
#include <QTimer>
#include <QXmlStreamReader>
#include <algorithm>
#include "Url.h"
#include "Version.h"

namespace rill {

namespace {

SyncFailure failure(SyncError error, const QString& message, int status = 0, int retryAfter = 0) {
    return {error, status, retryAfter, message};
}

bool loopback(const QUrl& url) {
    const QString host = url.host();
    return host == QLatin1String("localhost") || QHostAddress(host).isLoopback();
}

// Whole path segments, percent-decoded one by one: "%2F" stays inside its segment, so it can never
// make a path look deeper than it is.
QStringList segments(const QString& encodedPath) {
    QStringList out;
    for (const QString& part : encodedPath.split(QLatin1Char('/'), Qt::SkipEmptyParts))
        out << QUrl::fromPercentEncoding(part.toUtf8());
    return out;
}

// Names this format uses. Anything else in a folder belongs to someone else.
bool plainName(const QString& name) {
    return !name.isEmpty() && name.size() <= 200 && name.front() != QLatin1Char('.')
           && std::all_of(name.begin(), name.end(), [](QChar c) {
                  return (c.unicode() < 128 && c.isLetterOrNumber()) || c == u'.' || c == u'-' || c == u'_';
              });
}

// An ETag goes back in a request header, so it must be one: printable, quoted, of a sane length.
QString cleanEtag(const QString& text) {
    const QString etag = text.trimmed();
    if (etag.isEmpty() || etag.size() > 512) return {};
    if (!std::all_of(etag.begin(), etag.end(), [](QChar c) { return c.unicode() > 32 && c.unicode() < 127; })) return {};
    const QString value = etag.startsWith(QLatin1String("W/")) ? etag.mid(2) : etag;
    // Some servers leave the quotes out of a listing; a conditional request needs them, so such an
    // ETag is only good for telling that a file changed.
    if (value.size() < 2 || !value.startsWith(u'"') || !value.endsWith(u'"') || value.mid(1, value.size() - 2).contains(u'"')) return {};
    return etag;
}

int retryAfterSeconds(const QByteArray& header) {
    if (header.isEmpty()) return 0;
    bool number = false;
    const qint64 seconds = header.trimmed().toLongLong(&number);
    if (number) return int(std::clamp<qint64>(seconds, 0, 86400));
    auto stamp = header.trimmed();
    if (stamp.endsWith(" GMT")) stamp.replace(stamp.size() - 3, 3, "+0000");
    const auto date = QDateTime::fromString(QString::fromLatin1(stamp), Qt::RFC2822Date);
    if (!date.isValid()) return 0;
    return int(std::clamp<qint64>(QDateTime::currentDateTimeUtc().secsTo(date), 0, 86400));
}

// Whether less arrived than the server announced. Qt reports a connection that ends in the middle of a
// body as an error, except when the bytes and the end are both there before its network thread first
// looks: then it takes the end of the connection for the end of the body, and half a file would pass
// for a file.
bool cutShort(const QNetworkReply& reply, int status, qint64 received) {
    // An error status is judged by itself, and these have no body whatever the header says. A
    // length beside a transfer encoding means nothing.
    if (status < 200 || status >= 300 || status == 204 || status == 205 || reply.hasRawHeader("Transfer-Encoding")) return false;
    bool announced = false;
    const qint64 length = reply.rawHeader("Content-Length").trimmed().toLongLong(&announced);
    return announced && received < length;
}

}

SyncFailure failureForStatus(int status, int retryAfter) {
    const auto with = [&](SyncError error, const char* text) { return failure(error, QString::fromLatin1(text), status, retryAfter); };
    switch (status) {
    case 401: return with(SyncError::Unauthorized, "The server refused the user name or password.");
    case 403: return with(SyncError::Forbidden, "The server does not allow this in the sync folder.");
    case 404: case 409: case 410: return with(SyncError::MissingFolder, "The sync folder is not on the server.");
    case 405: case 501: return with(SyncError::NotWebDav, "This address is not a WebDAV folder.");
    case 408: return with(SyncError::Timeout, "The server took too long to answer.");
    case 413: case 507: return with(SyncError::StorageFull, "The server has no room left for the sync files.");
    case 423: return with(SyncError::Locked, "A sync file is locked on the server.");
    case 429: return with(SyncError::Throttled, "The server asks for fewer requests.");
    default: break;
    }
    if (status >= 300 && status < 400)
        return with(SyncError::Redirected, "The server sends this address somewhere else. Connect to the new address if you trust it.");
    if (status >= 500) return with(SyncError::Server, "The server has a problem right now.");
    return failure(SyncError::Refused, QStringLiteral("The server gave an unexpected answer (%1).").arg(status), status, retryAfter);
}

QString WebDavClient::normalizedEndpoint(const QString& input, SyncFailure* why) {
    const auto refuse = [&](const char* message) {
        if (why) *why = failure(SyncError::InvalidAddress, QString::fromLatin1(message));
        return QString();
    };
    QUrl url = normalizeWebUrl(input);
    if (url.isEmpty()) return refuse("Enter the https address of a WebDAV folder.");
    if (!url.userInfo().isEmpty()) return refuse("Enter the user name and password in their own fields, not in the address.");
    if (url.hasQuery() || url.hasFragment()) return refuse("Enter the address of a WebDAV folder, without ? or #.");
    if (url.scheme() != QLatin1String("https") && !loopback(url))
        return refuse("The address must start with https:// so that your password is encrypted on the way.");
    url = canonicalFeedUrl(url).adjusted(QUrl::NormalizePathSegments);
    for (const QString& part : segments(url.path(QUrl::FullyEncoded)))
        if (part == QLatin1String(".") || part == QLatin1String("..") || part.contains(u'/')) return refuse("Enter the plain address of a WebDAV folder.");
    QString out = url.toString(QUrl::FullyEncoded);
    while (out.endsWith(u'/')) out.chop(1);
    return out;
}

WebDavClient::WebDavClient(const QString& endpoint, const QString& username, const QByteArray& password, CancelFlag cancel)
    : m_cancel(std::move(cancel)) {
    m_base = QUrl(normalizedEndpoint(endpoint, &m_unusable), QUrl::StrictMode);
    const QByteArray user = username.toUtf8();
    const auto control = [](uchar c) { return c < 32 || c == 127; };
    if (!m_unusable && (user.isEmpty() || user.contains(':') || std::any_of(user.begin(), user.end(), control)))
        m_unusable = failure(SyncError::InvalidAddress, QStringLiteral("Enter the user name, without a colon."));
    if (!m_unusable && (password.isEmpty() || std::any_of(password.begin(), password.end(), control)))
        m_unusable = failure(SyncError::InvalidAddress, QStringLiteral("Enter the password."));
    m_authorization = "Basic " + (user + ':' + password).toBase64();
    // Nothing a server sets is kept: no cookies, no cached credentials, no cache.
    m_network.setAutoDeleteReplies(false);
    m_network.setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);
}

QUrl WebDavClient::url(const QString& path, bool folder) const {
    QUrl out = m_base;
    QString full = m_base.path(QUrl::FullyEncoded);
    if (!full.endsWith(u'/')) full += u'/';
    full += path;                                   // plain names only: nothing to encode
    if (folder && !full.endsWith(u'/')) full += u'/';
    out.setPath(full, QUrl::StrictMode);
    return out;
}

WebDavClient::Reply WebDavClient::send(const QByteArray& verb, const QString& path, bool folder, const QByteArray& body,
                                       const Headers& headers, qint64 maxBytes) {
    Reply out;
    const auto cancelled = [&] { return m_cancel && m_cancel->load(); };
    if (m_unusable) { out.failure = m_unusable; return out; }
    if (cancelled()) { out.failure = failure(SyncError::Cancelled, QStringLiteral("Sync was stopped.")); return out; }
    QNetworkRequest request(url(path, folder));
    request.setRawHeader("Authorization", m_authorization);
    // Uncompressed: a compressed reply could unpack far past its limit, and a server that compresses
    // on the way gives the file another ETag than the one its writes are checked against.
    request.setRawHeader("Accept-Encoding", "identity");
    request.setRawHeader("Cache-Control", "no-cache");
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
    for (const auto& [name, value] : headers) request.setRawHeader(name, value);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    request.setTransferTimeout(m_limits.silenceMs);
    ++m_requests;
    std::unique_ptr<QNetworkReply> reply(m_network.sendCustomRequest(request, verb, body));
    // Past the limit nothing more is read from the socket.
    reply->setReadBufferSize(maxBytes + 1);
    bool tooLarge = false, expired = false, stopped = false, tls = false;
    QByteArray received;
    QEventLoop loop;
    const auto collect = [&] {
        received += reply->read(maxBytes + 1 - received.size());
        if (received.size() > maxBytes && !tooLarge) {
            tooLarge = true;
            reply->abort();
        }
    };
    QObject::connect(reply.get(), &QNetworkReply::metaDataChanged, &loop, [&] {
        if (reply->header(QNetworkRequest::ContentLengthHeader).toLongLong() <= maxBytes || tooLarge) return;
        // The length of a 304 or a redirect describes another body than the one sent.
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status < 200 || status >= 300) return;
        tooLarge = true;
        reply->abort();
    });
    QObject::connect(reply.get(), &QNetworkReply::readyRead, &loop, collect);
    // Qt ends the request when nobody ignores the errors; nobody does.
    QObject::connect(reply.get(), &QNetworkReply::sslErrors, &loop, [&] { tls = true; });
    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer deadline, poll;
    deadline.setSingleShot(true);
    // Silence is limited above; this one ends a server that keeps a request alive with a trickle.
    const bool transfer = verb == "GET" || verb == "PUT";
    QObject::connect(&deadline, &QTimer::timeout, &loop, [&] { expired = true; reply->abort(); });
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] { if (cancelled() && !stopped) { stopped = true; reply->abort(); } });
    deadline.start(transfer ? m_limits.transferMs : m_limits.deadlineMs);
    if (m_cancel) poll.start(kCancelPollMs);
    if (!reply->isFinished()) loop.exec();
    if (!tooLarge && reply->isOpen()) collect();        // an ended one is closed

    out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const auto error = reply->error();
    // Qt's own error text names the full address, so none of it is passed on.
    if (stopped) out.failure = failure(SyncError::Cancelled, QStringLiteral("Sync was stopped."));
    else if (tls || error == QNetworkReply::SslHandshakeFailedError)
        out.failure = failure(SyncError::Tls, QStringLiteral("The server's certificate could not be verified, so nothing was sent."));
    else if (tooLarge && out.status < 300) out.failure = failure(SyncError::TooLarge, QStringLiteral("A file on the server is larger than sync allows."), out.status);
    // An error status is an answer, not a broken connection: the caller judges it.
    else if (out.status < 300 && (expired || error == QNetworkReply::TimeoutError || error == QNetworkReply::OperationCanceledError))
        out.failure = failure(SyncError::Timeout, QStringLiteral("The server took too long to answer."));
    else if (!out.status || (out.status < 300 && error != QNetworkReply::NoError))
        out.failure = failure(SyncError::Offline, QStringLiteral("The server could not be reached."));
    else if (cutShort(*reply, out.status, received.size()))
        out.failure = failure(SyncError::Offline, QStringLiteral("The connection ended before the server's answer was complete."));
    if (out.failure) return out;
    out.body = std::move(received);
    out.etag = cleanEtag(QString::fromLatin1(reply->rawHeader("ETag")));
    if (out.status >= 300 && out.status < 400) out.redirect = QUrl(QString::fromLatin1(reply->rawHeader("Location")), QUrl::StrictMode);
    if (out.status >= 400) out.failure = failureForStatus(out.status, retryAfterSeconds(reply->rawHeader("Retry-After")));
    return out;
}

WebDavClient::Reply WebDavClient::propfind(const QString& folder, const QByteArray& depth) {
    static const QByteArray body = "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                                   "<propfind xmlns=\"DAV:\"><prop><getetag/><resourcetype/></prop></propfind>";
    return send("PROPFIND", folder, true, body, {{"Depth", depth}, {"Content-Type", "application/xml; charset=utf-8"}}, kMaxListingBytes);
}

// The entries directly in `folder`. False when the document is not a complete multistatus answer about
// it: an empty listing means files are gone, so it is never guessed from a broken one.
bool WebDavClient::parseListing(const QByteArray& xml, const QString& folder, bool* isFolder, QHash<QString, Entry>& out) const {
    static const QString dav = QStringLiteral("DAV:");
    const QStringList base = segments(url(folder, true).path(QUrl::FullyEncoded));
    QXmlStreamReader reader(xml);
    bool sawSelf = false, sawRoot = false;
    int entries = 0;
    QString href, status, etag, propEtag;
    bool collection = false, propCollection = false, inPropstat = false;
    while (!reader.atEnd()) {
        const auto token = reader.readNext();
        if (token == QXmlStreamReader::DTD) return false;           // no entities, and no reason for one
        const bool ours = reader.namespaceUri() == dav;
        const auto name = reader.name();
        if (token == QXmlStreamReader::StartElement) {
            if (!sawRoot) {
                if (!ours || name != QLatin1String("multistatus")) return false;
                sawRoot = true;
            } else if (ours && name == QLatin1String("response")) {
                if (++entries > kMaxListingEntries) return false;
                href.clear(); status.clear(); etag.clear();
                collection = inPropstat = false;
            } else if (ours && name == QLatin1String("propstat")) {
                inPropstat = true;
                propEtag.clear(); propCollection = false; status.clear();
            } else if (ours && name == QLatin1String("href") && href.isEmpty()) {
                href = reader.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
            } else if (ours && name == QLatin1String("status")) {
                status = reader.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
            } else if (ours && name == QLatin1String("getetag")) {
                propEtag = reader.readElementText(QXmlStreamReader::SkipChildElements);
            } else if (ours && name == QLatin1String("collection")) {
                propCollection = true;
            }
        } else if (token == QXmlStreamReader::EndElement && ours) {
            const bool good = status.isEmpty() || status.section(u' ', 1, 1).startsWith(u'2');
            if (name == QLatin1String("propstat")) {
                if (good) {                                          // properties the server does not have come with a 404
                    if (!propEtag.isEmpty()) etag = propEtag;
                    collection |= propCollection;
                }
                inPropstat = false;
                status.clear();
            } else if (name == QLatin1String("response") && good && !inPropstat) {
                // Absolute or relative to the server; behind a proxy even under another host name. Only
                // the path counts, and requests always go to the address the person entered.
                const QUrl target(href, QUrl::TolerantMode);
                const QStringList path = segments(target.path(QUrl::FullyEncoded));
                if (!target.isValid() || path.size() < base.size() || path.mid(0, base.size()) != base) continue;
                if (path.size() == base.size()) {
                    sawSelf = true;
                    if (isFolder) *isFolder = collection;
                } else if (path.size() == base.size() + 1 && plainName(path.last())) {
                    out.insert(path.last(), {cleanEtag(etag), collection});
                }
            }
        }
    }
    return !reader.hasError() && sawRoot && sawSelf;
}

WebDavClient::Probe WebDavClient::probe() {
    Probe out;
    const QUrl original = m_base;
    for (int hop = 0; hop < 4; ++hop) {
        const auto reply = propfind({}, "0");
        out.endpoint = m_base.toString(QUrl::FullyEncoded);
        if (reply.status >= 300 && reply.status < 400 && !reply.failure) {
            // Followed only within the same server and only here, before anything is stored.
            const QUrl to = url({}, true).resolved(reply.redirect);
            const QString next = reply.redirect.isEmpty() ? QString() : normalizedEndpoint(to.toString(QUrl::FullyEncoded));
            const bool same = to.scheme() == original.scheme() && to.host() == original.host()
                              && to.port(to.scheme() == QLatin1String("https") ? 443 : 80)
                                     == original.port(original.scheme() == QLatin1String("https") ? 443 : 80);
            if (same && !next.isEmpty() && next != out.endpoint) { m_base = QUrl(next, QUrl::StrictMode); continue; }
            out.failure = failureForStatus(reply.status);
            if (!same && !to.host().isEmpty())
                out.failure.message = QStringLiteral("The server sends this address on to %1. Enter that address if you trust it.").arg(to.host());
            break;
        }
        if (reply.status == 404) { out.missing = true; return out; }
        if (reply.failure) { out.failure = reply.failure; break; }
        bool folder = false;
        QHash<QString, Entry> entries;
        if (reply.status != 207 || !parseListing(reply.body, {}, &folder, entries) || !folder)
            out.failure = failureForStatus(405);
        return out;
    }
    if (!out.failure) out.failure = failureForStatus(302);
    m_base = original;
    return out;
}

ReadLaterTransport::Listing WebDavClient::list(const QString& folder) {
    Listing out;
    const auto reply = propfind(folder, "1");
    if (reply.status == 404) { out.missing = true; return out; }
    if (reply.failure) { out.failure = reply.failure; return out; }
    if (reply.status != 207) { out.failure = failureForStatus(reply.status >= 300 ? reply.status : 405); return out; }
    if (!parseListing(reply.body, folder, nullptr, out.entries)) {
        out.entries.clear();
        out.failure = failure(SyncError::Malformed, QStringLiteral("The server's list of files could not be read."), reply.status);
    }
    return out;
}

ReadLaterTransport::File WebDavClient::get(const QString& path, qint64 maxBytes, const QString& ifNoneMatch) {
    File out;
    Headers headers;
    if (!ifNoneMatch.isEmpty()) headers << std::pair{QByteArray("If-None-Match"), ifNoneMatch.toLatin1()};
    auto reply = send("GET", path, false, {}, headers, maxBytes);
    if (reply.status == 404 || reply.status == 410) { out.missing = true; return out; }
    if (reply.failure) { out.failure = reply.failure; return out; }
    if (reply.status == 304 && !ifNoneMatch.isEmpty()) { out.notModified = true; out.etag = ifNoneMatch; return out; }
    if (reply.status != 200) { out.failure = failureForStatus(reply.status); return out; }
    out.data = std::move(reply.body);
    out.etag = reply.etag;
    return out;
}

ReadLaterTransport::Written WebDavClient::put(const QString& path, const QByteArray& data, const Condition& condition) {
    Written out;
    Headers headers{{"Content-Type", "application/json"}};
    if (condition.kind == Condition::OnlyNew) headers << std::pair{QByteArray("If-None-Match"), QByteArray("*")};
    else if (condition.kind == Condition::Match) headers << std::pair{QByteArray("If-Match"), condition.etag.toLatin1()};
    const auto reply = send("PUT", path, false, data, headers, 64 * 1024);
    if (reply.status == 412) { out.conflict = true; return out; }
    if (reply.failure) { out.failure = reply.failure; return out; }
    if (reply.status != 200 && reply.status != 201 && reply.status != 204) { out.failure = failureForStatus(reply.status); return out; }
    out.etag = reply.etag;
    return out;
}

SyncFailure WebDavClient::remove(const QString& path) {
    const auto reply = send("DELETE", path, false, {}, {}, 64 * 1024);
    if (reply.status == 404 || reply.status == 410) return {};
    if (reply.failure) return reply.failure;
    return reply.status == 200 || reply.status == 202 || reply.status == 204 ? SyncFailure{} : failureForStatus(reply.status);
}

SyncFailure WebDavClient::makeFolder(const QString& folder) {
    const auto reply = send("MKCOL", folder, true, {}, {}, 64 * 1024);
    if (reply.status == 201 || reply.status == 200) return {};
    if (reply.failure && reply.failure.error != SyncError::NotWebDav && reply.failure.error != SyncError::Refused
        && reply.failure.error != SyncError::Redirected && reply.failure.error != SyncError::Forbidden)
        return reply.failure;
    // 405 is the standard's answer for a folder that exists, but servers differ: look.
    const auto existing = propfind(folder, "0");
    if (existing.status == 207 && !existing.failure) return {};
    if (existing.failure && existing.status != 404) return existing.failure;
    return reply.failure ? reply.failure : failureForStatus(reply.status);
}

}
