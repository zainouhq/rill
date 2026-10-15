#pragma once
#include <QByteArray>
#include <QUrl>
#include "Types.h"

namespace rill {

struct ParseResult {
    bool ok = false;
    ParsedFeed feed;
    QString error;
};

class FeedParser {
public:
    // `feedUrl` is the base for relative links (pass the post-redirect URL). `charset` is the HTTP
    // Content-Type charset, used only when the document has no BOM and declares no encoding.
    static ParseResult parse(const QByteArray& data, const QUrl& feedUrl, const QByteArray& charset = {});
    static QDateTime parseDate(const QString& text);
    static QString dedupeKey(const QString& guid, const QString& link,
                             const QString& title, const QDateTime& published);
};

}
