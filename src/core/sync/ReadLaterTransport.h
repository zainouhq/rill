#pragma once
#include <QByteArray>
#include <QHash>
#include <QString>

namespace rill {

// Why a request to the sync location did not do what it asked.
enum class SyncError {
    None,
    Cancelled,       // sync was turned off or the app is closing
    Offline,         // no connection, a name that does not resolve, a connection cut short
    Timeout,
    Tls,             // the certificate or the encrypted connection is not acceptable
    Unauthorized,    // 401
    NoCredential,    // the system keyring has no password for this location, or is locked
    Forbidden,       // 403
    MissingFolder,   // the location itself is gone (404, or 409 for a file inside it)
    Locked,          // 423
    Throttled,       // 429
    Server,          // 5xx
    StorageFull,     // 507
    Redirected,      // the server sends this address somewhere else
    NotWebDav,       // the address answers, but not as a WebDAV folder
    TooLarge,        // a reply over its limit
    Malformed,       // a reply that is not what the protocol allows
    Refused,         // any other status
    InvalidAddress,
    LocalWrite,      // this device's library could not be read or written
    ClockAhead,      // this device's own edits are dated further ahead than other devices accept
    Duplicate,       // still another installation under this device id after taking a new one
};

struct SyncFailure {
    SyncError error = SyncError::None;
    int status = 0;                 // HTTP, when there was a reply
    int retryAfter = 0;             // seconds the server asked to wait
    QString message;                // for the person: never a password, an address or a server's own text
    explicit operator bool() const { return error != SyncError::None; }
};

// The few operations the sync format needs, on paths below the location ("devices/<id>/head.json").
// Blocking, on whichever thread owns the object. An answer is either a failure or one of the
// outcomes named here; missing files are an outcome, not a failure.
class ReadLaterTransport {
public:
    struct Entry { QString etag; bool folder = false; };
    struct Listing { SyncFailure failure; bool missing = false; QHash<QString, Entry> entries; };
    struct File { SyncFailure failure; bool missing = false, notModified = false; QByteArray data; QString etag; };
    struct Written { SyncFailure failure; bool conflict = false; QString etag; };   // conflict: a precondition failed
    // When a write may take effect. Match needs a strong ETag.
    struct Condition {
        enum Kind { Always, OnlyNew, Match } kind = Always;
        QString etag;
    };

    virtual ~ReadLaterTransport() = default;
    virtual Listing list(const QString& folder) = 0;                // names directly in the folder
    virtual File get(const QString& path, qint64 maxBytes, const QString& ifNoneMatch = {}) = 0;
    virtual Written put(const QString& path, const QByteArray& data, const Condition& condition) = 0;
    virtual SyncFailure remove(const QString& path) = 0;            // a missing file is removed
    virtual SyncFailure makeFolder(const QString& folder) = 0;      // an existing folder is made; "" is the location
};

}
