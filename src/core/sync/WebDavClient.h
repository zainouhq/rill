#pragma once
#include <QNetworkAccessManager>
#include <QUrl>
#include <atomic>
#include <memory>
#include "ReadLaterTransport.h"

class QNetworkReply;

namespace rill {

// WebDAV class 1 with conditional requests, for Read Later sync (RILL-58): PROPFIND, GET, PUT, DELETE
// and MKCOL with Basic authentication. Everything a server answers is untrusted:
// - https only, except to this machine, and every certificate problem ends the request;
// - a redirect is never followed, so the password goes to the address the person entered and nowhere
//   else. Only probe() accepts one, to a path on the same server, and returns it as the new address;
// - every reply has a size limit and every request a deadline, besides the limit on silence;
// - names in a listing are used only if they are plain file names inside the folder asked for.
// Requests block in an event loop of their own, so use it on a worker thread. Setting the cancel flag
// from any thread ends the running request within kCancelPollMs and refuses all later ones.
class WebDavClient final : public ReadLaterTransport {
public:
    using CancelFlag = std::shared_ptr<std::atomic_bool>;
    static constexpr int kCancelPollMs = 25;
    static constexpr qint64 kMaxListingBytes = 8 * 1024 * 1024;
    static constexpr int kMaxListingEntries = 20000;

    struct Limits { int silenceMs = 30'000, deadlineMs = 120'000, transferMs = 600'000; };

    // The address as it is stored: https (or this machine), without credentials, query or fragment,
    // ending in no slash. Empty, with the reason, for one that cannot be used.
    static QString normalizedEndpoint(const QString& input, SyncFailure* failure = nullptr);

    WebDavClient(const QString& endpoint, const QString& username, const QByteArray& password, CancelFlag cancel = {});
    void setLimits(const Limits& limits) { m_limits = limits; }

    // Whether the location answers as a WebDAV folder (missing: it does not exist yet). `endpoint` is
    // where: another path of the same server when it redirects there.
    struct Probe { SyncFailure failure; bool missing = false; QString endpoint; };
    Probe probe();

    Listing list(const QString& folder) override;
    File get(const QString& path, qint64 maxBytes, const QString& ifNoneMatch = {}) override;
    Written put(const QString& path, const QByteArray& data, const Condition& condition) override;
    SyncFailure remove(const QString& path) override;
    SyncFailure makeFolder(const QString& folder) override;
    int requests() const { return m_requests; }

private:
    struct Reply { SyncFailure failure; int status = 0; QByteArray body; QString etag; QUrl redirect; };
    using Headers = QList<std::pair<QByteArray, QByteArray>>;
    Reply send(const QByteArray& verb, const QString& path, bool folder, const QByteArray& body, const Headers& headers,
               qint64 maxBytes);
    Reply propfind(const QString& folder, const QByteArray& depth);
    QUrl url(const QString& path, bool folder) const;
    bool parseListing(const QByteArray& xml, const QString& folder, bool* isFolder, QHash<QString, Entry>& out) const;

    QNetworkAccessManager m_network;
    QUrl m_base;
    QByteArray m_authorization;
    CancelFlag m_cancel;
    Limits m_limits;
    SyncFailure m_unusable;         // set when the address or the credentials cannot be used at all
    int m_requests = 0;
};

// The outcome of a status no operation expects, in words for the person.
SyncFailure failureForStatus(int status, int retryAfter = 0);

}
