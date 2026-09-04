#include "SingleInstance.h"
#include <QDir>
#include <QFileInfo>
#include <QLocalSocket>
#include <QStandardPaths>
#include <unistd.h>

SingleInstance::SingleInstance(const QString& socketPath, QObject* parent) : QObject(parent), m_path(socketPath) {
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket* sock = m_server.nextPendingConnection()) {
            connect(sock, &QLocalSocket::readyRead, this, [this, sock] {
                if (sock->bytesAvailable() > 4096 && !sock->canReadLine()) {
                    sock->disconnectFromServer();
                    return;
                }
                while (sock->canReadLine()) {
                    QByteArray line = sock->readLine();
                    if (line.size() > 4096) continue;
                    while (line.endsWith('\n') || line.endsWith('\r')) line.chop(1);
                    emit messageReceived(line);
                }
            });
            connect(sock, &QLocalSocket::disconnected, sock, &QObject::deleteLater);
        }
    });
}

QString SingleInstance::defaultSocketPath() {
    const QByteArray xdgRuntimeDir = qgetenv("XDG_RUNTIME_DIR");
    if (!xdgRuntimeDir.isEmpty()) {
        return QString::fromLocal8Bit(xdgRuntimeDir) + "/rill.sock";
    }
    const QString localData = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir().mkpath(localData);
    return localData + "/rill.sock";
}

bool SingleInstance::tryListen() {
    QLocalSocket probe;
    probe.connectToServer(m_path);
    if (probe.waitForConnected(300)) { probe.disconnectFromServer(); return false; }
    QLocalServer::removeServer(m_path);          // stale socket file from a crashed instance
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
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
