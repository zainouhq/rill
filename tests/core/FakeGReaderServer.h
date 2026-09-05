#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include "FakeHttpServer.h"

// Minimal FreshRSS "Google Reader API" emulation for tests.
class FakeGReaderServer : public QObject {
    Q_OBJECT
public:
    struct Item { QString longId, title, url, author, content, feedStreamId; qint64 published = 0; bool read = false; bool starred = false; QStringList labels; };
    struct Subscription { QString id, title, url, htmlUrl; QList<QPair<QString, QString>> categories; };

    explicit FakeGReaderServer(QObject* parent = nullptr);
    QString baseUrl() const { return m_http.baseUrl(); }   // pass this as the account endpoint

    QString email = "me@example.com", password = "secret", validToken = "AUTHTOKEN", writeToken = "WRITETOKEN";
    bool rejectWriteTokenOnce = false;                       // first edit with the current write token → 401, forcing a refresh
    QList<Subscription> subscriptions;
    QList<Item> items;
    QList<QString> editCalls;                                // "add:<tag>|<ids>" / "remove:<tag>|<ids>"
    QList<QString> markAllCalls;                             // "<stream>|<ts>"
    int loginCalls = 0, tokenCalls = 0;
    // When overridePath matches the next authorized request's path, respond with overrideStatus/overrideBody
    // instead of the normal handling, then clear overridePath so later requests behave normally again.
    QString overridePath;
    int overrideStatus = 200;
    QByteArray overrideBody;
    QList<FakeHttpServer::Request>& requests() { return m_http.requests; }

private:
    FakeHttpServer::Response handle(const FakeHttpServer::Request& req);
    bool authorized(const FakeHttpServer::Request& req) const;
    FakeHttpServer m_http;
};
