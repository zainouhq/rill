#pragma once
#include <QLocalServer>
#include <QLockFile>
#include <QObject>

// One Rill per session: the first launch holds <socket>.lock for its lifetime and listens on the
// socket; later launches find the lock taken and forward their request over the socket.
class SingleInstance : public QObject {
    Q_OBJECT
public:
    enum Role { Primary, Forward, Error };
    static constexpr qsizetype MaxMessageSize = 4096;   // bytes per line, newline excluded

    explicit SingleInstance(const QString& socketPath, QObject* parent = nullptr);
    Role tryListen();
    QString errorString() const { return m_error; }
    static bool sendToPrimary(const QString& socketPath, const QByteArray& message, int timeoutMs = 1000);
    static QString defaultSocketPath();
    static QString socketForDatabase(const QString& path, const QString& defaultPath);

signals:
    void messageReceived(const QByteArray& line);

private:
    QString m_path, m_error;
    QLockFile m_lock;          // declared before m_server so the socket closes before the lock is released
    QLocalServer m_server;
};
