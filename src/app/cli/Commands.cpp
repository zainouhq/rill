#include "Commands.h"
#include "store/Store.h"
#include <QCommandLineParser>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTextStream>

namespace {
using namespace rill;

struct Request {
    QString command, path;
    ViewSelector view;
    SearchQuery search;
    std::optional<ArticleCursor> after;
    std::optional<qint64> since;
    qint64 article = 0;
    int limit = ArticlePage::size;
    bool json = false;
};

bool integer(const QString& text, qint64& value) {
    bool ok;
    value = text.toLongLong(&ok);
    return ok && QString::number(value) == text;
}

bool parse(const QStringList& arguments, Request& r) {
    QCommandLineParser parser;
    parser.addOptions({{"db", "Library", "path"}, {"json", "JSON"}, {"account", "Account", "id"},
                       {"scope", "View", "scope"}, {"unread", "Unread"}, {"starred", "Starred"},
                       {"since", "Published since", "seconds"}, {"after", "Page cursor", "cursor"},
                       {"limit", "Page size", "count"}, {"mode", "Search mode", "mode"}});
    if (!parser.parse(arguments)) return false;
    const auto args = parser.positionalArguments();
    r.command = args.value(0);
    const bool search = r.command == "search";
    const bool detail = r.command == "article";
    const bool list = search || r.command == "articles";
    if (args.size() != (search || detail ? 2 : 1)) return false;
    for (const auto& option : parser.optionNames()) {
        if (parser.optionNames().count(option) != 1) return false;
        if (option == "db" || option == "json" || option == "account") continue;
        if (!list || (option == "mode" && !search)) return false;
    }
    r.json = parser.isSet("json");
    r.path = parser.isSet("db") ? parser.value("db")
        : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/rill.db";
    if (r.path.isEmpty()) return false;
    if (parser.isSet("account") && (!integer(parser.value("account"), r.view.accountId) || r.view.accountId <= 0))
        return false;
    if (detail) return integer(args[1], r.article) && r.article > 0;
    if (search) {
        const auto mode = parser.isSet("mode") ? parser.value("mode") : "expanded";
        if (args[1].trimmed().isEmpty() || (mode != "expanded" && mode != "exact")) return false;
        r.search = SearchQuery(args[1], mode == "exact" ? SearchMode::Exact : SearchMode::Expanded);
    }
    if (parser.isSet("unread") && parser.isSet("starred")) return false;
    if (parser.isSet("unread")) r.view.filter = ViewFilter::Unread;
    if (parser.isSet("starred")) r.view.filter = ViewFilter::Starred;
    const auto scope = parser.isSet("scope") ? parser.value("scope") : "all";
    if (scope == "read-later") r.view.kind = ViewKind::ReadLater;
    else if (scope != "all") {
        if (scope.startsWith("feed:")) r.view.kind = ViewKind::Feed;
        else if (scope.startsWith("folder:")) r.view.kind = ViewKind::Folder;
        else return false;
        if (!integer(scope.section(':', 1), r.view.id) || r.view.id <= 0) return false;
    }
    if (parser.isSet("since") && !integer(parser.value("since"), r.since.emplace())) return false;
    if (parser.isSet("limit")) {
        qint64 limit;
        if (!integer(parser.value("limit"), limit) || limit < 1 || limit > 1000) return false;
        r.limit = int(limit);
    }
    if (parser.isSet("after")) {
        const auto parts = parser.value("after").split(':');
        ArticleCursor cursor;
        if (parts.size() != 2 || !integer(parts[0], cursor.publishedAt) || !integer(parts[1], cursor.id)
            || cursor.id <= 0) return false;
        r.after = cursor;
    }
    return true;
}

QString line(QString value) {
    for (auto& ch : value)
        if (ch.category() == QChar::Other_Control) ch = ' ';
    return value;
}

// Read Later uses the full URL as a placeholder before extraction.
QString displayTitle(const QString& title, const QString& url) {
    return title == url ? QStringLiteral("[untitled]") : title;
}

QJsonObject metadata(const ArticleRecord& a) {
    return {{"id", QString::number(a.id)}, {"feedId", QString::number(a.feedId)}, {"title", displayTitle(a.title, a.url)},
            {"publishedAt", a.publishedAt}, {"read", a.isRead}, {"starred", a.isStarred}};
}

bool query(Store& store, const Request& r, QJsonObject& result, QTextStream& text) {
    const auto account = r.view.accountId;
    if (account && !store.account(account)) return false;
    if (r.command == "status") {
        const auto count = store.unreadTotal(account);
        if (!count) return false;
        result["unread"] = *count;
        text << "Unread: " << *count << '\n';
    } else if (r.command == "feeds") {
        bool ok;
        const auto feeds = store.feeds(account ? std::optional(account) : std::nullopt, &ok);
        if (!ok) return false;
        QJsonArray rows;
        for (const auto& f : feeds) {
            rows.append(QJsonObject{{"id", QString::number(f.id)}, {"accountId", QString::number(f.accountId)},
                                    {"folderId", f.folderId ? QJsonValue(QString::number(*f.folderId)) : QJsonValue::Null},
                                    {"title", displayTitle(f.title, f.url)}});
            text << f.id << '\t' << f.accountId << '\t' << line(displayTitle(f.title, f.url)) << '\n';
        }
        result["items"] = rows;
    } else if (r.command == "article") {
        const auto a = store.article(r.article);
        if (!a) return false;
        const auto feed = store.feed(a->feedId);
        if (!feed || (account && feed->accountId != account)) return false;
        auto item = metadata(*a);
        item["accountId"] = QString::number(feed->accountId);
        item["body"] = a->bodyText;
        item["author"] = a->author;
        result["item"] = item;
        text << line(displayTitle(a->title, a->url)) << '\n' << line(a->bodyText) << '\n';
    } else {
        // One lookahead row determines whether another page satisfies the inclusive cutoff.
        const auto page = store.articlePage(r.view, r.search, r.after, {}, {}, r.limit + 1);
        if (!page.ok) return false;
        QJsonArray rows;
        result["next"] = QJsonValue::Null;
        for (const auto& a : page.rows) {
            if (r.since && a.publishedAt < *r.since) break;
            if (rows.size() == r.limit) {
                const auto& last = page.rows[r.limit - 1];
                const auto cursor = QString::number(last.publishedAt) + ':' + QString::number(last.id);
                result["next"] = cursor;
                text << "next\t" << cursor << '\n';
                break;
            }
            rows.append(metadata(a));
            text << a.id << '\t' << a.feedId << '\t' << a.publishedAt << '\t' << line(displayTitle(a.title, a.url)) << '\n';
        }
        result["items"] = rows;
    }
    return true;
}
}

int runLibraryQuery(const QStringList& arguments) {
    Request request;
    if (!parse(arguments, request)) {
        QTextStream(stderr) << "Usage: rill status|feeds|articles|article ID|search TEXT [options] (see docs/cli.md)\n";
        return 2;
    }
    rill::Store store;
    QJsonObject result{{"version", 1}, {"command", request.command}};
    QString output;
    QTextStream text(&output);
    if (!store.openSnapshot(request.path) || !query(store, request, result, text)) {
        QTextStream(stderr) << "Cannot query library. Check database version, path and requested IDs.\n";
        return 1;
    }
    const auto bytes = request.json ? QJsonDocument(result).toJson(QJsonDocument::Compact) + '\n' : output.toUtf8();
    if (fwrite(bytes.constData(), 1, bytes.size(), stdout) != size_t(bytes.size()) || fflush(stdout)) {
        QTextStream(stderr) << "Cannot write query result.\n";
        return 1;
    }
    return 0;
}
