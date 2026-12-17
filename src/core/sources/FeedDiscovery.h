#pragma once
#include "Source.h"
#include <QPointer>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;

namespace rill {

struct FeedCandidate {
    QUrl url;
    QString title;
    // A direct feed has already been fetched. An HTML link is only a suggestion.
    std::optional<FeedFetchResult> validated;
};

class FeedDiscovery : public QObject {
public:
    explicit FeedDiscovery(QNetworkAccessManager* nam, QObject* parent = nullptr);
    ~FeedDiscovery() override;
    void setRequestTimeout(int ms) { m_timeoutMs = ms; }
    void discover(const QUrl& url, Callback<QList<FeedCandidate>> done);
    void cancel();

private:
    QNetworkAccessManager* m_nam;
    QPointer<QNetworkReply> m_reply;
    int m_timeoutMs = 15000;
};

}
