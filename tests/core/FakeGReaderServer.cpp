#include "FakeGReaderServer.h"
#include <QJsonDocument>
#include <algorithm>
#include <limits>

// Decodes a query string or form body the way PHP does: '+' is a space, then %XX escapes. (QUrlQuery keeps '+',
// which would hide a client that leaves it unescaped.)
static QHash<QString, QStringList> formValues(const QByteArray& encoded) {
    QHash<QString, QStringList> out;
    const auto decode = [](QByteArray s) { return QString::fromUtf8(QByteArray::fromPercentEncoding(s.replace('+', ' '))); };
    for (const auto& pair : encoded.split('&')) {
        if (pair.isEmpty()) continue;
        const int eq = pair.indexOf('=');
        out[decode(pair.left(eq < 0 ? pair.size() : eq))] << (eq < 0 ? QString() : decode(pair.mid(eq + 1)));
    }
    return out;
}

static qint64 crawlTime(const FakeGReaderServer::Item& it) { return it.crawled ? it.crawled : it.published; }
static QString shortId(const FakeGReaderServer::Item& it) { return QString::number(it.longId.right(16).toULongLong(nullptr, 16)); }
static bool inStream(const FakeGReaderServer::Item& it, const QString& stream) {
    if (stream.endsWith("/state/com.google/reading-list")) return true;
    if (stream.endsWith("/state/com.google/starred")) return it.starred;
    if (stream.startsWith("user/-/label/")) return it.labels.contains(stream.mid(13));
    return it.feedStreamId == stream;
}
static void newestFirst(QList<FakeGReaderServer::Item>& items) {
    std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return crawlTime(a) > crawlTime(b); });
}

