#include "SingleInstance.h"
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QSaveFile>
#include <QStandardPaths>
#include <QSysInfo>
#include <QThread>
#include <QUuid>
#include <cerrno>
#include <fcntl.h>
#include <limits>
#include <sys/socket.h>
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
// Milliseconds on the system-wide monotonic clock, which wall-clock changes do not move.
static qint64 steadyMs() { return QDeadlineTimer::current().deadlineNSecs() / 1000000; }
static constexpr qsizetype kMaxSocketPath = qsizetype(sizeof(sockaddr_un::sun_path)) - 2;
static QString& aliasRoot() { static QString root = QStringLiteral("/tmp"); return root; }

void SingleInstance::setAliasRootForTesting(const QString& root) { aliasRoot() = root; }

// The socket both sides use for `path`: its resolved spelling when Qt can bind that, otherwise a short alias
// named after its hash in /tmp/rill-<uid>, a directory only this user owns, as tmux does. The root is
// fixed rather than taken from TMPDIR so that launches from different environments agree on it. An empty
// result means the alias directory is unsafe or unusable, and `error` says why.
// /tmp/rill-<uid>, created mode 0700. Its root is fixed rather than taken from TMPDIR or XDG_RUNTIME_DIR so
// that processes started from different environments agree on it. Empty, with error set, if it is unusable.
static QString privateDirectory(QString* error) {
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
    return dir;
}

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
    const QString dir = privateDirectory(error);
    return dir.isEmpty() ? QString() : dir + '/' + QString::fromLatin1(hash) + ".sock";
}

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

SingleInstance::SingleInstance(const QString& socketPath, QObject* parent)
    : QObject(parent), m_path(absolute(socketPath)), m_lock(m_path + ".lock") {
    m_address = socketAddress(m_path, &m_error);
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket* sock = m_server.nextPendingConnection()) {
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

SingleInstance::~SingleInstance() { release(); }

void SingleInstance::release() {
    m_server.close();
    // Remove the socket record while the library lock still keeps others from writing a new one. Free the
    // library before the socket: a process on another socket can take it at once, and one on this socket
    // finds it free as soon as it gets the socket.
    if (const auto record = std::exchange(m_ownerFile, {}); !record.isEmpty()) QFile::remove(record);
    m_library.reset();
    m_lock.unlock();
}

// One spelling per library file, whatever path or symlink names it, even before the first launch creates
// it. The socket and the library's lock both derive from it.
static QString libraryKey(const QString& path) {
    const QFileInfo file(path);
    if (file.exists()) return file.canonicalFilePath();
    const auto dir = file.absoluteDir().canonicalPath();
    return dir.isEmpty() ? file.absoluteFilePath() : QDir(dir).filePath(file.fileName());
}

// Qt writes the holder's machine ID on the lock's fourth line; hostnames can change while it runs.
static bool fromAnotherMachine(const QString& path, const QLockFile& lock) {
    // Like the socket record: never through a link, and never block on something that is not a file.
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    QFile file;
    struct stat st;
    if (fd >= 0 && file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle) && ::fstat(fd, &st) == 0
        && S_ISREG(st.st_mode)) {
        const auto lines = file.read(4096).split('\n');
        const QByteArray machine = lines.value(3).trimmed(), ours = QSysInfo::machineUniqueId();
        if (!machine.isEmpty() && !ours.isEmpty()) return machine != ours;
    } else if (fd >= 0 && !file.isOpen()) {
        ::close(fd);
    }
    qint64 pid = 0;
    QString hostname, application;
    return lock.getLockInfo(&pid, &hostname, &application) && !hostname.isEmpty() && hostname != QSysInfo::machineHostName();
}

QString SingleInstance::libraryIdentity(const QString& databasePath) { return libraryKey(databasePath); }

