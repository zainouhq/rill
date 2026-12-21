#include "SingleInstance.h"
#include "FilePermissions.h"
#include "LibraryPath.h"
#include "WindowsFile.h"
#include "WindowsUser.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QLocalSocket>
#include <QLockFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUuid>

namespace {
constexpr auto windowLibrary = "RILL_OPEN_LIBRARY_ID";

QString digest(const QByteArray& bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QString librarySocket(const QString& identity) {
    return QStringLiteral("library-") + identity;
}

QString& pathRoot() {
    static QString root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return root;
}

// The name exists exactly while a process holds its handle. Named pipes alone allow
// more than one server. Use the global namespace across sessions of the same user.
SingleInstance::Role takeLock(const QString& name, HANDLE& handle, QString& error) {
    const auto lock = QStringLiteral("Global\\Rill-") + name;
    handle = CreateMutexW(nullptr, FALSE, qUtf16Printable(lock));
    if (!handle) {
        error = QStringLiteral("cannot lock %1: %2").arg(name, qt_error_string(GetLastError()));
        return SingleInstance::Error;
    }
    if (GetLastError() != ERROR_ALREADY_EXISTS) return SingleInstance::Primary;
    CloseHandle(handle);
    handle = nullptr;
    return SingleInstance::Forward;
}
}

void LibraryPath::setRootForTesting(const QString& path) { pathRoot() = path; }

LibraryPath::LibraryPath(const QString& path, const SingleInstance* writer, const QString& requested) {
    if (path == ":memory:") { m_path = path; return; }
    // Both read-only snapshots and writers can be first. Publish the exact
    // pathname before SQLite can create a journal. Only this brief decision
    // needs serialization; readers never wait for a refresh to finish.
    m_error = QStringLiteral("Cannot identify the library.");
    QString canonical;
    const auto id = rill::windowsFileId(path, &canonical);
    if (id.isEmpty()) return;
    // A redirectable name may have changed since the CLI prepared its request
    // or the writer claimed a file. Never open a different database under that lock.
    m_error = QStringLiteral("The library changed while opening it. The request was not applied.");
    if (writer && (!writer->m_library || rill::windowsFileId(writer->m_file.get()) != id)) return;
    if (!requested.isEmpty() && requested != id) return;
    m_error = QStringLiteral("Cannot reserve the library's SQLite journal path.");
    const auto root = pathRoot() + "/library-paths";
    if (pathRoot().isEmpty() || !QDir().mkpath(root)) return;
    const auto record = root + '/' + id;
    QLockFile gate(record + ".lock");
    if (!gate.tryLock(5000)) return;
    if (QFileInfo::exists(record)) {
        if (!rill::restrictToOwner(record)) return;
    } else {
        if (canonical.isEmpty() || rill::windowsFileId(canonical) != id) return;
        const auto bytes = canonical.toUtf8();
        // Protect the still-empty file, then publish the complete record in
        // one rename. A failed ACL change must never expose the pathname.
        QTemporaryFile out(record + ".XXXXXX");
        if (!out.open() || !rill::restrictToOwner(out.fileName()) || out.write(bytes) != bytes.size()
            || !out.flush() || !out.rename(record)) return;
        out.setAutoRemove(false);
    }
    // Retain both handles without delete sharing. A stale record must never
    // redirect a connection to a replacement file at the previous name.
    m_record.setFileName(record);
    if (!m_record.open(QIODevice::ReadOnly) || m_record.size() > 4 * 32768) return;
    const auto selected = QString::fromUtf8(m_record.readAll());
    m_error = QStringLiteral("The recorded library path no longer identifies this file. Restore the original library and journal.");
    if (!QDir::isAbsolutePath(selected)) return;
    m_database.setFileName(selected);
    if (!m_database.open(QIODevice::ReadOnly) || rill::windowsFileId(selected) != id) return;
    m_path = selected;
    m_error.clear();
}

LibraryPath::~LibraryPath() {
    if (m_path.isEmpty() || !m_record.isOpen()) return;
    const auto record = m_record.fileName();
    QLockFile gate(record + ".lock");
    if (!gate.tryLock(5000)) return;
    m_record.close();
    // An open reader keeps its own handle. A crash or an uncheckpointed
    // commit keeps the record so recovery through any link uses the same WAL.
    if (QFileInfo(m_path + "-wal").size() == 0 && QFileInfo(m_path + "-journal").size() == 0)
        DeleteFileW(qUtf16Printable(QDir::toNativeSeparators(record)));
}

void SingleInstance::CloseHandle::operator()(void* handle) const { ::CloseHandle(handle); }

QString SingleInstance::defaultSocketPath() { return QStringLiteral("rill"); }

QString SingleInstance::socketAddress(const QString& socketPath, QString* error) {
    if (rill::currentUserSid().isEmpty()) {
        *error = QStringLiteral("cannot identify the current Windows user");
        return {};
    }
    return QStringLiteral("Rill-") + digest(rill::currentUserSid() + socketPath.toUtf8());
}

bool SingleInstance::peerIsThisUser(const QLocalSocket& sock) {
    ULONG pid;
    if (!GetNamedPipeServerProcessId(reinterpret_cast<HANDLE>(sock.socketDescriptor()), &pid)) return false;
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    return process && !rill::currentUserSid().isEmpty() && rill::userSid(process.get()) == rill::currentUserSid();
}

SingleInstance::SingleInstance(const LibraryTarget& target, QObject* parent) : SingleInstance(target.socket, parent) {
    m_selectedId = target.identity;
}

SingleInstance::SingleInstance(const QString& socketPath, QObject* parent)
    : QObject(parent), m_path(socketPath) {
    m_address = socketAddress(m_path, &m_error);
    initializeServer(m_server);
    initializeServer(m_libraryServer);
}

bool SingleInstance::ownsLock() const { return bool(m_lock); }

void SingleInstance::stopListening() {
    m_server.close();
    m_libraryServer.close();
}

void SingleInstance::release() {
    stopListening();
    m_file.reset();
    m_library.reset();
    m_lock.reset();
}

SingleInstance::Role SingleInstance::tryListen() {
    if (m_address.isEmpty()) return Error;
    m_error.clear();
    HANDLE lock;
    const auto role = takeLock(m_address, lock, m_error);
    if (role != Primary) return role;
    m_lock.reset(lock);
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    if (m_server.listen(m_address)) return Primary;
    m_error = m_server.errorString();
    release();
    return Error;
}

QString SingleInstance::libraryIdentity(const QString& databasePath) {
    const QString path = QDir::toNativeSeparators(QFileInfo(databasePath).absoluteFilePath());
    if (const auto id = rill::windowsFileId(path); !id.isEmpty()) return id;
    // Keep distinct spellings separate until the file exists. Windows allows
    // case-sensitive directories, and a launch line has no library ID.
    return path;
}

SingleInstance::LibraryTarget SingleInstance::targetForDatabase(const QString& path, const QString&, const QString& socketOverride) {
    const auto name = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    const auto id = rill::windowsFileId(name);
    // A missing path can point elsewhere on the next launch. Give each
    // first launch a private listener until claimLibrary can route by file ID.
    if (id.isEmpty()) return {QUuid::createUuid().toString(QUuid::WithoutBraces), {}};
    const auto key = id.toUtf8();
    if (!socketOverride.isEmpty())
        return {QStringLiteral("custom-") + digest(key + '\0' + socketOverride.toUtf8()), id};
    return {defaultSocketPath() + '-' + digest(key), id};
}

void SingleInstance::LibraryTarget::prepareWindow(QProcess& window) const {
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(windowLibrary, identity);
    window.setProcessEnvironment(environment);
    // Neither inherit open handles nor attach to the caller's console.
    // Redirecting just the standard streams to NUL leaves pipe writers
    // open, so a caller capturing rill open waits for the window to close.
    window.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->inheritHandles = false;
        args->startupInfo->dwFlags &= ~STARTF_USESTDHANDLES;
        args->flags = (args->flags & ~(CREATE_NO_WINDOW | CREATE_NEW_CONSOLE)) | DETACHED_PROCESS;
    });
}

