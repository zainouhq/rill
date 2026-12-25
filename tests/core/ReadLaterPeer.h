#pragma once
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <algorithm>
#include "store/Store.h"
#include "sync/ReadLaterMerge.h"

namespace rill {

// Text for a child process's command line. Qt on macOS splits a letter such as å in two on the way,
// so a password handed over as it is would not be the one the server knows.
inline QString toArgument(const QByteArray& text) { return QString::fromLatin1(text.toHex()); }
inline QByteArray fromArgument(const QString& argument) { return QByteArray::fromHex(argument.toLatin1()); }

// One Rill library with a Read Later account, on a clock that may run behind or ahead.
struct Peer {
    qint64* wall;
    qint64 skew = 0;
    QTemporaryDir dir;
    Store store;
    qint64 feed = 0;
    QList<QByteArray> sent;           // every segment it published, in order

    Peer(qint64* wall, qint64 skew = 0) : wall(wall), skew(skew) {}
    QString path() const { return dir.filePath("library.db"); }
    // Opens the library, made on the first call. The file may also be a copy put there before.
    bool open() {
        QString error;
        if (!store.open(path(), &error)) {
            qWarning("%s did not open: %s", qPrintable(path()), qPrintable(error));
            return false;
        }
        store.setReadLaterClock([this] { return now(); });
        if (const auto account = store.accountByKind("readlater")) {
            feed = store.feeds(account->id).value(0).id;
            return feed > 0;
        }
        AccountRecord a; a.kind = "readlater"; a.name = "Read Later";
        FeedRecord f; f.accountId = store.addAccount(a); f.url = "rill:readlater"; f.title = "Read Later";
        feed = store.upsertFeed(f);
        return feed > 0;
    }
    // A copy of the library as it is now, as a backup or a cloned machine would have it.
    bool copyTo(const QString& target) const {
        const QString name = "copy " + target;
        bool ok = false;
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", name);
            db.setDatabaseName(path());
            QSqlQuery q(db);
            if (db.open()) {
                q = QSqlQuery(db);
                q.prepare("VACUUM INTO ?");
                q.addBindValue(target);
                ok = q.exec();
            }
        }
        QSqlDatabase::removeDatabase(name);
        return ok;
    }
    qint64 now() const { return *wall + skew; }
    qint64 nowS() const { return now() / 1000; }

    // Edits by link, as the app makes them. False when the link or highlight is not there.
    qint64 save(const QString& url) { return store.saveReadLater(feed, url, nowS()); }
    bool save(const QString& url, const QString& title) {
        const auto id = save(url);
        if (id > 0) store.setReadLaterContent(id, title, {}, "<p>BODY-MARKER " + title + "</p>");
        return id > 0;
    }
    bool remove(const QString& url) { return store.removeSavedItem(article(url)); }
    bool star(const QString& url, bool on = true) { const auto id = article(url); if (id) store.setStarred(id, on); return id; }
    bool read(const QString& url, bool on = true) { const auto id = article(url); if (id) store.setRead(id, on); return id; }
    bool tag(const QString& url, const QString& label) { return store.tagArticle(article(url), label).ok(); }
    bool untag(const QString& url, const QString& label) {
        const auto id = article(url);
        for (const auto& t : store.articleTags(id).value_or(QList<TagRecord>{}))
            if (t.label == label) return store.untagArticle(id, t.id);
        return false;
    }
    bool highlight(const QString& url, const QString& quote, qint64 start = 0, const QString& note = {}) {
        HighlightRecord h;
        h.articleId = article(url); h.quote = quote; h.start = start; h.end = start + quote.size();
        h.prefix = "before "; h.suffix = " after"; h.textHash = "hash"; h.note = note;
        return h.articleId && store.addHighlight(h, nowS()) > 0;
    }
    bool note(const QString& url, const QString& quote, const QString& text) {
        return store.setHighlightNote(highlightId(url, quote), text, nowS());
    }
    bool unhighlight(const QString& url, const QString& quote) { return store.removeHighlight(highlightId(url, quote)); }

