#pragma once
#include "Source.h"
#include <QNetworkAccessManager>

namespace rill::FeedRequest {

// Both discovery and refresh use the same size, time and redirect limits.
inline constexpr qint64 maxBytes = 20 * 1024 * 1024;
QNetworkReply* get(QNetworkAccessManager* nam, const FeedRecord& feed, int timeoutMs, qint64 limit = maxBytes);
// For discovery, retain a successful response that did not parse as a feed.
FeedFetchResult read(QNetworkReply* reply, std::optional<QByteArray>* nonFeed = nullptr);

}