QString SingleInstance::LibraryTarget::windowSocket() const {
    // A window with a custom socket can win the library between releasing
    // the lock and starting our child. Both serve this same file-ID endpoint.
    return librarySocket(identity);
}

bool SingleInstance::LibraryTarget::matchesWindowRequest() const {
    const auto expected = qEnvironmentVariable(windowLibrary);
    if (expected.isEmpty()) return true;
    qunsetenv(windowLibrary);   // only the window started by this command
    return expected == identity;
}

QString SingleInstance::libraryFiles(const QString& databasePath) {
    return librarySocket(libraryIdentity(databasePath));
}

bool SingleInstance::claimLibrary(const QString& databasePath, QString* owner) {
    owner->clear();
    if (databasePath == ":memory:") return true;
    const auto path = QDir::toNativeSeparators(QFileInfo(databasePath).absoluteFilePath());
    // Two first launches can use different sockets and casing. Serialize the
    // lookup and creation on filesystems that emulate case-insensitive opens.
    // A contender retries while there is no file ID to route a request to.
    Handle creating;
    if (m_selectedId.isEmpty() && !QFileInfo::exists(databasePath)) {
        HANDLE lock;
        if (takeLock(QStringLiteral("create-") + digest(path.toCaseFolded().toUtf8()), lock, m_error) != Primary) {
            release();
            return false;
        }
        creating.reset(lock);
    }
    // Keep the handle without delete sharing so the file cannot be swapped
    // out before SQLite opens it. Only the file ID decides who may write.
    HANDLE file = CreateFileW(qUtf16Printable(path), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, m_selectedId.isEmpty() ? OPEN_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        m_error = QStringLiteral("cannot open the library: %1").arg(qt_error_string(GetLastError()));
        release();
        return false;
    }
    m_file.reset(file);
    const auto id = rill::windowsFileId(file);
    if (id.isEmpty()) {
        m_error = QStringLiteral("cannot identify the library: %1").arg(qt_error_string(GetLastError()));
        release();
        return false;
    }
    // A busy owner may have kept this launch waiting while a junction or
    // relative path changed. Neither serve nor forward through the new file.
    if (!m_selectedId.isEmpty() && id != m_selectedId) {
        m_error = QStringLiteral("The library changed while waiting. The request was not applied.");
        release();
        return false;
    }
    m_selectedId = id;   // the first successful open gives a new library its identity
    // A second, deterministic pipe reaches the writer even with a custom --socket,
    // a hard link, or a launch racing the creation of the file. No stale socket record.
    const auto name = librarySocket(id);
    HANDLE lock;
    const auto role = takeLock(name, lock, m_error);
    if (role != Primary) {
        release();
        if (role == Forward) *owner = name;
        return false;
    }
    m_library.reset(lock);
    m_libraryServer.setSocketOptions(QLocalServer::UserAccessOption);
    if (m_libraryServer.listen(socketAddress(name, &m_error))) return true;
    m_error = m_libraryServer.errorString();
    release();
    return false;
}
