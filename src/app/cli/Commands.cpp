#include "Commands.h"
#include "AppController.h"
#include "LaunchArgument.h"
#include "LibraryPath.h"
#include "Providers.h"
#include "Service.h"
#include "Settings.h"
#include "SingleInstance.h"
#include "Url.h"
#include "Version.h"
#include "reader/ReaderExtractor.h"
#include "sources/FeedDiscovery.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"
#include "models/FeedTitle.h"
#include "parse/HtmlText.h"
#include "store/Store.h"
#include <QCommandLineParser>
#include <QDeadlineTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QProcess>
#include <QSaveFile>
#include <QThread>
#include <QTimer>
#include <QtWebEngineQuick/qtwebenginequickglobal.h>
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
    bool full = false;   // the article's extracted page as its body
};

const QStringList kQueries{"status", "feeds", "folders", "accounts", "articles", "article", "search"};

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
    if (!kQueries.contains(r.command)) return false;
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
    else if (scope == "today") {
        r.view.kind = ViewKind::Today;   // as the GUI's Today row: this machine's local calendar day
        r.view.day = localDay(QDateTime::currentDateTime());
    } else if (scope != "all") {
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
        const QString body = r.full ? HtmlText::toPlainText(a->readerHtml) : linkOnly ? QString() : a->bodyText;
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
           "  articles, search: [--scope all|today|read-later|feed:ID|folder:ID] [--unread|--starred]\n"
           "                    [--since SECONDS] [--after CURSOR] [--limit 1-1000]\n"
           "  search: [--mode expanded|exact]\n"
           "       rill read|unread|star|unstar ID... [--account ID]\n"
           "       rill save URL|--stdin | discover URL | subscribe URL [--account ID] [--title TEXT]\n"
           "       rill unsubscribe FEED_ID --yes | import FILE\n"
           "       rill export [--account ID] [FILE] [--yes]\n"
           "  export: write one account's subscriptions as OPML (default: Local). Find IDs with rill accounts.\n"
           "       rill export --read-later [FILE] [--yes]\n"
           "  export --read-later: write saved links, tags, highlights and notes as JSON.\n"
           "       rill refresh [--account ID|--feed ID] | sync [--account ID] | article ID --full\n"
           "       rill open ID [--account ID]\n"
           "  write commands: [--json] [--db PATH] [--timeout 1-600]\n";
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

namespace {
bool writeOut(const QByteArray& bytes) {
    return fwrite(bytes.constData(), 1, bytes.size(), stdout) == size_t(bytes.size()) && !fflush(stdout);
}

// Use the same journal name through the final cleanup and close the snapshot
// before any output to a potentially slow pipe.
template<typename Read>
void withSnapshot(const QString& path, QString& error, Read read, const QString& requested = {}) {
    const LibraryPath library(path, nullptr, requested);
    if (library.path().isEmpty()) { error = library.errorString(); return; }
    {
        rill::Store store;
        if (store.openSnapshot(library.path(), &error)) read(store);
    }
    rill::Store::removeIdleWal(library.path());
}

int runQuery(const Request& request) {
    QJsonObject result{{"version", 1}, {"command", request.command}};
    QString output;
    QTextStream text(&output);
    QString error;
    bool ok = false;
    withSnapshot(request.path, error, [&](rill::Store& store) { ok = query(store, request, result, text, error); });
    if (!ok) {
        QTextStream(stderr) << error << '\n';
        return 1;
    }
    const auto bytes = request.json ? QJsonDocument(result).toJson(QJsonDocument::Compact) + '\n' : output.toUtf8();
    if (!writeOut(bytes)) {
        QTextStream(stderr) << "Cannot write query result.\n";
        return 1;
    }
    return 0;
}
}

int runLibraryQuery(const QStringList& arguments) {
    Request request;
    if (!parse(arguments, request)) {
        printUsage();
        return 2;
    }
    return runQuery(request);
}

#ifdef Q_OS_MACOS
void keepOutOfDock();   // MacBackground.mm
#endif

// Write commands (RILL-47). They change the library or reach the network, so they run in whichever process
// owns the library: the window if it is open on the same database, otherwise this process, which takes the
// single-instance lock and serves other command-line requests until its own work ends. Requests it has not
// finished then are handed back to their clients.
namespace {
struct Action {
    QString command, path, file, url, title;
    QJsonArray ids;
    qint64 account = 0, feed = 0, article = 0;
    int timeoutMs = 0;
    bool json = false, yes = false, fromStdin = false, readLater = false;
};

const QStringList kNetworkCommands{"save", "discover", "subscribe", "unsubscribe", "refresh", "sync", "article"};

bool positiveId(const QString& text, qint64& value) { return integer(text, value) && value > 0; }

bool parseAction(const QStringList& arguments, Action& a) {
    QCommandLineParser parser;
    parser.addOptions({{"db", "Library", "path"}, {"json", "JSON"}, {"timeout", "Seconds", "seconds"},
                       {"account", "Account", "id"}, {"feed", "Feed", "id"}, {"title", "Title", "text"},
                       {"yes", "Confirm"}, {"read-later", "Read Later"}, {"full", "Full article"}, {"stdin", "Read the address from standard input"}});
    if (!parser.parse(arguments)) return false;
    const auto args = parser.positionalArguments();
    a.command = args.value(0);
    const auto rest = args.mid(1);
    const auto names = parser.optionNames();
    QStringList allowed{"db", "json", "timeout"};
    const auto flags = QStringList{"read", "unread", "star", "unstar"}.contains(a.command);
    if (flags) {
        if (rest.isEmpty() || rest.size() > 1000) return false;
        for (const auto& text : rest) {
            qint64 id;
            if (!positiveId(text, id)) return false;
            a.ids << QString::number(id);
        }
        allowed << "account";
    } else if (a.command == "save" && parser.isSet("stdin")) {
        if (!rest.isEmpty()) return false;
        a.fromStdin = true;
        allowed << "stdin";
    } else if (a.command == "save" || a.command == "discover" || a.command == "subscribe") {
        if (rest.size() != 1 || rest[0].trimmed().isEmpty()) return false;
        a.url = rest[0];
        if (a.command == "subscribe") allowed << "account" << "title";
    } else if (a.command == "unsubscribe") {
        if (rest.size() != 1 || !positiveId(rest[0], a.feed)) return false;
        allowed << "yes";
    } else if (a.command == "import") {
        if (rest.size() != 1 || rest[0].isEmpty()) return false;
        a.file = QFileInfo(rest[0]).absoluteFilePath();   // the window has its own working directory
    } else if (a.command == "export") {
        if (rest.size() > 1 || (rest.size() == 1 && rest[0].isEmpty())) return false;
        a.file = rest.value(0);
        a.readLater = parser.isSet("read-later");
        allowed << (a.readLater ? "read-later" : "account") << "yes";   // reads one snapshot: --timeout has nothing to bound
        if (parser.isSet("json") && a.file.isEmpty()) return false;   // without FILE, standard output is the export
    } else if (a.command == "refresh" || a.command == "sync") {
        if (!rest.isEmpty()) return false;
        allowed << "account";
        if (a.command == "refresh") allowed << "feed";
    } else if (a.command == "article") {
        if (rest.size() != 1 || !positiveId(rest[0], a.article) || !parser.isSet("full")) return false;
        allowed << "account" << "full";
    } else if (a.command == "open") {
        if (rest.size() != 1 || !positiveId(rest[0], a.article)) return false;
        allowed << "account";
    } else {
        return false;
    }
    for (const auto& name : names)
        if (names.count(name) != 1 || !allowed.contains(name)) return false;
    if (parser.isSet("account") && !positiveId(parser.value("account"), a.account)) return false;
    if (parser.isSet("feed") && !positiveId(parser.value("feed"), a.feed)) return false;
    if (a.account && a.feed && a.command == "refresh") return false;
    a.json = parser.isSet("json");
    a.yes = parser.isSet("yes");
    a.title = parser.value("title");
    a.path = parser.isSet("db") ? parser.value("db")
        : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/rill.db";
    if (a.path.isEmpty()) return false;
    qint64 seconds = kNetworkCommands.contains(a.command) ? 120 : 30;
    if (parser.isSet("timeout") && (!integer(parser.value("timeout"), seconds) || seconds < 1 || seconds > 600)) return false;
    a.timeoutMs = int(seconds * 1000);
    return true;
}

QJsonObject requestFor(const Action& a, const SingleInstance::LibraryTarget& selected) {
    QJsonObject request{{"command", a.command == "article" ? QStringLiteral("extract") : a.command},
                        {"library", selected.identity}};
    const auto id = [](qint64 value) { return QString::number(value); };
    if (!a.ids.isEmpty()) request["ids"] = a.ids;
    if (a.account) request["account"] = id(a.account);
    if (a.feed) request["feed"] = id(a.feed);
    if (a.article) request["article"] = id(a.article);
    if (!a.url.isEmpty()) request["url"] = a.url;
    if (!a.title.isEmpty()) request["title"] = a.title;
    if (!a.file.isEmpty()) request["path"] = a.file;
    if (a.yes) request["yes"] = true;
    return request;
}

QTextStream& err() {
    static QTextStream stream(stderr);
    return stream;
}

// Diagnostics can carry text from servers and pages: one sanitized line each.
int fail(int code, const QString& message) {
    for (const auto& text : message.split('\n')) err() << line(text) << Qt::endl;
    return code;
}

// Print a finished request's result. Refresh and sync also print the accounts that failed.
int report(const Action& a, const ScriptReply& reply) {
    for (const auto& warning : reply.warnings) err() << line(warning) << Qt::endl;
    const bool partial = a.command == "refresh" || a.command == "sync";
    if (reply.exit != 0 && !(partial && reply.exit == 1 && reply.result.contains("accounts")))
        return fail(reply.exit, reply.error.isEmpty() ? QStringLiteral("The request failed.") : reply.error);
    if (a.command == "article") {
        Request query;
        query.command = "article";
        query.path = a.path;
        query.article = a.article;
        query.view.accountId = a.account;
        query.json = a.json;
        query.full = true;
        return runQuery(query);
    }
    QJsonObject json{{"version", 1}, {"command", a.command}};
    for (auto it = reply.result.begin(); it != reply.result.end(); ++it) json.insert(it.key(), it.value());
    QString text;
    QTextStream out(&text);
    const auto& r = reply.result;
    if (r.contains("changed")) {
        out << "Changed: " << r.value("changed").toInt() << '\n';
    } else if (a.command == "save") {
        const auto item = r.value("item").toObject();
        out << item.value("id").toString() << '\t' << (item.value("extracted").toBool() ? "extracted" : "link") << '\n';
    } else if (a.command == "subscribe") {
        const auto item = r.value("item").toObject();
        out << item.value("id").toString() << '\t' << item.value("accountId").toString() << '\n';
    } else if (a.command == "open") {
        out << r.value("item").toObject().value("id").toString() << '\n';
    } else if (a.command == "unsubscribe") {
        const auto item = r.value("item").toObject();
        out << item.value("id").toString() << '\t' << item.value("articles").toInt() << '\t'
            << item.value("starred").toInt() << '\n';
    } else if (a.command == "import") {
        out << "Imported " << r.value("imported").toInt() << " feeds in " << r.value("folders").toInt() << " folders ("
            << r.value("skipped").toInt() << " skipped)\n";
    } else if (partial) {
        for (const auto& value : r.value("accounts").toArray()) {
            const auto account = value.toObject();
            out << account.value("id").toString() << '\t' << (account.value("ok").toBool() ? "ok" : "failed") << '\n';
        }
        if (a.command == "sync") out << "pending\t" << r.value("pending").toInt() << '\n';
    }
    out.flush();
    if (!writeOut(a.json ? QJsonDocument(json).toJson(QJsonDocument::Compact) + '\n' : text.toUtf8()))
        return fail(1, "Cannot write the result.");
    return reply.exit != 0 ? fail(reply.exit, reply.error) : 0;
}

int discover(const Action& a) {
    QNetworkAccessManager nam;
    FeedDiscovery discovery(&nam);
    discovery.setRequestTimeout(a.timeoutMs);
    std::optional<Result<QList<FeedCandidate>>> found;
    QEventLoop loop;
    discovery.discover(subscriptionUrl(a.url), [&](Result<QList<FeedCandidate>> r) { found = std::move(r); loop.quit(); });
    if (!found) {
        QTimer::singleShot(a.timeoutMs, &loop, &QEventLoop::quit);
        loop.exec();
    }
    if (!found) return fail(1, QStringLiteral("Timed out after %1 s.").arg(a.timeoutMs / 1000));
    if (!found->ok) return fail(1, found->error);
    QJsonArray items;
    QString text;
    for (const auto& candidate : found->value) {
        const auto url = candidate.url.toString();
        items << QJsonObject{{"url", url}, {"title", candidate.title}, {"feed", candidate.validated.has_value()}};
        text += QStringLiteral("%1\t%2\t%3\n").arg(candidate.validated ? "feed" : "link", line(url), line(candidate.title));
    }
    const QJsonObject json{{"version", 1}, {"command", "discover"}, {"items", items}};
    if (!writeOut(a.json ? QJsonDocument(json).toJson(QJsonDocument::Compact) + '\n' : text.toUtf8()))
        return fail(1, "Cannot write the result.");
    return 0;
}

// Export reads one snapshot, like the queries, so it needs neither the window nor the lock.
// Standard output, or the file with a line about it.
int writeExport(const Action& a, const QByteArray& bytes, const QJsonObject& result, const QString& text) {
    if (a.file.isEmpty()) return writeOut(bytes) ? 0 : fail(1, "Cannot write the result.");
    QSaveFile file(a.file);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return fail(1, QStringLiteral("Cannot write %1: %2").arg(a.file, file.errorString()));
    return writeOut(a.json ? QJsonDocument(result).toJson(QJsonDocument::Compact) + '\n' : text.toUtf8()) ? 0 : fail(1, "Cannot write the result.");
}

int exportReadLater(const Action& a) {
    Result<ReadLaterController::Export> result;
    withSnapshot(a.path, result.error, [&](Store& store) { result = ReadLaterController::exportJson(store); });
    if (!result.ok) return fail(1, result.error);
    const auto& [json, items, notes, unreadable] = result.value;
    const auto text = QStringLiteral("Exported %1 saved link%2 and %3 recovered note%4\n").arg(items).arg(items == 1 ? "" : "s").arg(notes).arg(notes == 1 ? "" : "s");
    if (const int code = writeExport(a, json, {{"version", 1}, {"command", "export"}, {"exported", items}, {"recovered_notes", notes},
                                               {"unreadable", unreadable}}, text))
        return code;
    if (unreadable)
        err() << "The sync data of " << unreadable << (unreadable == 1 ? " link" : " links") << " could not be read. The links are exported; recovered notes and "
                 "conflicting copies of notes on them may be missing." << Qt::endl;
    return 0;
}

int exportSubscriptions(const Action& a) {
    if (!a.file.isEmpty() && QFileInfo::exists(a.file) && !a.yes)
        return fail(2, QStringLiteral("%1 exists. Add --yes to replace it.").arg(a.file));
    if (a.readLater) return exportReadLater(a);
    Result<AppController::OpmlExport> result;
    withSnapshot(a.path, result.error, [&](Store& store) { result = AppController::subscriptionsOpml(store, a.account); });
    if (!result.ok) return fail(1, result.error);
    const auto& [xml, feeds, skipped] = result.value;
    if (const int code = writeExport(a, xml, {{"version", 1}, {"command", "export"}, {"exported", feeds}, {"skipped", skipped.size()}},
                                     QStringLiteral("Exported %1 feeds\n").arg(feeds)))
        return code;
    if (!skipped.isEmpty()) {
        QStringList ids;
        for (const auto id : skipped) ids << QString::number(id);
        err() << "Skipped feeds whose address may contain login details that cannot be removed. Feed IDs: " << ids.join(", ") << Qt::endl;
    }
    return 0;
}

// No window shares the library: open it here, run the request, and answer other command-line requests that
// arrive meanwhile. Launches of the window are told "busy" and wait for the lock.
int serve(SingleInstance& instance, const Action& a, const QJsonObject& request, const QDeadlineTimer& deadline) {
    // Outlive the library: the next process may take it while WebEngine is still shutting down here.
    QNetworkAccessManager nam;
    ReaderExtractor extractor(&nam);
    std::optional<ScriptReply> own;
    bool timedOut = false;
    {
        const LibraryPath library(a.path, &instance, request.value("library").toString());
        if (library.path().isEmpty()) return fail(1, library.errorString());
        Store store;
        QString error;
        if (!store.open(library.path(), &error)) return fail(1, QStringLiteral("Cannot open database %1: %2").arg(a.path, error));
        SyncEngine engine(store);
        engine.setProviders(appProviders(store, nam));
        Settings settings(Settings::defaultPath());
        ThemeProvider theme;
        AppController controller(store, engine, settings, theme, &extractor, &nam);
        controller.ensureDefaultAccounts();
        engine.setIntervalMinutes(0);   // no background refresh in a short-lived process
        ScriptService service(controller, store, engine, &nam);
        instance.setLegacyMessages(false);
        service.serve(instance);

        // This process exits as soon as its own request ends, so that its own timeout holds. Requests it took
        // over and has not finished are told to ask again: their clients then take the lock themselves.
        const auto cancel = service.run(request, [&](const ScriptReply& reply) {
            own = reply;
            instance.stopListening();
            QCoreApplication::quit();
        });
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &service, [&] {
            timedOut = !own;
            cancel();
        });
        timer.start(std::max<qint64>(0, deadline.remainingTime()));
        if (!own) QCoreApplication::exec();
        instance.stopListening();
        service.handOff();
    }
    instance.release();   // the library is closed: let the next process have it now
    if (timedOut) return fail(1, QStringLiteral("Timed out after %1 s.").arg(a.timeoutMs / 1000));
    return report(a, *own);
}

// rill open (RILL-48) needs a window: the one that holds the library, or one this command starts. Unlike the
// other write commands it never opens the library itself. A command-line Rill holding it answers "retry", and
// this command waits for it within its timeout, as a launch of the window does.
QString startWindow(const Action& a, [[maybe_unused]] const SingleInstance::LibraryTarget& selected) {
#ifdef Q_OS_LINUX
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM") && qEnvironmentVariableIsEmpty("DISPLAY")
        && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"))
        return QStringLiteral("Rill is not running, and there is no display to open it on.");
#endif
    QProcess window;
    // Inside an AppImage this binary lives in the image's mount, which ends with this command: start the image.
    // The runtime exports APPIMAGE and APPDIR to everything it starts, so only trust them for a binary inside
    // that mount, not an installed Rill run from another AppImage's terminal.
    const QString self = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
    const QString image = qEnvironmentVariable("APPIMAGE");
    const QString mount = QFileInfo(qEnvironmentVariable("APPDIR")).canonicalFilePath();
    const bool fromImage = !mount.isEmpty() && self.startsWith(mount + '/') && QFileInfo(image).isExecutable();
    window.setProgram(fromImage ? image : QCoreApplication::applicationFilePath());
    // The same spelling of the library as this command, so the window listens on the socket it computes.
    window.setArguments({QStringLiteral("--db"), a.path});
#ifdef Q_OS_WIN
    selected.prepareWindow(window);
#else
    // The window outlives this command: it must not hold the caller's pipes open, or a caller reading
    // standard output to its end waits for the window to close.
    window.setStandardInputFile(QProcess::nullDevice());
    window.setStandardOutputFile(QProcess::nullDevice());
    window.setStandardErrorFile(QProcess::nullDevice());
#endif
    if (!window.startDetached()) return QStringLiteral("Cannot start Rill: %1").arg(window.errorString());
    return {};
}

int openInWindow(const Action& a, char* program) {
    static int argc = 1;
    static char* argv[] = {program, nullptr};
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName("rill");
    if (!QFileInfo::exists(a.path))
        return fail(1, QStringLiteral("No library at %1. Start Rill once, or import with rill --import FILE.").arg(a.path));
    const QString defaultDb = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/rill.db";
    const auto selected = SingleInstance::targetForDatabase(a.path, defaultDb);
    if (selected.identity.isEmpty()) return fail(1, "Cannot identify the library.");
    // An unknown article starts nothing. The window checks again: the article may go meanwhile.
    {
        QString error;
        bool found = false;
        withSnapshot(a.path, error, [&](Store& store) {
            const auto article = store.article(a.article);
            const auto feed = article ? store.feed(article->feedId) : std::nullopt;
            found = feed && (!a.account || feed->accountId == a.account);
        }, selected.identity);
        if (!error.isEmpty()) return fail(1, error);
        if (!found) return fail(1, QStringLiteral("No article with that ID in the selected accounts."));
    }
    const QDeadlineTimer deadline(a.timeoutMs);
    const auto& socket = selected.socket;
    const QJsonObject request = requestFor(a, selected);
    const auto timedOut = [&] { return fail(1, QStringLiteral("Timed out after %1 s.").arg(a.timeoutMs / 1000)); };
    QDeadlineTimer reach(std::min(5000, a.timeoutMs));
    QString target = socket;
    bool started = false;   // this command started the window: give it the whole timeout to start listening
    for (;;) {
        if (!started) {
            SingleInstance instance(selected);
            const auto role = instance.tryListen();
            target = socket;
            if (role == SingleInstance::Primary || (role == SingleInstance::Error && instance.ownsLock())) {
                if (instance.claimLibrary(a.path, &target)) {
                    instance.release();   // nothing holds the library: let the window have it
                    if (const auto error = startWindow(a, selected); !error.isEmpty()) return fail(1, error);
                    started = true;
                    target = selected.windowSocket();
                    reach = deadline;
                    continue;
                }
                if (role == SingleInstance::Primary && target.isEmpty() && !instance.errorString().isEmpty())
                    return fail(1, instance.errorString());
            } else if (role == SingleInstance::Error) {
                return fail(1, "Cannot take the single-instance lock: " + instance.errorString());
            }
        }
        if (deadline.remainingTime() < 300) return timedOut();
        const int remaining = int(std::max<qint64>(1, deadline.remainingTime()));
        const auto response = target.isEmpty() ? SingleInstance::Response{}
            : SingleInstance::request(target, request, remaining, started ? remaining : std::min(5000, a.timeoutMs), 250);
        switch (response.status) {
        case SingleInstance::Response::Done: {
            if (response.body.value("late").toBool())
                return fail(1, "The running Rill did not acknowledge the request in time, so it will not apply it. "
                               "If Rill predates this command, restart it.");
            auto reply = ScriptReply::fromJson(response.body);
            if (reply.retry) {   // a command-line Rill holds the library: wait for it to let go
                if (deadline.hasExpired()) return timedOut();
                reach = QDeadlineTimer(std::min(5000, a.timeoutMs));
                QThread::msleep(200);
                continue;
            }
            if (!response.body.contains("result") && reply.error.isEmpty()) reply.error = "The running Rill sent no result.";
            // A window from before this command knows the other write commands only.
            if (reply.exit == 2 && reply.error == QLatin1String("Unknown command."))
                return fail(1, "The running Rill is too old to open articles. Restart it, then retry.");
            return report(a, reply);
        }
        case SingleInstance::Response::Closed:
            if (deadline.hasExpired()) return timedOut();
            reach = QDeadlineTimer(std::min(5000, a.timeoutMs));
            QThread::msleep(50);
            continue;
        case SingleInstance::Response::Unreachable:
#ifdef Q_OS_WIN
            // The child refuses a changed file before listening. Tell the
            // caller why while the redirect is still visible.
            if (started && SingleInstance::libraryIdentity(a.path) != selected.identity)
                return fail(1, "The library changed while starting the window.");
#endif
            if (reach.hasExpired() || deadline.hasExpired()) {
                if (started) return fail(1, QStringLiteral("Started Rill, but it did not answer within %1 s.").arg(a.timeoutMs / 1000));
                if (target.isEmpty())
                    return fail(1, QStringLiteral("Another Rill process holds this library (%1.lock) and cannot be reached.")
                                       .arg(SingleInstance::libraryFiles(a.path)));
                return fail(1, "Cannot reach the running Rill instance at " + target);
            }
            QThread::msleep(50);
            continue;
        case SingleInstance::Response::NoAck:
            return fail(1, "The running Rill did not acknowledge the request in time, so it will not apply it. "
                           "If Rill predates this command, restart it.");
        case SingleInstance::Response::Lost:
            return fail(1, "The running Rill closed the connection before answering. The request may have completed.");
        case SingleInstance::Response::TimedOut:
            return fail(1, QStringLiteral("Timed out after %1 s. Rill may still finish the request.").arg(a.timeoutMs / 1000));
        }
    }
}

// The address of save --stdin: unlike the arguments, other users cannot list it.
bool readAddress(Action& a) {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly)) return false;
    // A pipe gives what has arrived so far: read on to its end, or until runWrite() refuses it as too large.
    QByteArray text;
    while (text.size() <= SingleInstance::MaxRequestSize) {
        const QByteArray more = input.read(SingleInstance::MaxRequestSize + 1 - text.size());
        if (more.isEmpty()) break;
        text += more;
    }
    a.url = QString::fromUtf8(text).trimmed();
    return !a.url.isEmpty() && !a.url.contains('\n') && !a.url.contains('\r');
}

