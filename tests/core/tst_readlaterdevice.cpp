#include <QtTest>
#include <QCoreApplication>
#include <QFile>
#include <QProcess>
#include <QRandomGenerator>
#include <QUuid>
#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/resource.h>
#endif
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

Q_DECLARE_METATYPE(std::function<void(FakeWebDav&)>)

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

    // The server starts to refuse everything with one status in the middle of a sync, at every request
    // in turn, and later recovers. The failure is named, no edit is lost and both devices converge.
    void aServerRefusingFromAnyRequestOn_data() {
        QTest::addColumn<int>("status");
        QTest::addColumn<int>("error");
        const auto row = [](int status, SyncError e) { QTest::addRow("%d", status) << status << int(e); };
        row(401, SyncError::Unauthorized); row(403, SyncError::Forbidden); row(404, SyncError::MissingFolder);
        row(409, SyncError::MissingFolder); row(423, SyncError::Locked); row(429, SyncError::Throttled);
        row(500, SyncError::Server); row(503, SyncError::Server); row(507, SyncError::StorageFull);
    }
    void aServerRefusingFromAnyRequestOn() {
        QFETCH(int, status);
        QFETCH(int, error);
        Base base;
        QVERIFY(makeBase(base));
        QJsonArray reference;
        bool ran = false;
        for (int at = 0;; ++at) {                                          // at 0 it never refuses
            qint64 wall = base.wall;
            FakeWebDav dav;
            dav.nodes = base.nodes;
            Peer a(&wall), b(&wall, -kHour);
            QVERIFY(QFile::copy(base.dir.filePath("a.db"), a.path()) && QFile::copy(base.dir.filePath("b.db"), b.path()));
            QVERIFY(a.open() && b.open());
            int seen = 0;
            dav.before = [&](const auto&, const QString&) -> std::optional<FakeWebDav::Response> {
                if (!at || ++seen < at) return std::nullopt;
                FakeWebDav::Response r; r.status = status;
                if (status == 429) r.headers.insert("Retry-After", "77");
                return r;
            };
            const auto report = syncPeer(a, dav);
            const auto where = QStringLiteral("%1 from request %2 on: %3").arg(status).arg(at).arg(describe(report));
            dav.before = {};
            if (at && seen < at) break;                                    // the sync was over before
            if (at) {
                ran = true;
                // A lying 404 reads as missing files, which are written again when that works.
                if (status == 404) QVERIFY2(report.failure || report.waiting.isEmpty(), qPrintable(where));
                else QVERIFY2(int(report.failure.error) == error, qPrintable(where));
                if (status == 429) QCOMPARE(report.failure.retryAfter, 77);
                QVERIFY2(!report.newDeviceId, qPrintable(where));
                QVERIFY(!report.failure.message.isEmpty() || status == 404);
                // What needs no further request is not asked for: one refusal ends the run for these.
                if (status == 401 || status == 429) QCOMPARE(seen, at);
            }
            a.tag(kTwo, "Afterwards");
            for (auto* p : {&a, &b, &a, &b}) {
                const auto r = syncPeer(*p, dav);
                QVERIFY2(clean(r), qPrintable(where + ", then " + describe(r)));
            }
            const auto differs = firstDifference(a.everything(), b.everything());
            QVERIFY2(differs.isEmpty(), qPrintable(where + ": " + differs));
            if (!at) reference = a.dump();
            const auto lost = firstDifference(a.dump(), reference);
            QVERIFY2(lost.isEmpty(), qPrintable(where + ": " + lost));
            for (const auto* device : {"dev-a", "dev-b"}) {
                const auto problem = storageProblem(dav, device);
                QVERIFY2(problem.isEmpty(), qPrintable(where + ": " + problem));
            }
        }
        QVERIFY(ran);
    }

    // Servers differ in what they promise. All of these hold the same conversation.
    void serversThatDiffer_data() {
        QTest::addColumn<std::function<void(FakeWebDav&)>>("setUp");
        using S = std::function<void(FakeWebDav&)>;
        using D = FakeWebDav;
        QTest::newRow("ignores If-None-Match") << S([](D& d) { d.honorsIfNoneMatch = false; });
        QTest::newRow("ignores every condition") << S([](D& d) { d.honorsIfNoneMatch = d.honorsIfMatch = false; });
        QTest::newRow("weak ETags") << S([](D& d) { d.etags = D::Etags::Weak; });
        QTest::newRow("no ETags") << S([](D& d) { d.etags = D::Etags::Missing; });
        QTest::newRow("no ETag after a write") << S([](D& d) { d.etagOnPut = false; });
        QTest::newRow("full URLs in listings") << S([](D& d) { d.hrefs = D::Hrefs::FullUrl; });
        QTest::newRow("an inner host name in listings") << S([](D& d) { d.hrefs = D::Hrefs::OtherHost; });
        QTest::newRow("lower case escapes") << S([](D& d) { d.hrefs = D::Hrefs::LowerCaseEscapes; });
        QTest::newRow("escapes everything") << S([](D& d) { d.hrefs = D::Hrefs::EscapeEverything; });
    }
    void serversThatDiffer() {
        QFETCH(std::function<void(FakeWebDav&)>, setUp);
        qint64 wall = kStart;
        FakeWebDav dav;
        setUp(dav);
        Peer a(&wall), b(&wall, -kHour);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        a.save(kOne, "One"); a.highlight(kOne, "quote", 3, "a note");
        b.save(kTwo, "Two");
        for (int i = 0; i < 3; ++i) {
            a.tag(kOne, QStringLiteral("a%1").arg(i)); b.tag(kTwo, QStringLiteral("b%1").arg(i));
            for (auto* p : {&a, &b, &a}) SYNCED(syncPeer(*p, dav));
        }
        SYNCED(syncPeer(b, dav));
        SAME(a.everything(), b.everything());
        QCOMPARE(a.dump().size(), 2);
        QCOMPARE(a.tags(kTwo).size(), 3);
        QCOMPARE(storageProblem(dav, "dev-a"), QString());
        QCOMPARE(storageProblem(dav, "dev-b"), QString());
        // Nothing changed: nothing is written, and only what cannot be asked conditionally is read again.
        dav.takeLog();
        for (auto* p : {&a, &b}) SYNCED(syncPeer(*p, dav));
        const auto idle = dav.takeLog();
        QVERIFY2(idle.filter(QRegularExpression("^(PUT|DELETE|MKCOL)")).isEmpty(), qPrintable(idle.join(' ')));
        QVERIFY2(idle.filter("/seg-").isEmpty() && idle.filter("/snap-").isEmpty(), qPrintable(idle.join(' ')));
        // A copy of a's library is noticed on this server too, and nothing of either is written over.
        Peer twin(&wall);
        QVERIFY(a.copyTo(twin.path()) && twin.open());
        a.tag(kOne, "from a"); twin.tag(kOne, "from the copy");
        SYNCED(syncPeer(a, dav));
        const auto r = syncPeer(twin, dav);
        QVERIFY2(!r.failure && r.newDeviceId, qPrintable(describe(r)));
        for (auto* p : {&a, &twin, &b, &a}) SYNCED(syncPeer(*p, dav));
        QCOMPARE(a.everything(), twin.everything());
        QCOMPARE(b.dump(), a.dump());
        QVERIFY(a.tags(kOne).contains("from a") && a.tags(kOne).contains("from the copy"));
    }

    // A library copied or restored: what it had is sent under a new id, once, and what the device sent
    // after the backup comes back, also when the copy has nothing of its own to send.
    void aRestoredBackupGetsItsLaterChangesBack_data() {
        QTest::addColumn<bool>("compacted");
        QTest::newRow("segments still there") << false;
        QTest::newRow("only a snapshot left") << true;
    }
    void aRestoredBackupGetsItsLaterChangesBack() {
        QFETCH(bool, compacted);
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall), backup(&wall), idle(&wall);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        a.save(kOne, "One");
        SYNCED(syncPeer(a, dav, "sync", 1000));
        QVERIFY(a.copyTo(idle.path()));                                    // nothing waiting in this one
        a.highlight(kOne, "quote", 3, "waiting"); a.tag(kOne, "Waiting");
        QVERIFY(a.copyTo(backup.path()));                                  // this one shares unsent edits
        a.save(kTwo, "Two"); a.tag(kOne, "Later");
        wall += kHour;
        SYNCED(syncPeer(a, dav, "sync", compacted ? 1 : 1000));
        SYNCED(syncPeer(b, dav));
        if (compacted) { SYNCED(syncPeer(a, dav, "compact")); }
        QCOMPARE(dav.names("devices/dev-a").filter("seg-").isEmpty(), compacted);
        QVERIFY(backup.open() && idle.open());
        for (auto* copy : {&idle, &backup}) {
            const auto r = syncPeer(*copy, dav, "sync", 1000);
            QVERIFY2(!r.failure && r.newDeviceId && r.waiting.isEmpty(), qPrintable(describe(r)));
            SAME(copy->dump(), a.dump());
            // The shared edits had been sent: this library has nothing to send under its new id.
            QCOMPARE(copy->store.readLaterSyncState()->seq, 0);
        }
        backup.tag(kOne, "From the backup");
        for (auto* p : {&backup, &a, &b, &idle, &backup}) SYNCED(syncPeer(*p, dav));
        for (auto* p : {&b, &idle, &backup}) SAME(p->dump(), a.dump());
        QCOMPARE(a.store.highlights(a.article(kOne))->size(), 1);
        QCOMPARE(a.store.highlights(a.article(kOne))->first().note, QStringLiteral("waiting"));      // not a conflict with itself
        QCOMPARE(a.store.readLaterSyncState()->device, QStringLiteral("dev-a"));
    }

    void anotherMachineOrPathTakesANewId() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall);
        QVERIFY(a.open() && a.store.enableReadLaterSync("dev-a"));
        const auto as = [&](Peer& p, const QString& installation) {
            WebDavClient client(dav.endpoint(), dav.username, dav.password);
            auto o = optionsAt([&] { return wall; });
            o.installation = installation;
            return ReadLaterDevice(p.store, client, o).sync();
        };
        a.save(kOne, "One");
        SYNCED(as(a, "here"));                                             // noted, not a change
        QCOMPARE(a.store.readLaterSyncState()->installation, QStringLiteral("here"));
        a.tag(kOne, "Unsent");
        Peer moved(&wall);
        QVERIFY(a.copyTo(moved.path()) && moved.open());
        const auto r = as(moved, "there");
        QVERIFY2(!r.failure && r.newDeviceId, qPrintable(describe(r)));
        QVERIFY(moved.store.readLaterSyncState()->device != "dev-a");
        SYNCED(as(moved, "there"));
        SYNCED(as(a, "here"));
        SYNCED(as(moved, "there"));
        SAME(a.dump(), moved.dump());
        QCOMPARE(a.tags(kOne), QStringList{"Unsent"});
    }

    // The files are deleted at the location, all or some: nobody takes that for deleted articles, and
    // what is missing is written again, for a device that starts from nothing too.
    void aWipedLocationIsFilledAgain_data() {
        QTest::addColumn<QString>("lost");
        QTest::newRow("everything") << "devices";
        QTest::newRow("one device's folder") << "devices/dev-a";
        QTest::newRow("a head") << "devices/dev-a/head.json";
        QTest::newRow("a snapshot") << "devices/dev-a/snap-";
        QTest::newRow("a segment") << "devices/dev-b/seg-";
    }
    void aWipedLocationIsFilledAgain() {
        QFETCH(QString, lost);
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall), c(&wall);
        QVERIFY(a.open() && b.open() && c.open());
        QVERIFY(a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b") && c.store.enableReadLaterSync("dev-c"));
        a.save(kOne, "One"); b.save(kTwo, "Two");
        SYNCED(syncPeer(a, dav)); SYNCED(syncPeer(b, dav, "sync", 1000)); SYNCED(syncPeer(a, dav));
        const auto before = a.dump();
        QCOMPARE(before.size(), 2);
        QVERIFY(dav.nodes.removeIf([&](auto it) { return it.key().startsWith(lost); }) > 0);
        for (auto* p : {&a, &b}) SYNCED(syncPeer(*p, dav));
        SAME(a.dump(), before);
        SAME(b.dump(), before);
        QCOMPARE(storageProblem(dav, "dev-a"), QString());
        QCOMPARE(storageProblem(dav, "dev-b"), QString());
        SYNCED(syncPeer(c, dav));
        SAME(c.dump(), before);
        QCOMPARE(a.store.readLaterSyncState()->device, QStringLiteral("dev-a"));
        // The location itself is gone: reported, not made anew behind the user's back.
        dav.nodes.clear();
        a.tag(kOne, "Meanwhile");
        const auto r = syncPeer(a, dav);
        QVERIFY2(r.failure.error == SyncError::MissingFolder, qPrintable(describe(r)));
        QVERIFY(dav.nodes.isEmpty());
        SAME(b.dump(), before);
    }

    // Files arrive in another order than they were written, or not whole: "not yet", never a guess.
    void truncatedAndOutOfOrderFilesWait() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        a.save(kOne, "One");
        SYNCED(syncPeer(a, dav, "sync", 1000));
        a.save(kTwo, "Two");
        SYNCED(syncPeer(a, dav, "sync", 1000));
        a.save(kThree, "Three");
        SYNCED(syncPeer(a, dav, "sync", 1000));
        const auto complete = dav.nodes;
        const auto segments = dav.names("devices/dev-a").filter("seg-");
        QCOMPARE(segments.size(), 3);
        const QString second = "devices/dev-a/" + segments.at(1);
        ReadLaterDevice::Memory memory;
        // Missing, cut under its final name, and empty.
        for (const auto& data : {std::optional<QByteArray>(), std::optional(complete.value(second).data.left(90)), std::optional(QByteArray())}) {
            if (data) dav.put(second, *data); else dav.nodes.remove(second);
            const auto r = syncPeer(b, dav, "sync", 1000, &memory);
            QVERIFY2(!r.failure && r.waiting.size() == 1 && r.waiting[0].device == "dev-a", qPrintable(describe(r)));
            QCOMPARE(b.dump().size(), 1);
        }
        // A file refused once is not downloaded again until it changes.
        dav.takeLog();
        QCOMPARE(syncPeer(b, dav, "sync", 1000, &memory).waiting.size(), 1);
        QVERIFY(dav.takeLog().filter("GET " + second).isEmpty());
        // A server that cuts its replies short, at every reply of a sync: a failure, and nothing kept.
        dav.nodes = complete;
        for (int at = 1;; ++at) {
            Peer c(&wall);
            QVERIFY(c.open() && c.store.enableReadLaterSync("dev-c"));
            int seen = 0;
            dav.after = [&](const auto&, const QString&, auto& response) {
                if (++seen == at) response.cutAfter = response.body.size() / 2;
            };
            const auto r = syncPeer(c, dav);
            dav.after = {};
            if (seen < at) break;
            QVERIFY2(r.waiting.isEmpty(), qPrintable(describe(r)));
            SYNCED(syncPeer(c, dav));
            SAME(c.dump(), a.dump());
            dav.nodes = complete;
        }
        SYNCED(syncPeer(b, dav, "sync", 1000, &memory));
        SAME(b.dump(), a.dump());
    }

    // What a hostile or broken device puts at the location stops that device only.
    void hostileDevicesStopOnlyThemselves() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        a.save(kOne, "One");
        SYNCED(syncPeer(a, dav));
        const auto before = b.everything();
        // Too large: refused by size, not read to the end.
        dav.put("devices/dev-big/head.json", QByteArray(ReadLaterDevice::kMaxHeadBytes + 1, ' '));
        dav.put("devices/dev-big/" + readlater::segmentName(1, 1), QByteArray(ReadLaterDevice::kMaxFileBytes + 1, ' '));
        // Names no Rill makes, folders where files belong, and files where folders belong.
        dav.put("devices/dev x/head.json", "x");
        dav.put("devices/..%2f/head.json", "x");
        dav.put("devices/not-a-folder", "x");
        dav.put("devices/dev-odd/seg-1-1.json", "x");
        dav.put("devices/dev-odd/seg-000000000005-000000000002.json", "x");
        dav.nodes.insert("devices/dev-odd/" + readlater::segmentName(1, 1), {true, {}, 0});
        dav.put("devices/dev-odd/head.json", readlater::encodeHead("dev-odd", {}));
        // It announces a path as its snapshot.
        dav.put("devices/dev-path/head.json",
                readlater::encode("head", "dev-path", QJsonObject{{"seq", 1}, {"ctx", QJsonObject{}}, {"hlc", QJsonArray{0, 0}},
                                                                  {"updated", kStart}, {"snapshot", "../dev-a/head.json"}}));
        dav.takeLog();
        const auto r = syncPeer(b, dav);
        QVERIFY2(!r.failure && !r.newDeviceId, qPrintable(describe(r)));
        QSet<QString> stopped;
        for (const auto& w : r.waiting) stopped << w.device;
        QCOMPARE(stopped, QSet<QString>({"dev-big", "dev-path"}));
        SAME(b.dump(), a.dump());
        QVERIFY(b.everything() != before);
        QVERIFY(dav.takeLog().filter("..").isEmpty());
        // Far too many devices: the first ones are read, and it says so.
        for (int i = 0; i < ReadLaterDevice::kMaxDevices + 20; ++i) dav.nodes.insert(QStringLiteral("devices/x%1").arg(i, 4, 10, QChar('0')), {true, {}, 0});
        const auto crowded = syncPeer(b, dav);
        QVERIFY(!crowded.failure);
        QVERIFY2(describe(crowded).contains("more than 200 devices"), qPrintable(describe(crowded)));
    }

    // The server hands back something else than it was given: the files a snapshot replaces stay.
    void nothingIsRemovedForASnapshotTheServerDidNotKeep() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        a.save(kOne, "One");
        SYNCED(syncPeer(a, dav, "sync", 1000));
        dav.after = [&](const auto& request, const QString& path, auto&) {
            if (request.method == "PUT" && path.contains("/snap-")) dav.put(path, dav.nodes.value(path).data.left(100));
        };
        const auto r = syncPeer(a, dav, "compact");
        dav.after = {};
        QVERIFY2(r.failure.error == SyncError::Malformed, qPrintable(describe(r)));
        QCOMPARE(dav.names("devices/dev-a").filter("seg-").size(), 1);
        const auto still = syncPeer(b, dav);
        QVERIFY(!still.failure);
        SYNCED(syncPeer(a, dav));                                          // written again
        SYNCED(syncPeer(b, dav));
        SAME(b.dump(), a.dump());
        QCOMPARE(storageProblem(dav, "dev-a"), QString());
    }

    // Segments go once every active device has them; one that stayed away past the retention, or that
    // left nothing readable, is treated as the design says.
    void segmentsWaitForActiveDevices() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall), c(&wall);
        QVERIFY(a.open() && b.open() && c.open());
        QVERIFY(a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b") && c.store.enableReadLaterSync("dev-c"));
        c.save(kFive, "Five");
        for (auto* p : {&c, &a, &b, &c}) SYNCED(syncPeer(*p, dav, "sync", 1000));
        const auto segments = [&] { return dav.names("devices/dev-a").filter("seg-").size(); };
        a.save(kOne, "One");
        SYNCED(syncPeer(a, dav, "sync", 1000)); SYNCED(syncPeer(b, dav, "sync", 1000));
        SYNCED(syncPeer(a, dav, "compact"));
        QCOMPARE(segments(), 1);                                           // c has not read it
        SYNCED(syncPeer(c, dav, "sync", 1000));
        const auto head = dav.nodes.value("devices/dev-b/head.json").data;
        dav.put("devices/dev-b/head.json", "damaged");
        SYNCED(syncPeer(a, dav, "compact"));
        QCOMPARE(segments(), 1);                                           // no telling what b has read
        dav.put("devices/dev-b/head.json", head);
        SYNCED(syncPeer(a, dav, "compact"));
        QCOMPARE(segments(), 0);
        // b and c go away; a goes on alone.
        a.save(kTwo, "Two");
        wall += 100 * kDayMs;
        SYNCED(syncPeer(a, dav, "compact"));
        QCOMPARE(segments(), 1);
        SYNCED(syncPeer(b, dav, "sync", 1000));
        wall += 100 * kDayMs;
        SYNCED(syncPeer(a, dav, "compact"));
        QCOMPARE(segments(), 0);                                           // c is silent for over 180 days
        SYNCED(syncPeer(c, dav));                                          // and joins the snapshot
        SAME(c.dump(), a.dump());
        // A library too large for one file keeps its segments.
        a.save(kThree, "Three");
        WebDavClient client(dav.endpoint(), dav.username, dav.password);
        auto o = optionsAt([&] { return wall; });
        o.maxSnapshotBytes = 500;
        const auto r = ReadLaterDevice(a.store, client, o).compact();
        QVERIFY2(clean(r) && !r.compacted, qPrintable(describe(r)));
        QCOMPARE(segments(), 1);
        SYNCED(syncPeer(b, dav));
        SAME(b.dump(), a.dump());
    }

    // Edits made while this device's clock was days ahead: others would refuse them and all after
    // them. They wait here, and other devices' changes still arrive.
    void editsFromAClockAheadWait() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        a.save(kOne, "One");
        SYNCED(syncPeer(a, dav));
        b.save(kTwo, "Two");
        SYNCED(syncPeer(b, dav));
        a.skew = 3 * kDayMs;
        a.tag(kOne, "From the future");
        a.skew = 0;
        dav.takeLog();
        const auto r = syncPeer(a, dav);
        QCOMPARE(r.failure.error, SyncError::ClockAhead);
        QCOMPARE(a.dump().size(), 2);                                      // b's save arrived
        QVERIFY(dav.takeLog().filter("PUT devices/dev-a/seg-").isEmpty());
        SYNCED(syncPeer(b, dav));
        wall += 3 * kDayMs;
        for (auto* p : {&a, &b}) SYNCED(syncPeer(*p, dav));
        SAME(a.dump(), b.dump());
        QCOMPARE(b.tags(kOne), QStringList{"From the future"});
    }

