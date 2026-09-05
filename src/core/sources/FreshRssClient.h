#pragma once
#include <QNetworkAccessManager>
#include <QObject>
#include <QStringList>
#include <QUrlQuery>
#include <memory>
#include "Source.h"

namespace rill {

struct GReaderSubscription { QString id, title, url, htmlUrl; QList<QPair<QString, QString>> categories; };
struct GReaderItem { QString id, title, url, author, contentHtml, feedStreamId; qint64 published = 0; QStringList categories; };
struct GReaderContents { QList<GReaderItem> items; QString continuation; };

class FreshRssClient : public QObject {
    Q_OBJECT
public:
    explicit FreshRssClient(QNetworkAccessManager* nam, QObject* parent = nullptr);
    void setEndpoint(const QString& endpoint) { m_endpoint = endpoint; while (m_endpoint.endsWith('/')) m_endpoint.chop(1); }
    void setAuthToken(const QString& token) { m_token = token; }
    QString authToken() const { return m_token; }

    static QString longItemId(const QString& shortOrLong);
    static QString shortItemId(const QString& longId);

    void login(const QString& email, const QString& password, Callback<QString> done);
    void subscriptionList(Callback<QList<GReaderSubscription>> done);
    void streamItemIds(const QString& stream, const QString& excludeTag, int n, Callback<QStringList> done);
    void streamContents(const QString& stream, qint64 olderThan, int n, const QString& continuation, Callback<GReaderContents> done);
    void itemContents(const QStringList& longIds, Callback<QList<GReaderItem>> done);
    void editTag(const QStringList& longIds, const QString& addTag, const QString& removeTag, Callback<Unit> done);
    void markAllAsRead(const QString& stream, qint64 cutoffSecs, Callback<Unit> done);

private:
    QNetworkRequest request(const QString& path, const QUrlQuery& query) const;
    void get(const QString& path, const QUrlQuery& query, std::function<void(int status, const QByteArray& body, const QString& error)> done);
    void post(const QString& path, const QUrlQuery& form, std::function<void(int status, const QByteArray& body, const QString& error)> done,
              const QUrlQuery& urlQuery = {});
    void withWriteToken(std::function<void(const QString& token)> use, Callback<Unit> fail);
    void postEdit(const QString& path, QUrlQuery form, Callback<Unit> done, bool retried);
    // Recurses (via a plain member-function call from the completion callback, not a self-referencing
    // closure) until `remaining` is drained 100 ids at a time.
    void itemContentsStep(std::shared_ptr<QStringList> remaining, std::shared_ptr<QList<GReaderItem>> acc, Callback<QList<GReaderItem>> done);
    static GReaderItem parseItem(const QJsonObject& o);
    static QString classify(int status, const QByteArray& body, const QString& netError);
    // Parses `body` as a JSON object; if `requiredArrayKey` is non-empty, also requires that key to hold
    // a JSON array. Returns an empty string on success (with `out` populated) or a "bad response: ..." error.
    static QString parseJson(const QByteArray& body, const QString& requiredArrayKey, QJsonObject& out);

    QNetworkAccessManager* m_nam;
    QString m_endpoint, m_token, m_writeToken;
};

}
