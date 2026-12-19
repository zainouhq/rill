#include "Commands.h"
#include "LaunchArgument.h"
#include "Url.h"
#include "models/FeedTitle.h"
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
                       {"limit", "Page size", "count"}, {"mode", "Search mode", "mode"},
                       {"show-hidden", "Include articles that rules hide"}});
    if (!parser.parse(arguments)) return false;
    const auto args = parser.positionalArguments();
    r.command = args.value(0);
    if (!libraryCommands().contains(r.command)) return false;
    const bool search = r.command == "search";
    const bool detail = r.command == "article";
    const bool list = search || r.command == "articles";
    if (args.size() != (search || detail ? 2 : 1)) return false;
    for (const auto& option : parser.optionNames()) {
        if (parser.optionNames().count(option) != 1) return false;
        if (option == "db" || option == "json" || option == "account") continue;
        if (option == "show-hidden" && r.command == "status") continue;
        if (!list || (option == "mode" && !search)) return false;
    }
    r.json = parser.isSet("json");
    // As in the GUI, which shows them only when asked to.
    r.view.includeHidden = parser.isSet("show-hidden");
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

// Keep one record per line and stop bidirectional overrides reordering a terminal.
QString line(QString value) {
    for (auto& ch : value) {
        const auto c = ch.unicode();
        if (ch.category() == QChar::Other_Control || ch.category() == QChar::Separator_Line
            || ch.category() == QChar::Separator_Paragraph || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069))
            ch = ' ';
    }
    return value;
}

// Read Later and OPML use addresses, which can carry tokens, as placeholder titles.
// OPML keeps the title verbatim but canonicalizes the subscription address.
QString safeTitle(const QString& title, const QString& url) {
    const auto text = title.trimmed();
    const bool address = text.contains("://") && !normalizeWebUrl(text).isEmpty();
    const bool own = (text.contains('/') || text.contains('?') || text.contains('@'))
        && !subscriptionUrl(text).isEmpty() && subscriptionUrl(text) == subscriptionUrl(url);
    return title == url || address || own ? QStringLiteral("[untitled]") : title;
}

QJsonObject metadata(const ArticleRecord& a) {
    return {{"id", QString::number(a.id)}, {"feedId", QString::number(a.feedId)}, {"title", safeTitle(a.title, a.url)},
            {"publishedAt", a.publishedAt}, {"read", a.isRead}, {"starred", a.isStarred}, {"hidden", a.hiddenByRule()}};
}

