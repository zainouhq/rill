#pragma once
#include "FakeHttpServer.h"
#include <QMap>
#include <QSet>

class FakeMinifluxServer : public FakeHttpServer {
public:
    FakeMinifluxServer();
    QString endpoint() const { return baseUrl() + "/reader"; }
    QString key = "synthetic-token";
    int user = 7;
    bool interrupted = false;
    bool omitStars = false;
    int conflict = 0;
    bool brokenUrl = false;
    bool omitFeed = false;
    int secondPages = 0;
    std::function<void()> onPage;

    // Mutable server state. Listings and write endpoints share it.
    QSet<qint64> unread{21, 22}, starred{1, 21};
    struct Feed { qint64 id = 0; QString title, url; qint64 category = 0; };
    QList<Feed> feeds{{3, "Daily", "https://example.test/rss", 2}};
    QMap<qint64, QString> categories{{2, "News"}};
    qint64 nextId = 100;
    QHash<QString, QString> redirects;   // requested feed address -> the one Miniflux ends up at and stores
    int toggles = 0;                 // applied bookmark toggles
    QList<Request> writes;           // every PUT, POST and DELETE, applied or rejected
    QString stored = "<p>Article</p>";   // the server's current copy of each entry's content
    bool crawler = false;                // the feed's "fetch original content" setting
    QByteArray fullText = R"({"content":"<article><p>Full story from the server.</p></article>"})";
    int fullTextStatus = 200;
    // After a write is applied: stall the reply (lost reply) or answer with this status.
    std::function<bool(const Request&)> stallAfterApply;
    int statusAfterApply = 0;
    int rejectWrites = 0;            // answer writes with this status without applying them (offline)
    // Per request, before applying: a status to refuse with, -1 to stall without applying (lost request), 0 to go on.
    std::function<int(const Request&)> refuse;
    std::function<void(const Request&)> onWrite;   // runs after a write is applied, before the reply

    QList<qint64> entryIds() const { return {1, 21, 22, 9007199254740993LL}; }
    int feedCount(qint64 category) const;
    bool feedHeld() const;           // feed 3, which owns every entry, is still subscribed

private:
    Response write(const Request& req);
};
