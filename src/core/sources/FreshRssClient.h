#pragma once
#include <QNetworkAccessManager>
#include <QObject>
#include <QStringList>
#include <memory>
#include "Source.h"

class QJsonObject;
class QNetworkReply;

namespace rill {

struct GReaderSubscription { QString id, title, url, htmlUrl; QList<QPair<QString, QString>> categories; };
struct GReaderItem { QString id, title, url, author, contentHtml, feedStreamId; qint64 published = 0; QStringList categories; };
struct GReaderContents { QList<GReaderItem> items; QString continuation; };
struct GReaderIds { QStringList ids; QString continuation; };

// Every failure reported through these callbacks starts with one of the prefixes the sync layer keys on:
// "auth: " (HTTP 401/403: sign in again), "network: " (transient: no response, timeout, 5xx, 429, a redirect
// that was not followed), or "http <code>: " / "bad response: " (permanent).
class FreshRssClient : public QObject {
    Q_OBJECT
public:
    explicit FreshRssClient(QNetworkAccessManager* nam, QObject* parent = nullptr);
    // Accepts a bare host, a scheme-less URL, or a URL that already includes the
    // "/api/greader.php" base (as copy-pasted from a browser address bar): normalises to
    // "https://<host>[/path]" with no trailing slash and no greader.php suffix, since request()
    // appends both the base and the endpoint path itself.
    void setEndpoint(const QString& endpoint);
    int lastStatus() const { return m_lastStatus; }
    bool timedOut() const { return m_timedOut; }
    QString endpoint() const { return m_endpoint; }
    void setAuthToken(const QString& token) { m_token = token; }
    QString authToken() const { return m_token; }
    // Hard per-request caps, on top of the 20 s inactivity timeout: a server that keeps dripping bytes or
    // streams an endless body is cut off with a "network: " error. Tests shrink them.
    void setLimits(int deadlineMs, qint64 maxBodyBytes) { m_deadlineMs = deadlineMs; m_maxBodyBytes = maxBodyBytes; }

    static QString longItemId(const QString& shortOrLong);
    static QString shortItemId(const QString& longId);

    void login(const QString& email, const QString& password, Callback<QString> done);
    // removeLabel: the feed's current category, to move it to the default category.
    void editSubscription(const SubscriptionChange& change, const QString& removeLabel, Callback<Unit> done);
    void subscriptionList(Callback<QList<GReaderSubscription>> done);
    // One page of at most `n` ids, newest first; a non-empty continuation means more pages remain.
    void streamItemIds(const QString& stream, const QString& excludeTag, int n, const QString& continuation, Callback<GReaderIds> done);
    void streamContents(const QString& stream, qint64 olderThan, int n, const QString& continuation, Callback<GReaderContents> done);
    void itemContents(const QStringList& longIds, Callback<QList<GReaderItem>> done);
    void editTag(const QStringList& longIds, const QString& addTag, const QString& removeTag, Callback<Unit> done);
    void markAllAsRead(const QString& stream, qint64 cutoffSecs, Callback<Unit> done);

private:
    using Params = QList<QPair<QString, QString>>;
    // Handles a 2xx body: delivers the result and returns an empty string, or returns a "bad response: "
    // problem without delivering anything (the failure then goes through the matching Fail).
    using Ok = std::function<QString(const QByteArray& body)>;
    using Fail = std::function<void(int status, const QString& problem)>;

    QNetworkRequest request(const QString& path, const Params& query) const;
    void get(const QString& path, const Params& query, Ok ok, Fail fail);
    void post(const QString& path, const Params& form, Ok ok, Fail fail, const Params& query = {});
    void track(QNetworkReply* reply, const char* method, const QString& path, Ok ok, Fail fail);
    void withWriteToken(std::function<void(const QString& token)> use, Callback<Unit> fail);
    void postEdit(const QString& path, Params form, Callback<Unit> done, bool retried);
    // Recurses (via a plain member-function call from the completion callback, not a self-referencing
    // closure) until `remaining` is drained 100 ids at a time.
    void itemContentsStep(std::shared_ptr<QStringList> remaining, std::shared_ptr<QList<GReaderItem>> acc, Callback<QList<GReaderItem>> done);
    static QString parseItems(const QJsonObject& root, QList<GReaderItem>& items);
    static GReaderItem parseItem(const QJsonObject& o);
    static QString classify(const QNetworkReply* reply, int status);
    // Parses `body` as a JSON object; if `requiredArrayKey` is non-empty, also requires that key to hold
    // a JSON array. Returns an empty string on success (with `out` populated) or a "bad response: ..." error.
    static QString parseJson(const QByteArray& body, const QString& requiredArrayKey, QJsonObject& out);

    QNetworkAccessManager* m_nam;
    QString m_endpoint, m_token, m_writeToken;
    int m_lastStatus = 0;
    bool m_timedOut = false;
    int m_deadlineMs = 60000;
    qint64 m_maxBodyBytes = 50 << 20;
};

}