FakeGReaderServer::FakeGReaderServer(QObject* parent) : QObject(parent) {
    const auto h = [this](const FakeHttpServer::Request& r) { return handle(r); };
    for (const char* path : {"/api/greader.php/accounts/ClientLogin", "/api/greader.php/reader/api/0/token",
                             "/api/greader.php/reader/api/0/subscription/edit",
                             "/api/greader.php/reader/api/0/rename-tag", "/api/greader.php/reader/api/0/disable-tag",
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
    const auto params = formValues(req.query.toLatin1());
    const auto form = formValues(req.body);
    const auto param = [&](const char* key) { return params.value(QString::fromLatin1(key)).value(0); };
    auto json = [&](const QJsonObject& o) { res.body = QJsonDocument(o).toJson(QJsonDocument::Compact); res.headers["Content-Type"] = "application/json"; return res; };

    if (path == "/accounts/ClientLogin") {
        ++loginCalls;
        if (form.value("Email").value(0) == email && form.value("Passwd").value(0) == password) { res.body = "SID=x\nLSID=y\nAuth=" + validToken.toUtf8() + "\n"; return res; }
        res.status = 401; res.body = "Error=BadAuthentication"; return res;
    }
    if (!authorized(req)) { res.status = 401; res.body = "Unauthorized"; return res; }
    if (!overridePath.isEmpty() && path == overridePath && overrideSkip-- <= 0) {
        res.status = overrideStatus; res.body = overrideBody; res.headers = overrideHeaders;
        overridePath.clear(); overrideStatus = 200; overrideSkip = 0; overrideBody.clear(); overrideHeaders.clear();
        return res;
    }
    if (path == "/reader/api/0/token") { ++tokenCalls; res.body = writeToken.toUtf8(); return res; }
    if (path == "/reader/api/0/subscription/list") {
        if (listStatus != 200) { res.status = listStatus; return res; }
        QJsonArray subs;
        for (const auto& s : subscriptions) {
            QJsonArray cats; for (const auto& c : s.categories) cats << QJsonObject{{"id", c.first}, {"label", c.second}};
            // FreshRSS lists titles through escapeToUnicodeAlternative().
            QString title = s.title;
            for (const auto& [from, to] : QList<std::pair<QString, QString>>{{"&", "＆"}, {"<", "＜"}, {">", "＞"}, {"'", "’"},
                                                                             {"\"", "＂"}, {"^", "＾"}, {"?", "？"}, {"\\", "＼"},
                                                                             {"/", "／"}, {",", "，"}, {";", "；"}})
                title.replace(from, to);
            subs << QJsonObject{{"id", s.id}, {"title", title}, {"url", s.url}, {"htmlUrl", s.htmlUrl}, {"categories", cats}};
        }
        return json({{"subscriptions", subs}});
    }
    if (path == "/reader/api/0/stream/items/ids") {
        const QString s = param("s"), xt = param("xt"), c = param("c");
        const int n = param("n").isEmpty() ? std::numeric_limits<int>::max() : param("n").toInt();
        QList<Item> matched;
        for (const auto& it : items) if (inStream(it, s) && !(xt.endsWith("/read") && it.read)) matched << it;
        newestFirst(matched);
        // Like FreshRSS: the continuation is the last id of a full page, and the next page starts after it.
        qsizetype start = 0;
        if (!c.isEmpty()) {
            start = matched.size();
            for (qsizetype i = 0; i < matched.size(); ++i) if (shortId(matched[i]) == c) { start = i + 1; break; }
        }
        const QList<Item> page = matched.mid(start, n);
        QJsonArray refs;
        for (const auto& it : page) refs << QJsonObject{{"id", shortId(it)}};
        QJsonObject out{{"itemRefs", refs}};
        if (!page.isEmpty() && page.size() >= n) out["continuation"] = shortId(page.last());
        return json(out);
    }
    if (path == "/reader/api/0/stream/items/contents") {
        QJsonArray out;
        for (const auto& id : form.value("i")) for (const auto& it : items) if (it.longId == id) out << itemJson(it);
        return json({{"items", out}});
    }
    if (path.startsWith("/reader/api/0/stream/contents/")) {
        const qint64 ot = param("ot").toLongLong();
        const int n = param("n").isEmpty() ? std::numeric_limits<int>::max() : param("n").toInt();
        const int offset = param("c").isEmpty() ? 0 : param("c").toInt();
        QList<Item> matched;
        for (const auto& it : items) if (crawlTime(it) >= ot) matched << it;
        newestFirst(matched);
        const QList<Item> page = matched.mid(offset, n);
        QJsonArray out;
        for (const auto& it : page) out << itemJson(it);
        const QString continuation = (offset + page.size() < matched.size()) ? QString::number(offset + page.size()) : QString();
        return json({{"items", out}, {"continuation", continuation}});
    }
    if (path == "/reader/api/0/subscription/edit" || path == "/reader/api/0/edit-tag" || path == "/reader/api/0/mark-all-as-read"
        || path == "/reader/api/0/rename-tag" || path == "/reader/api/0/disable-tag") {
        if (form.value("T").value(0) != writeToken || rejectWriteTokenOnce) { rejectWriteTokenOnce = false; res.status = 401; res.body = "Unauthorized"; return res; }
        if (path == "/reader/api/0/subscription/edit") {
            ++subscriptionWrites;
            const auto stream = form.value("s").value(0), action = form.value("ac").value(0);
            const auto title = form.value("t").value(0), label = form.value("a").value(0);
            if (action == "subscribe" && beforeSubscribe) beforeSubscribe(stream.mid(5));
            if (action == "subscribe" && loseSubscribe.contains(stream.mid(5))) { res.status = 504; return res; }
            if (action == "subscribe" && rejectSubscribe.contains(stream.mid(5))) {
                res.status = 400; res.body = "Bad Request!"; return res;
            }
            if (action == "subscribe" && stream.startsWith("feed/")) {
                const auto url = !subscribeStoresUrl.isEmpty() ? subscribeStoresUrl : redirects.value(stream.mid(5), stream.mid(5));
                // FreshRSS refuses an address it already has, before and after following redirects.
                for (const auto& known : std::as_const(subscriptions))
                    if (known.url == url || known.url == stream.mid(5)) { res.status = 400; res.body = "Bad Request!"; return res; }
                Subscription added{"feed/" + url, title, url, {}, {}};
                // Like FreshRSS: the label names an existing category regardless of case, or a new one.
                if (label.startsWith("user/-/label/")) {
                    added.categories = {{label, label.mid(13)}};
                    for (const auto& other : std::as_const(subscriptions))
                        for (const auto& existing : other.categories)
                            if (existing.first.compare(label, labelCase) == 0) added.categories = {existing};
                }
                subscriptions.append(added);
            }
            else if (action == "unsubscribe")
                subscriptions.removeIf([&](const Subscription& sub) { return sub.id == stream; });
            else if (action == "edit") {
                for (auto& sub : subscriptions) if (sub.id == stream) {
                    if (!title.isEmpty()) sub.title = title;
                    if (label.isEmpty() && form.value("r").value(0).startsWith("user/-/label/")) sub.categories = {defaultCategory};
                    if (label.isEmpty()) continue;
                    // FreshRSS on MySQL finds an existing category by name regardless of case.
                    auto category = std::pair{label, label.mid(13)};
                    for (const auto& other : std::as_const(subscriptions))
                        for (const auto& existing : other.categories)
                            if (existing.first.compare(label, labelCase) == 0) category = existing;
                    sub.categories = {category};
                }
            }
            if (onSubscriptionEdit) onSubscriptionEdit();
            res.status = editStatus;
            res.body = editReply;
            return res;
        }
        if (path == "/reader/api/0/rename-tag" || path == "/reader/api/0/disable-tag") {
            // Like FreshRSS: only categories in use here, matched by name (regardless of case on MySQL).
            ++subscriptionWrites;
            const auto from = form.value("s").value(0), dest = form.value("dest").value(0);
            bool found = false;
            for (auto& sub : subscriptions) for (auto& category : sub.categories) {
                if (category.first.compare(from, labelCase) != 0) continue;
                found = true;
                if (path.endsWith("rename-tag")) category = {dest, dest.mid(13)};
                else category = defaultCategory;
            }
            if (onSubscriptionEdit) onSubscriptionEdit();
            res.status = found ? editStatus : 400;
            res.body = found ? editReply : QByteArray("Bad Request!");
            return res;
        }
        if (path == "/reader/api/0/edit-tag") {
            const QStringList ids = form.value("i");
            for (const auto& tag : form.value("a")) { editCalls << "add:" + tag + "|" + ids.join(","); for (auto& it : items) if (ids.contains(it.longId)) { if (tag.endsWith("/read")) it.read = true; if (tag.endsWith("/starred")) it.starred = true; } }
            for (const auto& tag : form.value("r")) { editCalls << "remove:" + tag + "|" + ids.join(","); for (auto& it : items) if (ids.contains(it.longId)) { if (tag.endsWith("/read")) it.read = false; if (tag.endsWith("/starred")) it.starred = false; } }
        } else {
            const QString s = form.value("s").value(0);
            const qint64 ts = form.value("ts").value(0).toLongLong();
            markAllCalls << s + "|" + form.value("ts").value(0);
            for (auto& it : items) if (inStream(it, s) && crawlTime(it) * 1000000 <= ts) it.read = true;   // like FreshRSS: entry id <= ts
        }
        res.body = editReply; return res;
    }
    res.status = 404; return res;
}
