#include "SingleInstance.h"
#include <QLocalSocket>
#include <QStandardPaths>
#include <unistd.h>

SingleInstance::SingleInstance(const QString& socketPath, QObject* parent) : QObject(parent), m_path(socketPath) {
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket* sock = m_server.nextPendingConnection()) {
            connect(sock, &QLocalSocket::readyRead, this, [this, sock] {
                while (sock->canReadLine()) {
                    QByteArray line = sock->readLine();
                    while (line.endsWith('\n') || line.endsWith('\r')) line.chop(1);
                    emit messageReceived(line);
                }
            });
            connect(sock, &QLocalSocket::disconnected, sock, &QObject::deleteLater);
        }
    });
}

QString SingleInstance::defaultSocketPath() {
    const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (!runtime.isEmpty()) return runtime + "/rill.sock";
    return QStringLiteral("/tmp/rill-%1.sock").arg(getuid());
}

bool SingleInstance::tryListen() {
    QLocalSocket probe;
    probe.connectToServer(m_path);
    if (probe.waitForConnected(300)) { probe.disconnectFromServer(); return false; }
    QLocalServer::removeServer(m_path);          // stale socket file from a crashed instance
    return m_server.listen(m_path);
}

bool SingleInstance::sendToPrimary(const QString& socketPath, const QByteArray& message, int timeoutMs) {
    QLocalSocket sock;
    sock.connectToServer(socketPath);
    if (!sock.waitForConnected(timeoutMs)) return false;
    sock.write(message.endsWith('\n') ? message : message + '\n');
    const bool ok = sock.waitForBytesWritten(timeoutMs);
    sock.disconnectFromServer();
    if (sock.state() != QLocalSocket::UnconnectedState) sock.waitForDisconnected(timeoutMs);
    return ok;
}
