#include "FakeMinifluxServer.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrlQuery>
#include <algorithm>

namespace {
FakeHttpServer::Response json(int status, const QJsonValue& value) {
    const auto doc = value.isArray() ? QJsonDocument(value.toArray()) : QJsonDocument(value.toObject());
    return {status, doc.toJson(QJsonDocument::Compact), {{"Content-Type", "application/json"}}};
}
FakeHttpServer::Response error(int status, const QString& message) {
    return json(status, QJsonObject{{"error_message", message}});
}
QList<qint64> sorted(const QSet<qint64>& ids) {
    QList<qint64> list(ids.cbegin(), ids.cend());
    std::sort(list.begin(), list.end());
    return list;
}
}

bool FakeMinifluxServer::feedHeld() const {
    // Every entry belongs to feed 3, and Miniflux deletes entries with their feed.
    return std::any_of(feeds.cbegin(), feeds.cend(), [](const Feed& f) { return f.id == 3; });
}

int FakeMinifluxServer::feedCount(qint64 category) const {
    return int(std::count_if(feeds.cbegin(), feeds.cend(), [category](const Feed& f) { return f.category == category; }));
}

FakeMinifluxServer::FakeMinifluxServer() {
    auto entry = [this](qint64 id) {
        return QJsonObject{{"id", id}, {"feed_id", 3}, {"title", "News"}, {"url", "https://example.test/post"},
            {"status", unread.contains(id) ? "unread" : "read"}, {"starred", starred.contains(id)},
            {"content", stored}, {"feed", QJsonObject{{"id", 3}, {"crawler", crawler}}}, {"published_at", id == 1 ? "2010-01-01T00:00:00Z" : "2026-12-17T00:01:00+01:00"}};
    };
    auto handle = [this, entry](const Request& req) -> Response {
        if (!req.path.startsWith("/reader/v1/")) return {404, "not found", {}};
        if (req.headers.value("x-auth-token") != key) return {401, key.toUtf8(), {}};
        if (req.method != "GET") return write(req);
        const auto path = req.path.mid(QStringLiteral("/reader/v1/").size());
        if (path == "me")
            return {200, QJsonDocument(QJsonObject{{"id", user}, {"username","reader"}}).toJson(), {}};
        if (path == "categories") {
            QJsonArray rows;
            for (auto it = categories.cbegin(); it != categories.cend(); ++it)
                rows.append(QJsonObject{{"id", it.key()}, {"title", it.value()}, {"feed_count", feedCount(it.key())}});
            return json(200, rows);
        }
        if (path == "feeds") {
            QJsonArray rows;
            for (const auto& f : feeds)
                rows.append(QJsonObject{{"id", f.id}, {"title", f.title}, {"category", QJsonObject{{"id", f.category}}},
                                        {"feed_url", f.url}});
            return json(200, omitFeed ? QJsonArray{} : rows);
        }
        const auto parts = path.split('/');
        if (parts.value(0) == "entries" && parts.size() >= 2) {
            const auto id = parts[1].toLongLong();
            if (!entryIds().contains(id) || !feedHeld()) return error(404, "resource not found");
            if (parts.size() == 2) return json(200, entry(id));
            if (parts.size() == 3 && parts[2] == "fetch-content") return {fullTextStatus, fullText, {}};
            return {404, "404 page not found", {}};
        }
        if (path != "entries") return {404, "404 page not found", {}};

        const QUrlQuery q(req.query);
        const int offset = q.queryItemValue("offset").toInt();
        const bool starredOnly = q.queryItemValue("starred") == "true";
        if (starredOnly && omitStars) return {200, R"({"total":0,"entries":[]})", {}};
        const bool unreadOnly = q.queryItemValue("status") == "unread";
        const QList<qint64> ids = !feedHeld() ? QList<qint64>{} : starredOnly ? sorted(starred) : unreadOnly ? sorted(unread)
                                                                            : QList<qint64>{21, 22, 9007199254740993LL};
        if (onPage) onPage();
        if (offset > 0) {
            ++secondPages;
            if (interrupted) return {500, key.toUtf8(), {}};
        }
        QJsonArray page;
        for (auto id : ids.mid(offset, 1)) {
            auto row = entry(id);
            if (brokenUrl && id == 1) row.remove("url");
            if (id == 21 && ((conflict == 1 && unreadOnly) || (conflict == 2 && starredOnly)))
                row["url"] = "https://other.test/post";
            if (id == 21 && conflict == 3 && starredOnly) row.remove("published_at");
            page.append(row);
        }
        return {200, QJsonDocument(QJsonObject{{"entries",page},{"total",ids.size()}}).toJson(), {}};
    };
    for (const char* path : {"me","categories","feeds","entries"}) route("/reader/v1/" + QString(path), handle);
    fallback = handle;
}

