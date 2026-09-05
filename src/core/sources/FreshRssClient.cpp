#include "FreshRssClient.h"
#include "Log.h"
#include "Version.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QUrlQuery>
#include <memory>

namespace rill {

namespace {
const QString kBase = QStringLiteral("/api/greader.php");
const QString kItemPrefix = QStringLiteral("tag:google.com,2005:reader/item/");
}

FreshRssClient::FreshRssClient(QNetworkAccessManager* nam, QObject* parent) : QObject(parent), m_nam(nam) {}

void FreshRssClient::setEndpoint(const QString& endpoint) {
    QString e = endpoint.trimmed();
    while (e.endsWith('/')) e.chop(1);
    if (e.endsWith(kBase, Qt::CaseInsensitive)) e.chop(kBase.size());
    while (e.endsWith('/')) e.chop(1);
    // QUrl::scheme() misparses "host:port" (dots are legal in scheme names), so test for "://" instead.
    if (!e.isEmpty() && !e.contains(QStringLiteral("://"))) e.prepend(QStringLiteral("https://"));
    m_endpoint = e;
}

QString FreshRssClient::longItemId(const QString& id) {
    if (id.startsWith(kItemPrefix)) return id;
    bool ok = false;
    const quint64 n = id.toULongLong(&ok, 10);
    if (!ok) return id;
    return kItemPrefix + QStringLiteral("%1").arg(n, 16, 16, QChar('0'));
}

QString FreshRssClient::shortItemId(const QString& longId) {
    if (!longId.startsWith(kItemPrefix)) return longId;
    return QString::number(longId.mid(kItemPrefix.size()).toULongLong(nullptr, 16));
}

QNetworkRequest FreshRssClient::request(const QString& path, const QUrlQuery& query) const {
    QUrl url(m_endpoint + kBase + path);
    url.setQuery(query);
    QNetworkRequest req(url);
    req.setTransferTimeout(20000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
    if (!m_token.isEmpty()) req.setRawHeader("Authorization", ("GoogleLogin auth=" + m_token).toUtf8());
    return req;
}

QString FreshRssClient::classify(int status, const QByteArray& body, const QString& netError) {
    if (status == 401 || status == 403) return "auth: " + (body.isEmpty() ? QStringLiteral("unauthorized") : QString::fromUtf8(body.left(120)).trimmed());
    if (status >= 400) return QStringLiteral("http %1: %2").arg(status).arg(QString::fromUtf8(body.left(120)).trimmed());
    if (status == 0) return netError.isEmpty() ? QStringLiteral("network error") : netError;
    return {};
}

QString FreshRssClient::parseJson(const QByteArray& body, const QString& requiredArrayKey, QJsonObject& out) {
    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &perr);
    if (perr.error != QJsonParseError::NoError) return QStringLiteral("bad response: %1").arg(perr.errorString());
    if (!doc.isObject()) return QStringLiteral("bad response: expected a JSON object");
    out = doc.object();
    if (!requiredArrayKey.isEmpty() && !out.value(requiredArrayKey).isArray())
        return QStringLiteral("bad response: missing '%1' array").arg(requiredArrayKey);
    return {};
}

void FreshRssClient::get(const QString& path, const QUrlQuery& query, std::function<void(int, const QByteArray&, const QString&)> done) {
    QNetworkReply* reply = m_nam->get(request(path, query));
    connect(reply, &QNetworkReply::finished, this, [reply, done = std::move(done)] {
        reply->deleteLater();
        done(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), reply->readAll(),
             reply->error() != QNetworkReply::NoError ? reply->errorString() : QString());
    });
}

void FreshRssClient::post(const QString& path, const QUrlQuery& form, std::function<void(int, const QByteArray&, const QString&)> done,
                           const QUrlQuery& urlQuery) {
    QNetworkRequest req = request(path, urlQuery);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
    QNetworkReply* reply = m_nam->post(req, form.toString(QUrl::FullyEncoded).toUtf8());
    connect(reply, &QNetworkReply::finished, this, [reply, done = std::move(done)] {
        reply->deleteLater();
        done(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), reply->readAll(),
             reply->error() != QNetworkReply::NoError ? reply->errorString() : QString());
    });
}

