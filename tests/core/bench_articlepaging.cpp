// Measures article list paging on a synthetic library, with and without the publication-time
// index (articles_published, schema version 5). Not part of the test suite: run it by hand.
//
//   bench_articlepaging [--articles N] [--feeds N] [--ties N] [--runs N] [--builds N]
//
// Each library is a fresh file in a temporary directory: N stories spread over the feeds, in
// groups of --ties stories sharing a timestamp, half of them read and one in twenty starred.
// "without" drops the index from an identical library, as a version 4 library lacks it. Every
// timing is the median of --runs calls after one warm-up, each reading a 200-row page and its
// one-row lookahead. The insert cost is the median of --builds libraries of each kind, built in
// alternating order so neither kind always goes first.
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTimeZone>
#include <algorithm>
#include <cstdio>
#include <functional>
#include <optional>
#include "store/Store.h"

using namespace rill;

namespace {

struct Options { int articles = 50000, feeds = 150, ties = 37, runs = 21, builds = 6; };

struct Library {
    QString path;
    qint64 account = 0, firstFeed = 0;
    double insertMs = 0;
};

double median(QList<double> v) {
    std::sort(v.begin(), v.end());
    if (v.isEmpty()) return 0;
    const auto half = v.size() / 2;
    return v.size() % 2 ? v[half] : (v[half - 1] + v[half]) / 2;
}

double timeMs(int runs, const std::function<void()>& call) {
    call();   // warm-up
    QList<double> samples;
    for (int i = 0; i < runs; ++i) {
        QElapsedTimer timer; timer.start();
        call();
        samples << timer.nsecsElapsed() / 1e6;
    }
    return median(samples);
}

bool sql(const QString& path, const QStringList& statements) {
    bool ok = true;
    {
        auto db = QSqlDatabase::addDatabase("QSQLITE", "bench");
        db.setDatabaseName(path);
        ok = db.open();
        QSqlQuery q(db);
        for (const auto& s : statements) {
            if (!ok) break;
            ok = q.exec(s);
            if (!ok) std::fprintf(stderr, "failed: %s\n", qPrintable(s));
        }
        db.close();
    }
    QSqlDatabase::removeDatabase("bench");
    return ok;
}

qint64 fileBytes(const QString& path) {
    return QFileInfo(path).size() + QFileInfo(path + "-wal").size();
}

QString explain(const QString& path, const QString& text, const QVariantList& binds) {
    QStringList steps;
    {
        auto db = QSqlDatabase::addDatabase("QSQLITE", "plan");
        db.setDatabaseName(path);
        if (db.open()) {
            QSqlQuery q(db);
            if (q.prepare("EXPLAIN QUERY PLAN " + text)) {
                for (const auto& b : binds) q.addBindValue(b);
                if (q.exec()) while (q.next()) steps << q.value(3).toString();
            }
        }
    }
    QSqlDatabase::removeDatabase("plan");
    return steps.join("; ");
}

// withIndex false drops the index before any article is written, so the insert cost compares too.
std::optional<Library> build(const QString& path, const Options& o, bool withIndex) {
    Library lib{path};
    {
        Store s;
        if (!s.open(path)) return std::nullopt;
        AccountRecord a; a.kind = "local"; a.name = "Bench"; lib.account = s.addAccount(a);
        QList<qint64> feeds;
        for (int i = 0; i < o.feeds; ++i) {
            FeedRecord f; f.accountId = lib.account; f.url = QString("https://bench/%1").arg(i); f.title = f.url;
            feeds << s.upsertFeed(f);
        }
        lib.firstFeed = feeds.first();
        if (!withIndex && !sql(path, {"DROP INDEX articles_published"})) return std::nullopt;
        QHash<qint64, QList<ParsedItem>> byFeed;
        constexpr qint64 base = 1700000000;
        for (int i = 0; i < o.articles; ++i) {
            ParsedItem it;
            it.guid = QString::number(i);
            it.title = QString("Story %1").arg(i);
            it.url = "https://bench/story/" + it.guid;
            it.summary = "A short summary of story " + it.guid;
            it.contentHtml = QString("<p>Body of story %1 with a few ordinary words to index.</p>").arg(i);
            it.publishedAt = QDateTime::fromSecsSinceEpoch(base - qint64(i / o.ties) * 60, QTimeZone::UTC);
            byFeed[feeds[i % feeds.size()]] << it;
        }
        QElapsedTimer timer; timer.start();
        for (auto it = byFeed.cbegin(); it != byFeed.cend(); ++it)
            if (!s.upsertArticles(it.key(), *it, 100).ok) return std::nullopt;
        lib.insertMs = timer.nsecsElapsed() / 1e6;
    }
    if (!sql(path, {"UPDATE articles SET is_read = 1 WHERE id % 2 = 0",
                    "UPDATE articles SET is_starred = 1 WHERE id % 20 = 0",
                    "PRAGMA wal_checkpoint(TRUNCATE)"}))
        return std::nullopt;
    return lib;
}

}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    Options o;
    const auto args = app.arguments();
    if (args.size() % 2 == 0) {
        std::fprintf(stderr, "usage: bench_articlepaging [--articles N] [--feeds N] [--ties N] [--runs N] [--builds N]\n");
        return 2;
    }
    for (int i = 1; i + 1 < args.size(); i += 2) {
        const int value = args[i + 1].toInt();
        if (value <= 0) { std::fprintf(stderr, "bad value for %s\n", qPrintable(args[i])); return 2; }
        if (args[i] == "--articles") o.articles = value;
        else if (args[i] == "--feeds") o.feeds = value;
        else if (args[i] == "--ties") o.ties = value;
        else if (args[i] == "--runs") o.runs = value;
        else if (args[i] == "--builds") o.builds = value;
        else { std::fprintf(stderr, "unknown option %s\n", qPrintable(args[i])); return 2; }
    }
    QTemporaryDir dir;
    if (!dir.isValid()) return 1;
    std::printf("%d articles, %d feeds, %d per timestamp, median of %d runs, SQLite %s\n\n", o.articles, o.feeds, o.ties,
                o.runs, qPrintable([] {
                    QString version;
                    { auto db = QSqlDatabase::addDatabase("QSQLITE", "version"); db.setDatabaseName(":memory:");
                      if (db.open()) { QSqlQuery q(db); if (q.exec("SELECT sqlite_version()") && q.next()) version = q.value(0).toString(); } }
                    QSqlDatabase::removeDatabase("version");
                    return version;
                }()));
    struct Row { QString name; double without = 0, with = 0; QString planWithout, planWith; };
    QList<Row> rows;
    qint64 bytes[2] = {};
    double createIndexMs = 0;
    // Insert cost: fresh libraries of both kinds, alternating which is built first.
    QList<double> insertSamples[2];
    for (int b = 0; b < o.builds; ++b) {
        for (const bool second : {false, true}) {
            const bool withIndex = (b % 2 == 0) == second;
            const auto path = dir.filePath(QString("insert-%1-%2.db").arg(b).arg(withIndex));
            const auto lib = build(path, o, withIndex);
            if (!lib) { std::fprintf(stderr, "could not build %s\n", qPrintable(path)); return 1; }
            insertSamples[withIndex] << lib->insertMs;
            for (const auto& suffix : {"", "-wal", "-shm"}) QFile::remove(path + suffix);
        }
    }
    for (const bool withIndex : {false, true}) {
        const auto path = dir.filePath(withIndex ? "with.db" : "without.db");
        const auto lib = build(path, o, withIndex);
        if (!lib) { std::fprintf(stderr, "could not build %s\n", qPrintable(path)); return 1; }
        bytes[withIndex] = fileBytes(path);
        std::optional<Store> holder;
        holder.emplace();
        Store& s = *holder;
        if (!s.openSnapshot(path)) { std::fprintf(stderr, "could not open %s\n", qPrintable(path)); return 1; }
        const auto all = s.articles({ViewKind::All}, o.articles, 0, Store::Fields::List);
        const auto at = [&](int index) {
            const auto& row = all[std::clamp(index, 0, int(all.size()) - 1)];
            return ArticleCursor{row.publishedAt, row.id};
        };
        int r = 0;
        QString sqlText;
        QVariantList binds;
        Store::setPageQueryObserver([&](const QString& text, const QVariantList& values) { sqlText = text; binds = values; });
        const auto measure = [&](const QString& name, const std::function<void()>& call) {
            if (rows.size() <= r) rows << Row{name, 0, 0, {}, {}};
            sqlText.clear();
            (withIndex ? rows[r].with : rows[r].without) = timeMs(o.runs, call);
            // The plan of the statement that read the page, when it was one ordered query.
            (withIndex ? rows[r].planWith : rows[r].planWithout) = sqlText.isEmpty() ? QStringLiteral("(window or per-feed merge)")
                                                                                     : explain(path, sqlText, binds);
            ++r;
        };
        const auto page = [&](ViewSelector view, std::optional<ArticleCursor> after, SearchQuery query = {}) {
            return [&s, view, after, query] { if (!s.articlePage(view, query, after).ok) std::abort(); };
        };
        ViewSelector unread; unread.filter = ViewFilter::Unread;
        ViewSelector starred; starred.filter = ViewFilter::Starred;
        ViewSelector feed{ViewKind::Feed, lib->firstFeed};
        ViewSelector account; account.accountId = lib->account;
        measure("All, first page", page({}, std::nullopt));
        measure("All, page 2", page({}, at(ArticlePage::size - 1)));
        measure("All, middle page", page({}, at(o.articles / 2)));
        measure("All, last page", page({}, at(o.articles - 150)));
        measure("All, page up from the middle", [&] {
            if (!s.newerArticles({}, {}, at(o.articles / 2), {}, {}).ok) std::abort();
        });
        measure("All, page up from the end", [&] {
            if (!s.newerArticles({}, {}, at(o.articles - 1), {}, {}).ok) std::abort();
        });
        measure("Unread, first page", page(unread, std::nullopt));
        measure("Unread, middle page", page(unread, at(o.articles / 2)));
        measure("Starred, first page", page(starred, std::nullopt));
        measure("Feed, first page", page(feed, std::nullopt));
        measure("Account, first page", page(account, std::nullopt));
        measure("Account, middle page", page(account, at(o.articles / 2)));
        measure("Search \"story\" (every article), first page", page({}, std::nullopt, "story"));
        measure("Search \"story\", middle page", page({}, at(o.articles / 2), "story"));
        Store::setPageQueryObserver({});
        if (!withIndex) {
            holder.reset();
            QElapsedTimer timer; timer.start();
            if (!sql(path, {"CREATE INDEX articles_published ON articles(published_at DESC, id DESC)"})) return 1;
            createIndexMs = timer.nsecsElapsed() / 1e6;
        }
    }
    std::printf("| Query | Without index (ms) | With index (ms) |\n|---|---:|---:|\n");
    for (const auto& row : rows) std::printf("| %s | %.3f | %.3f |\n", qPrintable(row.name), row.without, row.with);
    std::printf("\n| Cost | Without index | With index |\n|---|---:|---:|\n");
    std::printf("| Database file (MiB) | %.2f | %.2f |\n", bytes[0] / 1048576.0, bytes[1] / 1048576.0);
    const auto spread = [](QList<double> v) {
        std::sort(v.begin(), v.end());
        return QString("%1 (%2 to %3)").arg(median(v), 0, 'f', 0).arg(v.first(), 0, 'f', 0).arg(v.last(), 0, 'f', 0);
    };
    std::printf("| Inserting every article, median of %d builds (ms, range) | %s | %s |\n", o.builds,
                qPrintable(spread(insertSamples[0])), qPrintable(spread(insertSamples[1])));
    std::printf("\n| Query | Plan without index | Plan with index |\n|---|---|---|\n");
    for (const auto& row : rows)
        std::printf("| %s | %s | %s |\n", qPrintable(row.name), qPrintable(row.planWithout), qPrintable(row.planWith));
    std::printf("\nBuilding the index on the populated library (the version 5 upgrade): %.0f ms\n", createIndexMs);
    return 0;
}
