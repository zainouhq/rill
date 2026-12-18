#include "FakeMinifluxServer.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrlQuery>

FakeMinifluxServer::FakeMinifluxServer() {
    auto handle = [this](const Request& req) -> Response {
        if (req.method != "GET" || req.headers.value("x-auth-token") != key)
            return {401, key.toUtf8(), {}};
        if (req.path.endsWith("/me"))
            return {200, QJsonDocument(QJsonObject{{"id", user}, {"username","reader"}}).toJson(), {}};
        if (req.path.endsWith("/categories"))
            return {200, R"([{"id":2,"title":"News","feed_count":1}])", {}};
        if (req.path.endsWith("/feeds"))
            return {200, omitFeed ? "[]" : R"([{"id":3,"title":"Daily","category":{"id":2},"feed_url":"https://example.test/rss"}])", {}};

        const QUrlQuery q(req.query);
        const int offset = q.queryItemValue("offset").toInt();
        const bool starred = q.queryItemValue("starred") == "true";
        if (starred && omitStars) return {200, R"({"total":0,"entries":[]})", {}};
        const bool unread = q.queryItemValue("status") == "unread";
        const QList<qint64> ids = starred ? QList<qint64>{1, 21} : unread ? QList<qint64>{21, 22}
                                                                          : QList<qint64>{21, 22, 9007199254740993LL};
        if (onPage) onPage();
        if (offset > 0) {
            ++secondPages;
            if (interrupted) return {500, key.toUtf8(), {}};
        }
        QJsonArray page;
        for (auto id : ids.mid(offset, 1)) {
            QJsonObject entry{{"id", id}, {"feed_id",3}, {"title","News"}, {"url","https://example.test/post"},
                {"status", id == 21 || id == 22 ? "unread" : "read"}, {"starred", id == 1 || id == 21},
                {"content","<p>Article</p>"}, {"published_at", id == 1 ? "2010-01-01T00:00:00Z" : "2026-12-17T00:01:00+01:00"}};
            if (brokenUrl && id == 1) entry.remove("url");
            if (id == 21 && ((conflict == 1 && unread) || (conflict == 2 && starred)))
                entry["url"] = "https://other.test/post";
            if (id == 21 && conflict == 3 && starred) entry.remove("published_at");
            page.append(entry);
        }
        return {200, QJsonDocument(QJsonObject{{"entries",page},{"total",ids.size()}}).toJson(), {}};
    };
    for (const char* path : {"me","categories","feeds","entries"}) route("/reader/v1/" + QString(path), handle);
}
