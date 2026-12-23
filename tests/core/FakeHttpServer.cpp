#include "FakeHttpServer.h"
#include <QPointer>
#include <QSslServer>
#include <QTcpSocket>
#include <QTimer>
#include <memory>

FakeHttpServer::FakeHttpServer(QObject* parent) : QObject(parent), m_server(std::make_unique<QTcpServer>()) { listen(); }

FakeHttpServer::FakeHttpServer(const QSslConfiguration& tls, QObject* parent) : QObject(parent), m_tls(true) {
    auto server = std::make_unique<QSslServer>();
    server->setSslConfiguration(tls);
    m_server = std::move(server);
    listen();
}

void FakeHttpServer::listen() {
    // For TLS this comes after the handshake, unlike newConnection.
    connect(m_server.get(), &QTcpServer::pendingConnectionAvailable, this, &FakeHttpServer::onNewConnection);
    if (!m_server->listen(QHostAddress::LocalHost, 0)) qFatal("FakeHttpServer: listen failed");
}

QString FakeHttpServer::baseUrl() const {
    return QStringLiteral("%1://127.0.0.1:%2").arg(m_tls ? "https" : "http").arg(m_server->serverPort());
}

void FakeHttpServer::route(const QString& path, Handler h) { m_routes[path] = std::move(h); }

void FakeHttpServer::routeStatic(const QString& path, int status, const QByteArray& body, const QHash<QString, QString>& headers) {
    route(path, [=](const Request&) { Response r; r.status = status; r.body = body; r.headers = headers; return r; });
}

static const char* reason(int status) {
    switch (status) {
    case 200: return "OK"; case 201: return "Created"; case 204: return "No Content"; case 301: return "Moved Permanently"; case 302: return "Found";
    case 207: return "Multi-Status"; case 304: return "Not Modified"; case 400: return "Bad Request"; case 401: return "Unauthorized";
    case 403: return "Forbidden"; case 404: return "Not Found"; case 500: return "Internal Server Error";
    default: return "Unknown";
    }
}

void FakeHttpServer::onNewConnection() {
    while (QTcpSocket* sock = m_server->nextPendingConnection()) {
        const auto buffer = std::make_shared<QByteArray>();
        connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        connect(sock, &QTcpSocket::readyRead, this, [this, sock, buffer] {
            buffer->append(sock->readAll());
            const int headerEnd = buffer->indexOf("\r\n\r\n");
            if (headerEnd < 0) return;
            const QList<QByteArray> lines = buffer->left(headerEnd).split('\n');
            Request req;
            const QList<QByteArray> start = lines[0].trimmed().split(' ');
            req.method = QString::fromLatin1(start.value(0));
            const QString target = QString::fromLatin1(start.value(1));
            const int qmark = target.indexOf('?');
            req.path = qmark < 0 ? target : target.left(qmark);
            req.query = qmark < 0 ? QString() : target.mid(qmark + 1);
            int contentLength = 0;
            for (int i = 1; i < lines.size(); ++i) {
                const int colon = lines[i].indexOf(':');
                if (colon < 0) continue;
                const QString key = QString::fromLatin1(lines[i].left(colon)).trimmed().toLower();
                const QString value = QString::fromLatin1(lines[i].mid(colon + 1)).trimmed();
                req.headers[key] = value;
                if (key == "content-length") contentLength = value.toInt();
            }
            const int bodyStart = headerEnd + 4;
            if (buffer->size() < bodyStart + contentLength) return;
            req.body = buffer->mid(bodyStart, contentLength);
            buffer->remove(0, bodyStart + contentLength);
            requests.append(req);

            Response res;
            if (m_routes.contains(req.path)) res = m_routes[req.path](req);
            else if (fallback) res = fallback(req);
            else { res.status = 404; res.body = "not found"; }

            if (res.drop) { sock->abort(); return; }
            QByteArray out = "HTTP/1.1 " + QByteArray::number(res.status) + ' ' + reason(res.status) + "\r\n";
            if (res.streamIntervalMs <= 0 && !res.noLength) out += "Content-Length: " + QByteArray::number(res.body.size()) + "\r\n";
            const bool stays = keepAlive && res.streamIntervalMs <= 0 && res.cutAfter < 0;
            if (!stays) out += "Connection: close\r\n";
            for (auto it = res.headers.cbegin(); it != res.headers.cend(); ++it)
                out += it.key().toLatin1() + ": " + it.value().toLatin1() + "\r\n";
            out += "\r\n";
            if (res.streamIntervalMs > 0) {
                sock->write(out);
                auto* timer = new QTimer(sock);
                connect(timer, &QTimer::timeout, sock, [sock, chunk = res.body] {
                    if (sock->state() == QAbstractSocket::ConnectedState) sock->write(chunk);
                });
                timer->start(res.streamIntervalMs);
                return;
            }
            auto send = [stays, delay = res.cutAfter < 0 ? 0 : res.cutDelayMs, alive = QPointer<QTcpSocket>(sock), data = out + (res.cutAfter < 0 ? res.body : res.body.left(res.cutAfter))] {
                if (!alive) return;
                alive->write(data);
                if (delay > 0) QTimer::singleShot(delay, alive, [alive] { alive->disconnectFromHost(); });
                else if (!stays) alive->disconnectFromHost();
            };
            if (holdResponses) held.append(send);
            else send();
        });
    }
}
