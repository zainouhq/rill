#pragma once
#include "Source.h"
#include <QNetworkAccessManager>

namespace rill::FeedRequest {

// Conditional requests stop at the first redirect so LocalSource can drop the
// validators. Callers supply the deadline (15 s discovery, 30 s refresh).
inline constexpr qint64 maxBytes = 20 * 1024 * 1024;
QNetworkReply* get(QNetworkAccessManager* nam, const FeedRecord& feed, int timeoutMs, qint64 limit = maxBytes);
// For discovery, retain a successful response that did not parse as a feed.
FeedFetchResult read(QNetworkReply* reply, const QUrl& selectedUrl, std::optional<QString>* nonFeed = nullptr);

}
