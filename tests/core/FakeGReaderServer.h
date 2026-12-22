#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <functional>
#include "FakeHttpServer.h"

// Minimal FreshRSS "Google Reader API" emulation for tests.
class FakeGReaderServer : public QObject {
    Q_OBJECT
public:
    // FreshRSS's entry id is the crawl time in microseconds: `ot` filters on it and streams are ordered by it, newest
    // first. `crawled` stands in for it (seconds; 0 means "same as published") since test ids are small counters.
    struct Item { QString longId, title, url, author, content, feedStreamId; qint64 published = 0, crawled = 0; bool read = false; bool starred = false; QStringList labels; };
    struct Subscription { QString id, title, url, htmlUrl; QList<QPair<QString, QString>> categories; };

    explicit FakeGReaderServer(QObject* parent = nullptr);
    QString baseUrl() const { return m_http.baseUrl(); }   // pass this as the account endpoint

    QString email = "me@example.com", password = "secret", validToken = "AUTHTOKEN", writeToken = "WRITETOKEN";
    QByteArray editReply = "OK";  // returned after applying an edit
    bool rejectWriteTokenOnce = false;                       // first edit with the current write token → 401, forcing a refresh
    QList<Subscription> subscriptions;
    QList<Item> items;
    QList<QString> editCalls;                                // "add:<tag>|<ids>" / "remove:<tag>|<ids>"
    QList<QString> markAllCalls;                             // "<stream>|<ts>"
    int subscriptionWrites = 0, editStatus = 200;
    QString subscribeStoresUrl;                              // e.g. a permanent redirect target FreshRSS keeps
    QHash<QString, QString> redirects;                       // requested address -> the permanent target FreshRSS keeps
    QSet<QString> rejectSubscribe;                           // feed URLs FreshRSS cannot fetch: subscribing answers 400
    QStringList loseSubscribe;           // feed addresses a proxy answers for, without FreshRSS seeing the request
    std::function<void(const QString& url)> beforeSubscribe;  // runs before a subscribe request is handled
    int listStatus = 200;                                    // answer for subscription/list
    std::function<void()> onSubscriptionEdit;                // runs after an edit is applied, before the reply
    QPair<QString, QString> defaultCategory{"user/-/label/Uncategorized", "Uncategorized"};
    Qt::CaseSensitivity labelCase = Qt::CaseInsensitive;      // MySQL; SQLite and PostgreSQL compare names exactly
    int loginCalls = 0, tokenCalls = 0;
    // When overridePath matches an authorized request's path (after letting overrideSkip such requests through),
    // respond with overrideStatus/Body/Headers instead of the normal handling, then reset every override field so later
    // requests behave normally again.
    QString overridePath;
    int overrideStatus = 200, overrideSkip = 0;
    QByteArray overrideBody;
    QHash<QString, QString> overrideHeaders;
    QList<FakeHttpServer::Request>& requests() { return m_http.requests; }

private:
    FakeHttpServer::Response handle(const FakeHttpServer::Request& req);
    bool authorized(const FakeHttpServer::Request& req) const;
    FakeHttpServer m_http;
};
