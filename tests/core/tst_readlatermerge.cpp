#include <QtTest>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include "store/Store.h"
#include "sync/ReadLaterMerge.h"

using namespace rill;
using namespace rill::readlater;

namespace {

QString digest(const Library& state) {
    return QString::fromLatin1(QCryptographicHash::hash(canonical(toJson(state)), QCryptographicHash::Sha256).toHex());
}

QJsonObject readTrace(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

qint64 dotSeq(const QString& dot) { return parseDot(dot)->second; }

// What differs first between two JSON values, for a readable failure.
QString firstDifference(const QJsonValue& a, const QJsonValue& b, const QString& at = QStringLiteral("$")) {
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
        if (x.size() != y.size()) return at + QStringLiteral(": length %1 vs %2").arg(x.size()).arg(y.size());
        for (qsizetype i = 0; i < x.size(); ++i)
            if (x.at(i) != y.at(i)) return firstDifference(x.at(i), y.at(i), at + QStringLiteral("[%1]").arg(i));
        return {};
    }
    return a == b ? QString() : at + QStringLiteral(": ") + QString::fromUtf8(canonical(a)) + " vs " + QString::fromUtf8(canonical(b));
}

constexpr qint64 kStart = 1'797'724'800'000;        // 2026-12-20T00:00:00Z
constexpr qint64 kMinute = 60'000, kHour = 60 * kMinute;
const QString kOne = QStringLiteral("https://example.org/one");
const QString kTwo = QStringLiteral("https://example.org/two");
const QString kThree = QStringLiteral("https://example.org/three");

HighlightRecord anchorOn(qint64 articleId, const QString& quote, qint64 start) {
    HighlightRecord h;
    h.articleId = articleId; h.quote = quote; h.start = start; h.end = start + quote.size();
    h.prefix = "before "; h.suffix = " after"; h.textHash = "hash";
    return h;
}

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
    bool open() {
        if (!store.open(path())) return false;
        store.setReadLaterClock([this] { return *wall + skew; });
        AccountRecord a; a.kind = "readlater"; a.name = "Read Later";
        FeedRecord f; f.accountId = store.addAccount(a); f.url = "rill:readlater"; f.title = "Read Later";
        feed = store.upsertFeed(f);
        return feed > 0;
    }
    qint64 nowS() const { return (*wall + skew) / 1000; }
    qint64 save(const QString& url) { return store.saveReadLater(feed, url, nowS()); }
    qint64 article(const QString& url) const {
        for (const auto& a : store.articles({ViewKind::ReadLater}, 100000)) if (a.guid == url) return a.id;
        return 0;
    }
    qint64 highlightId(const QString& url, const QString& quote) const {
        for (const auto& h : store.highlights(article(url)).value_or(QList<HighlightRecord>{})) if (h.quote == quote) return h.id;
        return 0;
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
    QJsonObject view() const {
        const auto v = store.readLaterSyncView();
        return v ? toJson(*v) : QJsonObject{};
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

int applyAll(Peer& to, const QString& device, const QList<QByteArray>& segments) {
    int applied = 0;
    for (const auto& s : segments) {
        const auto r = to.store.applyReadLaterSegment(device, s);
        if (!r.ok) qWarning() << "refused:" << r.error;
        applied += r.ok ? r.applied : -1000;
    }
    return applied;
}

// Every note text anywhere in a view: shown, as a conflicting copy, recoverable or recovered.
QStringList noteTexts(const QJsonObject& view) {
    QStringList out;
    const auto collect = [&](const QJsonArray& highlights) {
        for (const auto& h : highlights) {
            if (h.toObject().value("note").isString()) out << h.toObject().value("note").toString();
            for (const auto& c : h.toObject().value("conflicts").toArray()) out << c.toString();
        }
    };
    for (const auto& i : view.value("items").toArray()) collect(i.toObject().value("highlights").toArray());
    for (const auto& d : view.value("deleted").toArray()) collect(d.toObject().value("recoverable").toArray());
    for (const auto& r : view.value("recovered").toArray()) collect(r.toObject().value("notes").toArray());
    return out;
}

}

class tst_readlatermerge : public QObject {
    Q_OBJECT
private slots:
    // ---- the merge, against the RILL-56 prototype --------------------------------------------

    // tests/fixtures/readlater-sync/merge-trace.json records the prototype's random three-device
    // histories (make_merge_trace.py): saves, edits, tags, highlights, notes, removals, deletes and
    // compactions, with clock skew, exchanged in random partial orders. Replaying them here must
    // give the prototype's libraries byte for byte after every compaction and at the end, and its
    // views. RILL_MERGE_TRACE names a longer trace to replay by hand.
    void replaysThePrototypesHistories() {
        const QString path = qEnvironmentVariable("RILL_MERGE_TRACE",
                                                  QStringLiteral(RILL_FIXTURES_DIR "/readlater-sync/merge-trace.json"));
        const auto trace = readTrace(path);
        QCOMPARE(trace.value("format").toString(), QStringLiteral("rill-readlater-merge-trace"));
        const auto trials = trace.value("trials").toArray();
        QVERIFY(trials.size() >= 40);
        int compactions = 0, joins = 0, ops = 0, replays = 0, recovered = 0, deleted = 0, conflicts = 0;
        for (const auto& t : trials) {
            const auto trial = t.toObject();
            const auto seed = trial.value("seed").toInteger();
            std::map<QString, Library> states;
            std::map<QString, QJsonObject> byDot;
            std::map<QString, QList<QJsonObject>> journal;
            std::map<std::pair<QString, qint64>, Library> snapshots;
            for (const auto& e : trial.value("events").toArray()) {
                const auto event = e.toObject();
                if (event.contains("make")) {
                    const QString dev = event.value("make").toString();
                    const auto op = event.value("op").toObject();
                    const QString dot = op.value("dot").toString();
                    // Every op the prototype makes passes this version's validation.
                    const QString error = checkOp(op, dev, dotSeq(dot));
                    QVERIFY2(error.isEmpty(), qPrintable(QStringLiteral("seed %1: %2").arg(seed).arg(error)));
                    applyOp(states[dev], op);
                    byDot[dot] = op;
                    journal[dev] << op;
                    ++ops;
                } else if (event.contains("apply")) {
                    applyOp(states[event.value("apply").toString()], byDot.at(event.value("dot").toString()));
                } else if (event.contains("compact")) {
                    const QString dev = event.value("compact").toString();
                    states[dev] = compact(states[dev], event.value("now").toInteger());
                    QVERIFY2(digest(states[dev]) == event.value("state").toString(),
                             qPrintable(QStringLiteral("seed %1: compaction by %2 differs").arg(seed).arg(dev)));
                    snapshots[{dev, event.value("snap").toInteger()}] = states[dev];
                    ++compactions;
                } else if (event.contains("join")) {
                    const QString dev = event.value("join").toString();
                    states[dev] = join(states[dev], snapshots.at({event.value("from").toString(), event.value("snap").toInteger()}));
                    ++joins;
                }
            }
            const auto views = trial.value("views").toObject();
            const auto states0 = trial.value("states").toObject();
            for (const auto& dev : views.keys()) {
                const auto mine = toJson(view(states[dev]));
                QVERIFY2(mine == views.value(dev).toObject(),
                         qPrintable(QStringLiteral("seed %1, %2: %3").arg(seed).arg(dev, firstDifference(mine, views.value(dev)))));
                QVERIFY2(digest(states[dev]) == states0.value(dev).toString(),
                         qPrintable(QStringLiteral("seed %1, %2: library differs").arg(seed).arg(dev)));
                // The stored form reads back to the same library.
                QString error;
                const auto back = libraryFromJson(toJson(states[dev]), &error);
                QVERIFY2(back, qPrintable(error));
                QCOMPARE(digest(*back), digest(states[dev]));
                recovered += views.value(dev).toObject().value("recovered").toArray().size();
                deleted += views.value(dev).toObject().value("deleted").toArray().size();
                for (const auto& item : views.value(dev).toObject().value("items").toArray())
                    for (const auto& h : item.toObject().value("highlights").toArray())
                        conflicts += h.toObject().value("conflicts").toArray().size();
            }
            const auto exports = trial.value("exports").toObject();
            for (const auto& dev : exports.keys())
                QCOMPARE(exportLibrary(view(states[dev])), exports.value(dev).toObject());
            if (trial.contains("replay")) {
                // Without compaction a fresh device replaying every journal, device by device in
                // both orders or interleaved at random, twice, shows the same library. Each device's
                // own ops stay in sequence, as its segments do.
                ++replays;
                Library fresh, backwards, shuffled;
                QRandomGenerator rng{quint32(seed)};
                for (int round = 0; round < 2; ++round) {
                    for (const auto& [dev, ops] : journal)
                        for (const auto& op : ops) applyOp(fresh, op);
                    for (auto it = journal.rbegin(); it != journal.rend(); ++it)
                        for (const auto& op : it->second) applyOp(backwards, op);
                    std::map<QString, qsizetype> next;
                    for (;;) {
                        QStringList open;
                        for (const auto& [dev, ops] : journal) if (next[dev] < ops.size()) open << dev;
                        if (open.isEmpty()) break;
                        const QString dev = open.at(rng.bounded(int(open.size())));
                        applyOp(shuffled, journal.at(dev).at(next[dev]++));
                    }
                }
                QCOMPARE(toJson(view(fresh)), trial.value("replay").toObject());
                QCOMPARE(toJson(view(backwards)), trial.value("replay").toObject());
                QCOMPARE(toJson(view(shuffled)), trial.value("replay").toObject());
            }
            // Each device's journal makes a segment that reads back exactly.
            for (const auto& [dev, ops] : journal) {
                if (ops.isEmpty()) continue;
                const auto decoded = decodeSegment(encodeSegment(dev, ops), dev);
                QVERIFY2(decoded.ok(), qPrintable(decoded.error));
                QCOMPARE(decoded.segment.ops, ops);
            }
        }
        qInfo("%lld trials, %d ops, %d compactions, %d snapshot joins, %d replays; at the end %d deleted with notes, "
              "%d recovered, %d conflicting copies",
              qint64(trials.size()), ops, compactions, joins, replays, deleted, recovered, conflicts);
        QVERIFY(compactions > 0 && joins > 0 && replays > 0);
    }

    // Forty concurrent versions of one note and an edit that saw half of them: every arrival order
    // gives the same library, and every version the edit did not see stays.
    void noteVersionsConvergeInAnyOrder() {
        Library base;
        applyOp(base, stamp(saveOp(base, kOne, "u1", std::nullopt, 1000), "dev-a", 1, {1000, 0, "dev-a"}));
        applyOp(base, stamp(highlightOp(base, kOne, "h1", {{}, "q", "", "", 0, 1, "x"}), "dev-a", 2, {1001, 0, "dev-a"}));
        QList<QJsonObject> notes;
        Library half = base;
        for (int i = 0; i < 40; ++i) {
            const QString dev = QStringLiteral("dev-%1").arg(i);
            notes << stamp(noteOp(base, kOne, "h1", QStringLiteral("text %1").arg(i)), dev, 1, {2000 + i, 0, dev});
            if (i < 20) applyOp(half, notes.last());
        }
        const auto edit = stamp(noteOp(half, kOne, "h1", "edited"), "dev-a", 3, {5000, 0, "dev-a"});
        Library forward = base, backward = base;
        for (const auto& n : notes) applyOp(forward, n);
        applyOp(forward, edit);
        applyOp(backward, edit);
        for (auto it = notes.crbegin(); it != notes.crend(); ++it) applyOp(backward, *it);
        // The same library. (A replaced entry for a version that arrived after the edit can stay in
        // the bookkeeping until the next join, as in the prototype; it shows nothing.)
        QCOMPARE(toJson(view(forward)), toJson(view(backward)));
        QCOMPARE(toJson(view(join(forward, backward))), toJson(view(forward)));
        const auto item = linkView(forward, kOne).item;
        QVERIFY(item);
        QCOMPARE(item->highlights.first().note.value_or(QString()), QStringLiteral("edited"));
        QCOMPARE(item->highlights.first().conflicts.size(), 20);
        QVERIFY(item->highlights.first().conflicts.contains("text 39"));
        QVERIFY(!item->highlights.first().conflicts.contains("text 0"));
        applyOp(forward, notes.first());                            // a late copy of a replaced version
        QCOMPARE(toJson(view(forward)), toJson(view(backward)));
    }

    // The app's note holds the conflicting copies that fit in a note; an edit replaces only those, so a
    // copy too long to show is never replaced unseen.
    void aNoteEditReplacesOnlyWhatWasShown() {
        Library lib;
        applyOp(lib, stamp(saveOp(lib, kOne, "u1", std::nullopt, 1000), "dev-a", 1, {1000, 0, "dev-a"}));
        applyOp(lib, stamp(highlightOp(lib, kOne, "h1", {{}, "q", "", "", 0, 1, "x"}), "dev-a", 2, {1001, 0, "dev-a"}));
        const Library base = lib;
        applyOp(lib, stamp(noteOp(base, kOne, "h1", QString(6000, 'b')), "dev-b", 1, {2000, 0, "dev-b"}));
        applyOp(lib, stamp(noteOp(base, kOne, "h1", "short"), "dev-c", 1, {2001, 0, "dev-c"}));
        applyOp(lib, stamp(noteOp(base, kOne, "h1", QString(6000, 'd')), "dev-d", 1, {2002, 0, "dev-d"}));
        const auto h = linkView(lib, kOne).item->highlights.first();
        const auto shown = shownNote(h);
        QVERIFY(shown.text.size() <= readlater::kMaxNoteLength);
        QVERIFY(shown.text.startsWith(QString(6000, 'd')));              // the latest
        QVERIFY(shown.text.contains("short"));
        QVERIFY(!shown.text.contains(QString(6000, 'b')));               // would not fit
        QCOMPARE(shown.dots, (QStringList{"dev-d:1", "dev-c:1"}));
        applyOp(lib, stamp(noteOp(lib, kOne, "h1", "merged", shown.dots), "dev-a", 3, {3000, 0, "dev-a"}));
        const auto after = linkView(lib, kOne).item->highlights.first();
        QCOMPARE(after.note.value_or(QString()), QStringLiteral("merged"));
        QCOMPARE(after.conflicts, QStringList{QString(6000, 'b')});
    }

    void snapshotsAreCheckedWhole() {
        Library lib;
        applyOp(lib, stamp(saveOp(lib, kOne, "u1", QStringLiteral("T"), 1000), "dev-a", 1, {1000, 0, "dev-a"}));
        const QByteArray data = encodeSnapshot("dev-a", lib, 1000, 0);
        const auto ok = decodeSnapshot(data, "dev-a");
        QVERIFY2(ok.ok(), qPrintable(ok.error));
        QCOMPARE(canonical(toJson(ok.snapshot.library)), canonical(toJson(lib)));
        QVERIFY(snapshotName(1, data).startsWith("snap-000000000001-"));
        QVERIFY(snapshotName(1, data) != snapshotName(1, encodeSnapshot("dev-a", Library{}, 1000, 0)));
        QCOMPARE(decodeSnapshot(data, "dev-b").refusal, Refusal::Invalid);
        QCOMPARE(decodeSnapshot(data, "dev-a", 1000 - 2 * readlater::kDayMs).refusal, Refusal::Ahead);
        QJsonObject body{{"state", toJson(lib)}, {"hlc", QJsonArray{1000, 0}}};
        QCOMPARE(decodeSnapshot(encode("snapshot", "dev-a", body, kFormatVersion + 1), "dev-a").refusal, Refusal::Newer);
        auto fileRecord = recordToJson(lib.items.at(kOne));
        fileRecord.insert("url", "file:///etc/passwd");
        auto longNote = recordToJson(lib.items.at(kOne));
        longNote.insert("title", QJsonObject{{"dev-a:1", QJsonArray{QString(readlater::kMaxTitleLength + 1, 'x'),
                                                                     QJsonArray{1000, 0, "dev-a"}}}});
        for (const auto& [path, value] : std::vector<std::pair<QString, QJsonValue>>{
                 {"ctx", QJsonObject{{"../escape", 1}}}, {"labels", QJsonObject{{"k", "not a label"}}},
                 {"items", QJsonObject{{kOne, QJsonObject{{"url", kOne}}}}},
                 {"items", QJsonObject{{"file:///etc/passwd", fileRecord}}},       // only http and https, as in ops
                 {"items", QJsonObject{{kOne, longNote}}}}) {                      // and the same limits
            auto state = toJson(lib).toObject();
            state.insert(path, value);
            body.insert("state", state);
            QCOMPARE(decodeSnapshot(encode("snapshot", "dev-a", body), "dev-a").refusal, Refusal::Invalid);
        }
        {
            // Saves dated past the writer's clock, as for ops.
            Library future;
            applyOp(future, stamp(saveOp(future, kOne, "u1", std::nullopt, 1000 + 3 * readlater::kDayMs), "dev-a", 1,
                                  {1000 + 3 * readlater::kDayMs, 0, "dev-a"}));
            QCOMPARE(decodeSnapshot(encodeSnapshot("dev-a", future, 1000, 0), "dev-a").refusal, Refusal::Invalid);
        }
        // A tag whose label normalizes to nothing shows its key, normalized and within Store's length.
        QVERIFY(localTagLabel(QString(QChar(0x200B)), QString(300, 'k')).size() <= Store::kMaxTagLength);
        QCOMPARE(localTagLabel(QStringLiteral(" Rust "), QStringLiteral("rust")), QStringLiteral("Rust"));
        // A cleared note with a conflicting copy starts with the copy's heading.
        HighlightView cleared;
        cleared.note = QString();
        cleared.noteDot = QStringLiteral("dev-a:1");
        cleared.conflicts = QStringList{"kept"};
        cleared.conflictDots = QStringList{"dev-b:1"};
        QVERIFY(shownNote(cleared).text.startsWith(QString::fromUtf8(kConflictHeading)));
        // Joiners belong in a link's words, never in its host.
        QVERIFY(syncableLink(QStringLiteral("https://fa.example.org/\u0645\u06CC\u200C\u062E\u0648")));
        QVERIFY(!syncableLink(QStringLiteral("https://exa\u200Cmple.org/page")));
        QVERIFY(!syncableLink(QStringLiteral("https://example.org\u200D/page")));
        // A host Qt accepts with the joiner (it is contextually valid there): still never synced.
        QVERIFY(!syncableLink(QStringLiteral("https://\u0645\u06CC\u200C\u062E\u0648\u0627\u0647\u0645.example/")));
        QVERIFY(!syncableLink(QStringLiteral("https://\u0915\u094D\u200C\u0937.example.org/page")));   // ZWNJ after a virama
        QVERIFY(!syncableLink(QStringLiteral("https://example.org/\u061Cfile")));       // an Arabic letter mark
        QVERIFY(syncableLink(QStringLiteral("https://example.org/?q=a\u200Db")));
        QVERIFY(!validDeviceId(u".."));
        QVERIFY(!validDeviceId(u"a/b"));
        QVERIFY(!validDeviceId(QString(readlater::kMaxDeviceIdLength + 1, 'a')));
        QVERIFY(validDeviceId(u"dev-A_1.2"));
        QVERIFY(!checkOp(QJsonObject{}, "../x", 1).isEmpty());
    }

    // ---- two libraries, through Store -------------------------------------------------------

    // The acceptance scenario: two libraries made before sync meet, then edit offline with a clock
    // two hours apart. a deletes an item b keeps annotating, and both edit one note. Each applies the
    // other's journal twice; two fresh libraries replay both journals in opposite orders, twice.
    // All four end with the same library, in the merge and in the tables the app reads, and no note
    // text is lost.
    void twoOfflineJournalsConverge() {
        qint64 wall = kStart;
        Peer a(&wall), b(&wall, -2 * kHour), c(&wall, 5 * kMinute), d(&wall);
        QVERIFY(a.open() && b.open() && c.open() && d.open());
        // Before sync: a saved one (titled, tagged, highlighted) and two; b saved one too, and three.
        const auto aOne = a.save(kOne);
        a.store.setReadLaterContent(aOne, "One", {}, "<p>One body</p>");
        QVERIFY(a.store.tagArticle(aOne, "Design").ok());
        QVERIFY(a.store.addHighlight(anchorOn(aOne, "shared quote", 3), a.nowS()) > 0);
        QVERIFY(a.save(kTwo) > 0);
        wall += kMinute;
        b.store.setStarred(b.save(kOne), true);
        QVERIFY(b.store.tagArticle(b.save(kThree), "DESIGN").ok());      // the same tag, spelled otherwise
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(b.store.enableReadLaterSync("dev-b"));
        QVERIFY(c.store.enableReadLaterSync("dev-c"));
        QVERIFY(d.store.enableReadLaterSync("dev-d"));
        const auto aFirst = a.publish(), bFirst = b.publish();
        QVERIFY(applyAll(a, "dev-b", bFirst) > 0);
        QVERIFY(applyAll(b, "dev-a", aFirst) > 0);
        QCOMPARE(a.view(), b.view());
        QCOMPARE(a.dump(), b.dump());
        QVERIFY(a.publish().isEmpty() && b.publish().isEmpty());          // applying made no ops of its own
        const auto one = a.view().value("items").toArray().at(0).toObject();
        QCOMPARE(one.value("url").toString(), kOne);
        QCOMPARE(one.value("uids").toArray().size(), 2);                  // one link, both saves
        QVERIFY(one.value("starred").toBool());
        QCOMPARE(one.value("title").toString(), QStringLiteral("One"));

        // Offline, both edit.
        wall += kHour;
        a.store.setRead(a.article(kOne), true);
        QVERIFY(a.store.setHighlightNote(a.highlightId(kOne, "shared quote"), "Note from a", a.nowS()));
        QVERIFY(a.store.removeSavedItem(a.article(kTwo)));
        QVERIFY(a.store.tagArticle(a.article(kThree), "Later").ok());
        wall += kMinute;
        QVERIFY(b.store.setHighlightNote(b.highlightId(kOne, "shared quote"), "Note from b", b.nowS()));
        const auto bTwo = b.article(kTwo);
        QVERIFY(bTwo > 0);
        auto onTwo = anchorOn(bTwo, "kept by b", 9);
        onTwo.note = "Note on two by b, see dev-a:99999";      // text that looks like a dot is only text
        QVERIFY(b.store.addHighlight(onTwo, b.nowS()) > 0);
        b.store.setStarred(bTwo, true);
        b.store.setStarred(b.article(kOne), false);       // b's clock is 2 h behind, but it saw a's star
        const auto aSegs = a.publish(), bSegs = b.publish();
        QVERIFY(!aSegs.isEmpty() && !bSegs.isEmpty());

        // Each applies the other's journal, twice: the second time changes nothing.
        QVERIFY(applyAll(a, "dev-b", bSegs) > 0);
        const auto aAfter = a.everything();
        QCOMPARE(applyAll(a, "dev-b", bSegs), 0);
        QCOMPARE(applyAll(a, "dev-b", bFirst + bSegs), 0);
        QCOMPARE(a.everything(), aAfter);
        QVERIFY(applyAll(b, "dev-a", aSegs) > 0);
        QCOMPARE(applyAll(b, "dev-a", aSegs), 0);
        // Fresh libraries replay both journals, a's first or b's first, twice.
        for (int round = 0; round < 2; ++round) {
            QVERIFY(applyAll(c, "dev-a", a.sent) >= 0);
            QVERIFY(applyAll(c, "dev-b", b.sent) >= 0);
            QVERIFY(applyAll(d, "dev-b", b.sent) >= 0);
            QVERIFY(applyAll(d, "dev-a", a.sent) >= 0);
        }
        const auto expected = a.view();
        for (Peer* p : {&b, &c, &d}) {
            QVERIFY2(p->view() == expected, qPrintable(firstDifference(p->view(), expected)));
            QVERIFY2(p->dump() == a.dump(), qPrintable(firstDifference(p->dump(), a.dump())));
            QVERIFY(p->publish().isEmpty());
        }
        QVERIFY(a.publish().isEmpty());

        // What converged: a's delete wins over b's star, b's note on two stays recoverable, both
        // texts of the shared note are kept, a's later read mark stands, and b's unstar wins.
        const auto items = expected.value("items").toArray();
        QCOMPARE(items.size(), 2);
        QCOMPARE(a.article(kTwo), 0);
        const auto deleted = expected.value("deleted").toArray();
        QCOMPARE(deleted.size(), 1);
        QCOMPARE(deleted.at(0).toObject().value("url").toString(), kTwo);
        const auto texts = noteTexts(expected);
        for (const auto& note : {"Note from a", "Note from b", "Note on two by b, see dev-a:99999"})
            QVERIFY2(texts.contains(QLatin1String(note)), note);
        const auto shared = items.at(0).toObject().value("highlights").toArray().at(0).toObject();
        QCOMPARE(shared.value("note").toString(), QStringLiteral("Note from a"));   // a's edit is later by HLC
        QCOMPARE(shared.value("conflicts").toArray(), QJsonArray{"Note from b"});
        QVERIFY(items.at(0).toObject().value("read").toBool());
        QVERIFY(!items.at(0).toObject().value("starred").toBool());
        QCOMPARE(items.at(1).toObject().value("tags").toArray(), (QJsonArray{"Design", "Later"}));
        // Two spellings of one tag are one tag on every device.
        for (Peer* p : {&a, &b, &c, &d}) QCOMPARE(p->store.tags()->size(), 2);

        // The app shows one note per highlight: the conflicting copy is in it, under a heading, so
        // editing the note never discards a text nobody saw.
        const auto aNote = a.store.highlight(a.highlightId(kOne, "shared quote"))->note;
        QCOMPARE(aNote, QStringLiteral("Note from a\n\n") + QString::fromUtf8(readlater::kConflictHeading) + "\nNote from b");
        QCOMPARE(b.store.highlight(b.highlightId(kOne, "shared quote"))->note, aNote);
        wall += kMinute;
        QVERIFY(a.store.setHighlightNote(a.highlightId(kOne, "shared quote"), aNote + " (merged)", a.nowS()));
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QVERIFY(b.publish().isEmpty());
        const auto resolved = b.view().value("items").toArray().at(0).toObject().value("highlights").toArray().at(0).toObject();
        QCOMPARE(resolved.value("conflicts").toArray().size(), 0);
        QVERIFY(resolved.value("note").toString().contains("Note from b"));
        QCOMPARE(b.store.highlight(b.highlightId(kOne, "shared quote"))->note, aNote + " (merged)");
    }

    // A file this version cannot apply, whole, leaves the library as it was: a newer format, a
    // damaged checksum, another device's name, one op of an unknown type or a wrong field, a gap, a
    // clock over a day ahead, our own id, and sync turned off. The next valid file still applies.
    void invalidFilesLeaveTheLibraryIntact() {
        qint64 wall = kStart;
        Peer a(&wall), b(&wall), ahead(&wall, 3 * readlater::kDayMs), off(&wall);
        QVERIFY(a.open() && b.open() && ahead.open() && off.open());
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(b.store.enableReadLaterSync("dev-b"));
        QVERIFY(ahead.store.enableReadLaterSync("dev-ahead"));
        a.save(kOne);
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        const auto bOne = b.article(kOne);
        b.store.setStarred(bOne, true);
        QVERIFY(b.store.tagArticle(bOne, "Kept").ok());
        b.save(kTwo);
        const auto first = b.publish();
        QCOMPARE(first.size(), 1);
        b.store.setRead(bOne, true);
        const auto second = b.publish();
        const auto before = a.everything();
        const auto refused = [&](const QString& device, const QByteArray& data, readlater::Refusal why) {
            const auto r = a.store.applyReadLaterSegment(device, data);
            if (r.ok || r.refusal != why) {
                qWarning() << "expected refusal" << int(why) << "got ok" << r.ok << int(r.refusal) << r.error;
                return false;
            }
            return a.everything() == before;
        };
        const auto decoded = readlater::decodeSegment(first.at(0), "dev-b");
        QVERIFY(decoded.ok());
        QVERIFY(decoded.segment.ops.size() >= 3);
        QVERIFY(refused("dev-b", readlater::encode("segment", "dev-b", decoded.body, readlater::kFormatVersion + 1),
                        readlater::Refusal::Newer));
        QByteArray damaged = first.at(0);
        damaged.replace("example.org/two", "example.org/twX");
        QVERIFY(refused("dev-b", damaged, readlater::Refusal::Unreadable));
        QVERIFY(refused("dev-b", first.at(0).left(first.at(0).size() / 2), readlater::Refusal::Unreadable));
        QVERIFY(refused("dev-c", first.at(0), readlater::Refusal::Invalid));
        for (const auto& [field, value] : std::vector<std::pair<QString, QJsonValue>>{
                 {"type", "explode"}, {"url", "file:///etc/passwd"}, {"saved_at", "soon"}, {"uid", QJsonValue()},
                 {"replaces", QJsonArray{"read"}},
                 // Seen ops of a that a never made: another installation publishing as b's peer.
                 {"seen", QJsonObject{{"dev-a", 999}}}, {"origin", QJsonArray{"dev-a:999"}},
                 // A lone surrogate: SQLite would store it altered and the record would not read back.
                 {"uid", QString(QChar(0xD800)) + "x"}}) {
            auto ops = decoded.segment.ops;
            ops[1].insert(field, value);
            QVERIFY2(refused("dev-b", readlater::encodeSegment("dev-b", ops), readlater::Refusal::Invalid), qPrintable(field));
        }
        QVERIFY(refused("dev-b", second.at(0), readlater::Refusal::Gap));
        // A snapshot that has seen more of a than a made.
        {
            Library claimed;
            claimed.ctx["dev-a"] = 999;
            const auto data = readlater::encodeSnapshot("dev-b", claimed, kStart, 0);
            const auto r = a.store.joinReadLaterSnapshot("dev-b", readlater::snapshotName(1, data), data);
            QVERIFY(!r.ok && r.refusal == readlater::Refusal::Invalid);
            QCOMPARE(a.everything(), before);
            // Bytes that are not the ones its name was made from: a damaged or unfinished upload.
            const auto valid = readlater::encodeSnapshot("dev-b", Library{}, kStart, 0);
            const auto misnamed = a.store.joinReadLaterSnapshot("dev-b", readlater::snapshotName(1, data), valid);
            QVERIFY(!misnamed.ok && misnamed.refusal == readlater::Refusal::Unreadable);
            QCOMPARE(a.everything(), before);
        }
        ahead.save(kThree);
        QVERIFY(refused("dev-ahead", ahead.publish().at(0), readlater::Refusal::Ahead));
        QVERIFY(refused("dev-a", first.at(0), readlater::Refusal::Invalid));         // never our own ops
        QVERIFY(!off.store.applyReadLaterSegment("dev-b", first.at(0)).ok);
        QVERIFY(!off.store.readLaterOutgoing());
        QCOMPARE(off.store.articles({ViewKind::ReadLater}).size(), 0);
        // The valid files still apply, in order, once.
        QCOMPARE(applyAll(a, "dev-b", first), int(decoded.segment.ops.size()));
        QVERIFY(applyAll(a, "dev-b", second) > 0);
        QCOMPARE(a.dump(), b.dump());
        QCOMPARE(a.view(), b.view());
    }

    // A failure after part of a segment was written (here, the database refusing one highlight)
    // rolls the whole transaction back: no record, link, tag, context or clock change survives. The
    // retry applies it exactly once.
    void aFailedApplyRollsBackAndRetries() {
        qint64 wall = kStart;
        Peer a(&wall), b(&wall, 10 * kMinute);
        QVERIFY(a.open() && b.open());
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(b.store.enableReadLaterSync("dev-b"));
        a.store.setStarred(a.save(kOne), true);
        const auto bOne = b.save(kOne);
        QVERIFY(b.store.tagArticle(bOne, "New tag").ok());
        b.save(kTwo);
        QVERIFY(b.store.addHighlight(anchorOn(b.article(kTwo), "boom", 0), b.nowS()) > 0);
        const auto segments = b.publish();
        const auto aSegs = a.publish();
        const auto before = a.everything();
        const auto stateBefore = a.store.readLaterSyncState();
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("rollback"); });
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "rollback");
            db.setDatabaseName(a.path());
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("CREATE TRIGGER boom BEFORE INSERT ON highlights WHEN new.quote = 'boom' "
                           "BEGIN SELECT RAISE(ABORT, 'boom'); END"));
            const auto r = a.store.applyReadLaterSegment("dev-b", segments.at(0));
            QVERIFY(!r.ok);
            QCOMPARE(a.everything(), before);
            QCOMPARE(a.store.readLaterSyncState()->clock.ms, stateBefore->clock.ms);
            QCOMPARE(a.store.tags()->size(), 0);
            QVERIFY(a.publish().isEmpty());
            QVERIFY(q.exec("DROP TRIGGER boom"));
            db.close();
        }
        const auto r = a.store.applyReadLaterSegment("dev-b", segments.at(0));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.applied, int(readlater::decodeSegment(segments.at(0), "dev-b").segment.ops.size()));
        QCOMPARE(a.store.applyReadLaterSegment("dev-b", segments.at(0)).applied, 0);
        QVERIFY(applyAll(b, "dev-a", aSegs + a.publish()) > 0);
        QCOMPARE(a.dump(), b.dump());
        QCOMPARE(a.store.highlights(a.article(kTwo))->size(), 1);
        QCOMPARE(a.store.tags()->size(), 1);
    }

    // A device away for 200 days returns with edits to an item the other deleted and then collected.
    // The item does not come back; the returning device's notes are kept as recovered notes and its
    // star and tag go. A fresh library from the snapshot agrees. Saving the link again keeps it.
    void aStaleDeviceDoesNotResurrectADeletedItem() {
        qint64 wall = kStart;
        Peer a(&wall), b(&wall, -kHour), c(&wall);
        QVERIFY(a.open() && b.open() && c.open());
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(b.store.enableReadLaterSync("dev-b"));
        QVERIFY(c.store.enableReadLaterSync("dev-c"));
        const auto aOne = a.save(kOne);
        QVERIFY(a.store.tagArticle(aOne, "Old").ok());
        QVERIFY(a.store.addHighlight(anchorOn(aOne, "first", 0), a.nowS()) > 0);
        a.save(kTwo);
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        const QString uid = *b.store.savedItemUid(b.article(kOne));
        // b, offline: star, tag, a note on a's highlight and a highlight of its own.
        wall += kHour;
        b.store.setStarred(b.article(kOne), true);
        QVERIFY(b.store.tagArticle(b.article(kOne), "Mine").ok());
        QVERIFY(b.store.setHighlightNote(b.highlightId(kOne, "first"), "b's note", b.nowS()));
        auto own = anchorOn(b.article(kOne), "second", 40);
        own.note = "b's own";
        QVERIFY(b.store.addHighlight(own, b.nowS()) > 0);
        // a deletes it, keeps editing, and 200 days later collects the tombstone.
        QVERIFY(a.store.removeSavedItem(aOne));
        a.store.setStarred(a.article(kTwo), true);
        a.publish();
        const auto early = a.store.compactReadLater();             // within the retention: kept
        QVERIFY(early && !early->data.isEmpty());
        QCOMPARE(a.view().value("deleted").toArray().size(), 1);
        wall += 200 * readlater::kDayMs;
        a.store.setRead(a.article(kTwo), true);
        QVERIFY(!a.store.compactReadLater());                      // an unpublished op refuses it
        a.publish();
        const auto snapshot = a.store.compactReadLater();
        QVERIFY(snapshot && !snapshot->data.isEmpty());
        QVERIFY(snapshot->name.startsWith("snap-"));
        QVERIFY(!a.view().value("deleted").toArray().size());      // the tombstone is gone
        // b returns: it joins the snapshot, then a's journal; a applies b's.
        const auto bSegs = b.publish();
        const auto joined = b.store.joinReadLaterSnapshot("dev-a", snapshot->name, snapshot->data);
        QVERIFY2(joined.ok, qPrintable(joined.error));
        QCOMPARE(b.store.joinReadLaterSnapshot("dev-a", snapshot->name, snapshot->data).applied, 0);
        QVERIFY(applyAll(b, "dev-a", a.sent) >= 0);
        QVERIFY(applyAll(a, "dev-b", bSegs) > 0);
        QVERIFY(c.store.joinReadLaterSnapshot("dev-a", snapshot->name, snapshot->data).ok);
        QVERIFY(applyAll(c, "dev-b", b.sent) > 0);
        QVERIFY(applyAll(c, "dev-a", a.sent) >= 0);
        for (Peer* p : {&b, &c}) {
            QVERIFY2(p->view() == a.view(), qPrintable(firstDifference(p->view(), a.view())));
            QCOMPARE(p->dump(), a.dump());
        }
        QCOMPARE(a.article(kOne), 0);
        QCOMPARE(b.article(kOne), 0);
        const auto recovered = a.view().value("recovered").toArray();
        QCOMPARE(recovered.size(), 1);
        QCOMPARE(recovered.at(0).toObject().value("url").toString(), kOne);
        auto texts = noteTexts(a.view());
        texts.sort();
        QCOMPARE(texts, (QStringList{"b's note", "b's own"}));
        // A recovered note can be dismissed too, on every device; the other stays.
        QString noteId;
        for (const auto& n : recovered.at(0).toObject().value("notes").toArray())
            if (n.toObject().value("note").toString() == QLatin1String("b's note")) noteId = n.toObject().value("id").toString();
        QVERIFY(!noteId.isEmpty());
        QVERIFY(a.store.dismissReadLaterNote(kOne, noteId));
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QCOMPARE(noteTexts(b.view()), QStringList{"b's own"});
        QCOMPARE(b.view(), a.view());
        QVERIFY(b.publish().isEmpty() && a.publish().isEmpty());
        // Saving the link again keeps it, with what the delete never saw. The collected record has no
        // save left, so the item takes a new uid (before collection it keeps the original, below).
        wall += kMinute;
        const auto again = b.save(kOne);
        QVERIFY(again > 0);
        QVERIFY(applyAll(a, "dev-b", b.publish()) > 0);
        QCOMPARE(a.dump(), b.dump());
        QCOMPARE(a.view(), b.view());
        QCOMPARE(*a.store.savedItemUid(a.article(kOne)), *b.store.savedItemUid(b.article(kOne)));
        QVERIFY(*b.store.savedItemUid(b.article(kOne)) != uid);
        QVERIFY(!a.store.article(a.article(kOne))->isRead);
        QCOMPARE(a.store.highlights(a.article(kOne))->size(), 1);          // b's own highlight, never seen by the delete
    }

    // Before collection, saving a deleted link again revives the item under its original uid with
    // its tags and notes, and the notes the delete never saw are recoverable until then.
    void aResaveRevivesTheDeletedItem() {
        qint64 wall = kStart;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open());
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(b.store.enableReadLaterSync("dev-b"));
        const auto aOne = a.save(kOne);
        QVERIFY(a.store.tagArticle(aOne, "Kept").ok());
        const QString uid = *a.store.savedItemUid(aOne);
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        auto h = anchorOn(b.article(kOne), "unseen", 2);
        h.note = "b wrote this";
        QVERIFY(b.store.addHighlight(h, b.nowS()) > 0);
        QVERIFY(a.store.removeSavedItem(aOne));
        QVERIFY(applyAll(a, "dev-b", b.publish()) > 0);
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QCOMPARE(a.view(), b.view());
        QCOMPARE(b.article(kOne), 0);
        const auto deleted = a.view().value("deleted").toArray();
        QCOMPARE(deleted.size(), 1);
        QCOMPARE(noteTexts(a.view()), QStringList{"b wrote this"});
        wall += kMinute;
        const auto revived = a.save(kOne);
        QVERIFY(revived > 0);
        QCOMPARE(*a.store.savedItemUid(revived), uid);
        QCOMPARE(a.store.articleTags(revived)->size(), 1);
        QCOMPARE(a.store.highlights(revived)->size(), 1);
        QCOMPARE(a.store.highlights(revived)->at(0).note, QStringLiteral("b wrote this"));
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QCOMPARE(a.dump(), b.dump());
        QCOMPARE(a.view(), b.view());
    }

    // Every way the app changes a saved article reaches the other library, and applying it there
    // makes no ops of its own.
    void everyLocalChangeIsJournaled() {
        qint64 wall = kStart;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open());
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(b.store.enableReadLaterSync("dev-b"));
        const auto one = a.save(kOne), two = a.save(kTwo);
        int step = 0;
        const auto check = [&](const char* what) {
            ++step;
            wall += kMinute;
            const auto segs = a.publish();
            if (segs.isEmpty()) { qWarning() << what << "made no ops"; return false; }
            if (applyAll(b, "dev-a", segs) <= 0) return false;
            if (!b.publish().isEmpty()) { qWarning() << what << "echoed"; return false; }
            if (a.dump() != b.dump()) { qWarning() << what << firstDifference(a.dump(), b.dump()); return false; }
            return a.view() == b.view();
        };
        QVERIFY(check("save"));
        a.store.setRead(one, true);                                   QVERIFY(check("setRead"));
        a.store.setStarred(one, true);                                QVERIFY(check("setStarred"));
        a.store.markReadByIds({two});                                 QVERIFY(check("markReadByIds"));
        a.store.setRead(two, false);
        a.store.setRead(one, false);                                  QVERIFY(check("setRead unread"));
        a.store.markAllRead({ViewKind::ReadLater}, a.nowS() + 60);    QVERIFY(check("markAllRead"));
        a.store.setReadLaterContent(one, "Extracted title", "Someone", "<p>Body</p>");
        QVERIFY(check("setReadLaterContent"));
        QCOMPARE(b.store.article(b.article(kOne))->title, QStringLiteral("Extracted title"));
        QVERIFY(b.store.article(b.article(kOne))->contentHtml != QStringLiteral("<p>Body</p>"));   // bodies stay local
        QCOMPARE(a.save(kOne), one);                                  QVERIFY(check("save again"));
        QVERIFY(!b.store.article(b.article(kOne))->isRead);
        QVERIFY(a.store.tagArticle(one, "Alpha").ok());
        QVERIFY(a.store.tagArticle(two, "Beta").ok());                QVERIFY(check("tagArticle"));
        const auto tagId = [&](Peer& p, const QString& label) {
            const auto tags = p.store.tags().value_or(QList<TagRecord>{});
            for (const auto& t : tags) if (t.label == label) return t.id;
            return qint64(0);
        };
        QVERIFY(a.store.renameTag(tagId(a, "Alpha"), "ALPHA").ok()); QVERIFY(check("renameTag label"));
        QVERIFY(tagId(b, "ALPHA") > 0);
        QVERIFY(a.store.renameTag(tagId(a, "ALPHA"), "Gamma").ok()); QVERIFY(check("renameTag key"));
        QVERIFY(a.store.mergeTags(tagId(a, "Beta"), tagId(a, "Gamma"))); QVERIFY(check("mergeTags"));
        QVERIFY(a.store.untagArticle(one, tagId(a, "Gamma")));       QVERIFY(check("untagArticle"));
        QVERIFY(a.store.removeTag(tagId(a, "Gamma")));               QVERIFY(check("removeTag"));
        const auto hl = a.store.addHighlight(anchorOn(one, "quote", 5), a.nowS());
        QVERIFY(hl > 0);                                              QVERIFY(check("addHighlight"));
        QVERIFY(a.store.setHighlightNote(hl, "A note", a.nowS()));    QVERIFY(check("setHighlightNote"));
        QVERIFY(a.store.setHighlightNote(hl, "", a.nowS()));          QVERIFY(check("clear note"));
        QVERIFY(a.store.moveHighlights({anchorOn(one, "quote", 50)}) || true);
        QVERIFY(a.store.removeHighlight(hl));                         QVERIFY(check("removeHighlight"));
        QVERIFY(a.store.removeSavedItem(two));                        QVERIFY(check("removeSavedItem"));
        QCOMPARE(b.article(kTwo), 0);
        QVERIFY(a.save(kTwo) > 0);                                    QVERIFY(check("save after delete"));
        QVERIFY(step >= 20);
    }

    // Enrolling a library and applying it elsewhere at size: RILL_MERGE_ITEMS=2000 times the spec's
    // measured size by hand.
    void aLargeLibraryEnrollsAndApplies() {
        const int count = qEnvironmentVariableIntValue("RILL_MERGE_ITEMS") > 0 ? qEnvironmentVariableIntValue("RILL_MERGE_ITEMS") : 300;
        qint64 wall = kStart;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open());
        QVERIFY(a.store.beginBulk());
        for (int i = 0; i < count; ++i) {
            const auto id = a.save(QStringLiteral("https://example.org/p/%1").arg(i));
            if (i % 4 == 0) QVERIFY(a.store.tagArticle(id, QStringLiteral("Tag %1").arg(i % 3)).ok());
            if (i % 2 == 0) {
                auto h = anchorOn(id, "a quote", 10);
                h.note = QString(150, 'n');
                QVERIFY(a.store.addHighlight(h, a.nowS()) > 0);
            }
        }
        QVERIFY(a.store.endBulk());
        QElapsedTimer timer;
        timer.start();
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        const auto enrolled = timer.restart();
        QVERIFY(b.store.enableReadLaterSync("dev-b"));
        const auto segments = a.publish();
        const auto published = timer.restart();
        QVERIFY(applyAll(b, "dev-a", segments) > 0);
        const auto applied = timer.restart();
        a.store.setRead(a.article("https://example.org/p/1"), true);
        const auto oneEdit = timer.restart();
        qInfo("%d items: enroll %lld ms, publish %lld ms (%lld segments), apply %lld ms, one edit %lld ms",
              count, enrolled, published, qint64(segments.size()), applied, oneEdit);
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QVERIFY2(a.dump() == b.dump(), qPrintable(firstDifference(a.dump(), b.dump())));
        QCOMPARE(a.view(), b.view());
        QVERIFY(b.publish().isEmpty());
    }

    // A link sync cannot carry stays as it is, local-only: one with decoded characters (a space, as
    // links are stored) syncs; one past the length limit is kept and never written over, whether it
    // was saved before sync was on or after.
    void unusualLinksAreNeverLost() {
        qint64 wall = kStart;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open());
        const QString spaced = QStringLiteral("https://example.org/a b?q=c d#e f");
        const QString disguised = QStringLiteral("https://example.org/\u202Egnp.exe");          // shows reversed
        const QString persian = QStringLiteral("https://fa.example.org/\u0645\u06CC\u200C\u062E\u0648\u0627\u0647\u0645");   // a ZWNJ in a word
        const QString huge = QStringLiteral("https://example.org/") + QString(readlater::kMaxUrlLength, 'x');
        for (const auto& url : {spaced, huge, disguised, persian}) {
            const auto id = a.save(url);
            QVERIFY(id > 0);
            QVERIFY(a.store.tagArticle(id, "Kept").ok());
            auto h = anchorOn(id, "quote", 1);
            h.note = "A note";
            QVERIFY(a.store.addHighlight(h, a.nowS()) > 0);
        }
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(b.store.enableReadLaterSync("dev-b"));
        const QString later = QStringLiteral("https://example.org/later one");
        const QString hugeLater = huge + "y";
        QVERIFY(a.save(later) > 0);
        QVERIFY(a.save(hugeLater) > 0);
        for (const auto& url : {spaced, huge, disguised, later, hugeLater}) QVERIFY2(a.article(url) > 0, qPrintable(url.left(40)));
        for (const auto& url : {spaced, huge, disguised}) {
            QCOMPARE(a.store.articleTags(a.article(url))->size(), 1);
            QCOMPARE(a.store.highlights(a.article(url))->at(0).note, QStringLiteral("A note"));
        }
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QVERIFY(b.article(spaced) > 0 && b.article(later) > 0 && b.article(persian) > 0);
        QCOMPARE(b.store.articleTags(b.article(spaced))->size(), 1);
        QCOMPARE(b.article(huge), 0);
        QCOMPARE(b.article(hugeLater), 0);
        QCOMPARE(b.article(disguised), 0);
        {
            // A link sync cannot carry keeps no mark, so it costs nothing at later commits.
            const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("marks"); });
            auto db = QSqlDatabase::addDatabase("QSQLITE", "marks");
            db.setDatabaseName(a.path());
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("SELECT COUNT(*) FROM readlater_sync_dirty"));
            QVERIFY(q.next());
            QCOMPARE(q.value(0).toInt(), 0);
            q.finish();
            db.close();
        }
        // Later edits to the long one stay local too, and are not undone.
        a.store.setStarred(a.article(huge), true);
        QVERIFY(a.store.article(a.article(huge))->isStarred);
        QVERIFY(a.store.removeSavedItem(a.article(spaced)));
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QCOMPARE(b.article(spaced), 0);
    }

    // An op that passes validation is stored in a form that reads back: a label kept as sent (here
    // one that composition would lengthen) and a key derived here within its limit. Later local
    // edits keep working.
    void everyAcceptedOpReadsBack() {
        qint64 wall = kStart;
        Peer a(&wall);
        QVERIFY(a.open());
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        Library lib;
        QList<QJsonObject> ops;
        const auto add = [&](QJsonObject op) {
            const qint64 seq = ops.size() + 1;
            op = stamp(op, "dev-x", seq, {kStart, seq, "dev-x"});
            applyOp(lib, op);
            ops << op;
        };
        add(saveOp(lib, kOne, "uid-x", std::nullopt, kStart));
        add(tagOp(lib, kOne, QString(200, QChar(0x0958)), Store::tagKey(QString(200, QChar(0x0958))), true));
        auto keyless = tagOp(lib, kOne, QString(60, QChar(0xFDFA)), {}, true);
        keyless.remove("key");
        add(keyless);
        const auto r = a.store.applyReadLaterSegment("dev-x", readlater::encodeSegment("dev-x", ops));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(a.view().value("items").toArray().size(), 1);
        QCOMPARE(a.store.articleTags(a.article(kOne))->size(), 2);
        a.store.setStarred(a.article(kOne), true);
        QVERIFY(a.store.article(a.article(kOne))->isStarred);
        QVERIFY(a.store.tagArticle(a.article(kOne), "Plain").ok());
        QVERIFY(!a.publish().isEmpty());
        // A key folding would grow past its limit is refused before anything is stored.
        auto huge = tagOp(lib, kOne, QString(200, QChar(0xFDFA)), {}, true);
        huge.remove("key");
        QVERIFY(!readlater::checkOp(stamp(huge, "dev-x", 4, {kStart, 4, "dev-x"}), "dev-x", 4).isEmpty());
        // So is a tag turned on with no label.
        auto unnamed = tagOp(lib, kOne, "", "k", true);
        QVERIFY(!readlater::checkOp(stamp(unnamed, "dev-x", 4, {kStart, 4, "dev-x"}), "dev-x", 4).isEmpty());
    }

    // Applying another device's star rewrites only what changed: an unread item keeps its unread
    // revision, so a pending mark-read confirmation still covers it. A local title longer than sync
    // carries stays whole.
    void applyRewritesOnlyWhatChanged() {
        qint64 wall = kStart;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open());
        const auto one = a.save(kOne);
        const QString longTitle = QString(readlater::kMaxTitleLength - 1, 'x') + QString::fromUtf8("\U0001F600") + "tail";
        a.store.setReadLaterContent(one, longTitle, {}, "<p>Body</p>");
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(b.store.enableReadLaterSync("dev-b"));
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QCOMPARE(b.store.article(b.article(kOne))->title, QString(readlater::kMaxTitleLength - 1, 'x'));   // never half a character
        const auto before = a.store.unreadSnapshot({ViewKind::ReadLater}, a.nowS() + 60);
        QVERIFY(before.contains(one));
        b.store.setStarred(b.article(kOne), true);
        QVERIFY(applyAll(a, "dev-b", b.publish()) > 0);
        QVERIFY(a.store.article(one)->isStarred);
        QCOMPARE(a.store.unreadSnapshot({ViewKind::ReadLater}, a.nowS() + 60).value(one), before.value(one));
        QCOMPARE(a.store.article(one)->title, longTitle);
        QVERIFY(a.publish().isEmpty());
    }

    // A recovered or recoverable note can be dismissed, and goes on every device.
    void aDismissedNoteGoesEverywhere() {
        qint64 wall = kStart;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open());
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(b.store.enableReadLaterSync("dev-b"));
        a.save(kOne);
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        auto h = anchorOn(b.article(kOne), "unseen", 2);
        h.note = "b wrote this";
        QVERIFY(b.store.addHighlight(h, b.nowS()) > 0);
        QVERIFY(a.store.removeSavedItem(a.article(kOne)));
        QVERIFY(applyAll(a, "dev-b", b.publish()) > 0);
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QCOMPARE(noteTexts(a.view()), QStringList{"b wrote this"});
        const QString hid = a.view().value("deleted").toArray().at(0).toObject().value("recoverable").toArray()
                                .at(0).toObject().value("id").toString();
        QVERIFY(!a.store.dismissReadLaterNote(kTwo, hid));          // nothing listed there
        QVERIFY(a.store.dismissReadLaterNote(kOne, hid));
        QVERIFY(noteTexts(a.view()).isEmpty());
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QCOMPARE(b.view(), a.view());
        // Saving the link again brings back neither the dismissed highlight nor its note.
        b.save(kOne);
        QVERIFY(applyAll(a, "dev-b", b.publish()) > 0);
        QCOMPARE(a.store.highlights(a.article(kOne))->size(), 0);
        QCOMPARE(a.dump(), b.dump());
    }

    // A link whose local change is not in the merged state yet is never written over: stored state
    // this version cannot read stalls only its own link, and other links' changes and incoming ops go
    // on; once it reads again, the change goes out. A local change no op can carry (here a highlight
    // hash past the limit) stays, whatever arrives for that link. A row saved while the clock ran
    // ahead syncs, dated now.
    void waitingLocalChangesAreNeverOverwritten() {
        qint64 wall = kStart;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open());
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(b.store.enableReadLaterSync("dev-b"));
        for (const auto& url : {kOne, kTwo, kThree}) a.save(url);
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("damage"); });
        QString kept;
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "damage");
            db.setDatabaseName(a.path());
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec(QStringLiteral("SELECT record FROM readlater_sync_records WHERE url = '%1'").arg(kOne)));
            QVERIFY(q.next());
            kept = q.value(0).toString();
            q.finish();
            QVERIFY(q.exec(QStringLiteral("UPDATE readlater_sync_records SET record = '{}' WHERE url = '%1'").arg(kOne)));
            db.close();
        }
        a.store.setStarred(a.article(kOne), true);
        a.store.setStarred(a.article(kTwo), true);
        QVERIFY(a.store.article(a.article(kOne))->isStarred);       // the write itself never waits
        const auto first = a.publish();
        QVERIFY(applyAll(b, "dev-a", first) > 0);
        QVERIFY(b.store.article(b.article(kTwo))->isStarred);       // the readable link went out
        QVERIFY(!b.store.article(b.article(kOne))->isStarred);
        {
            // An incoming change to the unreadable link waits ("not yet"); one for another link applies.
            Library x;
            const auto save = stamp(saveOp(x, kOne, "uid-x", std::nullopt, kStart), "dev-x", 1, {kStart, 0, "dev-x"});
            const auto r = a.store.applyReadLaterSegment("dev-x", readlater::encodeSegment("dev-x", {save}));
            QVERIFY(!r.ok && r.refusal == readlater::Refusal::Unreadable);
        }
        b.store.setRead(b.article(kThree), true);
        QVERIFY(applyAll(a, "dev-b", b.publish()) > 0);             // an incoming op for another link
        QVERIFY(a.store.article(a.article(kOne))->isStarred);
        {
            auto db = QSqlDatabase::database("damage");
            QVERIFY(db.open());
            QSqlQuery q(db);
            q.prepare("UPDATE readlater_sync_records SET record = ? WHERE url = ?");
            q.addBindValue(kept); q.addBindValue(kOne);
            QVERIFY(q.exec());
            db.close();
        }
        QVERIFY(a.store.journalReadLater());
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QVERIFY(b.store.article(b.article(kOne))->isStarred);       // the waiting star arrived
        QCOMPARE(a.dump(), b.dump());

        // A highlight no op can carry stays local with its note; the rest of its link syncs both ways,
        // and nothing stale is sent back over the other device's changes.
        auto odd = anchorOn(a.article(kTwo), "odd", 1);
        odd.textHash = QString(readlater::kMaxIdLength + 1, 'h');
        odd.note = "kept here";
        QVERIFY(a.store.beginBulk());
        QVERIFY(a.store.addHighlight(odd, a.nowS()) > 0);
        auto after = anchorOn(a.article(kTwo), "after", 50);       // listed after the odd one
        after.note = "sent";
        QVERIFY(a.store.addHighlight(after, a.nowS()) > 0);
        QVERIFY(a.store.endBulk());
        a.store.setRead(a.article(kTwo), true);
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QVERIFY(b.store.article(b.article(kTwo))->isRead);
        b.store.setStarred(b.article(kTwo), true);
        QVERIFY(b.store.tagArticle(b.article(kTwo), "From b").ok());
        auto theirs = anchorOn(b.article(kTwo), "theirs", 9);
        theirs.note = "b's note";
        QVERIFY(b.store.addHighlight(theirs, b.nowS()) > 0);
        QVERIFY(applyAll(a, "dev-b", b.publish()) > 0);
        QVERIFY(a.store.article(a.article(kTwo))->isStarred);
        QCOMPARE(a.store.highlights(a.article(kTwo))->size(), 3);
        for (int i = 0; i < 3; ++i) QVERIFY(a.store.journalReadLater());
        QVERIFY(a.publish().isEmpty());                              // nothing sent back
        a.store.setRead(a.article(kOne), !a.store.article(a.article(kOne))->isRead);   // an unrelated edit elsewhere
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QVERIFY(b.store.article(b.article(kTwo))->isStarred);
        QCOMPARE(b.store.articleTags(b.article(kTwo))->size(), 1);
        // Removing the local-only highlight sends nothing that could remove b's.
        QVERIFY(a.store.removeHighlight(a.highlightId(kTwo, "odd")));
        QVERIFY(a.publish().isEmpty());
        QCOMPARE(a.store.highlights(a.article(kTwo))->size(), 2);
        QCOMPARE(b.store.highlights(b.article(kTwo))->size(), 2);
        QCOMPARE(b.store.highlight(b.highlightId(kTwo, "after"))->note, QStringLiteral("sent"));
        QCOMPARE(b.store.highlight(b.highlightId(kTwo, "theirs"))->note, QStringLiteral("b's note"));
        QCOMPARE(a.dump(), b.dump());

        // Saved while the clock ran a week ahead, before sync: it syncs, dated now, with its notes,
        // and the same link saved on another device keeps them.
        Peer c(&wall), d(&wall);
        QVERIFY(c.open() && d.open());
        const auto ahead = c.store.saveReadLater(c.feed, kOne, c.nowS() + 7 * 24 * 3600);
        auto note = anchorOn(ahead, "later", 3);
        note.note = "from the future";
        QVERIFY(c.store.addHighlight(note, c.nowS()) > 0);
        QVERIFY(c.store.tagArticle(ahead, "Kept").ok());
        QVERIFY(c.store.enableReadLaterSync("dev-c"));
        QVERIFY(d.store.enableReadLaterSync("dev-d"));
        d.save(kOne);
        QVERIFY(applyAll(d, "dev-c", c.publish()) > 0);
        QVERIFY(applyAll(c, "dev-d", d.publish()) > 0);
        QCOMPARE(c.store.highlights(c.article(kOne))->at(0).note, QStringLiteral("from the future"));
        QCOMPARE(c.store.articleTags(c.article(kOne))->size(), 1);
        QCOMPARE(c.dump(), d.dump());
        QVERIFY(c.store.article(c.article(kOne))->publishedAt <= c.nowS());
    }

    // A highlight a compaction collected goes on a device that joins the snapshot without having seen
    // the delete, and does not come back when that device later edits the link.
    void aCollectedHighlightStaysCollected() {
        qint64 wall = kStart;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open());
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(b.store.enableReadLaterSync("dev-b"));
        const auto one = a.save(kOne);
        auto h = anchorOn(one, "collected", 4);
        h.note = "seen by the delete";
        QVERIFY(a.store.addHighlight(h, a.nowS()) > 0);
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QVERIFY(b.store.removeSavedItem(b.article(kOne)));
        b.publish();
        wall += 200 * readlater::kDayMs;
        QVERIFY(b.store.compactReadLater());
        b.save(kOne);
        b.publish();
        const auto snapshot = b.store.compactReadLater();
        QVERIFY(snapshot && !snapshot->data.isEmpty());
        // a never got the delete: it joins the snapshot.
        const auto joined = a.store.joinReadLaterSnapshot("dev-b", snapshot->name, snapshot->data);
        QVERIFY2(joined.ok, qPrintable(joined.error));
        QCOMPARE(a.store.highlights(a.article(kOne))->size(), 0);
        QVERIFY(applyAll(a, "dev-b", b.sent) >= 0);
        QVERIFY(a.publish().isEmpty());
        a.store.setStarred(a.article(kOne), true);
        QVERIFY(applyAll(b, "dev-a", a.publish()) > 0);
        QCOMPARE(b.store.highlights(b.article(kOne))->size(), 0);
        QCOMPARE(a.dump(), b.dump());
        QCOMPARE(a.view(), b.view());
    }

    void enablingSyncIsExplicit() {
        qint64 wall = kStart;
        Peer a(&wall);
        QVERIFY(a.open());
        a.save(kOne);
        QVERIFY(!a.store.readLaterSyncState());
        QVERIFY(!a.store.readLaterOutgoing());
        QVERIFY(!a.store.enableReadLaterSync("not a device id"));
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(a.store.enableReadLaterSync("dev-a"));
        QVERIFY(!a.store.enableReadLaterSync("dev-other"));
        QCOMPARE(a.store.readLaterSyncState()->device, QStringLiteral("dev-a"));
        const auto out = a.store.readLaterOutgoing();
        QVERIFY(out && !out->data.isEmpty());
        QCOMPARE(out->first, 1);
        QCOMPARE(out->name, readlater::segmentName(out->first, out->last));
        QCOMPARE(a.store.readLaterOutgoing()->data, out->data);      // a retry writes the same bytes
        // Journaling survives a restart, and a write from another connection is journaled too.
        const auto path = a.path();
        {
            Store other;
            QVERIFY(other.open(path));
            other.setRead(a.article(kOne), true);
        }
        QVERIFY(a.store.journalReadLater());
        const auto after = a.store.readLaterOutgoing();
        QVERIFY(after->last > out->last);
    }
};

QTEST_GUILESS_MAIN(tst_readlatermerge)
#include "tst_readlatermerge.moc"