void FreshRssClient::login(const QString& email, const QString& password, Callback<QString> done) {
    QUrlQuery form;
    form.addQueryItem("Email", QUrl::toPercentEncoding(email));
    form.addQueryItem("Passwd", QUrl::toPercentEncoding(password));
    const QString saved = m_token;
    m_token.clear();
    post("/accounts/ClientLogin", form, [this, saved, done](int status, const QByteArray& body, const QString& err) {
        const QString problem = classify(status, body, err);
        if (!problem.isEmpty()) { m_token = saved; done(Result<QString>::failure(problem)); return; }
        for (const auto& line : body.split('\n')) {
            if (line.startsWith("Auth=")) { m_token = QString::fromUtf8(line.mid(5)).trimmed(); m_writeToken.clear(); done(Result<QString>::success(m_token)); return; }
        }
        m_token = saved;
        done(Result<QString>::failure("auth: no token in response"));
    });
}

void FreshRssClient::subscriptionList(Callback<QList<GReaderSubscription>> done) {
    QUrlQuery q; q.addQueryItem("output", "json");
    get("/reader/api/0/subscription/list", q, [done](int status, const QByteArray& body, const QString& err) {
        const QString problem = classify(status, body, err);
        if (!problem.isEmpty()) { done(Result<QList<GReaderSubscription>>::failure(problem)); return; }
        QJsonObject root;
        const QString parseErr = parseJson(body, "subscriptions", root);
        if (!parseErr.isEmpty()) { done(Result<QList<GReaderSubscription>>::failure(parseErr)); return; }
        QList<GReaderSubscription> out;
        for (const auto v : root.value("subscriptions").toArray()) {
            const auto o = v.toObject();
            GReaderSubscription s;
            s.id = o.value("id").toString(); s.title = o.value("title").toString(); s.url = o.value("url").toString(); s.htmlUrl = o.value("htmlUrl").toString();
            for (const auto c : o.value("categories").toArray()) s.categories << qMakePair(c.toObject().value("id").toString(), c.toObject().value("label").toString());
            out << s;
        }
        done(Result<QList<GReaderSubscription>>::success(out));
    });
}

void FreshRssClient::streamItemIds(const QString& stream, const QString& excludeTag, int n, Callback<QStringList> done) {
    QUrlQuery q; q.addQueryItem("s", stream); if (!excludeTag.isEmpty()) q.addQueryItem("xt", excludeTag); q.addQueryItem("n", QString::number(n)); q.addQueryItem("output", "json");
    get("/reader/api/0/stream/items/ids", q, [done](int status, const QByteArray& body, const QString& err) {
        const QString problem = classify(status, body, err);
        if (!problem.isEmpty()) { done(Result<QStringList>::failure(problem)); return; }
        QJsonObject root;
        const QString parseErr = parseJson(body, "itemRefs", root);
        if (!parseErr.isEmpty()) { done(Result<QStringList>::failure(parseErr)); return; }
        QStringList ids;
        for (const auto v : root.value("itemRefs").toArray()) ids << longItemId(v.toObject().value("id").toVariant().toString());
        done(Result<QStringList>::success(ids));
    });
}

GReaderItem FreshRssClient::parseItem(const QJsonObject& o) {
    GReaderItem it;
    it.id = longItemId(o.value("id").toString());
    it.title = o.value("title").toString();
    it.author = o.value("author").toString();
    it.published = o.value("published").toVariant().toLongLong();
    const auto canonical = o.value("canonical").toArray(), alternate = o.value("alternate").toArray();
    if (!canonical.isEmpty()) it.url = canonical.first().toObject().value("href").toString();
    if (it.url.isEmpty() && !alternate.isEmpty()) it.url = alternate.first().toObject().value("href").toString();
    it.contentHtml = o.value("content").toObject().value("content").toString();
    if (it.contentHtml.isEmpty()) it.contentHtml = o.value("summary").toObject().value("content").toString();
    it.feedStreamId = o.value("origin").toObject().value("streamId").toString();
    for (const auto c : o.value("categories").toArray()) it.categories << c.toString();
    return it;
}

