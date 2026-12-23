#pragma once
#include <QHash>
#include <QObject>
#include <QSslConfiguration>
#include <QTcpServer>
#include <functional>
#include <memory>

class FakeHttpServer : public QObject {
    Q_OBJECT
public:
    struct Request { QString method, path, query; QHash<QString, QString> headers; QByteArray body; };
    // streamIntervalMs > 0 sends no Content-Length and then repeats `body` every interval until the
    // client hangs up: an endless stream, like internet radio behind a feed URL.
    struct Response { int status = 200; QByteArray body; QHash<QString, QString> headers; int streamIntervalMs = 0;
                      // The connection closes after this many bytes of the body, which the headers
                      // announce in full; before any answer at all when drop is set.
                      int cutAfter = -1; bool drop = false;
                      int cutDelayMs = 0;         // with cutAfter: stays open this long after the last byte
                      bool noLength = false; };   // no Content-Length but one in `headers`
    using Handler = std::function<Response(const Request&)>;

    explicit FakeHttpServer(QObject* parent = nullptr);
    explicit FakeHttpServer(const QSslConfiguration& tls, QObject* parent = nullptr);
    QString baseUrl() const;
    void route(const QString& path, Handler h);
    void routeStatic(const QString& path, int status, const QByteArray& body, const QHash<QString, QString>& headers = {});

    // One connection takes many requests, one after the other. A test that makes thousands of requests
    // needs it: a firewall that tracks connections remembers each for minutes and can run full.
    bool keepAlive = false;
    QList<Request> requests;
    // Answers paths without an exact route, e.g. ones that carry an ID.
    Handler fallback;
    // While set, finished answers wait in `held` until the test calls them, in any order.
    // Calling one after the client hung up does nothing. Streams are never held.
    bool holdResponses = false;
    QList<std::function<void()>> held;

private:
    void onNewConnection();
    void listen();
    std::unique_ptr<QTcpServer> m_server;
    bool m_tls = false;
    QHash<QString, Handler> m_routes;
};
