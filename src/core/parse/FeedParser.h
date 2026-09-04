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
    static ParseResult parse(const QByteArray& data, const QUrl& feedUrl);
    static QDateTime parseDate(const QString& text);
    static QString dedupeKey(const QString& guid, const QString& link,
                             const QString& title, const QDateTime& published);
};

}
