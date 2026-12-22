#include "FreshRssClient.h"
#include "Log.h"
#include "Url.h"
#include "Version.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <memory>

namespace rill {

namespace {
const QString kBase = QStringLiteral("/api/greader.php");
const QString kItemPrefix = QStringLiteral("tag:google.com,2005:reader/item/");

// application/x-www-form-urlencoded, as PHP decodes it: every reserved character is escaped, so a '+'
// (which PHP reads as a space) or a literal "%41" in a label or stream id survives the round trip.
QByteArray encodeParams(const QList<QPair<QString, QString>>& params) {
    QByteArray out;
    for (const auto& [k, v] : params) {
        if (!out.isEmpty()) out += '&';
        out += QUrl::toPercentEncoding(k) + '=' + QUrl::toPercentEncoding(v);
    }
    return out;
}

// A missing id would turn a partial server response into an authoritative deletion.
QString itemId(const QJsonValue& value) {
    if (!value.isString() && !value.isDouble()) return {};
    const QString id = FreshRssClient::longItemId(value.toVariant().toString());
    static const QRegularExpression hex(QStringLiteral("^[0-9a-fA-F]{16}$"));
    if (!id.startsWith(kItemPrefix) || !hex.match(id.mid(kItemPrefix.size())).hasMatch()) return {};
    // Existing libraries use the server's long ID verbatim as the article GUID.
    return id;
}
}

FreshRssClient::FreshRssClient(QNetworkAccessManager* nam, QObject* parent) : QObject(parent), m_nam(nam) {}

void FreshRssClient::setEndpoint(const QString& endpoint) {
    // Setup refuses credentials in the address. Accounts saved before that can have them, for a
    // server behind HTTP authentication, and must keep signing in.
    QUrl url = normalizeWebUrl(endpoint);
    const QString credentials = url.userInfo(QUrl::FullyEncoded);
    url.setUserInfo({});
    m_endpoint = accountEndpoint(url.toString(QUrl::FullyEncoded), true);
    if (credentials.isEmpty() || m_endpoint.isEmpty()) return;
    url = QUrl(m_endpoint);
    url.setUserInfo(credentials);
    m_endpoint = url.toString(QUrl::FullyEncoded);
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

QNetworkRequest FreshRssClient::request(const QString& path, const Params& query) const {
    QUrl url(m_endpoint + kBase + path);
    if (!query.isEmpty()) url.setQuery(QString::fromLatin1(encodeParams(query)), QUrl::StrictMode);
    QNetworkRequest req(url);
    req.setTransferTimeout(20000);
    // Redirects are vetted in track(): same origin, or an http -> https upgrade on the same host.
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
    if (!m_token.isEmpty()) req.setRawHeader("Authorization", ("GoogleLogin auth=" + m_token).toUtf8());
    return req;
}

QString FreshRssClient::classify(const QNetworkReply* reply, int status) {
    // These errors also reach account history and the sync log. Neither the
    // server's body/reason phrase nor a transport error containing a URL is safe.
    if (status == 401 || status == 403) return QStringLiteral("auth: http %1").arg(status);
    if (status == 429 || status >= 500) return QStringLiteral("network: http %1").arg(status);
    if (status >= 400) return QStringLiteral("http %1: request rejected").arg(status);
    if (status >= 300) return QStringLiteral("network: http %1 redirect not followed").arg(status);
    // We never request a range. The initial fetch uses POST to retrieve old
    // unread and starred items that incremental GETs may never return.
    if (status == 206 || reply->hasRawHeader("Content-Range"))
        return QStringLiteral("bad response: partial content");
    if (status == 0 || reply->error() != QNetworkReply::NoError) return QStringLiteral("network: request failed (error %1)").arg(int(reply->error()));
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
    const auto continuation = out.value("continuation");
    if (!continuation.isUndefined() && !continuation.isNull() && !continuation.isString() && !continuation.isDouble())
        return QStringLiteral("bad response: invalid continuation");
    return {};
}

void FreshRssClient::get(const QString& path, const Params& query, Ok ok, Fail fail) {
    track(m_nam->get(request(path, query)), "GET", path, std::move(ok), std::move(fail));
}

void FreshRssClient::post(const QString& path, const Params& form, Ok ok, Fail fail, const Params& query) {
    QNetworkRequest req = request(path, query);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
    track(m_nam->post(req, encodeParams(form)), "POST", path, std::move(ok), std::move(fail));
}

void FreshRssClient::track(QNetworkReply* reply, const char* method, const QString& path, Ok ok, Fail fail) {
    // The transfer timeout only fires on inactivity: a slow drip or an endless body would otherwise hold the
    // sync open forever. Both cut-offs abort the reply, which then finishes through the handler below.
    auto cutOff = std::make_shared<QString>();
    QTimer::singleShot(m_deadlineMs, reply, [reply, cutOff, secs = m_deadlineMs / 1000.0] {
        reply->setProperty("deadlineExpired", true);
        *cutOff = QStringLiteral("network: no complete response within %1 s").arg(secs);
        reply->abort();
    });
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply, cutOff, max = m_maxBodyBytes](qint64 received, qint64 total) {
        if (!cutOff->isEmpty() || std::max(received, total) <= max) return;
        *cutOff = QStringLiteral("network: response larger than %1 bytes").arg(max);
        reply->abort();
    });
    // Following a redirect to another host would hand it the Authorization header, and a 307 on ClientLogin
    // would re-POST the password there; an http -> https upgrade on the same host only adds encryption.
    // reply->url() already names the target by the time redirected() fires, so track each hop's source.
    connect(reply, &QNetworkReply::redirected, reply, [reply, from = std::make_shared<QUrl>(reply->url())](const QUrl& to) {
        const auto port = [](const QUrl& u) { return u.port(u.scheme() == QLatin1String("https") ? 443 : 80); };
        const bool sameHost = from->host().compare(to.host(), Qt::CaseInsensitive) == 0;
        const bool sameOrigin = sameHost && from->scheme() == to.scheme() && port(*from) == port(to);
        const bool upgrade = sameHost && from->scheme() == QLatin1String("http") && to.scheme() == QLatin1String("https");
        if (!sameOrigin && !upgrade) { reply->abort(); return; }   // finishes as "network: redirect … not followed"
        *from = to;
        emit reply->redirectAllowed();
    });
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);   // even if this client is gone by then
    connect(reply, &QNetworkReply::finished, this, [this, reply, method, path, cutOff, ok = std::move(ok), fail = std::move(fail)] {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        m_lastStatus = status;
        m_timedOut = reply->error() == QNetworkReply::TimeoutError
                     || reply->property("deadlineExpired").toBool();
        const QByteArray body = cutOff->isEmpty() && reply->isOpen() ? reply->readAll() : QByteArray();
        QString problem = cutOff->isEmpty() ? classify(reply, status) : *cutOff;
        if (problem.isEmpty()) problem = ok(body);
        if (problem.isEmpty()) return;
        // Path only: no query, body, token or Authorization header ever reaches the log.
        qCWarning(rillFreshRss).noquote() << method << path << "failed:" << (status ? QString::number(status) : QStringLiteral("-")) << problem;
        fail(status, problem);
    });
}

