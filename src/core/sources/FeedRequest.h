#pragma once
#include "Source.h"
#include <QNetworkAccessManager>

namespace rill::FeedRequest {

// Discovery follows redirects automatically. LocalSource supplies the cached
// record and follows each hop within one deadline to scope conditional headers.
inline constexpr qint64 maxBytes = 20 * 1024 * 1024;
QNetworkReply* get(QNetworkAccessManager* nam, const QUrl& url, int timeoutMs,
                   qint64 limit = maxBytes, const FeedRecord* cached = nullptr);
// Discovery requests strict validation and the decoded page for HTML fallback.
FeedFetchResult read(QNetworkReply* reply, const QUrl& selectedUrl, std::optional<QString>* nonFeed = nullptr);

}
