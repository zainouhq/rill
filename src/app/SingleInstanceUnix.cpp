#include "SingleInstance.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocalSocket>
#include <QSaveFile>
#include <QStandardPaths>
#include <QSysInfo>
#include <cerrno>
#include <fcntl.h>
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

QString SingleInstance::socketAddress(const QString& socketPath, QString* error) {
    const QString path = absolute(socketPath);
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

SingleInstance::SingleInstance(const LibraryTarget& target, QObject* parent) : SingleInstance(target.socket, parent) {}

SingleInstance::SingleInstance(const QString& socketPath, QObject* parent)
    : QObject(parent), m_path(absolute(socketPath)), m_lock(m_path + ".lock") {
    m_address = socketAddress(m_path, &m_error);
    initializeServer(m_server);
}

bool SingleInstance::ownsLock() const { return m_lock.isLocked(); }

void SingleInstance::stopListening() { m_server.close(); }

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

SingleInstance::LibraryTarget SingleInstance::targetForDatabase(const QString& path, const QString& defaultPath,
                                                              const QString& socketOverride) {
    const auto key = libraryKey(path);
    if (!socketOverride.isEmpty()) return {socketOverride, key};
    if (key == libraryKey(defaultPath)) return {defaultSocketPath(), key};
    const auto hash = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    return {defaultSocketPath() + "-" + QString::fromLatin1(hash), key};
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
    if (m_server.listen(m_address)) {
        m_error.clear();   // the previous attempt may have failed while another process held the library
        return Primary;
    }
    m_error = QStringLiteral("cannot listen on %1: %2").arg(m_address, m_server.errorString());
    return Error;
}

// Only a process of this user may receive a request or answer it. A socket named by a record beside the
// library, or a path in a shared directory, could belong to anyone.
bool SingleInstance::peerIsThisUser(const QLocalSocket& sock) {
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