int runWrite(const Action& a, char* program) {
    if (a.command == "open") return openInWindow(a, program);
    if (a.command == "discover" || a.command == "export") {
        int argc = 1;
        char* argv[] = {program, nullptr};
        QCoreApplication app(argc, argv);
        QCoreApplication::setApplicationName("rill");
        return a.command == "discover" ? discover(a) : exportSubscriptions(a);
    }
    if (!QFileInfo::exists(a.path))
        return fail(1, QStringLiteral("No library at %1. Start Rill once, or import with rill --import FILE.").arg(a.path));
#ifdef Q_OS_LINUX
    // Never shows a window: stay off the display server, even one QT_QPA_PLATFORM names, and work over SSH.
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qunsetenv("QT_QPA_PLATFORMTHEME");
#elif defined(Q_OS_MACOS)
    // The bundle ships only the Cocoa platform. Do not turn this run into a foreground app.
    qputenv("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM", "1");
#endif
    QtWebEngineQuick::initialize();   // extraction runs Readability in a hidden page
    static int argc = 1;
    static char* argv[] = {program, nullptr};
    QGuiApplication app(argc, argv);
#ifdef Q_OS_MACOS
    keepOutOfDock();
#endif
    QCoreApplication::setApplicationName("rill");
    QCoreApplication::setApplicationVersion(rill::version());
    const QDeadlineTimer deadline(a.timeoutMs);
    const QString defaultDb = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/rill.db";
    const auto selected = SingleInstance::targetForDatabase(a.path, defaultDb);
    if (selected.identity.isEmpty()) return fail(1, "Cannot identify the library.");
    const auto& socket = selected.socket;
    const QJsonObject request = requestFor(a, selected);
    // Leave room for the fields the instance protocol adds.
    if (QJsonDocument(request).toJson(QJsonDocument::Compact).size() > SingleInstance::MaxRequestSize - 256)
        return fail(2, "The request is too large.");
    // A command-line primary stops listening a moment before it releases the lock. Keep trying to take
    // the lock for a while before deciding that a primary holds it without listening.
    QDeadlineTimer reach(std::min(5000, a.timeoutMs));
    const auto timedOut = [&] { return fail(1, QStringLiteral("Timed out after %1 s.").arg(a.timeoutMs / 1000)); };
    QString target = socket;   // where the process writing the library listens
    const auto unreachable = [&] {
        if (target.isEmpty())   // the library's lock is held, and its holder has not said where it listens
            return fail(1, QStringLiteral("Another Rill process holds this library (%1.lock) and cannot be reached.")
                               .arg(SingleInstance::libraryFiles(a.path)));
        return fail(1, "Cannot reach the running Rill instance at " + target);
    };
    const auto notAcknowledged = [] {
        return fail(1, "The running Rill did not acknowledge the request in time, so it will not apply it. "
                       "If Rill predates this command, restart it.");
    };
    bool reached = true;   // the last attempt connected to a primary
    for (;;) {
        SingleInstance instance(selected);
        const auto role = instance.tryListen();
        target = socket;
        // Without a usable socket the lock still keeps other processes off the library. A window started
        // with --socket may hold the library through another socket: then the request goes there.
        if (role == SingleInstance::Primary || (role == SingleInstance::Error && instance.ownsLock())) {
            if (instance.claimLibrary(a.path, &target)) return serve(instance, a, request, deadline);
            if (role == SingleInstance::Primary && target.isEmpty() && !instance.errorString().isEmpty())
                return fail(1, instance.errorString());
        } else if (role == SingleInstance::Error) {
            return fail(1, "Cannot take the single-instance lock: " + instance.errorString());
        }
        // The primary refuses a request it reads after the acknowledgement margin: that is a timeout.
        if (deadline.remainingTime() < 300) return reached ? timedOut() : unreachable();
        // An owner still starting has not recorded its socket yet: like an unreachable one, try again.
        const auto response = target.isEmpty() ? SingleInstance::Response{}
            : SingleInstance::request(target, request, int(std::max<qint64>(1, deadline.remainingTime())), std::min(5000, a.timeoutMs),
                                      250);   // short: this loop goes back to taking the lock, which a leaving primary frees
        switch (response.status) {
        case SingleInstance::Response::Done: {
            // Refused for arriving after its acknowledgement deadline: the same outcome as no acknowledgement.
            if (response.body.value("late").toBool()) return notAcknowledged();
            auto reply = ScriptReply::fromJson(response.body);
            if (reply.retry) {   // a command-line Rill exited before finishing it: it releases the lock next
                if (deadline.hasExpired()) return timedOut();
                reached = true;
                reach = QDeadlineTimer(std::min(5000, a.timeoutMs));
                QThread::msleep(50);
                continue;
            }
            if (!response.body.contains("result") && reply.error.isEmpty()) reply.error = "The running Rill sent no result.";
            return report(a, reply);
        }
        case SingleInstance::Response::Closed:
            reached = true;
            // A command-line Rill was exiting: the lock is about to be free.
            if (deadline.hasExpired()) return timedOut();
            reach = QDeadlineTimer(std::min(5000, a.timeoutMs));
            QThread::msleep(50);
            continue;
        case SingleInstance::Response::Unreachable:
            if (reach.hasExpired() || deadline.hasExpired()) return unreachable();
            reached = false;
            QThread::msleep(50);
            continue;
        case SingleInstance::Response::NoAck:
            return notAcknowledged();
        case SingleInstance::Response::Lost:
            return fail(1, "The running Rill closed the connection before answering. The request may have completed.");
        case SingleInstance::Response::TimedOut:
            return fail(1, QStringLiteral("Timed out after %1 s. Rill may still finish the request.").arg(a.timeoutMs / 1000));
        }
    }
}
}

int runCommand(int argc, char* argv[], const QStringList& arguments) {
    if (!isWriteCommand(arguments)) {
        QCoreApplication app(argc, argv);
        QCoreApplication::setApplicationName("rill");
        return runLibraryQuery(arguments);
    }
    QCoreApplication::setApplicationName("rill");   // the default library path
    Action action;
    if (!parseAction(arguments, action)) {
        printUsage();
        return 2;
    }
    if (action.command == "unsubscribe" && !action.yes)
        return fail(2, "Unsubscribing deletes the feed's articles, including starred ones. Add --yes to confirm.");
    if (action.fromStdin && !readAddress(action)) return fail(2, "Give one web address on standard input.");
    return runWrite(action, argv[0]);
}
