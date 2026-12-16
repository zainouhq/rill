#include "SingleInstance.h"
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QThread>
#include <sys/stat.h>

// QLocalServer reads a relative name as one inside the temp dir; resolve it against the cwd instead
// so the lock file, the stat check and the socket all name the same file.
static QString absolute(const QString& path) { return QFileInfo(path).absoluteFilePath(); }

SingleInstance::SingleInstance(const QString& socketPath, QObject* parent)
    : QObject(parent), m_path(absolute(socketPath)), m_lock(m_path + ".lock") {
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket* sock = m_server.nextPendingConnection()) {
            connect(sock, &QLocalSocket::readyRead, this, [this, sock] {
                if (sock->bytesAvailable() > MaxMessageSize && !sock->canReadLine()) {
                    sock->disconnectFromServer();
                    return;
                }
                while (sock->canReadLine()) {
                    QByteArray line = sock->readLine();
                    while (line.endsWith('\n') || line.endsWith('\r')) line.chop(1);
                    if (line.size() > MaxMessageSize) continue;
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

QString SingleInstance::socketForDatabase(const QString& path, const QString& defaultPath) {
    // Resolve parent symlinks even before the first launch creates the database.
    const auto resolved = [](const QString& name) {
        const QFileInfo file(name);
        if (file.exists()) return file.canonicalFilePath();
        const auto dir = file.absoluteDir().canonicalPath();
        return dir.isEmpty() ? file.absoluteFilePath() : QDir(dir).filePath(file.fileName());
    };
    const auto key = resolved(path);
    if (key == resolved(defaultPath)) return defaultSocketPath();
    const auto hash = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    return defaultSocketPath() + "-" + QString::fromLatin1(hash);
}

SingleInstance::Role SingleInstance::tryListen() {
    // Probe, remove and listen only under the lock: otherwise two simultaneous launches both find no
    // server, and the second unlinks the first one's socket and listens too.
    m_lock.setStaleLockTime(0);   // held for the whole session, so age says nothing; a dead holder's PID does
    if (!m_lock.tryLock()) {
        if (m_lock.error() == QLockFile::LockFailedError) return Forward;
        m_error = QStringLiteral("cannot create the lock file %1").arg(m_lock.fileName());
        return Error;
    }
    QLocalSocket probe;
    probe.connectToServer(m_path);
    if (probe.waitForConnected(300)) { m_lock.unlock(); return Forward; }   // a primary from a build without the lock
    struct stat st;
    if (::lstat(QFile::encodeName(m_path).constData(), &st) == 0) {
        if (!S_ISSOCK(st.st_mode)) { m_error = QStringLiteral("%1 exists and is not a socket").arg(m_path); return Error; }
        QLocalServer::removeServer(m_path);   // left behind by a crashed instance
    }
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    if (m_server.listen(m_path)) return Primary;
    m_error = QStringLiteral("cannot listen on %1: %2").arg(m_path, m_server.errorString());
    return Error;
}

bool SingleInstance::sendToPrimary(const QString& socketPath, const QByteArray& message, int timeoutMs) {
    const QByteArray line = message.endsWith('\n') ? message : message + '\n';
    if (line.size() > MaxMessageSize + 1) return false;   // the primary drops longer lines
    const QString path = absolute(socketPath);
    // The primary may hold the lock but not listen yet: keep retrying the connect until the deadline.
    const QDeadlineTimer deadline(timeoutMs);
    QLocalSocket sock;
    sock.connectToServer(path);
    while (!sock.waitForConnected(int(deadline.remainingTime()))) {
        if (deadline.hasExpired()) return false;
        QThread::msleep(25);
        sock.connectToServer(path);
    }
    const bool ok = sock.write(line) == line.size() && sock.waitForBytesWritten(timeoutMs);
    sock.disconnectFromServer();
    if (sock.state() != QLocalSocket::UnconnectedState) sock.waitForDisconnected(timeoutMs);
    return ok;
}
