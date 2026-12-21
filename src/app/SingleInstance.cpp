#include "SingleInstance.h"
#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QThread>
#include <QUuid>
#include <limits>

// Milliseconds on the system-wide monotonic clock, which wall-clock changes do not move.
static qint64 steadyMs() { return QDeadlineTimer::current().deadlineNSecs() / 1000000; }

InstanceRequest::InstanceRequest(QLocalSocket* socket, QJsonObject body)
    : QObject(socket), m_socket(socket), m_body(std::move(body)) {
    connect(socket, &QLocalSocket::disconnected, this, [this] {
        if (m_finished) return;
        m_finished = true;
        emit abandoned();
    });
}

void InstanceRequest::finish(const QJsonObject& response) {
    if (!isOpen()) return;
    m_finished = true;
    QJsonObject done = response;
    done["version"] = SingleInstance::ProtocolVersion;
    done["id"] = m_body.value("id");
    done["done"] = true;
    m_socket->write(QJsonDocument(done).toJson(QJsonDocument::Compact) + '\n');
    m_socket->flush();
}

SingleInstance::~SingleInstance() { release(); }

void SingleInstance::initializeServer(QLocalServer& server) {
    connect(&server, &QLocalServer::newConnection, this, [this, &server] {
        while (QLocalSocket* sock = server.nextPendingConnection()) {
            connect(sock, &QLocalSocket::readyRead, this, [this, sock] { readLines(sock); });
            connect(sock, &QLocalSocket::disconnected, sock, &QObject::deleteLater);
        }
    });
}

void SingleInstance::readLines(QLocalSocket* sock) {
    // A launch may write its line and hang up at once: read what arrived even from a closed connection.
    for (;;) {
        if (!sock->canReadLine()) {
            if (sock->state() != QLocalSocket::ConnectedState || !sock->bytesAvailable()) return;
            // Refuse an endless line before buffering it. A request may be longer than a launch message.
            const qsizetype limit = sock->peek(1) == "{" ? MaxRequestSize : MaxMessageSize;
            if (sock->bytesAvailable() > limit) sock->disconnectFromServer();
            return;
        }
        QByteArray line = sock->readLine();
        while (line.endsWith('\n') || line.endsWith('\r')) line.chop(1);
        if (line.startsWith('{')) {
            if (line.size() <= MaxRequestSize) handleRequest(sock, line);
            continue;
        }
        if (line.size() > MaxMessageSize) continue;
        // Answer first: handling an import can take a while, and the launcher only waits briefly.
        sock->write(m_legacy ? "ok\n" : "busy\n");
        sock->flush();
        if (m_legacy) emit messageReceived(line);
    }
}

void SingleInstance::handleRequest(QLocalSocket* sock, const QByteArray& line) {
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(line, &parse);
    const QJsonObject body = document.object();
    const QJsonValue id = body.value("id");
    const auto reply = [sock, id](QJsonObject answer) {
        answer["version"] = ProtocolVersion;
        answer["id"] = id;
        sock->write(QJsonDocument(answer).toJson(QJsonDocument::Compact) + '\n');
        sock->flush();
    };
    if (parse.error != QJsonParseError::NoError || !document.isObject() || !id.isString()) {
        reply({{"done", true}, {"exit", 2}, {"error", "Malformed request."}});
        return;
    }
    if (body.value("version") != QJsonValue(ProtocolVersion)) {
        reply({{"done", true}, {"exit", 1}, {"error", "The running Rill does not support this request version."}});
        return;
    }
    // A primary whose event loop stalled may read a request its client has given up on. Starting it then
    // would apply a change the client already reported as failed. Keep a margin for the acknowledgement's trip.
    const auto ackBy = body.value("ackBy").toInteger(std::numeric_limits<qint64>::max());
    if (sock->state() != QLocalSocket::ConnectedState || steadyMs() > ackBy) {
        reply({{"done", true}, {"exit", 1}, {"late", true}, {"error", "The request arrived too late and was not applied."}});
        return;
    }
    reply({{"ack", true}});
    emit requestReceived(new InstanceRequest(sock, body));
}

// Connect, retrying while the primary holds the lock but does not listen yet.
bool SingleInstance::connectBefore(QLocalSocket& sock, const QString& path, const QDeadlineTimer& deadline) {
    sock.connectToServer(path);
    while (!sock.waitForConnected(int(deadline.remainingTime()))) {
        if (deadline.hasExpired()) return false;
        QThread::msleep(25);
        sock.connectToServer(path);
    }
    if (peerIsThisUser(sock)) return true;
    sock.abort();
    return false;
}

