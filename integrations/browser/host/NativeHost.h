#pragma once
// The browser extension's native messaging host: one request from the extension, one `rill save`, one reply.
// The protocol, and the replies the extension shows, are described in docs/browser.md.
#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <optional>

namespace rill::browserhost {

// install.sh writes a launcher that answers in this version itself when the host is gone: change both.
constexpr int ProtocolVersion = 1;
// Browsers send up to 64 MiB to a host. A web address is far shorter: refuse anything larger unread.
constexpr quint32 MaxRequestSize = 1024 * 1024;
// Refuse longer addresses before running Rill, whose own request holds 1 MiB with the address escaped as JSON.
constexpr qsizetype MaxUrlLength = 64 * 1024;
// Diagnostics from Rill are clipped so that a reply stays far below the 1 MiB browsers accept from a host.
constexpr qsizetype MaxDetailLength = 500;

// Error codes the extension maps to its messages.
namespace Error {
inline const QString BadRequest = QStringLiteral("bad-request");
inline const QString NotWeb = QStringLiteral("not-web");
inline const QString NoRill = QStringLiteral("no-rill");
inline const QString Unsupported = QStringLiteral("unsupported");
inline const QString Failed = QStringLiteral("failed");
inline const QString Timeout = QStringLiteral("timeout");
}

QJsonObject failure(const QString& error, const QString& detail = {});

// Returns the web address to save, or fills `error` with the reply to send instead.
std::optional<QString> parseRequest(const QByteArray& message, QJsonObject& error);

// True for an absolute http or https address with a host, the only pages Rill saves.
bool isWebUrl(const QString& url);

// What `rill save --stdin --json` reported, as the reply to the extension.
struct RillResult {
    bool started = true;   // false: Rill is there, but could not be started (startError says why)
    QString startError;
    bool crashed = false;
    bool timedOut = false;
    int exitCode = 0;
    QByteArray out, err;
};
QJsonObject replyFor(const RillResult& result);

// A native message: the JSON preceded by its length in native byte order.
QByteArray frame(const QJsonObject& reply);

}
