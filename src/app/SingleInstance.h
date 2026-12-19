#pragma once
#include <QJsonObject>
#include <QLocalServer>
#include <QLockFile>
#include <QObject>
#include <QPointer>
#include <memory>

class QLocalSocket;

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

// One Rill per session: the first launch holds <socket>.lock for its lifetime and listens on the
// socket; later launches find the lock taken and forward their request over the socket. A socket path
// too long for a Unix socket is reached through a short alias in /tmp/rill-<uid>, private to the user.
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

    explicit SingleInstance(const QString& socketPath, QObject* parent = nullptr);
    ~SingleInstance() override;
    Role tryListen();
    // The lock is ours: no other process can open the library through this socket path.
    bool ownsLock() const { return m_lock.isLocked(); }
    QString errorString() const { return m_error; }
    // Stop accepting connections. The lock stays held until destruction.
    void stopListening() { m_server.close(); }
    // Stop listening and give up the library and the socket, before a slow shutdown. Also on destruction.
    void release();
    // After tryListen(): take the library's own lock, so that one process writes it whatever socket each
    // was started with (--socket). The holder records its socket next to the lock. On false, another
    // process writes the library: this one has given up its socket, and owner names the socket to forward
    // to, or is empty while that process is still starting. A lock left by another machine is taken over.
    // Without a usable lock file the library is not guarded, as before.
    bool claimLibrary(const QString& databasePath, QString* owner);
    // The library's lock (<base>.lock) and socket record (<base>.socket): beside the library when only this
    // user can write its directory, otherwise in the private /tmp/rill-<uid>. Never environment-dependent.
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
    static QString socketForDatabase(const QString& path, const QString& defaultPath);
    static void setAliasRootForTesting(const QString& root);   // where rill-<uid> lives; /tmp by default

signals:
    void messageReceived(const QByteArray& line);
    void requestReceived(InstanceRequest* request);

private:
    void readLines(QLocalSocket* socket);
    void handleRequest(QLocalSocket* socket, const QByteArray& line);
    bool claimRecord(const QString& recordPath);

    QString m_path, m_address, m_error;   // configured path (and lock name), socket actually used
    std::unique_ptr<QLockFile> m_library;   // released after the socket lock: declared first
    QString m_ownerFile;                     // the socket record this process wrote, removed on exit
    QLockFile m_lock;          // declared before m_server so the socket closes before the lock is released
    QLocalServer m_server;
    bool m_legacy = true;
};