    qint64 article(const QString& url) const {
        for (const auto& a : store.articles({ViewKind::ReadLater}, 100000)) if (a.guid == url) return a.id;
        return 0;
    }
    qint64 highlightId(const QString& url, const QString& quote) const {
        for (const auto& h : store.highlights(article(url)).value_or(QList<HighlightRecord>{})) if (h.quote == quote) return h.id;
        return 0;
    }
    QStringList tags(const QString& url) const {
        QStringList out;
        for (const auto& t : store.articleTags(article(url)).value_or(QList<TagRecord>{})) out << t.label;
        out.sort();
        return out;
    }

    // Every unpublished op, as segments, marked published.
    QList<QByteArray> publish() {
        QList<QByteArray> out;
        for (;;) {
            const auto next = store.readLaterOutgoing();
            if (!next || next->data.isEmpty()) break;
            out << next->data;
            sent << next->data;
            if (!store.markReadLaterPublished(next->last)) break;
        }
        return out;
    }
    // Compacts as the device protocol does when the upload succeeds.
    std::optional<ReadLaterOutgoing> compact() {
        const auto snapshot = store.prepareReadLaterSnapshot(64 * 1024 * 1024);
        if (!snapshot || snapshot->data.isEmpty()) return snapshot;
        if (!store.adoptReadLaterSnapshot(snapshot->name, snapshot->data).ok) return std::nullopt;
        return snapshot;
    }
    QJsonObject view() const {
        const auto v = store.readLaterSyncView();
        return v ? readlater::toJson(*v) : QJsonObject{};
    }
    // The Read Later library as the app shows it: links, titles, flags, list order, tags, highlights.
    QJsonArray dump() const {
        QJsonArray out;
        auto list = store.articles({ViewKind::ReadLater}, 100000);
        std::sort(list.begin(), list.end(), [](const auto& x, const auto& y) { return x.guid < y.guid; });
        for (const auto& a : list) {
            QStringList tags;
            for (const auto& t : store.articleTags(a.id).value_or(QList<TagRecord>{})) tags << t.label;
            tags.sort();
            auto hs = store.highlights(a.id).value_or(QList<HighlightRecord>{});
            std::sort(hs.begin(), hs.end(), [](const auto& x, const auto& y) { return x.uid < y.uid; });
            QJsonArray highlights;
            for (const auto& h : hs) highlights.append(QJsonObject{{"uid", h.uid}, {"quote", h.quote}, {"note", h.note}});
            out.append(QJsonObject{{"url", a.guid}, {"title", a.title}, {"read", a.isRead}, {"starred", a.isStarred},
                                   {"published", a.publishedAt}, {"tags", QJsonArray::fromStringList(tags)},
                                   {"highlights", highlights}});
        }
        return out;
    }
    QJsonObject everything() const { return {{"view", view()}, {"dump", dump()}, {"context", context()}}; }
    QJsonObject context() const {
        QJsonObject out;
        if (const auto s = store.readLaterSyncState())
            for (const auto& [k, v] : s->context) out.insert(k, v);
        return out;
    }
};

// What differs first between two JSON values, for a readable failure.
inline QString firstDifference(const QJsonValue& a, const QJsonValue& b, const QString& at = QStringLiteral("$")) {
    if (a.type() != b.type()) return at + QStringLiteral(": type");
    if (a.isObject()) {
        const auto x = a.toObject(), y = b.toObject();
        if (x.keys() != y.keys()) return at + QStringLiteral(": keys ") + x.keys().join(',') + " vs " + y.keys().join(',');
        for (const auto& k : x.keys())
            if (x.value(k) != y.value(k)) return firstDifference(x.value(k), y.value(k), at + '.' + k);
        return {};
    }
    if (a.isArray()) {
        const auto x = a.toArray(), y = b.toArray();
        if (x.size() != y.size())
            return at + QStringLiteral(": length %1 vs %2: ").arg(x.size()).arg(y.size())
                 + QString::fromUtf8(QJsonDocument(x).toJson(QJsonDocument::Compact)) + " vs "
                 + QString::fromUtf8(QJsonDocument(y).toJson(QJsonDocument::Compact));
        for (qsizetype i = 0; i < x.size(); ++i)
            if (x.at(i) != y.at(i)) return firstDifference(x.at(i), y.at(i), at + QStringLiteral("[%1]").arg(i));
        return {};
    }
    return a == b ? QString() : at + QStringLiteral(": ") + QString::fromUtf8(readlater::canonical(a)) + " vs "
                                    + QString::fromUtf8(readlater::canonical(b));
}

}