bool SingleInstance::sendToPrimary(const QString& socketPath, const QByteArray& message, int timeoutMs) {
    const QByteArray line = message.endsWith('\n') ? message : message + '\n';
    if (line.size() > MaxMessageSize + 1) return false;   // the primary drops longer lines
    QString error;
    const QString path = socketAddress(socketPath, &error);
    if (path.isEmpty()) return false;
    // The primary may hold the lock but not listen yet: keep retrying the connect until the deadline.
    const QDeadlineTimer deadline(timeoutMs);
    QLocalSocket sock;
    if (!connectBefore(sock, path, deadline)) return false;
    const bool ok = sock.write(line) == line.size() && sock.waitForBytesWritten(timeoutMs);
    sock.disconnectFromServer();
    if (sock.state() != QLocalSocket::UnconnectedState) sock.waitForDisconnected(timeoutMs);
    return ok;
}

SingleInstance::Delivery SingleInstance::forward(const QString& socketPath, const QByteArray& message, int timeoutMs) {
    const QByteArray line = message.endsWith('\n') ? message : message + '\n';
    if (line.size() > MaxMessageSize + 1) return Delivery::Failed;
    QString error;
    const QString path = socketAddress(socketPath, &error);
    const QDeadlineTimer deadline(timeoutMs);
    QLocalSocket sock;
    if (path.isEmpty() || !connectBefore(sock, path, deadline)) return Delivery::Failed;
    if (sock.write(line) != line.size() || !sock.waitForBytesWritten(int(deadline.remainingTime()))) return Delivery::Failed;
    while (!sock.canReadLine()) {
        if (sock.state() != QLocalSocket::ConnectedState) return Delivery::Busy;   // a primary on its way out
        if (deadline.hasExpired()) return Delivery::Delivered;                 // an older primary never answers
        sock.waitForReadyRead(int(deadline.remainingTime()));
    }
    return sock.readLine().trimmed() == "busy" ? Delivery::Busy : Delivery::Delivered;
}

SingleInstance::Response SingleInstance::request(const QString& socketPath, QJsonObject body, int timeoutMs, int ackTimeoutMs,
                                                 int connectTimeoutMs) {
    Response out;
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QDeadlineTimer deadline(timeoutMs);
    const QDeadlineTimer ackDeadline(std::min(ackTimeoutMs, timeoutMs));
    body["version"] = ProtocolVersion;
    body["id"] = id;
    // The latest time the primary may still start the request, on the steady clock both share on one machine.
    // The margin leaves the acknowledgement time to arrive: up to 250 ms, less for a short wait.
    const qint64 margin = std::min<qint64>(250, std::min(ackTimeoutMs, timeoutMs) / 8);
    body["ackBy"] = ackDeadline.deadlineNSecs() / 1000000 - margin;
    const QByteArray line = QJsonDocument(body).toJson(QJsonDocument::Compact) + '\n';
    QString error;
    const QString path = socketAddress(socketPath, &error);
    QLocalSocket sock;
    const QDeadlineTimer connectDeadline(std::min(connectTimeoutMs, timeoutMs));
    if (line.size() > MaxRequestSize + 1 || path.isEmpty() || !connectBefore(sock, path, connectDeadline)) return out;
    if (sock.write(line) != line.size() || !sock.waitForBytesWritten(int(ackDeadline.remainingTime()))) {
        out.status = Response::Closed;
        return out;
    }
    bool acked = false;
    for (;;) {
        while (sock.canReadLine()) {
            const auto answer = QJsonDocument::fromJson(sock.readLine()).object();
            if (answer.value("id").toString() != id) continue;
            if (answer.value("done").toBool()) {
                out.status = Response::Done;
                out.body = answer;
                return out;
            }
            acked = acked || answer.value("ack").toBool();
        }
        if (sock.state() != QLocalSocket::ConnectedState) {
            out.status = acked ? Response::Lost : Response::Closed;
            return out;
        }
        const QDeadlineTimer& limit = acked ? deadline : ackDeadline;
        // A client that was itself paused may find the answer waiting: read it before giving up.
        if (limit.hasExpired() && sock.waitForReadyRead(0)) continue;
        if (limit.hasExpired()) {
            out.status = acked ? Response::TimedOut : Response::NoAck;   // unacknowledged: never started
            return out;
        }
        sock.waitForReadyRead(int(limit.remainingTime()));
    }
}