#ifdef Q_OS_UNIX
    // The local disk fills up at different moments of a sync: reported, nothing half applied, and
    // nothing counted as sent that was not. With room again, all of it arrives.
    void aFullLocalDiskLosesNothing() {
        Base base;
        QVERIFY(makeBase(base));
        int failed = 0, finished = 0;
        QJsonArray reference;
        for (int kilobytes = 400; kilobytes >= 36; kilobytes -= kilobytes > 200 ? 100 : 12) {
            qint64 wall = base.wall;
            FakeWebDav dav;
            dav.nodes = base.nodes;
            Peer a(&wall), b(&wall, -kHour);
            QVERIFY(QFile::copy(base.dir.filePath("a.db"), a.path()) && QFile::copy(base.dir.filePath("b.db"), b.path()));
            QProcess child;
            child.setProgram(QCoreApplication::applicationFilePath());
            child.setArguments({"--sync-child", a.path(), dav.endpoint(), dav.username, QString::fromUtf8(dav.password), QString::number(wall)});
            child.setChildProcessModifier([kilobytes] {
                const rlimit limit{rlim_t(kilobytes) * 1024, rlim_t(kilobytes) * 1024};
                ::signal(SIGXFSZ, SIG_IGN);
                ::setrlimit(RLIMIT_FSIZE, &limit);
            });
            child.start();
            QTRY_COMPARE_WITH_TIMEOUT(child.state(), QProcess::NotRunning, 20000);
            const auto said = child.readAllStandardOutput();
            QCOMPARE(child.exitStatus(), QProcess::NormalExit);
            const auto where = QStringLiteral("%1 KiB: exit %2, %3").arg(kilobytes).arg(child.exitCode()).arg(QString::fromUtf8(said));
            if (child.exitCode() == 0) ++finished;
            else {
                ++failed;
                QVERIFY2(child.exitCode() == 4 || said.contains(QStringLiteral("error %1 ").arg(int(SyncError::LocalWrite)).toUtf8()), qPrintable(where));
            }
            QVERIFY(a.open() && b.open());
            for (auto* p : {&a, &b, &a, &b}) {
                const auto r = syncPeer(*p, dav);
                QVERIFY2(clean(r), qPrintable(where + ", then " + describe(r)));
            }
            const auto differs = firstDifference(a.everything(), b.everything());
            QVERIFY2(differs.isEmpty(), qPrintable(where + ": " + differs));
            if (reference.isEmpty()) reference = a.dump();
            const auto lost = firstDifference(a.dump(), reference);
            QVERIFY2(lost.isEmpty(), qPrintable(where + ": " + lost));
        }
        qInfo("%d syncs met a full disk, %d finished", failed, finished);
        QVERIFY(failed > 3 && finished > 0);
    }