void FreshRssClient::login(const QString& email, const QString& password, Callback<QString> done) {
    if (m_endpoint.isEmpty()) {
        done(Result<QString>::failure("Enter a valid FreshRSS server URL without a query or fragment"));
        return;
    }
    const QString saved = m_token;
    m_token.clear();
    post("/accounts/ClientLogin", {{"Email", email}, {"Passwd", password}}, [this, done](const QByteArray& body) {
        for (const auto& line : body.split('\n')) {
            if (!line.startsWith("Auth=")) continue;
            const QString token = QString::fromUtf8(line.mid(5)).trimmed();
            if (token.isEmpty()) continue;
            m_token = token;
            m_writeToken.clear();
            done(Result<QString>::success(m_token));
            return QString();
        }
        return QStringLiteral("bad response: no Auth token in the login reply");
    }, [this, saved, done](int, const QString& problem) { m_token = saved; done(Result<QString>::failure(problem)); });
}

void FreshRssClient::subscriptionList(Callback<QList<GReaderSubscription>> done) {
    get("/reader/api/0/subscription/list", {{"output", "json"}}, [done](const QByteArray& body) {
        QJsonObject root;
        if (QString err = parseJson(body, "subscriptions", root); !err.isEmpty()) return err;
        // Reconciliation deletes subscriptions absent from this response. Only complete lists are safe.
        if (!root.value("continuation").toVariant().toString().isEmpty())
            return QStringLiteral("bad response: incomplete subscription list");
        QList<GReaderSubscription> out;
        QSet<QString> ids, urls;
        for (const auto v : root.value("subscriptions").toArray()) {
            const auto o = v.toObject();
            GReaderSubscription s;
            s.id = o.value("id").toString(); s.title = o.value("title").toString(); s.url = o.value("url").toString(); s.htmlUrl = o.value("htmlUrl").toString();
            if (!s.id.startsWith("feed/") || s.id.size() == 5 || ids.contains(s.id))
                return QStringLiteral("bad response: invalid or duplicate subscription id");
            ids.insert(s.id);
            if (s.url.isEmpty()) s.url = s.id.mid(5);
            if (urls.contains(s.url)) return QStringLiteral("bad response: duplicate subscription URL");
            urls.insert(s.url);
            const auto categories = o.value("categories");
            if (!categories.isUndefined() && !categories.isArray()) return QStringLiteral("bad response: invalid categories");
            for (const auto c : categories.toArray()) {
                const auto category = c.toObject();
                const QString id = category.value("id").toString();
                if (id.isEmpty()) return QStringLiteral("bad response: missing category id");
                s.categories << qMakePair(id, category.value("label").toString(id));
            }
            out << s;
        }
        done(Result<QList<GReaderSubscription>>::success(out));
        return QString();
    }, [done](int, const QString& problem) { done(Result<QList<GReaderSubscription>>::failure(problem)); });
}