FakeHttpServer::Response FakeMinifluxServer::write(const Request& req) {
    writes.append(req);
    if (rejectWrites) return error(rejectWrites, "unavailable");
    if (const int status = refuse ? refuse(req) : 0; status < 0) return {200, " ", {}, 100};
    else if (status) return error(status, "The feed title cannot be used.");
    const auto parts = req.path.mid(QStringLiteral("/reader/v1/").size()).split('/');
    const auto body = QJsonDocument::fromJson(req.body).object();
    const auto id = parts.value(1).toLongLong();
    auto feed = std::find_if(feeds.begin(), feeds.end(), [id](const Feed& f) { return f.id == id; });
    auto categoryTaken = [this](const QString& title, qint64 except) {
        for (auto it = categories.cbegin(); it != categories.cend(); ++it)
            if (it.key() != except && it.value().compare(title, Qt::CaseInsensitive) == 0) return true;
        return false;
    };
    Response applied{204, {}, {}};
    if (req.method == "PUT" && parts == QStringList{"entries"}) {
        const auto status = body.value("status").toString();
        const auto ids = body.value("entry_ids").toArray();
        if (ids.isEmpty() || (status != "read" && status != "unread")) return error(400, "invalid entry status");
        for (const auto& value : ids) {
            if (status == "read") unread.remove(value.toInteger());
            else if (entryIds().contains(value.toInteger())) unread.insert(value.toInteger());
        }
    } else if (req.method == "PUT" && parts.size() == 3 && parts[0] == "entries" && parts[2] == "bookmark") {
        if (!entryIds().contains(id) || !feedHeld()) return error(500, "store: nothing has been updated");
        if (!starred.remove(id)) starred.insert(id);
        ++toggles;
    } else if (req.method == "POST" && parts == QStringList{"feeds"}) {
        const auto url = body.value("feed_url").toString();
        auto category = body.value("category_id").toInteger();
        if (!category && !categories.isEmpty()) {
            category = categories.firstKey();
            for (auto it = categories.cbegin(); it != categories.cend(); ++it)
                if (it.value() < categories.value(category)) category = it.key();
        }
        if (url.isEmpty()) return error(400, "The URL and the category are mandatory.");
        if (std::any_of(feeds.cbegin(), feeds.cend(), [&](const Feed& f) { return f.url == url; }))
            return error(400, "This feed already exists.");
        if (!categories.contains(category)) return error(400, "This category does not exist or does not belong to this user.");
        // A duplicate found only after following redirects is a server error, like a feed that cannot be fetched.
        const auto stored = redirects.value(url, url);
        if (stored != url && std::any_of(feeds.cbegin(), feeds.cend(), [&](const Feed& f) { return f.url == stored; }))
            return error(500, "This feed already exists.");
        const auto created = nextId++;
        feeds.append({created, "New feed", stored, category});
        applied = json(201, QJsonObject{{"feed_id", created}});
    } else if (parts.size() == 2 && parts[0] == "feeds" && (req.method == "PUT" || req.method == "DELETE")) {
        if (feed == feeds.end()) return error(404, "resource not found");
        if (req.method == "DELETE") {
            feeds.erase(feed);
        } else {
            if (body.contains("title") && body.value("title").toString().isEmpty()) return error(400, "The feed title cannot be empty.");
            if (body.contains("category_id") && !categories.contains(body.value("category_id").toInteger()))
                return error(400, "This category does not exist or does not belong to this user.");
            if (body.contains("title")) feed->title = body.value("title").toString();
            if (body.contains("category_id")) feed->category = body.value("category_id").toInteger();
            applied = json(201, QJsonObject{{"id", feed->id}, {"title", feed->title}});
        }
    } else if (req.method == "POST" && parts == QStringList{"categories"}) {
        const auto title = body.value("title").toString();
        if (title.isEmpty()) return error(400, "The title is mandatory.");
        if (categoryTaken(title, 0)) return error(400, "This category already exists.");
        const auto created = nextId++;
        categories.insert(created, title);
        applied = json(201, QJsonObject{{"id", created}, {"title", title}, {"user_id", user}});
    } else if (parts.size() == 2 && parts[0] == "categories" && (req.method == "PUT" || req.method == "DELETE")) {
        if (!categories.contains(id)) return error(404, "resource not found");
        if (req.method == "DELETE") {
            // Miniflux deletes the category's feeds and their entries with it.
            categories.remove(id);
            feeds.removeIf([id](const Feed& f) { return f.category == id; });
        } else {
            const auto title = body.value("title").toString();
            if (title.isEmpty()) return error(400, "The title is mandatory.");
            if (categoryTaken(title, id)) return error(400, "This category already exists.");
            categories[id] = title;
            applied = json(201, QJsonObject{{"id", id}, {"title", title}});
        }
    } else {
        return {405, "Method Not Allowed", {}};
    }
    if (onWrite) onWrite(req);
    if (stallAfterApply && stallAfterApply(req)) return {200, " ", {}, 100};
    if (statusAfterApply) return error(statusAfterApply, "gateway timeout");
    return applied;
}
