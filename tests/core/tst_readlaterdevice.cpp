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
                ReadLaterDevice::Memory* memory = nullptr, const QString& installation = {}) {
    WebDavClient client(dav.endpoint(), dav.username, dav.password);
    auto options = optionsAt([&peer] { return peer.now(); });
    options.compactAfter = compactAfter;
    options.installation = installation;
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
                        {"--sync-child", a.path(), dav.endpoint(), toArgument(dav.username.toUtf8()), toArgument(dav.password), QString::number(wall)});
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

    // A copy syncs before its original has sent what both hold, so the same edits arrive under two ids.
    // Every device ends alike, no text is lost and none is shown twice.
    void sharedUnsentEditsSentTwiceConverge_data() {
        QTest::addColumn<bool>("editsFirst");               // the copy, before its first sync
        QTest::addColumn<int>("failing");                   // the original's first uploads answered so
        QTest::newRow("a plain copy") << false << 0;
        QTest::newRow("both go on editing") << true << 0;
        QTest::newRow("the original's first upload fails") << true << 503;
    }
    void sharedUnsentEditsSentTwiceConverge() {
        QFETCH(bool, editsFirst);
        QFETCH(int, failing);
        for (const int compactAfter : {1, 1000}) {
            qint64 wall = kStart;
            FakeWebDav dav;
            Peer a(&wall), b(&wall), copy(&wall);
            QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
            const auto sync = [&](Peer& p) { wall += kMinute; return syncPeer(p, dav, "sync", compactAfter, nullptr, &p == &copy ? "copy" : &p == &a ? "a" : "b"); };
            a.save(kOne, "One");
            SYNCED(sync(a)); SYNCED(sync(b));
            a.highlight(kOne, "quote", 3); a.highlight(kOne, "noted", 9, "the note"); a.save(kTwo, "Two"); a.save(kFour, "Four");
            QVERIFY(a.copyTo(copy.path()) && copy.open());
            if (editsFirst) {
                copy.save(kThree, "Three"); copy.tag(kOne, "copy"); copy.note(kOne, "noted", "changed by the copy");
                a.tag(kOne, "original"); a.save(kFive, "Five");
            }
            auto r = sync(copy);
            QVERIFY2(!r.failure && r.newDeviceId && r.waiting.isEmpty(), qPrintable(describe(r)));
            SYNCED(sync(b));
            QVERIFY(b.unhighlight(kOne, "quote"));
            SYNCED(sync(b));
            if (failing) {
                dav.before = [&](const auto& request, const QString&) -> std::optional<FakeWebDav::Response> {
                    if (request.method != "PUT") return std::nullopt;
                    FakeWebDav::Response out; out.status = failing;
                    return out;
                };
                QVERIFY(sync(a).failure);
                dav.before = {};
            }
            for (int i = 0; i < 4; ++i)
                for (auto* p : {&a, &b, &copy}) { r = sync(*p); QVERIFY2(!r.failure && r.waiting.isEmpty(), qPrintable(describe(r))); }
            SAME(a.view(), b.view()); SAME(copy.view(), b.view());
            SAME(a.dump(), b.dump()); SAME(copy.dump(), b.dump());
            QCOMPARE(a.dump().size(), editsFirst ? 5 : 3);
            const auto noted = a.store.highlights(a.article(kOne));
            QVERIFY(noted && noted->size() >= 1);
            const auto note = std::find_if(noted->begin(), noted->end(), [](const HighlightRecord& h) { return h.quote == "noted"; });
            QVERIFY(note != noted->end());
            QCOMPARE(note->note.count("the note"), editsFirst ? note->note.count("the note") : 1);
            QVERIFY(note->note.contains(editsFirst ? "changed by the copy" : "the note"));
            QVERIFY(note->note.count("the note") <= 1 && note->note.count("changed by the copy") <= 1);
            QCOMPARE(a.tags(kOne), editsFirst ? (QStringList{"copy", "original"}) : QStringList());
        }
    }

    // Someone has copied the data folder to a second computer long before sync existed. Both connect, and
    // both send the same highlights and notes: each is one, and an edit or a removal of it counts everywhere.
    void copiesFromBeforeSyncConnectAsOneLibrary() {
        for (const bool removeEarly : {false, true}) {
            qint64 wall = kStart;
            FakeWebDav dav;
            Peer a(&wall), b(&wall), c(&wall);
            QVERIFY(a.open() && c.open());
            a.save(kOne, "One"); a.highlight(kOne, "plain", 3); a.highlight(kOne, "noted", 9, "my note"); a.tag(kOne, "tag");
            QVERIFY(a.copyTo(b.path()) && b.open());
            wall += 30 * kDayMs;
            QVERIFY(a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b") && c.store.enableReadLaterSync("dev-c"));
            const auto sync = [&](Peer& p) { wall += kMinute; return syncPeer(p, dav, "sync", 8); };
            SYNCED(sync(a)); SYNCED(sync(b));
            if (removeEarly) QVERIFY(a.unhighlight(kOne, "plain"));       // before it has read b's files
            for (int i = 0; i < 3; ++i) for (auto* p : {&a, &b, &c}) SYNCED(sync(*p));
            SAME(a.view(), b.view()); SAME(c.view(), b.view());
            SAME(a.dump(), b.dump()); SAME(c.dump(), b.dump());
            const auto noteOf = [](Peer& p) { return p.store.highlight(p.highlightId(kOne, "noted"))->note; };
            for (auto* p : {&a, &b, &c}) QCOMPARE(noteOf(*p), QStringLiteral("my note"));
            // One edit replaces both, one removal removes both.
            QVERIFY(c.note(kOne, "noted", "edited"));
            for (int i = 0; i < 2; ++i) for (auto* p : {&c, &a, &b}) SYNCED(sync(*p));
            for (auto* p : {&a, &b, &c}) QCOMPARE(noteOf(*p), QStringLiteral("edited"));
            QVERIFY(b.unhighlight(kOne, "noted"));
            for (int i = 0; i < 2; ++i) for (auto* p : {&b, &c, &a}) SYNCED(sync(*p));
            for (auto* p : {&a, &b, &c}) QVERIFY(!p->highlightId(kOne, "noted"));
            SAME(a.view(), b.view()); SAME(c.view(), b.view());
        }
    }

    // A backup is restored, edited offline and then moved on. Its edits have numbers the library before the
    // restore used for others, so they are not the original's, and none of them may be lost.
    void editsOfARestoredAndMovedBackupAreItsOwn_data() {
        QTest::addColumn<bool>("wiped");
        QTest::newRow("the files are there") << false;
        QTest::newRow("the files are gone") << true;
    }
    void editsOfARestoredAndMovedBackupAreItsOwn() {
        QFETCH(bool, wiped);
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall), restored(&wall), moved(&wall);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        const auto as = [&](Peer& p) { return syncPeer(p, dav, "sync", 8, nullptr, &p == &b ? "b" : &p == &moved ? "moved" : "a"); };
        a.save(kOne, "One");
        SYNCED(as(a));
        QVERIFY(a.copyTo(restored.path()));
        for (int i = 0; i < 3; ++i) a.tag(kOne, QStringLiteral("before %1").arg(i));
        SYNCED(as(a)); SYNCED(as(b));
        QVERIFY(restored.open());
        for (int i = 0; i < 2; ++i) restored.tag(kOne, QStringLiteral("after %1").arg(i));
        QVERIFY(restored.copyTo(moved.path()) && moved.open());
        moved.tag(kOne, "moved");
        if (wiped) dav.nodes = {{"", {true, {}, 0}}};
        for (int round = 0; round < 3; ++round)
            for (auto* p : {&moved, &b}) {
                const auto r = as(*p);
                QVERIFY2(!r.failure && r.waiting.isEmpty(), qPrintable(describe(r)));
            }
        SAME(moved.dump(), b.dump());
        QCOMPARE(b.tags(kOne), (QStringList{"after 0", "after 1", "before 0", "before 1", "before 2", "moved"}));
    }

    // The original goes back to a backup after its copy has sent what both held. The numbers of its next
    // edits must still be free: a copy never uses the original's.
    void theOriginalIsRestoredAfterItsCopySynced() {
        for (const int edits : {1, 6}) {
            qint64 wall = kStart;
            FakeWebDav dav;
            Peer a(&wall), b(&wall), copy(&wall), restored(&wall);
            QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
            const auto sync = [&](Peer& p) { wall += kMinute; return syncPeer(p, dav, "sync", 8, nullptr, &p == &b ? "b" : &p == &copy ? "copy" : "a"); };
            a.save(kOne, "One");
            SYNCED(sync(a)); SYNCED(sync(b));
            QVERIFY(a.copyTo(restored.path()) && restored.open());
            a.save(kTwo, "Two"); a.tag(kTwo, "x"); a.tag(kOne, "y");
            QVERIFY(a.copyTo(copy.path()) && copy.open());
            QVERIFY(sync(copy).newDeviceId);
            SYNCED(sync(b));
            restored.save(kThree, "Three");
            for (int i = 1; i < edits; ++i) restored.tag(kThree, QStringLiteral("t%1").arg(i));
            for (int i = 0; i < 3; ++i) for (auto* p : {&restored, &b, &copy}) SYNCED(sync(*p));
            SAME(restored.dump(), b.dump()); SAME(copy.dump(), b.dump());
            QCOMPARE(b.dump().size(), 3);
            QCOMPARE(b.tags(kThree).size(), edits - 1);
            QCOMPARE(b.tags(kTwo), QStringList{"x"});
        }
    }

    // One clock runs ahead, so the next edit of a library and of its restored backup get the same dot and
    // the same clock. Different texts are still different edits.
    void anotherTextUnderTheSameClockIsNotTheSameEdit() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall, 3 * kHour), restored(&wall);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        a.save(kOne, "One"); a.highlight(kOne, "quote", 3, "first");
        SYNCED(syncPeer(a, dav)); SYNCED(syncPeer(b, dav));
        b.tag(kOne, "ahead");
        SYNCED(syncPeer(b, dav)); SYNCED(syncPeer(a, dav));
        QVERIFY(a.copyTo(restored.path()) && restored.open());
        wall += kMinute;
        a.note(kOne, "quote", "the original's");
        SYNCED(syncPeer(a, dav)); SYNCED(syncPeer(b, dav));
        wall += kMinute;
        restored.note(kOne, "quote", "the backup's");
        const auto r = syncPeer(restored, dav);
        QVERIFY2(!r.failure && r.newDeviceId, qPrintable(describe(r)));
        for (int i = 0; i < 2; ++i) for (auto* p : {&b, &restored, &a}) SYNCED(syncPeer(*p, dav));
        SAME(restored.dump(), b.dump()); SAME(a.dump(), b.dump());
        const auto text = QJsonDocument(b.view()).toJson();
        QVERIFY2(text.contains("the original's") && text.contains("the backup's"), text.constData());
    }

    // A note waited to be sent when the library was copied, and the original has rewritten it since. Its
    // snapshot no longer shows that text, so the copy sends it again: beside the newer one, not over it.
    void anEditReplacedSinceTheCopyComesBackBesideTheNewerOne() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall), copy(&wall);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        a.save(kOne, "One"); a.highlight(kOne, "quote", 3);
        SYNCED(syncPeer(a, dav));
        QVERIFY(a.note(kOne, "quote", "the draft") && a.tag(kOne, "waited too"));
        QVERIFY(a.copyTo(copy.path()) && copy.open());
        wall += kMinute;
        QVERIFY(a.note(kOne, "quote", "the final text"));
        SYNCED(syncPeer(a, dav, "sync", 1)); SYNCED(syncPeer(b, dav));
        wall += kMinute;
        const auto r = syncPeer(copy, dav);
        QVERIFY2(!r.failure && r.newDeviceId, qPrintable(describe(r)));
        for (int i = 0; i < 2; ++i) for (auto* p : {&copy, &b, &a}) SYNCED(syncPeer(*p, dav, "sync", 1));
        SAME(copy.dump(), b.dump()); SAME(a.dump(), b.dump());
        SAME(copy.view(), b.view()); SAME(a.view(), b.view());
        const QString note = b.store.highlight(b.highlightId(kOne, "quote"))->note;
        QVERIFY2(note.startsWith("the final text") && note.count("the draft") == 1, qPrintable(note));
        QCOMPARE(b.tags(kOne), QStringList{"waited too"});
    }

    // A library and its copy go on differently and then make the same removal at the same number. That one
    // edit in common says nothing about those before it: each side's own must survive.
    void anEditInCommonDoesNotVouchForTheOnesBefore() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall), copy(&wall);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        a.save(kOne, "One"); a.save(kTwo, "Two"); a.save(kThree, "Three"); a.highlight(kOne, "quote", 3);
        SYNCED(syncPeer(a, dav));
        QVERIFY(a.copyTo(copy.path()) && copy.open());
        a.tag(kTwo, "the original's");
        QVERIFY(a.unhighlight(kOne, "quote"));
        SYNCED(syncPeer(a, dav, "sync", 1));                    // its files are one snapshot now
        QVERIFY(dav.names("devices/dev-a").filter("seg-").isEmpty() && !dav.names("devices/dev-a").filter("snap-").isEmpty());
        wall += kMinute;
        copy.tag(kThree, "the copy's");
        QVERIFY(copy.unhighlight(kOne, "quote"));
        const auto r = syncPeer(copy, dav);
        QVERIFY2(!r.failure && r.newDeviceId, qPrintable(describe(r)));
        for (int i = 0; i < 2; ++i) for (auto* p : {&copy, &b, &a}) SYNCED(syncPeer(*p, dav, "sync", 1));
        SAME(copy.dump(), b.dump()); SAME(a.dump(), b.dump());
        for (auto* p : {&a, &b, &copy}) {
            QCOMPARE(p->tags(kTwo), QStringList{"the original's"});
            QCOMPARE(p->tags(kThree), QStringList{"the copy's"});
            QVERIFY(!p->highlightId(kOne, "quote"));
        }
    }

    // The files are deleted at the location, all or some: nobody takes that for deleted articles, and
    // what is missing is written again, for a device that starts from nothing too.
    void aWipedLocationIsFilledAgain_data() {
        QTest::addColumn<QString>("lost");
        QTest::addColumn<bool>("headLost");
        QTest::newRow("everything") << "devices" << true;
        QTest::newRow("one device's folder") << "devices/dev-a" << true;
        QTest::newRow("a head") << "devices/dev-a/head.json" << true;
        QTest::newRow("a snapshot") << "devices/dev-a/snap-" << false;
        QTest::newRow("a segment") << "devices/dev-b/seg-" << false;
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
        // Without its head a device cannot tell how far its id got, and goes on under another.
        QFETCH(bool, headLost);
        for (auto* p : {&a, &b}) {
            const auto r = syncPeer(*p, dav);
            QVERIFY2(!r.failure && r.waiting.isEmpty(), qPrintable(describe(r)));
            QCOMPARE(r.newDeviceId, headLost && (p == &a || lost == "devices"));
        }
        SAME(a.dump(), before);
        SAME(b.dump(), before);
        for (auto* p : {&a, &b}) QCOMPARE(storageProblem(dav, p->store.readLaterSyncState()->device), QString());
        SYNCED(syncPeer(c, dav));
        SAME(c.dump(), before);
        for (auto* p : {&a, &b, &a}) SYNCED(syncPeer(*p, dav));
        // The location itself is gone: reported, not made anew behind the user's back.
        dav.nodes.clear();
        a.tag(kOne, "Meanwhile");
        const auto r = syncPeer(a, dav);
        QVERIFY2(r.failure.error == SyncError::MissingFolder && !r.newDeviceId, qPrintable(describe(r)));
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
        QVERIFY(!syncPeer(b, dav, "sync", 1000, &memory).failure);     // its own files went with the reset
        SAME(b.dump(), a.dump());
    }

    // The same library in a new place, connected to a location that has none of its files: everything it
    // sent before must get there too, and to a device that had read all it could see of the old id.
    void aMovedLibraryBringsEverythingAlong_data() {
        QTest::addColumn<bool>("emptyLocation");
        QTest::newRow("to an empty location") << true;
        QTest::newRow("a head was never written") << false;
    }
    void aMovedLibraryBringsEverythingAlong() {
        QFETCH(bool, emptyLocation);
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall), moved(&wall);
        QVERIFY(a.open() && b.open());
        const auto as = [&](Peer& p, const QString& installation, ReadLaterDevice::Memory* memory = nullptr) {
            WebDavClient client(dav.endpoint(), dav.username, dav.password);
            auto o = optionsAt([&] { return wall; });
            o.installation = installation;
            o.compactAfter = 8;                                            // as Rill does it
            return ReadLaterDevice(p.store, client, o, memory).sync();
        };
        const ReadLaterLocation location{"https://one.example/dav", "me", "ref", 1, 0};
        QVERIFY(a.store.connectReadLater(location, "dev-a", "old home") && b.store.connectReadLater(location, "dev-b", "b"));
        a.save(kOne, "One");
        ReadLaterDevice::Memory memory;
        for (auto* p : {&a, &b, &a, &b}) SYNCED(as(*p, p == &a ? "old home" : "b", p == &b ? &memory : nullptr));
        a.save(kTwo, "Two"); a.highlight(kTwo, "quote", 3, "note");
        // The segment lands, the head does not.
        dav.before = [](const auto& request, const QString& path) -> std::optional<FakeWebDav::Response> {
            if (request.method != "PUT" || !path.endsWith("head.json")) return std::nullopt;
            FakeWebDav::Response r; r.status = 503;
            return r;
        };
        QCOMPARE(as(a, "old home").failure.error, SyncError::Server);
        dav.before = {};
        QCOMPARE(a.store.readLaterUnsent(), 0);
        QVERIFY(a.copyTo(moved.path()) && moved.open());
        if (emptyLocation) {
            QVERIFY(moved.store.disconnectReadLater() && b.store.disconnectReadLater());
            dav.nodes = {{"", {true, {}, 0}}};
            QVERIFY(moved.store.connectReadLater(location, "unused", "new home") && b.store.connectReadLater(location, "unused", "b"));
        }
        auto r = as(moved, "new home");
        QVERIFY2(!r.failure && r.newDeviceId && r.waiting.isEmpty(), qPrintable(describe(r)));
        r = as(b, "b", &memory);
        QVERIFY2(!r.failure, qPrintable(describe(r)));
        SAME(b.dump(), moved.dump());
        QCOMPARE(b.dump().size(), 2);
        QVERIFY(b.highlightId(kTwo, "quote"));
        Peer c(&wall);
        QVERIFY(c.open() && c.store.connectReadLater(location, "dev-c", "c"));
        SYNCED(as(c, "c"));
        SAME(c.dump(), moved.dump());
    }

    // A backup is restored at the same place while its files at the location are gone too. Its next edits
    // must not go out under numbers that other devices have already seen.
    void aRestoredBackupAtAnEmptiedLocationLosesNoNewEdit() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall), restored(&wall);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        a.save(kOne, "One");
        SYNCED(syncPeer(a, dav, "sync", 8));
        QVERIFY(a.copyTo(restored.path()));
        for (int i = 0; i < 3; ++i) a.tag(kOne, QStringLiteral("before %1").arg(i));
        SYNCED(syncPeer(a, dav, "sync", 8)); SYNCED(syncPeer(b, dav, "sync", 8));
        dav.nodes = {{"", {true, {}, 0}}};
        QVERIFY(restored.open());
        for (int i = 0; i < 4; ++i) restored.tag(kOne, QStringLiteral("after %1").arg(i));
        for (int round = 0; round < 2; ++round)
            for (auto* p : {&restored, &b}) {
                const auto r = syncPeer(*p, dav, "sync", 8);
                QVERIFY2(!r.failure && r.waiting.isEmpty() && r.newDeviceId == !round, qPrintable(describe(r)));
            }
        SAME(restored.dump(), b.dump());
        QCOMPARE(b.tags(kOne), (QStringList{"after 0", "after 1", "after 2", "after 3", "before 0", "before 1", "before 2"}));
    }

    // What a device took from others but never announced goes along to another location.
    void readChangesFollowToANewLocation() {
        qint64 wall = kStart;
        FakeWebDav dav, next;
        Peer a(&wall), b(&wall), c(&wall);
        QVERIFY(a.open() && b.open() && c.open());
        const ReadLaterLocation location{"https://one.example/dav", "me", "ref", 1, 0};
        QVERIFY(a.store.connectReadLater(location, "dev-a", "a") && b.store.connectReadLater(location, "dev-b", "b") && c.store.connectReadLater(location, "dev-c", "c"));
        a.save(kOne, "One");
        SYNCED(syncPeer(a, dav, "sync", 8));
        dav.before = [](const auto& request, const QString&) -> std::optional<FakeWebDav::Response> {
            if (request.method != "PUT") return std::nullopt;
            FakeWebDav::Response r; r.status = 507;
            return r;
        };
        QCOMPARE(syncPeer(b, dav, "sync", 8).failure.error, SyncError::StorageFull);
        QVERIFY(b.article(kOne));
        QVERIFY(b.store.disconnectReadLater() && b.store.connectReadLater(location, "unused", "b"));
        SYNCED(syncPeer(b, next, "sync", 8));
        SYNCED(syncPeer(c, next, "sync", 8));
        SAME(c.dump(), b.dump());
        QCOMPARE(c.dump().size(), 1);
    }

    // One folder nobody can read: reported, and the rest goes on, the missing files included.
    void aRefusedFolderHoldsUpNothingElse() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        a.save(kOne, "One");
        SYNCED(syncPeer(a, dav));
        dav.put("devices/dev-x/head.json", "x");
        QVERIFY(dav.nodes.removeIf([](auto it) { return it.key().startsWith("devices/dev-a/snap-") || it.key().startsWith("devices/dev-a/seg-"); }) > 0);
        dav.before = [](const auto&, const QString& path) -> std::optional<FakeWebDav::Response> {
            if (!path.startsWith("devices/dev-x")) return std::nullopt;
            FakeWebDav::Response r; r.status = 403;
            return r;
        };
        for (auto* p : {&a, &b}) {
            const auto r = syncPeer(*p, dav);
            QVERIFY2(!r.failure && r.waiting.size() == 1 && r.waiting[0].device == "dev-x", qPrintable(describe(r)));
        }
        SAME(b.dump(), a.dump());
        QCOMPARE(storageProblem(dav, "dev-a"), QString());
        // Its progress is unknown, so nothing it may still need is removed.
        a.tag(kOne, "More");
        QVERIFY(!syncPeer(a, dav).failure);
        QVERIFY(!dav.names("devices/dev-a").filter("seg-").isEmpty());
    }

    // A library that no snapshot can hold says so as long as files are missing, and is not packed again
    // at every sync.
    void aLibraryTooLargeForASnapshotSaysSo() {
        qint64 wall = kStart;
        FakeWebDav dav;
        Peer a(&wall);
        QVERIFY(a.open() && a.store.enableReadLaterSync("dev-a"));
        ReadLaterDevice::Memory memory;
        const auto run = [&] {
            WebDavClient client(dav.endpoint(), dav.username, dav.password);
            auto o = optionsAt([&] { return wall; });
            o.maxSnapshotBytes = 200;
            return ReadLaterDevice(a.store, client, o, &memory).sync();
        };
        a.save(kOne, "One");
        SYNCED(run());                                                     // its segments hold everything
        QVERIFY(memory.snapshotTooLarge);
        QVERIFY(dav.nodes.removeIf([](auto it) { return it.key().contains("/seg-"); }) > 0);
        a.tag(kOne, "Still sent");
        for (int i = 0; i < 2; ++i) QCOMPARE(run().failure.error, SyncError::TooLarge);
        QCOMPARE(a.store.readLaterUnsent(), 0);
    }

    // nginx makes its ETags of the time in seconds and the size: two heads of one second look the same.
    void headsOfTheSameSecondAreToldApart() {
        qint64 wall = kStart;
        FakeWebDav dav;
        dav.etags = FakeWebDav::Etags::Seconds;
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open() && a.store.enableReadLaterSync("dev-a") && b.store.enableReadLaterSync("dev-b"));
        ReadLaterDevice::Memory memory;
        int paused = 0;
        const auto run = [&](Peer& p, ReadLaterDevice::Memory* m) {
            WebDavClient client(dav.endpoint(), dav.username, dav.password);
            auto o = optionsAt([&] { return wall; });
            o.compactAfter = 1000;
            o.pause = [&](int ms) { ++paused; QThread::msleep(ulong(ms)); };
            return ReadLaterDevice(p.store, client, o, m).sync();
        };
        a.save(kOne, "One"); a.tag(kOne, "x0");
        SYNCED(run(a, &memory));
        for (int i = 1; i <= 3; ++i) {
            SYNCED(run(b, nullptr));
            a.tag(kOne, QStringLiteral("x%1").arg(i));
            SYNCED(run(a, &memory));
        }
        SYNCED(run(b, nullptr));
        QCOMPARE(b.tags(kOne), (QStringList{"x0", "x1", "x2", "x3"}));
        QVERIFY(paused >= 3);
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
                                                                  {"updated_ms", kStart}, {"snapshot", "../dev-a/head.json"}}));
        dav.takeLog();
        const auto r = syncPeer(b, dav);
        QVERIFY2(!r.failure && !r.newDeviceId, qPrintable(describe(r)));
        QSet<QString> stopped;
        for (const auto& w : r.waiting) stopped << w.device;
        QCOMPARE(stopped, QSet<QString>({"dev-big", "dev-path"}));
        SAME(b.dump(), a.dump());
        QVERIFY(b.everything() != before);
        QVERIFY(dav.takeLog().filter("..").isEmpty());
        // Far too many devices: each sync reads some and says so, and in the end all were read.
        for (int i = 0; i < 2 * ReadLaterDevice::kMaxDevices + 20; ++i) dav.nodes.insert(QStringLiteral("devices/x%1").arg(i, 4, 10, QChar('0')), {true, {}, 0});
        Peer z(&wall);
        QVERIFY(z.open() && z.store.enableReadLaterSync("z-last"));
        z.save(kTwo, "Two");
        QVERIFY(!syncPeer(z, dav, "publish").failure);
        ReadLaterDevice::Memory memory;
        for (int i = 0; i < 3; ++i) {
            dav.takeLog();
            const auto crowded = syncPeer(b, dav, "sync", 1, &memory);
            QVERIFY(!crowded.failure);
            QVERIFY2(describe(crowded).contains("one sync reads 200"), qPrintable(describe(crowded)));
            QVERIFY(dav.takeLog().size() < 3 * ReadLaterDevice::kMaxDevices);
        }
        QVERIFY(b.article(kTwo));
        // The text of another device's file is not passed on at any length.
        dav.nodes.removeIf([](auto it) { return it.key().startsWith("devices/x"); });
        dav.put("devices/dev-long/head.json", readlater::encode("head", QString(100'000, 'x'), QJsonObject{}));
        for (const auto& w : syncPeer(b, dav).waiting) QVERIFY(w.message.size() <= 300);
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
            child.setArguments({"--sync-child", a.path(), dav.endpoint(), toArgument(dav.username.toUtf8()), toArgument(dav.password), QString::number(wall)});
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
    WebDavClient client(args.at(2), QString::fromUtf8(fromArgument(args.at(3))), fromArgument(args.at(4)));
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
