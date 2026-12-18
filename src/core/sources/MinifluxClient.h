#pragma once
#include "Source.h"
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QUrlQuery>

namespace rill {

class MinifluxClient : public QObject {
public:
    using QObject::QObject;
    void authenticate(const QString& endpoint, const QByteArray& key, Callback<QString> done);
    QString endpoint() const { return m_endpoint; }
    void get(const QString& path, const QUrlQuery& query, Callback<QJsonDocument> done);

private:
    QNetworkAccessManager m_network;
    QString m_endpoint;
    QByteArray m_key;
};

}
