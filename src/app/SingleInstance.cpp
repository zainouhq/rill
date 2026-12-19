#include "SingleInstance.h"
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QThread>
#include <cerrno>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

// QLocalServer reads a relative name as one inside the temp dir; resolve it against the cwd instead
// so the lock file, the stat check and the socket all name the same file.
static QString absolute(const QString& path) { return QFileInfo(path).absoluteFilePath(); }

// QLocalServer and QLocalSocket refuse a path longer than sun_path less two bytes: 106 on Linux, 102 on
// macOS. With UserAccessOption the server first binds <parent>/XXXXXX/s and renames it into place, so
// the parent must leave room for those 9 bytes too. Past either limit a deep XDG_RUNTIME_DIR or --socket
// path would leave every later launch unable to reach the first.
static constexpr qsizetype kMaxSocketPath = qsizetype(sizeof(sockaddr_un::sun_path)) - 2;
static QString& aliasRoot() { static QString root = QStringLiteral("/tmp"); return root; }

void SingleInstance::setAliasRootForTesting(const QString& root) { aliasRoot() = root; }

// The socket both sides use for `path`: its resolved spelling when Qt can bind that, otherwise a short alias
// named after its hash in /tmp/rill-<uid>, a directory only this user owns, as tmux does. The root is
// fixed rather than taken from TMPDIR so that launches from different environments agree on it. An empty
// result means the alias directory is unsafe or unusable, and `error` says why.
static QString socketAddress(const QString& path, QString* error) {
    // Decide on the resolved spelling: spellings through a symlink open the same lock file, so they
    // must reach the same socket even when only one of them is too long.
    const QFileInfo file(path);
    const QString parent = file.dir().canonicalPath();
    const QString resolved = parent.isEmpty() ? path : QDir(parent).filePath(file.fileName());
    if (QFile::encodeName(resolved).size() <= kMaxSocketPath
        && QFile::encodeName(QFileInfo(resolved).path()).size() + 9 <= kMaxSocketPath)
        return resolved;
    const auto hash = QCryptographicHash::hash(resolved.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    const QString dir = aliasRoot() + QStringLiteral("/rill-%1").arg(::getuid());
    const QByteArray encoded = QFile::encodeName(dir);
    if (::mkdir(encoded.constData(), 0700) != 0 && errno != EEXIST) {
        *error = QStringLiteral("cannot create %1: %2").arg(dir, qt_error_string(errno));
        return {};
    }
    // Another user may have created it first: refuse anything but a private directory of our own.
    struct stat st;
    if (::lstat(encoded.constData(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid()
        || (st.st_mode & 077) != 0) {
        *error = QStringLiteral("%1 is not a private directory of this user").arg(dir);
        return {};
    }
    return dir + '/' + QString::fromLatin1(hash) + ".sock";
}

SingleInstance::SingleInstance(const QString& socketPath, QObject* parent)
    : QObject(parent), m_path(absolute(socketPath)), m_lock(m_path + ".lock") {
    m_address = socketAddress(m_path, &m_error);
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
    if (m_address.isEmpty()) return Error;   // keeps the lock: later launches still stay off the library
    QLocalSocket probe;
    probe.connectToServer(m_address);
    if (probe.waitForConnected(300)) { m_lock.unlock(); return Forward; }   // a primary from a build without the lock
    struct stat st;
    if (::lstat(QFile::encodeName(m_address).constData(), &st) == 0) {
        if (!S_ISSOCK(st.st_mode)) { m_error = QStringLiteral("%1 exists and is not a socket").arg(m_address); return Error; }
        QLocalServer::removeServer(m_address);   // left behind by a crashed instance
    }
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    if (m_server.listen(m_address)) return Primary;
    m_error = QStringLiteral("cannot listen on %1: %2").arg(m_address, m_server.errorString());
    return Error;
}

bool SingleInstance::sendToPrimary(const QString& socketPath, const QByteArray& message, int timeoutMs) {
    const QByteArray line = message.endsWith('\n') ? message : message + '\n';
    if (line.size() > MaxMessageSize + 1) return false;   // the primary drops longer lines
    QString error;
    const QString path = socketAddress(absolute(socketPath), &error);
    if (path.isEmpty()) return false;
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
