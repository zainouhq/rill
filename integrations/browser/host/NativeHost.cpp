#include "NativeHost.h"
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QStringList>
#include <QUrl>
#include <cstring>

namespace rill::browserhost {

namespace {
QString clip(QString text) {
    text = text.simplified();
    if (text.size() > MaxDetailLength) text = text.left(MaxDetailLength - 1) + QChar(0x2026);
    return text;
}

QStringList lines(const QByteArray& err) { return QString::fromUtf8(err).split('\n', Qt::SkipEmptyParts); }

// Rill states why a command failed in its last line on standard error, before any usage text. WebEngine,
// Chromium and Qt may log there too, before or after it: those lines are not the reason.
QString diagnostic(const QByteArray& err) {
    static const QRegularExpression noise(QStringLiteral(R"(^(\[\d+:\d+:|js: |qt\.[\w.-]+: ))"));
    QString reason;
    for (const QString& line : lines(err)) {
        if (line.startsWith(u"Usage: ")) break;
        if (!line.trimmed().isEmpty() && !noise.match(line).hasMatch()) reason = line;
    }
    return clip(reason);
}

// A successful save can still warn. WebEngine may log to standard error as well, so only Rill's own
// warning lines count.
QString warning(const QByteArray& err) {
    const QStringList all = lines(err);
    for (auto it = all.crbegin(); it != all.crend(); ++it)
        if (it->startsWith(u"Saved the link only:") || it->startsWith(u"Kept the earlier copy:")) return clip(*it);
    return {};
}
}

QJsonObject failure(const QString& error, const QString& detail) {
    QJsonObject reply{{"version", ProtocolVersion}, {"ok", false}, {"error", error}};
    if (!detail.isEmpty()) reply.insert("detail", clip(detail));
    return reply;
}

bool isWebUrl(const QString& url) {
    for (const QChar c : url)
        if (c.category() == QChar::Other_Control || c.isSpace()) return false;   // never a browser's address
    const QUrl parsed(url, QUrl::TolerantMode);   // as Rill reads it
    const QString scheme = parsed.scheme();
    return parsed.isValid() && !parsed.isRelative() && (scheme == u"http" || scheme == u"https") && !parsed.host().isEmpty();
}

std::optional<QString> parseRequest(const QByteArray& message, QJsonObject& error) {
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(message, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        error = failure(Error::BadRequest, QStringLiteral("The request is not a JSON object."));
        return std::nullopt;
    }
    const QJsonObject request = document.object();
    // A newer extension may need a newer host: say so rather than guess what it asked for.
    if (request.value("version").toInt(-1) != ProtocolVersion) {
        error = failure(Error::BadRequest, QStringLiteral("The extension speaks a different version of the protocol."));
        return std::nullopt;
    }
    const QJsonValue url = request.value("url");
    if (!url.isString()) {
        error = failure(Error::BadRequest, QStringLiteral("The request has no web address."));
        return std::nullopt;
    }
    if (!isWebUrl(url.toString())) {
        error = failure(Error::NotWeb);
        return std::nullopt;
    }
    if (url.toString().toUtf8().size() > MaxUrlLength) {
        error = failure(Error::Failed, QStringLiteral("The address is too long to save."));
        return std::nullopt;
    }
    return url.toString();
}

QJsonObject replyFor(const RillResult& result) {
    if (!result.started) return failure(Error::Failed, result.startError);
    if (result.timedOut) return failure(Error::Timeout);
    const QString reason = diagnostic(result.err);
    if (result.crashed) return failure(Error::Failed, reason);
    // A Rill without `save --stdin` (before RILL-94) reports a usage error, or an unknown option before the command line.
    if (result.exitCode == 2 || (result.exitCode != 0 && result.err.contains("Unknown option")))
        return failure(Error::Unsupported, reason);
    // Rill gave up waiting for a window or command that took the request: the save may still finish. Without
    // "may still finish", Rill ran out of time itself, while waiting for the library or after storing the link
    // (a save stores it before fetching the page): the save failed, but the link may be there.
    if (result.exitCode != 0 && reason.startsWith(u"Timed out after")) {
        if (reason.contains(u"may still finish")) return failure(Error::Timeout, reason);
        return failure(Error::Failed, reason + QStringLiteral(" The link may be saved without its text: check Read Later, or save again."));
    }
    if (result.exitCode != 0) return failure(Error::Failed, reason);

    // The acknowledgement is Rill's last line on standard output.
    const QList<QByteArray> output = result.out.trimmed().split('\n');
    const QJsonObject out = QJsonDocument::fromJson(output.last()).object();
    const QJsonObject item = out.value("item").toObject();
    if (out.value("version").toInt() != 1 || out.value("command").toString() != u"save" || !item.value("id").isString()
        || !item.value("extracted").isBool())
        return failure(Error::Unsupported, QStringLiteral("Rill answered in a format this host does not know."));

    QJsonObject reply{{"version", ProtocolVersion}, {"ok", true}, {"id", item.value("id")}, {"extracted", item.value("extracted")}};
    // Saved without the page's text, or kept an earlier copy: Rill says why.
    if (const QString why = warning(result.err); !why.isEmpty()) reply.insert("detail", why);
    return reply;
}

QByteArray frame(const QJsonObject& reply) {
    const QByteArray json = QJsonDocument(reply).toJson(QJsonDocument::Compact);
    const quint32 length = quint32(json.size());
    QByteArray bytes(sizeof length, Qt::Uninitialized);
    std::memcpy(bytes.data(), &length, sizeof length);   // native byte order, as the protocol says
    return bytes + json;
}

}
