#pragma once
#include <QByteArray>
#include <QUrl>
#include "Types.h"

namespace rill {

struct ParseResult {
    bool ok = false;
    ParsedFeed feed;
    QString error;
    bool mayBeHtml = false;  // Only unrecognized documents should be scanned for alternate links.
};

class FeedParser {
public:
    // A malformed item blocks a new subscription. An existing subscription
    // can still refresh the usable items in a well-formed JSON document.
    enum class Mode { Validate, Refresh };
    // `feedUrl` is the base for relative links (pass the post-redirect URL). `charset` is the HTTP
    // Content-Type charset, used only when the document has no BOM and declares no encoding.
    static ParseResult parse(const QByteArray& data, const QUrl& feedUrl, const QByteArray& charset = {},
                             Mode mode = Mode::Validate);
    static QDateTime parseDate(const QString& text);
    static QString dedupeKey(const QString& guid, const QString& link,
                             const QString& title, const QDateTime& published);
};

}
