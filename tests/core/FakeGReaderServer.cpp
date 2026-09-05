#include "FakeGReaderServer.h"
#include <QJsonDocument>
#include <QUrlQuery>
#include <algorithm>
#include <limits>

static QHash<QString, QStringList> formValues(const QString& body) {
    QHash<QString, QStringList> out;
    for (const auto& pair : QUrlQuery(body).queryItems(QUrl::FullyDecoded)) out[pair.first] << pair.second;
    return out;
}

FakeGReaderServer::FakeGReaderServer(QObject* parent) : QObject(parent) {
    const auto h = [this](const FakeHttpServer::Request& r) { return handle(r); };
    for (const char* path : {"/api/greader.php/accounts/ClientLogin", "/api/greader.php/reader/api/0/token",
                             "/api/greader.php/reader/api/0/subscription/list", "/api/greader.php/reader/api/0/stream/items/ids",
                             "/api/greader.php/reader/api/0/stream/items/contents", "/api/greader.php/reader/api/0/edit-tag",
                             "/api/greader.php/reader/api/0/mark-all-as-read",
                             "/api/greader.php/reader/api/0/stream/contents/user/-/state/com.google/reading-list"})
        m_http.route(QString::fromLatin1(path), h);
}

bool FakeGReaderServer::authorized(const FakeHttpServer::Request& req) const {
    return req.headers.value("authorization") == "GoogleLogin auth=" + validToken;
}

static QJsonObject itemJson(const FakeGReaderServer::Item& it) {
    QJsonArray cats;
    if (it.read) cats << "user/-/state/com.google/read";
    if (it.starred) cats << "user/-/state/com.google/starred";
    for (const auto& l : it.labels) cats << ("user/-/label/" + l);
    return {{"id", it.longId}, {"title", it.title}, {"published", it.published}, {"author", it.author},
            {"canonical", QJsonArray{QJsonObject{{"href", it.url}}}}, {"alternate", QJsonArray{QJsonObject{{"href", it.url}}}},
            {"summary", QJsonObject{{"content", it.content}}}, {"origin", QJsonObject{{"streamId", it.feedStreamId}}}, {"categories", cats}};
}

FakeHttpServer::Response FakeGReaderServer::handle(const FakeHttpServer::Request& req) {
    FakeHttpServer::Response res;
    const QString path = req.path.mid(QString("/api/greader.php").size());
    const auto query = QUrlQuery(req.query);
    const auto form = formValues(QString::fromUtf8(req.body));
    auto json = [&](const QJsonObject& o) { res.body = QJsonDocument(o).toJson(QJsonDocument::Compact); res.headers["Content-Type"] = "application/json"; return res; };

    if (path == "/accounts/ClientLogin") {
        ++loginCalls;
        if (form.value("Email").value(0) == email && form.value("Passwd").value(0) == password) { res.body = "SID=x\nLSID=y\nAuth=" + validToken.toUtf8() + "\n"; return res; }
        res.status = 401; res.body = "Error=BadAuthentication"; return res;
    }
    if (!authorized(req)) { res.status = 401; res.body = "Unauthorized"; return res; }
    if (!overridePath.isEmpty() && path == overridePath) {
        res.status = overrideStatus; res.body = overrideBody;
        overridePath.clear(); overrideStatus = 200;
        return res;
    }
    if (path == "/reader/api/0/token") { ++tokenCalls; res.body = writeToken.toUtf8(); return res; }
    if (path == "/reader/api/0/subscription/list") {
        QJsonArray subs;
        for (const auto& s : subscriptions) {
            QJsonArray cats; for (const auto& c : s.categories) cats << QJsonObject{{"id", c.first}, {"label", c.second}};
            subs << QJsonObject{{"id", s.id}, {"title", s.title}, {"url", s.url}, {"htmlUrl", s.htmlUrl}, {"categories", cats}};
        }
        return json({{"subscriptions", subs}});
    }
    if (path == "/reader/api/0/stream/items/ids") {
        const QString s = query.queryItemValue("s"), xt = query.queryItemValue("xt");
        const int n = query.queryItemValue("n").isEmpty() ? std::numeric_limits<int>::max() : query.queryItemValue("n").toInt();
        QList<Item> matched;
        for (const auto& it : items) {
            const bool inStream = s.endsWith("reading-list") || (s.endsWith("starred") && it.starred);
            const bool excluded = xt.endsWith("/read") && it.read;
            if (inStream && !excluded) matched << it;
        }
        std::sort(matched.begin(), matched.end(), [](const Item& a, const Item& b) { return a.published > b.published; });
        if (matched.size() > n) matched = matched.mid(0, n);
        QJsonArray refs;
        for (const auto& it : matched) refs << QJsonObject{{"id", QString::number(it.longId.right(16).toULongLong(nullptr, 16))}};
        return json({{"itemRefs", refs}});
    }
    if (path == "/reader/api/0/stream/items/contents") {
        QJsonArray out;
        for (const auto& id : form.value("i")) for (const auto& it : items) if (it.longId == id) out << itemJson(it);
        return json({{"items", out}});
    }
    if (path.startsWith("/reader/api/0/stream/contents/")) {
        const qint64 ot = query.queryItemValue("ot").toLongLong();
        const int n = query.queryItemValue("n").isEmpty() ? std::numeric_limits<int>::max() : query.queryItemValue("n").toInt();
        const int offset = query.queryItemValue("c").isEmpty() ? 0 : query.queryItemValue("c").toInt();
        QList<Item> matched;
        for (const auto& it : items) if (it.published >= ot) matched << it;
        std::sort(matched.begin(), matched.end(), [](const Item& a, const Item& b) { return a.published > b.published; });
        const QList<Item> page = matched.mid(offset, n);
        QJsonArray out;
        for (const auto& it : page) out << itemJson(it);
        const QString continuation = (offset + page.size() < matched.size()) ? QString::number(offset + page.size()) : QString();
        return json({{"items", out}, {"continuation", continuation}});
    }
    if (path == "/reader/api/0/edit-tag" || path == "/reader/api/0/mark-all-as-read") {
        if (form.value("T").value(0) != writeToken || rejectWriteTokenOnce) { rejectWriteTokenOnce = false; res.status = 401; res.body = "Unauthorized"; return res; }
        if (path == "/reader/api/0/edit-tag") {
            const QStringList ids = form.value("i");
            for (const auto& tag : form.value("a")) { editCalls << "add:" + tag + "|" + ids.join(","); for (auto& it : items) if (ids.contains(it.longId)) { if (tag.endsWith("/read")) it.read = true; if (tag.endsWith("/starred")) it.starred = true; } }
            for (const auto& tag : form.value("r")) { editCalls << "remove:" + tag + "|" + ids.join(","); for (auto& it : items) if (ids.contains(it.longId)) { if (tag.endsWith("/read")) it.read = false; if (tag.endsWith("/starred")) it.starred = false; } }
        } else {
            markAllCalls << form.value("s").value(0) + "|" + form.value("ts").value(0);
        }
        res.body = "OK"; return res;
    }
    res.status = 404; return res;
}
