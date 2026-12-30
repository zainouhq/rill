#pragma once
#include "Source.h"
#include <QDeadlineTimer>
#include <QNetworkAccessManager>

namespace rill::FeedRequest {

// Follows no redirect: each address decides on its own cookies and conditional headers, so the
// caller asks redirect() and requests the next one. LocalSource supplies the cached record.
inline constexpr qint64 maxBytes = 20 * 1024 * 1024;
QNetworkReply* get(QNetworkAccessManager* nam, const QUrl& url, int timeoutMs,
                   qint64 limit = maxBytes, const FeedRecord* cached = nullptr);
// Where a finished answer leads on to, if it does, or why it must not be followed.
struct Redirect { QUrl target; QString error; };
std::optional<Redirect> redirect(const QNetworkReply* reply, int hops, const QDeadlineTimer& deadline);
// Discovery requests strict validation and the decoded page for HTML fallback.
FeedFetchResult read(QNetworkReply* reply, std::optional<QString>* nonFeed = nullptr);

}
