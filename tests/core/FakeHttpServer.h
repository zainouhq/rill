#pragma once
#include <QHash>
#include <QObject>
#include <QTcpServer>
#include <functional>

class FakeHttpServer : public QObject {
    Q_OBJECT
public:
    struct Request { QString method, path, query; QHash<QString, QString> headers; QByteArray body; };
    // streamIntervalMs > 0 sends no Content-Length and then repeats `body` every interval until the
    // client hangs up: an endless stream, like internet radio behind a feed URL.
    struct Response { int status = 200; QByteArray body; QHash<QString, QString> headers; int streamIntervalMs = 0; };
    using Handler = std::function<Response(const Request&)>;

    explicit FakeHttpServer(QObject* parent = nullptr);
    QString baseUrl() const;
    void route(const QString& path, Handler h);
    void routeStatic(const QString& path, int status, const QByteArray& body, const QHash<QString, QString>& headers = {});

    QList<Request> requests;
    // Answers paths without an exact route, e.g. ones that carry an ID.
    Handler fallback;
    // While set, finished answers wait in `held` until the test calls them, in any order.
    // Calling one after the client hung up does nothing. Streams are never held.
    bool holdResponses = false;
    QList<std::function<void()>> held;

private:
    void onNewConnection();
    QTcpServer m_server;
    QHash<QString, Handler> m_routes;
};