QString SingleInstance::libraryFiles(const QString& databasePath) {
    // Every process must find the same files whatever its environment (XDG_RUNTIME_DIR differs between a
    // desktop session, cron and su), and no other user may plant them. Beside the library when only this
    // user can write its directory; otherwise in the private /tmp/rill-<uid>.
    const QString key = libraryKey(databasePath);
    struct stat st;
    if (::stat(QFile::encodeName(QFileInfo(key).absolutePath()).constData(), &st) == 0 && S_ISDIR(st.st_mode)
        && st.st_uid == ::getuid() && (st.st_mode & 022) == 0)
        return key + ".rill";
    QString error;
    const QString dir = privateDirectory(&error);
    if (dir.isEmpty()) return {};
    const auto hash = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    return dir + "/library-" + QString::fromLatin1(hash);
}

// Record where this process listens, beside the library's lock it holds.
bool SingleInstance::claimRecord(const QString& recordPath) {
    QSaveFile record(recordPath);
    if (record.open(QIODevice::WriteOnly) && record.write(QFile::encodeName(m_path)) >= 0 && record.commit()) {
        m_ownerFile = recordPath;
        QFile::setPermissions(recordPath, QFile::ReadOwner | QFile::WriteOwner);   // the directory is private anyway
    }
    return true;
}

bool SingleInstance::claimLibrary(const QString& databasePath, QString* owner) {
    owner->clear();
    const QString base = libraryFiles(databasePath);
    if (base.isEmpty()) return true;   // nowhere private to keep the lock: unguarded, as before
    auto lock = std::make_unique<QLockFile>(base + ".lock");
    lock->setStaleLockTime(0);   // held for the whole session: only a dead holder's lock is stale
    const QString recordPath = base + ".socket";
    if (lock->tryLock()) {
        m_library = std::move(lock);
        return claimRecord(recordPath);
    }
    if (lock->error() != QLockFile::LockFailedError) return true;   // no lock file possible: unguarded, as before
    // A runtime directory in a synced or network home can carry a lock from another machine. It never goes
    // stale here and its socket is not reachable from here. Take it over, so this machine still has one
    // writer, rather than ignore it and let two local processes write.
    if (fromAnotherMachine(base + ".lock", *lock) && lock->removeStaleLockFile() && lock->tryLock()) {
        m_library = std::move(lock);
        return claimRecord(recordPath);
    }
    // Another process writes this library through another socket. Leave ours to whoever reaches it next.
    m_server.close();
    m_lock.unlock();
    // Trust the record only if it is this user's own plain file: not a link, a second name or a FIFO that
    // would block. It must name a socket path.
    const int fd = ::open(QFile::encodeName(recordPath).constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    QFile record;
    struct stat st;
    if (fd >= 0 && record.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle) && ::fstat(fd, &st) == 0
        && S_ISREG(st.st_mode) && st.st_nlink == 1 && st.st_uid == ::getuid()) {
        const QByteArray text = record.read(MaxMessageSize + 1);
        const QString path = QFile::decodeName(text.trimmed());
        if (text.size() <= MaxMessageSize && QDir::isAbsolutePath(path)) *owner = path;
    } else if (fd >= 0 && !record.isOpen()) {
        ::close(fd);
    }
    return false;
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
    const auto key = libraryKey(path);
    if (key == libraryKey(defaultPath)) return defaultSocketPath();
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

// Only a process of this user may receive a request or answer it. A socket named by a record beside the
// library, or a path in a shared directory, could belong to anyone.
static bool peerIsThisUser(const QLocalSocket& sock) {
    const int fd = int(sock.socketDescriptor());
    if (fd < 0) return false;
#ifdef Q_OS_LINUX
    ucred peer{};
    socklen_t size = sizeof peer;
    return ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 && peer.uid == ::getuid();
#else
    uid_t uid = 0;
    gid_t gid = 0;
    return ::getpeereid(fd, &uid, &gid) == 0 && uid == ::getuid();
#endif
}

// Connect, retrying while the primary holds the lock but does not listen yet.
static bool connectBefore(QLocalSocket& sock, const QString& path, const QDeadlineTimer& deadline) {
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
    const QString path = socketAddress(absolute(socketPath), &error);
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
    const QString path = socketAddress(absolute(socketPath), &error);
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
    const QString path = socketAddress(absolute(socketPath), &error);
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
