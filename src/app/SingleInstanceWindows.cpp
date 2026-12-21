#include "SingleInstance.h"
#include "WindowsUser.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QLocalSocket>

namespace {
QString digest(const QByteArray& bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QString fileId(HANDLE file) {
    FILE_ID_INFO info{};
    if (!GetFileInformationByHandleEx(file, FileIdInfo, &info, sizeof info)) return {};
    const QByteArray id(reinterpret_cast<const char*>(info.FileId.Identifier), sizeof info.FileId.Identifier);
    return QString::number(info.VolumeSerialNumber, 16) + '-' + QString::fromLatin1(id.toHex());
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
    HANDLE file = CreateFileW(qUtf16Printable(path), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        Handle opened(file);
        if (const auto id = fileId(file); !id.isEmpty()) return id;
    }
    // Keep distinct spellings separate until the file exists. Windows allows
    // case-sensitive directories, and a launch line has no library ID.
    return path;
}

QString SingleInstance::socketForDatabase(const QString& path, const QString& defaultPath, const QString& socketOverride) {
    const auto key = libraryIdentity(path);
    // Legacy launches carry no library ID. Even an explicit socket name must
    // never deliver an import or a saved URL to a different library.
    if (!socketOverride.isEmpty())
        return QStringLiteral("custom-") + digest(key.toUtf8() + '\0' + socketOverride.toUtf8());
    if (key == libraryIdentity(defaultPath)) return defaultSocketPath();
    return defaultSocketPath() + '-' + digest(key.toUtf8());
}

QString SingleInstance::libraryFiles(const QString& databasePath) {
    return QStringLiteral("library-") + libraryIdentity(databasePath);
}

bool SingleInstance::claimLibrary(const QString& databasePath, QString* owner) {
    owner->clear();
    if (databasePath == ":memory:") return true;
    const auto path = QDir::toNativeSeparators(QFileInfo(databasePath).absoluteFilePath());
    // Two first launches can use different sockets and casing. Serialize the
    // lookup and creation on filesystems that emulate case-insensitive opens.
    // A contender retries while there is no file ID to route a request to.
    Handle creating;
    if (!QFileInfo::exists(databasePath)) {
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
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        m_error = QStringLiteral("cannot open the library: %1").arg(qt_error_string(GetLastError()));
        release();
        return false;
    }
    m_file.reset(file);
    const auto id = fileId(file);
    if (id.isEmpty()) {
        m_error = QStringLiteral("cannot identify the library: %1").arg(qt_error_string(GetLastError()));
        release();
        return false;
    }
    // A second, deterministic pipe reaches the writer even with a custom --socket,
    // a hard link, or a launch racing the creation of the file. No stale socket record.
    const auto name = QStringLiteral("library-") + id;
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