void FreshRssClient::streamContents(const QString& stream, qint64 olderThan, int n, const QString& continuation, Callback<GReaderContents> done) {
    QUrlQuery q; if (olderThan > 0) q.addQueryItem("ot", QString::number(olderThan)); q.addQueryItem("n", QString::number(n));
    if (!continuation.isEmpty()) q.addQueryItem("c", continuation); q.addQueryItem("output", "json");
    get("/reader/api/0/stream/contents/" + stream, q, [done](int status, const QByteArray& body, const QString& err) {
        const QString problem = classify(status, body, err);
        if (!problem.isEmpty()) { done(Result<GReaderContents>::failure(problem)); return; }
        QJsonObject root;
        const QString parseErr = parseJson(body, "items", root);
        if (!parseErr.isEmpty()) { done(Result<GReaderContents>::failure(parseErr)); return; }
        GReaderContents out;
        for (const auto v : root.value("items").toArray()) out.items << parseItem(v.toObject());
        out.continuation = root.value("continuation").toString();
        done(Result<GReaderContents>::success(out));
    });
}

void FreshRssClient::itemContents(const QStringList& longIds, Callback<QList<GReaderItem>> done) {
    itemContentsStep(std::make_shared<QStringList>(longIds), std::make_shared<QList<GReaderItem>>(), std::move(done));
}

void FreshRssClient::itemContentsStep(std::shared_ptr<QStringList> remaining, std::shared_ptr<QList<GReaderItem>> acc, Callback<QList<GReaderItem>> done) {
    if (remaining->isEmpty()) { done(Result<QList<GReaderItem>>::success(*acc)); return; }
    const QStringList batch = remaining->mid(0, 100);
    remaining->erase(remaining->begin(), remaining->begin() + batch.size());
    QUrlQuery form; for (const auto& id : batch) form.addQueryItem("i", id);
    QUrlQuery q; q.addQueryItem("output", "json");
    post("/reader/api/0/stream/items/contents", form, [this, remaining, acc, done](int status, const QByteArray& body, const QString& err) {
        const QString problem = classify(status, body, err);
        if (!problem.isEmpty()) { done(Result<QList<GReaderItem>>::failure(problem)); return; }
        QJsonObject root;
        const QString parseErr = parseJson(body, "items", root);
        if (!parseErr.isEmpty()) { done(Result<QList<GReaderItem>>::failure(parseErr)); return; }
        for (const auto v : root.value("items").toArray()) acc->append(parseItem(v.toObject()));
        itemContentsStep(remaining, acc, done);
    }, q);
}

void FreshRssClient::withWriteToken(std::function<void(const QString&)> use, Callback<Unit> fail) {
    if (!m_writeToken.isEmpty()) { use(m_writeToken); return; }
    get("/reader/api/0/token", {}, [this, use, fail](int status, const QByteArray& body, const QString& err) {
        const QString problem = classify(status, body, err);
        if (!problem.isEmpty()) { fail(Result<Unit>::failure(problem)); return; }
        m_writeToken = QString::fromUtf8(body).trimmed();
        use(m_writeToken);
    });
}

void FreshRssClient::postEdit(const QString& path, QUrlQuery form, Callback<Unit> done, bool retried) {
    withWriteToken([this, path, form, done, retried](const QString& token) mutable {
        form.removeAllQueryItems("T");
        form.addQueryItem("T", token);
        post(path, form, [this, path, form, done, retried](int status, const QByteArray& body, const QString& err) {
            if (status == 401 && !retried) { m_writeToken.clear(); postEdit(path, form, done, true); return; }
            const QString problem = classify(status, body, err);
            if (!problem.isEmpty()) { done(Result<Unit>::failure(problem)); return; }
            done(Result<Unit>::success(Unit{}));
        });
    }, done);
}

void FreshRssClient::editTag(const QStringList& longIds, const QString& addTag, const QString& removeTag, Callback<Unit> done) {
    QUrlQuery form;
    for (const auto& id : longIds) form.addQueryItem("i", id);
    if (!addTag.isEmpty()) form.addQueryItem("a", addTag);
    if (!removeTag.isEmpty()) form.addQueryItem("r", removeTag);
    postEdit("/reader/api/0/edit-tag", form, std::move(done), false);
}

void FreshRssClient::markAllAsRead(const QString& stream, qint64 cutoffSecs, Callback<Unit> done) {
    QUrlQuery form;
    form.addQueryItem("s", stream);
    form.addQueryItem("ts", QString::number(cutoffSecs) + "000000");
    postEdit("/reader/api/0/mark-all-as-read", form, std::move(done), false);
}

}
