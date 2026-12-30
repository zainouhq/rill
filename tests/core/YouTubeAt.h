#pragma once
#include <QNetworkAccessManager>
#include "FakeHttpServer.h"

// Answers for every youtube.com address from a local server.
class YouTubeAt : public QNetworkAccessManager {
public:
    explicit YouTubeAt(const FakeHttpServer& server) : m_server(server.baseUrl()) {}
    QStringList asked;

protected:
    QNetworkReply* createRequest(Operation op, const QNetworkRequest& request, QIODevice* data) override {
        QNetworkRequest local(request);
        QUrl url = request.url();
        asked << url.toString();
        if (url.host().endsWith("youtube.com")) {
            url.setScheme(m_server.scheme()); url.setHost(m_server.host()); url.setPort(m_server.port());
            local.setUrl(url);
        }
        return QNetworkAccessManager::createRequest(op, local, data);
    }

private:
    QUrl m_server;
};
