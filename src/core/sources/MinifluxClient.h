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
    explicit MinifluxClient(QObject* parent = nullptr, qsizetype budget = 128 * 1024 * 1024)
        : QObject(parent), m_remaining(budget) {}
    void setRequestGuard(std::function<bool()> guard) { m_current = std::move(guard); }
    void setDeadline(int ms) { m_deadlineMs = ms; }
    void cancel();
    void authenticate(const QString& endpoint, const QByteArray& key, Callback<QString> done);
    QString endpoint() const { return m_endpoint; }
    void get(const QString& path, const QUrlQuery& query, Callback<QJsonDocument> done);

private:
    QNetworkAccessManager m_network;
    QPointer<QNetworkReply> m_active;
    std::function<bool()> m_current;
    int m_deadlineMs = 30000;
    qsizetype m_remaining; // total decoded JSON per job, including overlapping streams
    QString m_endpoint;
    QByteArray m_key;
};

}
