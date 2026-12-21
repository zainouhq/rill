#pragma once
#include <QJsonObject>
#include <QLocalServer>
#include <QDeadlineTimer>
#ifndef Q_OS_WIN
#include <QLockFile>
#endif
#include <QObject>
#include <QPointer>
#include <memory>

class QLocalSocket;
class QProcess;

// One versioned request from another process. The primary has acknowledged it already; finish() sends the
// answer once. The client gives up after its timeout and disconnects: abandoned() then fires, isOpen() turns
// false and a later finish() goes nowhere. Owned by its connection, so hold it through a QPointer.
class InstanceRequest : public QObject {
    Q_OBJECT
public:
    const QJsonObject& body() const { return m_body; }
    bool isOpen() const { return m_socket && !m_finished; }
    void finish(const QJsonObject& response);

signals:
    void abandoned();

private:
    friend class SingleInstance;
    InstanceRequest(QLocalSocket* socket, QJsonObject body);
    QPointer<QLocalSocket> m_socket;
    QJsonObject m_body;
    bool m_finished = false;
};

// The first launch holds the socket lock for its lifetime. Other launches forward to that socket.
// Unix uses a private short alias for long paths. Windows uses a named pipe for this user.
//
// Two kinds of line travel over the socket. A launch forwards a one-line message ("raise", "add URL",
// "subscribe URL", "import PATH") and the primary answers "ok", or "busy" when it serves only command-line
// work. A command-line request is one JSON object per line with "version" and "id": the primary answers
// {"id","ack":true} at once and {"id","done":true,...} when the work ends.
class SingleInstance : public QObject {
    Q_OBJECT
public:
    enum Role { Primary, Forward, Error };
    enum class Delivery { Delivered, Busy, Failed };
    struct Response {
        // Unreachable: nothing listens. Closed: the primary hung up before acknowledging, as one that is
        // exiting does, so the request did not start. NoAck: no acknowledgement in time, from a primary that
        // predates versioned requests or one stalled past the deadline, which then refuses the request. Only a
        // primary stalled between that check and its acknowledgement, longer than the margin, still runs it.
        // Lost: it hung up after acknowledging. TimedOut: no answer before the deadline.
        enum Status { Done, Unreachable, Closed, NoAck, Lost, TimedOut };
        Status status = Unreachable;
        QJsonObject body;
    };
    static constexpr qsizetype MaxMessageSize = 4096;      // bytes per launch line, newline excluded
    static constexpr qsizetype MaxRequestSize = 1 << 20;   // bytes per request line, newline excluded
    static constexpr int ProtocolVersion = 1;

    // Select the socket and the library together, once per launch. A writer
    // may wait for a busy process and have to claim the library much later.
    struct LibraryTarget {
        QString socket, identity;
#ifdef Q_OS_WIN
        // A window started by rill open must select the file the parent checked.
        void prepareWindow(QProcess& window) const;
        bool matchesWindowRequest() const;
        QString windowSocket() const;
#else
        QString windowSocket() const { return socket; }
#endif
    };
    explicit SingleInstance(const LibraryTarget& target, QObject* parent = nullptr);
    explicit SingleInstance(const QString& socketPath, QObject* parent = nullptr);
    ~SingleInstance() override;
    Role tryListen();
    // The lock is ours: no other process can open the library through this socket path.
    bool ownsLock() const;
    QString errorString() const { return m_error; }
    // Stop accepting connections. The lock stays held until destruction.
    void stopListening();
    // Stop listening and give up the library and the socket, before a slow shutdown. Also on destruction.
    void release();
    // After tryListen(): take the library's own lock, so that one process writes it whatever socket each
    // was started with (--socket). On contention, give up our socket and return false with the owner's
    // address (empty while starting). A Windows lock error also returns false with errorString() set.
    bool claimLibrary(const QString& databasePath, QString* owner);
    // Unix lock and socket record base, or the Windows library's rendezvous name.
    static QString libraryFiles(const QString& databasePath);
    // The one spelling of a library file that requests carry, so a primary can refuse one meant for another.
    static QString libraryIdentity(const QString& databasePath);
    // false: answer launch messages "busy" and drop them, for a primary without a window.
    void setLegacyMessages(bool accept) { m_legacy = accept; }

    static bool sendToPrimary(const QString& socketPath, const QByteArray& message, int timeoutMs = 1000);
    // Send a launch message and wait up to timeoutMs for the primary's answer. No answer counts as
    // delivered: a primary from an older build never answers.
    static Delivery forward(const QString& socketPath, const QByteArray& message, int timeoutMs = 1000);
    // Send one versioned request ("version" and "id" are added) and wait for its answer. Connecting may take
    // connectTimeoutMs and the acknowledgement ackTimeoutMs; the whole exchange ends after timeoutMs.
    // Unreachable can mean a primary on its way out that still holds the lock: try tryListen() again.
    static Response request(const QString& socketPath, QJsonObject request, int timeoutMs, int ackTimeoutMs = 5000,
                            int connectTimeoutMs = 1000);
    static QString defaultSocketPath();
    static LibraryTarget targetForDatabase(const QString& path, const QString& defaultPath, const QString& socketOverride = {});
    static QString socketForDatabase(const QString& path, const QString& defaultPath, const QString& socketOverride = {}) {
        return targetForDatabase(path, defaultPath, socketOverride).socket;
    }
#ifndef Q_OS_WIN
    static void setAliasRootForTesting(const QString& root);   // where rill-<uid> lives; /tmp by default
#endif

signals:
    void messageReceived(const QByteArray& line);
    void requestReceived(InstanceRequest* request);

private:
    void readLines(QLocalSocket* socket);
    void handleRequest(QLocalSocket* socket, const QByteArray& line);
    void initializeServer(QLocalServer& server);
    static QString socketAddress(const QString& socketPath, QString* error);
    static bool peerIsThisUser(const QLocalSocket& sock);
    static bool connectBefore(QLocalSocket& sock, const QString& path, const QDeadlineTimer& deadline);

    QString m_path, m_address, m_error;   // configured path (and lock name), socket actually used
#ifdef Q_OS_WIN
    friend class LibraryPath;   // verify the claimed handle before opening SQLite
    struct CloseHandle { void operator()(void* handle) const; };
    using Handle = std::unique_ptr<void, CloseHandle>;
    Handle m_lock, m_library, m_file;
    QString m_selectedId;
    QLocalServer m_libraryServer;
#else
    bool claimRecord(const QString& recordPath);
    std::unique_ptr<QLockFile> m_library;   // released after the socket lock: declared first
    QString m_ownerFile;                     // the socket record this process wrote, removed on exit
    QLockFile m_lock;          // declared before m_server so the socket closes before the lock is released
#endif
    QLocalServer m_server;
    bool m_legacy = true;
};
