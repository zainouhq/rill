#include <QtTest>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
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
};

QTEST_GUILESS_MAIN(tst_readlatermerge)
#include "tst_readlatermerge.moc"
