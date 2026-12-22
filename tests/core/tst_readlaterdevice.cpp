#include <QtTest>
#include <QCoreApplication>
#include <QFile>
#include <QProcess>
#include <QRandomGenerator>
#include <QUuid>
#include "FakeWebDav.h"
#include "ReadLaterPeer.h"
#include "sync/ReadLaterDevice.h"
#include "sync/WebDavClient.h"

// The device protocol of Read Later sync (RILL-58) against a fake WebDAV server.

using namespace rill;
using readlater::kDayMs;

namespace {

constexpr qint64 kStart = 1'797'724'800'000;        // 2026-12-20T00:00:00Z
constexpr qint64 kMinute = 60'000, kHour = 60 * kMinute;
const QString kOne = QStringLiteral("https://example.org/one");
const QString kTwo = QStringLiteral("https://example.org/two");
const QString kThree = QStringLiteral("https://example.org/three");
const QString kFour = QStringLiteral("https://example.org/four");
const QString kFive = QStringLiteral("https://example.org/five");

ReadLaterDevice::Options optionsAt(std::function<qint64()> now) {
    ReadLaterDevice::Options o;
    o.now = std::move(now);
    o.newDeviceId = [] { return "dev-" + QUuid::createUuid().toString(QUuid::Id128); };
    o.compactAfter = 1;                              // compact as often as there is anything to compact
    return o;
}

using Report = ReadLaterDevice::Report;

Report syncPeer(Peer& peer, const FakeWebDav& dav, const QString& step = "sync", int compactAfter = 1,
                ReadLaterDevice::Memory* memory = nullptr) {
    WebDavClient client(dav.endpoint(), dav.username, dav.password);
    auto options = optionsAt([&peer] { return peer.now(); });
    options.compactAfter = compactAfter;
    ReadLaterDevice device(peer.store, client, options, memory);
    return step == "publish" ? device.publish() : step == "pull" ? device.pull() : step == "compact" ? device.compact() : device.sync();
}

QString describe(const Report& r) {
    QStringList waiting;
    for (const auto& w : r.waiting) waiting << w.device + ": " + w.message;
    return QStringLiteral("error %1 (%2) \"%3\", new id %4, waiting [%5]").arg(int(r.failure.error)).arg(r.failure.status)
        .arg(r.failure.message).arg(r.newDeviceId).arg(waiting.join("; "));
}
bool clean(const Report& r) { return !r.failure && r.waiting.isEmpty() && !r.newDeviceId; }

#define SYNCED(call) do { const auto r_ = (call); QVERIFY2(clean(r_), qPrintable(describe(r_))); } while (false)
#define SAME(x, y) do { const auto d_ = firstDifference(x, y); QVERIFY2(d_.isEmpty(), qPrintable(d_)); } while (false)

// Whether what a device keeps at the location is whole: the head it announced can be read, with its
// snapshot, every segment after it, and no other snapshot.
QString storageProblem(const FakeWebDav& dav, const QString& device) {
    const QString folder = "devices/" + device;
    const auto head = readlater::decodeHead(dav.nodes.value(folder + "/head.json").data, device);
    if (!head.ok()) return "head: " + head.error;
    qint64 have = 0;
    int snapshots = 0;
    QList<std::pair<qint64, qint64>> segments;
    for (const auto& name : dav.names(folder)) {
        const auto data = dav.nodes.value(folder + '/' + name).data;
        if (const auto s = readlater::parseSegmentName(name)) {
            segments << *s;
            if (const auto d = readlater::decodeSegment(data, device); !d.ok()) return name + ": " + d.error;
        } else if (readlater::parseSnapshotName(name)) {
            ++snapshots;
            if (!readlater::snapshotNameMatches(name, data)) return name + " is damaged";
        } else if (name != "head.json") return "unexpected " + name;
    }
    if (!head.head.snapshot.isEmpty()) {
        if (!dav.nodes.contains(folder + '/' + head.head.snapshot)) return "the announced snapshot is missing";
        have = *readlater::parseSnapshotName(head.head.snapshot);
    }
    if (snapshots > (head.head.snapshot.isEmpty() ? 0 : 1)) return QStringLiteral("%1 snapshots").arg(snapshots);
    std::sort(segments.begin(), segments.end());
    for (const auto& [first, last] : segments) if (first <= have + 1) have = std::max(have, last);
    return have == head.head.seq ? QString() : QStringLiteral("files reach op %1 of %2").arg(have).arg(head.head.seq);
}

FakeWebDav::Response dropped() { FakeWebDav::Response r; r.drop = true; return r; }

QJsonArray without(const QJsonArray& dump, const QString& url) {
    QJsonArray out;
    for (const auto& v : dump) if (v.toObject().value("url") != url) out.append(v);
    return out;
}

}