#endif

    void aPreviewWritesNothingAndCountsBothSides() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall), c(&wall);
        QVERIFY(a.open() && b.open() && c.open());
        QVERIFY(a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        a.save(kOne, "One"); a.save(kTwo, "Two"); a.save(kFour, "Four");
        SYNCED(syncPeer(a, dav));
        b.save(kThree, "Three");
        SYNCED(syncPeer(b, dav));
        b.remove(kFour);
        SYNCED(syncPeer(b, dav));
        c.save(kTwo, "Two here"); c.save(kFive, "Five");
        const auto nodes = dav.nodes;
        const auto local = c.dump();
        const auto password = dav.password;
        const auto preview = [&] {
            WebDavClient client(dav.endpoint(), dav.username, password);
            ReadLaterPreview out;
            out.folderExists = true;
            readLaterPreview(c.store, client, wall, out);
            return out;
        };
        auto p = preview();
        QVERIFY(!p.failure && p.waiting.isEmpty());
        QCOMPARE(p.here, 2); QCOMPARE(p.there, 3); QCOMPARE(p.both, 1); QCOMPARE(p.devices, 2);
        QCOMPARE(p.lastChange, wall);
        QCOMPARE(dav.nodes, nodes);
        QCOMPARE(c.dump(), local);
        QVERIFY(!c.store.readLaterSyncState());
        // Files that cannot be read are named: the count may be low.
        dav.put("devices/dev-a/head.json", "x");
        dav.put("devices/dev-z/" + readlater::segmentName(3, 3), "x");
        p = preview();
        QCOMPARE(p.there, 3);
        QCOMPARE(p.waiting.size(), 2);
        // An empty location: nothing there yet.
        dav.nodes = {{"", {true, {}, 0}}};
        p = preview();
        QVERIFY(!p.failure && !p.there && !p.devices);
        dav.password = "other";
        QCOMPARE(preview().failure.error, SyncError::Unauthorized);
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