void FreshRssClient::streamItemIds(const QString& stream, const QString& excludeTag, int n, const QString& continuation, Callback<GReaderIds> done) {
    Params q{{"s", stream}};
    if (!excludeTag.isEmpty()) q.append({"xt", excludeTag});
    q.append({"n", QString::number(n)});
    if (!continuation.isEmpty()) q.append({"c", continuation});
    q.append({"output", QStringLiteral("json")});
    get("/reader/api/0/stream/items/ids", q, [done](const QByteArray& body) {
        QJsonObject root;
        if (QString err = parseJson(body, "itemRefs", root); !err.isEmpty()) return err;
        GReaderIds out;
        for (const auto v : root.value("itemRefs").toArray()) {
            const QString id = itemId(v.toObject().value("id"));
            if (id.isEmpty()) return QStringLiteral("bad response: invalid item reference");
            out.ids << id;
        }
        out.continuation = root.value("continuation").toVariant().toString();
        done(Result<GReaderIds>::success(out));
        return QString();
    }, [done](int, const QString& problem) { done(Result<GReaderIds>::failure(problem)); });
}

GReaderItem FreshRssClient::parseItem(const QJsonObject& o) {
    GReaderItem it;
    it.id = itemId(o.value("id"));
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

QString FreshRssClient::parseItems(const QJsonObject& root, QList<GReaderItem>& items) {
    for (const auto v : root.value("items").toArray()) {
        auto item = parseItem(v.toObject());
        if (item.id.isEmpty() || item.feedStreamId.isEmpty()) return QStringLiteral("bad response: incomplete item");
        items << std::move(item);
    }
    return {};
}

void FreshRssClient::streamContents(const QString& stream, qint64 olderThan, int n, const QString& continuation, Callback<GReaderContents> done) {
    Params q;
    if (olderThan > 0) q.append({"ot", QString::number(olderThan)});
    q.append({"n", QString::number(n)});
    if (!continuation.isEmpty()) q.append({"c", continuation});
    q.append({"output", QStringLiteral("json")});
    const QString path = "/reader/api/0/stream/contents/" + QString::fromLatin1(QUrl::toPercentEncoding(stream, "/"));
    get(path, q, [done](const QByteArray& body) {
        QJsonObject root;
        if (QString err = parseJson(body, "items", root); !err.isEmpty()) return err;
        GReaderContents out;
        if (QString err = parseItems(root, out.items); !err.isEmpty()) return err;
        out.continuation = root.value("continuation").toVariant().toString();
        done(Result<GReaderContents>::success(out));
        return QString();
    }, [done](int, const QString& problem) { done(Result<GReaderContents>::failure(problem)); });
}

void FreshRssClient::itemContents(const QStringList& longIds, Callback<QList<GReaderItem>> done) {
    itemContentsStep(std::make_shared<QStringList>(longIds), std::make_shared<QList<GReaderItem>>(), std::move(done));
}

void FreshRssClient::itemContentsStep(std::shared_ptr<QStringList> remaining, std::shared_ptr<QList<GReaderItem>> acc, Callback<QList<GReaderItem>> done) {
    if (remaining->isEmpty()) { done(Result<QList<GReaderItem>>::success(*acc)); return; }
    const QStringList batch = remaining->mid(0, 100);
    remaining->erase(remaining->begin(), remaining->begin() + batch.size());
    Params form;
    for (const auto& id : batch) form.append({"i", id});
    post("/reader/api/0/stream/items/contents", form, [this, remaining, acc, done](const QByteArray& body) {
        QJsonObject root;
        if (QString err = parseJson(body, "items", root); !err.isEmpty()) return err;
        // Each POST asks for one explicit batch, with no follow-up cursor.
        if (!root.value("continuation").toVariant().toString().isEmpty())
            return QStringLiteral("bad response: incomplete item contents");
        if (QString err = parseItems(root, *acc); !err.isEmpty()) return err;
        itemContentsStep(remaining, acc, done);
        return QString();
    }, [done](int, const QString& problem) { done(Result<QList<GReaderItem>>::failure(problem)); }, {{"output", "json"}});
}

void FreshRssClient::withWriteToken(std::function<void(const QString&)> use, Callback<Unit> fail) {
    if (!m_writeToken.isEmpty()) { use(m_writeToken); return; }
    get("/reader/api/0/token", {}, [this, use](const QByteArray& body) {
        // A single printable word: anything else (an HTML page from a captive portal) is not a token.
        static const QRegularExpression kToken(QStringLiteral("^[\\x21-\\x7e]{1,256}$"));
        const QString token = QString::fromUtf8(body).trimmed();
        if (!kToken.match(token).hasMatch()) return QStringLiteral("bad response: no write token");
        m_writeToken = token;
        use(m_writeToken);
        return QString();
    }, [fail](int, const QString& problem) { fail(Result<Unit>::failure(problem)); });
}

void FreshRssClient::postEdit(const QString& path, Params form, Callback<Unit> done, bool retried) {
    withWriteToken([this, path, form, done, retried](const QString& token) mutable {
        form.removeIf([](const QPair<QString, QString>& p) { return p.first == "T"; });
        form.append({"T", token});
        post(path, form, [done](const QByteArray& body) {
            // FreshRSS answers "OK" even when it matched nothing; any other 2xx body is not FreshRSS saying yes.
            const auto response = body.trimmed();
            if (response.isEmpty()) return QStringLiteral("bad response: expected OK, got an empty body");
            if (response != "OK") return QStringLiteral("bad response: expected OK");
            done(Result<Unit>::success(Unit{}));
            return QString();
        }, [this, path, form, done, retried](int status, const QString& problem) {
            if (status == 401 && !retried) { m_writeToken.clear(); postEdit(path, form, done, true); return; }
            done(Result<Unit>::failure(problem));
        });
    }, done);
}

void FreshRssClient::editSubscription(const SubscriptionChange& change, const QString& removeLabel, Callback<Unit> done) {
    using Kind = SubscriptionChange::Kind;
    // Categories are labels. FreshRSS renames or deletes a category before trying a tag of the same name.
    if (change.kind == Kind::RenameFolder) {
        postEdit("/reader/api/0/rename-tag", {{"s", change.folderRemoteId}, {"dest", "user/-/label/" + change.title}},
                 std::move(done), false);
        return;
    }
    if (change.kind == Kind::RemoveFolder) {
        postEdit("/reader/api/0/disable-tag", {{"s", change.folderRemoteId}}, std::move(done), false);
        return;
    }
    const bool add = change.kind == Kind::Subscribe;
    Params form{{"ac", add ? "subscribe" : change.kind == Kind::Unsubscribe ? "unsubscribe" : "edit"},
                {"s", add ? "feed/" + change.url : change.feedRemoteId}};
    if (!change.title.isEmpty()) form.append({"t", change.title});
    if (!change.folderRemoteId.isEmpty()) form.append({"a", change.folderRemoteId});
    // Without a destination, FreshRSS moves the feed to its default category.
    else if (!removeLabel.isEmpty()) form.append({"r", removeLabel});
    postEdit("/reader/api/0/subscription/edit", form, std::move(done), false);
}

void FreshRssClient::editTag(const QStringList& longIds, const QString& addTag, const QString& removeTag, Callback<Unit> done) {
    Params form;
    for (const auto& id : longIds) form.append({"i", id});
    if (!addTag.isEmpty()) form.append({"a", addTag});
    if (!removeTag.isEmpty()) form.append({"r", removeTag});
    postEdit("/reader/api/0/edit-tag", form, std::move(done), false);
}

void FreshRssClient::markAllAsRead(const QString& stream, qint64 cutoffSecs, Callback<Unit> done) {
    postEdit("/reader/api/0/mark-all-as-read", {{"s", stream}, {"ts", QString::number(cutoffSecs) + "000000"}}, std::move(done), false);
}

}