class tst_readlaterdevice : public QObject {
    Q_OBJECT

    // Two devices in the middle of real work, as files to start each trial from: a snapshot and
    // segments of both, a delete that has just expired, and changes on both sides not yet exchanged.
    struct Base { QTemporaryDir dir; QMap<QString, FakeWebDav::Node> nodes; qint64 wall = 0; };
    bool makeBase(Base& base) {
        qint64 wall = kStart;
        FakeWebDav dav;
        {
            Peer a(&wall), b(&wall, -kHour);
            if (!a.open() || !b.open() || !a.store.enableReadLaterSync("dev-a") || !b.store.enableReadLaterSync("dev-b")) return false;
            a.save(kOne, "One"); a.tag(kOne, "Sync"); a.highlight(kOne, "quote", 3, "first note");
            a.save(kTwo, "Two"); a.save(kThree);
            for (auto* p : {&a, &b, &a}) if (!clean(syncPeer(*p, dav))) return false;
            wall += kHour;
            b.star(kTwo);
            a.remove(kThree);
            for (auto* p : {&a, &b, &a, &b}) if (!clean(syncPeer(*p, dav))) return false;
            wall += 200 * kDayMs;                                          // the delete can be forgotten now
            b.note(kOne, "quote", "b's note"); b.save(kFive, "Five");
            if (!clean(syncPeer(b, dav, "publish"))) return false;
            wall += kMinute;
            a.note(kOne, "quote", "a's note"); a.tag(kOne, "Later"); a.untag(kOne, "Sync"); a.save(kFour, "Four");
            if (!clean(syncPeer(a, dav, "publish"))) return false;
            a.star(kFour); a.read(kTwo);
            wall += kMinute;
            if (!a.copyTo(base.dir.filePath("a.db")) || !b.copyTo(base.dir.filePath("b.db"))) return false;
        }
        base.nodes = dav.nodes;
        base.wall = wall;
        return true;
    }

private slots:
    // The process dies (SIGKILL) at every request of a sync that publishes, pulls, collects a deleted
    // item, writes a snapshot and removes the files it replaces: once with the request not done, once
    // with it done and nothing of the reply seen. A new device reads what is there, so it may have seen
    // ops the dead process never recorded as sent. Then either the restarted device just syncs, which
    // must be enough for the others to get everything; or it is edited first and finds the server full,
    // so that it can only pull. Later all go on editing. Nothing is lost, doubled or taken for a second
    // installation, and the files stay whole.
    void aSyncKilledAtAnyRequestLosesNothing_data() {
        QTest::addColumn<bool>("done");
        QTest::addColumn<bool>("editedFirst");
        QTest::newRow("before it takes effect") << false << false;
        QTest::newRow("after it took effect") << true << false;
        QTest::newRow("before it takes effect, then edited and full") << false << true;
        QTest::newRow("after it took effect, then edited and full") << true << true;
    }
    void aSyncKilledAtAnyRequestLosesNothing() {
        QFETCH(bool, done);
        QFETCH(bool, editedFirst);
        Base base;
        QVERIFY(makeBase(base));
        QJsonArray reference;
        int requests = 0;
        QStringList log;
        for (int trial = 0; trial <= requests; ++trial) {
            const int at = trial ? trial : -1;                              // trial 0 runs undisturbed
            const auto where = [&] {
                return QStringLiteral("killed at request %1 (%2), %3").arg(at).arg(log.value(at - 1), QTest::currentDataTag());
            };
            qint64 wall = base.wall;
            FakeWebDav dav;
            dav.nodes = base.nodes;
            Peer a(&wall), b(&wall, -kHour), c(&wall, kHour);
            QVERIFY(QFile::copy(base.dir.filePath("a.db"), a.path()) && QFile::copy(base.dir.filePath("b.db"), b.path()));
            QProcess child;
            child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
            int seen = 0;
            const auto kill = [&] { child.kill(); child.waitForFinished(); };
            dav.before = [&](const auto&, const QString&) -> std::optional<FakeWebDav::Response> {
                if (++seen == at && !done) { kill(); return dropped(); }
                return std::nullopt;
            };
            dav.after = [&](const auto&, const QString&, auto&) { if (seen == at && done) kill(); };
            child.start(QCoreApplication::applicationFilePath(),
                        {"--sync-child", a.path(), dav.endpoint(), dav.username, QString::fromUtf8(dav.password), QString::number(wall)});
            QTRY_COMPARE_WITH_TIMEOUT(child.state(), QProcess::NotRunning, 20000);
            dav.before = {};
            dav.after = {};
            if (trial == 0) {
                QCOMPARE(child.exitStatus(), QProcess::NormalExit);
                QVERIFY2(child.exitCode() == 0, child.readAllStandardOutput().constData());
                log = dav.takeLog();
                requests = seen;
                // The base must make a sync do all of it, or the trials prove little.
                const QString all = log.join('\n');
                for (const auto* step : {"PUT devices/dev-a/seg-", "PUT devices/dev-a/snap-", "PUT devices/dev-a/head.json",
                                         "GET devices/dev-b/seg-", "DELETE devices/dev-a/seg-", "DELETE devices/dev-a/snap-"})
                    QVERIFY2(all.contains(step), qPrintable(all));
            } else {
                QVERIFY2(child.exitStatus() == QProcess::CrashExit, qPrintable(where()));
            }
            QVERIFY(a.open() && b.open() && c.open());
            QVERIFY(c.store.enableReadLaterSync("dev-c"));
            wall += kMinute;
            auto r = syncPeer(c, dav);
            QVERIFY2(clean(r), qPrintable(where() + ": c: " + describe(r)));
            if (editedFirst) {
                a.tag(kTwo, "After the restart");
                dav.before = [](const auto& request, const QString&) -> std::optional<FakeWebDav::Response> {
                    if (request.method != "PUT") return std::nullopt;
                    FakeWebDav::Response full; full.status = 507;
                    return full;
                };
                r = syncPeer(a, dav);
                dav.before = {};
                QVERIFY2(r.waiting.isEmpty() && !r.newDeviceId && r.failure.error == SyncError::StorageFull, qPrintable(where() + ": full: " + describe(r)));
            } else {
                for (auto* p : {&a, &b}) {
                    r = syncPeer(*p, dav, "sync", 1000);                   // no new snapshot to hide a gap
                    QVERIFY2(clean(r), qPrintable(where() + ": " + p->store.readLaterSyncState()->device + ": " + describe(r)));
                }
                const auto differs = firstDifference(a.view(), b.view());
                QVERIFY2(differs.isEmpty(), qPrintable(where() + ": without another edit: " + differs));
                a.tag(kTwo, "After the restart");
            }
            c.save("https://example.org/from-c", "From c");
            // b saves the link whose delete is being forgotten.
            b.save(kThree);
            b.tag(kOne, "From b");
            wall += kMinute;
            for (auto* p : {&a, &b, &c, &a, &b, &c}) {
                r = syncPeer(*p, dav);
                QVERIFY2(clean(r), qPrintable(where() + ": " + p->store.readLaterSyncState()->device + ": " + describe(r)));
            }
            QCOMPARE(a.store.readLaterSyncState()->device, QStringLiteral("dev-a"));
            const auto differs = firstDifference(a.everything(), b.everything());
            QVERIFY2(differs.isEmpty(), qPrintable(where() + ": " + differs));
            QCOMPARE(c.everything(), b.everything());
            if (trial == 0) {
                reference = a.dump();
                QCOMPARE(reference.size(), 6);
            }
            // Every edit of both, whatever the crash cut off. The link saved anew is only compared
            // between the devices: what it revives depends on whether its delete was forgotten yet.
            const auto lost = firstDifference(without(a.dump(), kThree), without(reference, kThree));
            QVERIFY2(lost.isEmpty(), qPrintable(where() + ": " + lost));
            for (const auto* device : {"dev-a", "dev-b", "dev-c"}) {
                const auto problem = storageProblem(dav, device);
                QVERIFY2(problem.isEmpty(), qPrintable(where() + ": " + device + ": " + problem));
            }
        }
        qInfo("%d requests, killed at each", requests);
    }
};

// The device of the crash test in its own process: one sync of one library.
static int syncChild(const QStringList& args) {
    qint64 wall = args.at(5).toLongLong();
    Store store;
    if (!store.open(args.at(1))) return 4;
    store.setReadLaterClock([wall] { return wall; });
    WebDavClient client(args.at(2), args.at(3), args.at(4).toUtf8());
    ReadLaterDevice device(store, client, optionsAt([wall] { return wall; }));
    const auto report = device.sync();
    if (clean(report)) return 0;
    QTextStream(stdout) << describe(report) << Qt::endl;
    return 3;
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments().mid(1);
    if (args.value(0) == "--sync-child" && args.size() == 6) return syncChild(args);
    tst_readlaterdevice test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_readlaterdevice.moc"
