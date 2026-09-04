#pragma once
#include <QLocalServer>
#include <QObject>

class SingleInstance : public QObject {
    Q_OBJECT
public:
    explicit SingleInstance(const QString& socketPath, QObject* parent = nullptr);
    bool tryListen();
    static bool sendToPrimary(const QString& socketPath, const QByteArray& message, int timeoutMs = 1000);
    static QString defaultSocketPath();

signals:
    void messageReceived(const QByteArray& line);

private:
    QLocalServer m_server;
    QString m_path;
};