bool query(Store& store, const Request& r, QJsonObject& result, QTextStream& text, QString& error) {
    const auto account = r.view.accountId;
    error = "Cannot read the library.";
    if (account && !store.account(account)) {
        error = "No account with that ID.";
        return false;
    }
    if (r.command == "status") {
        const auto count = store.unreadTotal(account, r.view.includeHidden);
        if (!count) return false;
        result["unread"] = *count;
        text << "Unread: " << *count << '\n';
    } else if (r.command == "feeds") {
        const auto feeds = store.feedSummaries(account);
        if (!feeds) return false;
        QJsonArray rows;
        for (const auto& f : *feeds) {
            // As in the sidebar, an untitled feed shows its host.
            const auto title = safeTitle(rill::displayTitle(f), f.url);
            rows.append(QJsonObject{{"id", QString::number(f.id)}, {"accountId", QString::number(f.accountId)},
                                    {"folderId", f.folderId ? QJsonValue(QString::number(*f.folderId)) : QJsonValue::Null},
                                    {"title", title}});
            text << f.id << '\t' << f.accountId << '\t' << (f.folderId ? QString::number(*f.folderId) : QString())
                 << '\t' << line(title) << '\n';
        }
        result["items"] = rows;
    } else if (r.command == "folders") {
        const auto folders = store.folderSummaries(account);
        if (!folders) return false;
        QJsonArray rows;
        for (const auto& f : *folders) {
            const auto title = safeTitle(f.title, {});
            rows.append(QJsonObject{{"id", QString::number(f.id)}, {"accountId", QString::number(f.accountId)},
                                    {"parentId", f.parentId ? QJsonValue(QString::number(*f.parentId)) : QJsonValue::Null},
                                    {"title", title}});
            text << f.id << '\t' << f.accountId << '\t' << (f.parentId ? QString::number(*f.parentId) : QString())
                 << '\t' << line(title) << '\n';
        }
        result["items"] = rows;
    } else if (r.command == "accounts") {
        const auto accounts = store.accountSummaries(account);
        if (!accounts) return false;
        QJsonArray rows;
        for (const auto& a : *accounts) {
            rows.append(QJsonObject{{"id", QString::number(a.id)}, {"kind", a.kind}, {"name", a.name}});
            text << a.id << '\t' << line(a.kind) << '\t' << line(a.name) << '\n';
        }
        result["items"] = rows;
    } else if (r.command == "article") {
        const auto a = store.article(r.article);
        const auto feed = a ? store.feed(a->feedId) : std::nullopt;
        if (!feed || (account && feed->accountId != account)) {
            error = "No article with that ID in the selected accounts.";
            return false;
        }
        auto item = metadata(*a);
        item["accountId"] = QString::number(feed->accountId);
        const auto owner = store.account(feed->accountId);
        if (!owner) return false;
        // The link-only fallback is the private URL converted to plain text.
        const bool linkOnly = owner->kind == "readlater" && a->readerHtml.isEmpty();
        const QString body = linkOnly ? QString() : a->bodyText;
        item["body"] = body;
        item["author"] = a->author;
        result["item"] = item;
        text << line(item.value("title").toString()) << '\n' << line(body) << '\n';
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
            const auto item = metadata(a);
            rows.append(item);
            text << a.id << '\t' << a.feedId << '\t' << a.publishedAt << '\t' << line(item.value("title").toString()) << '\n';
        }
        result["items"] = rows;
    }
    return true;
}

void printUsage() {
    QTextStream(stderr)
        << "Usage: rill status|feeds|folders|accounts|articles|article ID|search TEXT [--json] [--db PATH] [--account ID]\n"
           "  status, articles, search: [--show-hidden]\n"
           "  articles, search: [--scope all|read-later|feed:ID|folder:ID] [--unread|--starred]\n"
           "                    [--since SECONDS] [--after CURSOR] [--limit 1-1000]\n"
           "  search: [--mode expanded|exact]\n";
}
}

int rejectUnknownCommand(const QString& word) {
    if (libraryCommands().contains(word))
        QTextStream(stderr) << "Launch options cannot be combined with " << word << ".\n";
    else
        QTextStream(stderr) << "Unknown command: " << line(word) << ". Run 'rill -- " << line(word)
                            << "' to save it as a web address.\n";
    printUsage();
    return 2;
}

int runLibraryQuery(const QStringList& arguments) {
    Request request;
    if (!parse(arguments, request)) {
        printUsage();
        return 2;
    }
    QJsonObject result{{"version", 1}, {"command", request.command}};
    QString output;
    QTextStream text(&output);
    QString error;
    bool ok;
    {
        rill::Store store;
        ok = store.openSnapshot(request.path, &error) && query(store, request, result, text, error);
    } // Release the snapshot before a slow output pipe can block.
    // A read-only connection cannot remove the WAL files it uses.
    rill::Store::removeIdleWal(request.path);
    if (!ok) {
        QTextStream(stderr) << error << '\n';
        return 1;
    }
    const auto bytes = request.json ? QJsonDocument(result).toJson(QJsonDocument::Compact) + '\n' : output.toUtf8();
    if (fwrite(bytes.constData(), 1, bytes.size(), stdout) != size_t(bytes.size()) || fflush(stdout)) {
        QTextStream(stderr) << "Cannot write query result.\n";
        return 1;
    }
    return 0;
}
