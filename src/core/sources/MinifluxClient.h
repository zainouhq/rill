#pragma once
#include "Source.h"
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QUrlQuery>
#include <QPointer>
#include <QNetworkReply>

namespace rill {

class MinifluxClient : public QObject {
public:
    explicit MinifluxClient(QObject* parent = nullptr, qint64 budget = 2LL * 1024 * 1024 * 1024)
        : QObject(parent), m_remaining(budget) {}
    void setRequestGuard(std::function<bool()> guard) { m_current = std::move(guard); }
    void setDeadline(int ms) { m_deadlineMs = ms; }
    void cancel();
    bool replyTooLarge() const { return m_replyTooLarge; }
    int lastStatus() const { return m_lastStatus; }
    // The server's own JSON error message for the last request, if it sent one.
    QString lastErrorMessage() const { return m_lastErrorMessage; }
    qint64 serverTime() const { return m_serverTime; }
    enum class InvalidInput { None, Endpoint, Key };
    InvalidInput invalidInput() const { return m_invalidInput; }
    void authenticate(const QString& endpoint, const QByteArray& key, Callback<QString> done);
    bool timedOut() const { return m_timedOut; }
    QString endpoint() const { return m_endpoint; }
    void get(const QString& path, const QUrlQuery& query, Callback<QJsonDocument> done);
    // PUT, POST or DELETE. A 4xx answer is a definite rejection; anything else
    // that is not a success may follow an applied change.
    void send(const QByteArray& verb, const QString& path, const QJsonObject& body, Callback<QJsonDocument> done);

private:
    void request(const QByteArray& verb, const QString& path, const QUrlQuery& query, const QByteArray& body,
                 Callback<QJsonDocument> done);
    QNetworkAccessManager m_network;
    QPointer<QNetworkReply> m_active;
    std::function<bool()> m_current;
    bool m_replyTooLarge = false;
    int m_lastStatus = 0;
    QString m_lastErrorMessage;
    qint64 m_serverTime = 0;
    InvalidInput m_invalidInput = InvalidInput::None;
    bool m_timedOut = false;
    int m_deadlineMs = 30000;
    qint64 m_remaining; // total decoded JSON per job, including overlapping streams
    QString m_endpoint;
    QByteArray m_key;
};

}
