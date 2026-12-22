#include <QtTest>
#include <QFile>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QUuid>
#include <map>
#include <memory>
#include "FakeWebDav.h"
#include "ReadLaterPeer.h"
#include "sync/ReadLaterDevice.h"
#include "sync/WebDavClient.h"

// The scenarios of the RILL-56 prototype (tests/fixtures/readlater-sync/run_scenarios.py), replayed
// through the library, the device protocol and the WebDAV client. Each ends with the library its
// expected/<scenario>.json holds. Device names, clocks and edits are the prototype's; ids it made from
// a seed are random here, so they are left out of the comparison.

using namespace rill;
using readlater::kDayMs;

namespace {

constexpr qint64 kStart = 1'797'724'800'000;        // 2026-12-20T00:00:00Z
constexpr qint64 kMinute = 60'000, kHour = 60 * kMinute;

QJsonObject readJson(const QString& name) {
    QFile f(QStringLiteral(RILL_FIXTURES_DIR "/readlater-sync/") + name);
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject{};
}

// Without the random ids, and with every list in an order that does not depend on them.
QJsonValue comparable(const QJsonValue& value) {
    if (value.isObject()) {
        QJsonObject out;
        const auto o = value.toObject();
        for (auto it = o.begin(); it != o.end(); ++it) {
            if (it.key() == "uid" || it.key() == "id" || it.key() == "highlight") continue;
            out.insert(it.key(), it.key() == "uids" ? QJsonValue(it.value().toArray().size()) : comparable(it.value()));
        }
        return out;
    }
    if (value.isArray()) {
        QList<QJsonValue> list;
        for (const auto& v : value.toArray()) list << comparable(v);
        std::sort(list.begin(), list.end(), [](const auto& x, const auto& y) { return readlater::canonical(x) < readlater::canonical(y); });
        QJsonArray out;
        for (const auto& v : list) out.append(v);
        return out;
    }
    return value;
}

using Report = ReadLaterDevice::Report;

QString describe(const Report& r) {
    QStringList waiting;
    for (const auto& w : r.waiting) waiting << w.device + ": " + w.message;
    return QStringLiteral("error %1 (%2) \"%3\", waiting [%4]").arg(int(r.failure.error)).arg(r.failure.status).arg(r.failure.message, waiting.join("; "));
}

// A failed step throws; the test function reports it.
struct Failed { QString why; };
void check(bool ok, const QString& why) { if (!ok) throw Failed{why}; }

struct World {
    qint64 wall = kStart;
    FakeWebDav dav;
    std::map<QString, std::unique_ptr<Peer>> peers;
    std::map<QString, ReadLaterDevice::Memory> memory;
    QStringList urls;
    // Per device: other devices whose folder it does not find for now.
    std::map<QString, QString> hidden;
    QString active;
    // Answers the next request that matches, then goes. `done`: the request takes effect first.
    struct Fault { QString method, part; bool done = false; int status = 503; int cut = -1; };
    std::optional<Fault> fault;

    World() {
        dav.before = [this](const auto& request, const QString& path) -> std::optional<FakeWebDav::Response> {
            FakeWebDav::Response r;
            if (hidden.contains(active) && path.startsWith("devices/" + hidden[active])) { r.status = 404; return r; }
            if (!fault || request.method != fault->method || !path.contains(fault->part) || fault->done) return std::nullopt;
            if (fault->cut >= 0) dav.put(path, request.body.left(fault->cut));
            r.status = fault->status;
            fault.reset();
            return r;
        };
        dav.after = [this](const auto& request, const QString& path, auto& response) {
            if (!fault || !fault->done || request.method != fault->method || !path.contains(fault->part)) return;
            response = {};
            response.status = fault->status;
            fault.reset();
        };
    }
    Peer& device(const QString& name, qint64 skew = 0) {
        auto& p = peers[name] = std::make_unique<Peer>(&wall, skew);
        check(p->open() && p->store.enableReadLaterSync("dev-" + name), "a new device opens");
        return *p;
    }
    Peer& operator[](const QString& name) { return *peers.at(name); }
    Report run(const QString& name, const QString& step) {
        active = name;
        auto& peer = *peers.at(name);
        WebDavClient client(dav.endpoint(), dav.username, dav.password);
        ReadLaterDevice::Options o;
        o.now = [&peer] { return peer.now(); };
        o.newDeviceId = [] { return QString("dev-new"); };
        ReadLaterDevice device(peer.store, client, o, &memory[name]);
        return step == "publish" ? device.publish() : step == "pull" ? device.pull() : step == "compact" ? device.compact() : device.sync();
    }
    void step(const QString& name, const QString& step) {
        const auto r = run(name, step);
        check(!r.failure, name + ' ' + step + ": " + describe(r));
    }
    void publish(const QString& n) { step(n, "publish"); }
    void pull(const QString& n) { step(n, "pull"); }
    void compact(const QString& n) { step(n, "compact"); }
    void sync(const QString& n) { step(n, "sync"); }
    void fails(const QString& name, const QString& stepName, SyncError error) {
        const auto r = run(name, stepName);
        check(r.failure.error == error, name + ' ' + stepName + " should fail: " + describe(r));
    }
    void round(const QStringList& names) {
        for (const auto& n : names) publish(n);
        for (const auto& n : names) pull(n);
    }
    QJsonObject converge(const QStringList& names) {
        const QStringList reversed(names.rbegin(), names.rend());
        for (const auto& order : {names, reversed, names}) round(order);
        for (const auto& n : names.mid(1)) {
            const auto differs = firstDifference((*this)[names[0]].view(), (*this)[n].view());
            check(differs.isEmpty(), names[0] + " and " + n + " differ: " + differs);
            const auto shown = firstDifference((*this)[names[0]].dump(), (*this)[n].dump());
            check(shown.isEmpty(), names[0] + " and " + n + " show something else: " + shown);
        }
        return (*this)[names[0]].view();
    }
    QStringList files(const QString& name) const { return dav.names("devices/dev-" + name); }
    QStringList segments(const QString& name) const { return files(name).filter(QRegularExpression("^seg-")); }
    QString joined(const QString& by, const QString& of) { return (*this)[by].store.readLaterSyncState()->joined.value("dev-" + of); }
    QString snapshot(const QString& name) { return (*this)[name].store.readLaterSyncState()->snapshot; }

    // The small library both devices share; b's clock runs two hours behind throughout.
    void seed() {
        auto& a = device("a");
        device("b", -2 * kHour);
        for (const auto& v : readJson("library.json").value("items").toArray()) {
            const auto item = v.toObject();
            const QString url = item.value("url").toString();
            urls << url;
            check(a.save(url, item.value("title").toString()), "save");
            for (const auto& t : item.value("tags").toArray()) check(a.tag(url, t.toString()), "tag");
            if (item.value("starred").toBool()) a.star(url);
            for (const auto& hv : item.value("highlights").toArray()) {
                const auto h = hv.toObject();
                check(a.highlight(url, h.value("quote").toString(), h.value("start").toInt()), "highlight");
                if (const auto note = h.value("note").toString(); !note.isEmpty()) check(a.note(url, h.value("quote").toString(), note), "note");
            }
            wall += kMinute;
        }
        const auto view = converge({"a", "b"});
        check(view.value("items").toArray().size() == 4, "both devices hold the four saved items");
        for (const auto& node : std::as_const(dav.nodes)) check(!node.data.contains("BODY-MARKER"), "article text reached the location");
    }
};

QJsonObject itemOf(const QJsonObject& view, const QString& url) {
    for (const auto& v : view.value("items").toArray()) if (v.toObject().value("url") == url) return v.toObject();
    return {};
}
QStringList recovered(const QJsonObject& view) {
    QStringList out;
    for (const auto& r : view.value("recovered").toArray())
        for (const auto& n : r.toObject().value("notes").toArray()) out << n.toObject().value("note").toString();
    return out;
}

using Scenario = std::function<QJsonObject(World&)>;

QJsonObject offlineEdits(World& w) {
    auto &a = w["a"], &b = w["b"];
    const auto& u = w.urls;
    a.star(u[3], false);
    w.wall += kMinute;
    a.star(u[1]);
    w.converge({"a", "b"});
    w.wall += kMinute;
    b.star(u[1], false);
    w.converge({"a", "b"});
    check(!itemOf(a.view(), u[1]).value("starred").toBool(), "a later edit from a device whose clock runs behind still wins");
    const QString quote = "small text records travel well";
    w.wall += kHour;
    a.star(u[0]); a.tag(u[1], "Rust"); a.note(u[0], quote, "Small records, small conflicts."); a.read(u[2]);
    w.wall += 5 * kMinute;
    b.read(u[0]); b.untag(u[1], "later"); b.note(u[0], quote, "Records should stay human readable."); b.tag(u[2], "Long read");
    auto view = w.converge({"a", "b"});
    const auto note = itemOf(view, u[0]).value("highlights").toArray().first().toObject();
    check(note.value("conflicts").toArray().size() == 1, "both concurrent note texts are kept");
    check(a.tags(u[1]) == QStringList({"Design", "Rust"}), "a tag added and a tag removed both apply");
    a.note(u[0], quote, "Small records, readable records.");
    return w.converge({"a", "b"});
}

QJsonObject interruptedWrites(World& w) {
    auto &a = w["a"], &b = w["b"];
    const auto& u = w.urls;
    // 1. and 2. The upload stops half way and leaves a cut file under the final name.
    a.tag(u[0], "draft");
    a.tag(u[1], "partial");
    const auto before = b.everything();
    w.fault = {.method = "PUT", .part = "/seg-", .cut = 120};
    w.fails("a", "publish", SyncError::Server);
    auto r = w.run("b", "pull");
    check(!r.failure && b.everything() == before, "a cut segment changes nothing");
    w.publish("a");
    w.pull("b");
    check(b.tags(u[0]).contains("draft") && b.tags(u[1]).contains("partial"), "the retried segment arrives");
    a.tag(u[1], "late segment");
    w.publish("a"); w.pull("b");
    // 3. The segment landed, its reply did not: sent once, applied once.
    a.tag(u[2], "once");
    w.fault = {.method = "PUT", .part = "/seg-", .done = true};
    w.fails("a", "publish", SyncError::Server);
    check(a.store.readLaterUnsent() == 1, "the op still waits");
    const auto files = w.segments("a");
    w.publish("a");
    check(w.segments("a") == files, "no second segment");
    r = w.run("b", "pull");
    check(!r.failure && r.applied == 1, "the op is applied exactly once");
    a.read(u[0]); w.publish("a"); a.read(u[1]); w.publish("a"); w.pull("b");
    // 5., 6., 10., 11. Files other devices cannot use: each stops only its own device.
    const auto op = [&](const QJsonObject& with) {
        QJsonObject o{{"type", "delete"}, {"uid", QString(32, '0')}, {"url", u[0]}, {"origin", QJsonArray{}}, {"seen", QJsonObject{}},
                      {"dot", "dev-x:1"}, {"hlc", QJsonArray{kStart, 0, "dev-x"}}};
        for (auto it = with.begin(); it != with.end(); ++it) o.insert(it.key(), it.value());
        return readlater::encodeSegment("dev-x", {o});
    };
    const QString segment = "devices/dev-x/" + readlater::segmentName(1, 1);
    QList<std::pair<QByteArray, readlater::Refusal>> bad{
        {readlater::encode("segment", "dev-x", QJsonObject{}, readlater::kFormatVersion + 1), readlater::Refusal::Newer},
        {op({}).replace("articles/plain", "articles/plaim"), readlater::Refusal::Unreadable},
        {op({{"type", "archive"}}), readlater::Refusal::Invalid}, {op({{"seen", "abc"}}), readlater::Refusal::Invalid},
        {op({{"seen", QJsonObject{{"dev-a", "5"}}}}), readlater::Refusal::Invalid},
        {op({{"hlc", QJsonArray{"1", 0, "dev-x"}}}), readlater::Refusal::Invalid}, {op({{"replaces", 5}}), readlater::Refusal::Invalid},
        {op({{"type", QJsonArray{"x"}}}), readlater::Refusal::Invalid},
        {op({{"origin", QJsonArray{QStringLiteral("dev-x:²")}}}), readlater::Refusal::Invalid},
        {op({{"type", "note"}, {"hid", "h-new"}, {"text", "t"}, {"hdot", "abc"}}), readlater::Refusal::Invalid}};
    for (int i = 0; i < bad.size(); ++i) {
        w.dav.put(segment, bad[i].first);
        const auto label = i < 3 ? QString("still flowing") : QStringLiteral("typed %1").arg(i - 3);
        a.tag(u[1], label);
        w.publish("a");
        r = w.run("b", "pull");
        check(!r.failure && r.waiting.size() == 1 && r.waiting[0].device == "dev-x" && r.waiting[0].refusal == bad[i].second,
              QStringLiteral("bad file %1: %2").arg(i).arg(describe(r)));
        check(b.tags(u[1]).contains(label), "other devices' changes still apply");
        if (i < 2) a.untag(u[1], label);
        check(!b.context().contains("dev-x"), "nothing of it is kept");
    }
    // 11b. A snapshot without a highlight's anchor, and a head of the wrong shape.
    w.dav.nodes.remove(segment);
    const auto snapshot = readlater::encode("snapshot", "dev-x", QJsonObject{{"state", QJsonObject{{"ctx", 5}}}, {"hlc", QJsonArray{kStart, 0}}});
    w.dav.put("devices/dev-x/" + readlater::snapshotName(1, snapshot), snapshot);
    w.dav.put("devices/dev-x/head.json", readlater::encode("head", "dev-x", QJsonObject{{"seq", 0}}));
    a.tag(u[1], "past a bad snapshot");
    w.publish("a");
    r = w.run("b", "pull");
    check(!r.failure && r.waiting.size() == 2 && b.tags(u[1]).contains("past a bad snapshot") && w.joined("b", "x").isEmpty(), describe(r));
    w.compact("b");                                              // reads that head without stopping
    check(!w.segments("b").isEmpty() || w.files("b").size() == 2, "b's files");
    w.dav.nodes.removeIf([](auto it) { return it.key().startsWith("devices/dev-x"); });
    // 8. A segment request fails: the rest applies, nothing is marked seen, the next pull fetches it.
    a.tag(u[2], "after a timeout");
    w.publish("a");
    w.fault = {.method = "GET", .part = "dev-a/seg-"};
    w.fails("b", "pull", SyncError::Server);
    check(!b.tags(u[2]).contains("after a timeout"), "nothing from the failed request");
    w.pull("b");
    check(b.tags(u[2]).contains("after a timeout"), "the next pull fetches it");
    // 9. The segment lands but the head that announces it does not: the next sync writes it.
    a.tag(u[3], "unannounced");
    w.fault = {.method = "PUT", .part = "head.json"};
    w.fails("a", "publish", SyncError::Server);
    check(a.store.readLaterUnsent() == 0, "the segment is sent");
    w.publish("a");
    w.pull("b");
    check(b.tags(u[3]).contains("unannounced"), "the next sync announces the segment");
    // 12. A segment lands, its reply is lost, and a new device reads it before the writer retries.
    a.tag(u[2], "reply lost");
    w.fault = {.method = "PUT", .part = "/seg-", .done = true};
    w.fails("a", "publish", SyncError::Server);
    auto& c = w.device("c");
    w.pull("c");
    check(c.context().value("dev-a") == a.store.readLaterSyncState()->seq, "c has applied the segment whose reply a lost");
    const auto list = w.dav.before;
    w.dav.before = [&](const auto& request, const QString& path) -> std::optional<FakeWebDav::Response> {
        FakeWebDav::Response down; down.status = 503;
        if (request.method == "PROPFIND" && path == "devices/dev-a") return down;
        return std::nullopt;
    };
    r = w.run("a", "pull");                                      // its own folder cannot be read: no verdict
    w.dav.before = list;
    check(r.failure.error == SyncError::Server && a.store.readLaterUnsent() == 1, "a keeps the op unsent and raises no alarm: " + describe(r));
    w.pull("a");
    check(a.store.readLaterUnsent() == 0, "the landed segment counts as published");
    const auto sent = w.segments("a");
    w.publish("a");
    check(w.segments("a") == sent, "and is not sent again");
    // 12b. A newer Rill wrote under a's own id: a stops and leaves the file alone.
    const auto seq = a.store.readLaterSyncState()->seq;
    const QString newer = "devices/dev-a/" + readlater::segmentName(seq + 1, seq + 1);
    w.dav.put(newer, readlater::encode("segment", "dev-a", QJsonObject{}, readlater::kFormatVersion + 1));
    a.tag(u[0], "from the older Rill");
    w.fails("a", "publish", SyncError::Duplicate);
    check(w.dav.nodes.contains(newer), "the newer file is left alone");
    w.dav.nodes.remove(newer);
    w.publish("a");
    // 12c. A pull's head write fails: the next pull writes it.
    w.pull("b");
    b.read(u[0], false);
    w.publish("b");
    a.tag(u[1], "for the head");
    w.publish("a");
    w.fault = {.method = "PUT", .part = "head.json"};
    w.fails("b", "pull", SyncError::Server);
    w.pull("b");
    const auto head = readlater::decodeHead(w.dav.nodes.value("devices/dev-b/head.json").data, "dev-b");
    check(head.ok() && head.head.ctx.at("dev-a") == a.store.readLaterSyncState()->published, "the next pull tells what b applied");
    // 13. Compaction writes its snapshot but not the head announcing it.
    w.fault = {.method = "PUT", .part = "head.json"};
    w.fails("a", "compact", SyncError::Server);
    w.sync("a");
    w.pull("b");
    check(!w.joined("b", "a").isEmpty() && w.joined("b", "a") == w.snapshot("a"), "the next sync announces the snapshot and b joins it");
    // 7. A copy of a's profile publishes as dev-a too: it stops instead of writing over a's files.
    auto& twin = *(w.peers["twin"] = std::make_unique<Peer>(&w.wall));
    check(a.copyTo(twin.path()) && twin.open(), "copy the profile");
    a.tag(u[3], "from a");
    twin.tag(u[3], "from the twin"); twin.star(u[3], false);
    w.publish("a");
    w.fails("twin", "publish", SyncError::Duplicate);
    check(twin.store.readLaterUnsent() == 2, QStringLiteral("the twin keeps its edits: %1").arg(twin.store.readLaterUnsent().value_or(-1)));
    w.pull("b");
    check(b.tags(u[3]).contains("from a"), "the first writer's segment is intact");
    w.fails("twin", "pull", SyncError::Duplicate);               // b has seen an op of dev-a the twin never made
    return w.converge({"a", "b"});
}

QJsonObject simultaneousSaves(World& w) {
    auto &a = w["a"], &b = w["b"];
    const QString shared = "https://example.org/articles/found-twice";
    a.save(shared, "Found twice"); a.tag(shared, "from a"); a.save("https://example.org/articles/only-on-a", "Only on a");
    b.save(shared); b.tag(shared, "from b"); b.save("https://example.org/articles/only-on-b", "Only on b");
    const auto view = w.converge({"a", "b"});
    check(itemOf(view, shared).value("uids").toArray().size() == 2, "one item with both uids");
    check(view.value("items").toArray().size() == 7, "seven items");
    return view;
}

QJsonObject deletedItem(World& w) {
    auto &a = w["a"], &b = w["b"];
    const QString tomb = w.urls[2];
    w.wall += kHour;
    a.remove(tomb);
    b.star(tomb); b.tag(tomb, "keep"); b.highlight(tomb, "disagree", 36);
    b.note(tomb, "disagree", "Written offline on b after a deleted it.");
    auto view = w.converge({"a", "b"});
    check(itemOf(view, tomb).isEmpty(), "edits that had not seen the delete do not bring the item back");
    a.remove(w.urls[3]);
    w.converge({"a", "b"});
    w.wall += kHour;
    b.save(tomb);
    view = w.converge({"a", "b"});
    check(!itemOf(view, tomb).isEmpty(), "saving the link again revives the item");
    return view;
}

QJsonObject staleReconnect(World& w) {
    auto &a = w["a"], &b = w["b"];
    const auto& u = w.urls;
    b.read(u[1]); b.tag(u[0], "revisit"); b.note(u[3], "must stay deleted", "Note written on the stale device.");
    w.wall += kHour;
    a.remove(u[3]);
    for (int i = 0; i < 30; ++i) {
        a.read(u[i % 3], i % 2 == 0);
        if (i % 4 == 3) w.publish("a");
    }
    a.read(u[2]);
    w.publish("a");
    w.wall += 200 * kDayMs;
    w.compact("a");
    check(w.segments("a").isEmpty(), "a's segments were compacted away: " + w.files("a").join(' '));
    w.publish("b");
    w.pull("b");
    check(itemOf(b.view(), u[3]).isEmpty() && b.view().value("deleted").toArray().isEmpty(), "the stale device does not bring the item back");
    const auto view = w.converge({"a", "b"});
    check(recovered(view) == QStringList{"Note written on the stale device."}, "its note is recovered");
    w.device("c");
    const auto withNew = w.converge({"a", "b", "c"});
    check(withNew == view, "a new device converges from the snapshot");
    return view;
}

QJsonObject resaveAfterCollection(World& w) {
    auto &a = w["a"], &b = w["b"];
    w.device("c");
    w.converge({"a", "b", "c"});
    w.wall += kHour;
    a.remove(w.urls[2]);
    b.save(w.urls[2]); b.tag(w.urls[2], "mine");
    w.publish("a"); w.pull("c");
    w.wall += 200 * kDayMs;
    w.compact("a"); w.pull("c"); w.sync("b");
    return w.converge({"a", "b", "c"});
}

QJsonObject repeatCompaction(World& w) {
    auto &a = w["a"], &b = w["b"];
    w.device("c");
    w.converge({"a", "b", "c"});
    w.wall += kHour;
    a.remove(w.urls[2]);
    b.save(w.urls[2]); b.tag(w.urls[2], "mine");
    w.publish("a"); w.pull("c");
    w.wall += 10 * kDayMs;
    w.compact("a"); w.pull("c");
    const auto first = w.joined("c", "a");
    check(!first.isEmpty(), "c joins the first snapshot");
    w.wall += 200 * kDayMs;
    w.compact("a");
    check(w.snapshot("a") != first, "a rewritten snapshot takes a new name");
    // It is not whole at first: not joined, and the head announcing it is not marked seen.
    const QString path = "devices/dev-a/" + w.snapshot("a");
    const auto whole = w.dav.nodes.value(path).data;
    w.dav.put(path, whole.left(60));
    const auto r = w.run("c", "pull");
    check(!r.failure && r.waiting.size() == 1 && w.joined("c", "a") == first, "an incomplete snapshot is not joined: " + describe(r));
    w.dav.put(path, whole);
    w.pull("c");
    check(w.joined("c", "a") == w.snapshot("a"), "the complete snapshot is joined");
    w.sync("b");
    return w.converge({"a", "b", "c"});
}

QJsonObject skewedBootstrap(World& w) {
    auto& a = w["a"];
    const auto& u = w.urls;
    w.wall += kHour;
    w.compact("a");
    auto& c = w.device("c", -2 * kHour);
    w.pull("c");
    check(w.segments("a").isEmpty(), "the snapshot is all c reads");
    check(!(c.store.readLaterSyncState()->clock.ms < a.store.readLaterSyncState()->clock.ms), "joining a snapshot advances the clock");
    w.wall += kMinute;
    const auto tags = c.store.articleTags(c.article(u[0])).value_or(QList<TagRecord>{});
    for (const auto& t : tags) if (t.label == "Sync") check(c.store.renameTag(t.id, "SYNC").ok(), "relabel");
    c.store.setReadLaterContent(c.article(u[0]), "Retitled on c", {}, "<p>x</p>");
    w.converge({"a", "b", "c"});
    for (int i = 0; i < 50; ++i) c.star(u[1], i % 2 == 0);
    for (int i = 0; i < 10; ++i) if (i % 2 == 0) c.tag(u[1], "a|b"); else c.untag(u[1], "a|b");
    return w.converge({"a", "b", "c"});
}

QJsonObject noteAfterCollection(World& w) {
    auto &a = w["a"], &b = w["b"];
    const QString url = w.urls[0];
    w.wall += kHour;
    a.remove(url);
    b.note(url, "small text records travel well", "Rewritten offline on b.");
    b.highlight(url, "Every sync system", 14);
    b.note(url, "Every sync system", "A new note on b.");
    b.save(url);
    w.publish("a");
    w.wall += 200 * kDayMs;
    w.compact("a");
    const auto view = w.converge({"a", "b"});
    check(recovered(view) == QStringList{"Rewritten offline on b."}, "the rewrite of a removed highlight's note is recovered");
    return view;
}

QJsonObject supersededAfterCompaction(World& w) {
    auto &a = w["a"], &b = w["b"];
    auto& c = w.device("c");
    w.converge({"a", "b", "c"});
    const QString url = "https://example.org/articles/superseded";
    b.save(url, "Superseded"); b.highlight(url, "quote", 1);
    w.round({"a", "b", "c"});
    a.note(url, "quote", "N1, replaced later");
    w.publish("a"); w.pull("b");
    b.note(url, "quote", "N2 replaces N1");
    w.publish("b");
    w.hidden["c"] = "dev-a";
    w.pull("c");
    w.hidden.clear();
    w.wall += kHour;
    c.remove(url);
    w.publish("c");
    w.wall += 200 * kDayMs;
    w.compact("c");
    return w.converge({"a", "b", "c"});
}

QJsonObject expiryWaits(World& w) {
    auto &a = w["a"], &b = w["b"];
    auto& c = w.device("c");
    w.converge({"a", "b", "c"});
    const QString url = "https://example.org/articles/saved-twice";
    b.save(url, "Saved twice");
    w.publish("b"); w.pull("c");
    w.wall += kMinute;
    b.save(url, "Saved twice, again");
    w.publish("b"); w.pull("a");
    a.remove(url);
    w.publish("a");
    w.fault = {.method = "GET", .part = w.segments("b").last()};
    w.fails("c", "pull", SyncError::Server);
    w.wall += 200 * kDayMs;
    w.compact("c");
    check(!c.view().value("deleted").toArray().isEmpty(), "c keeps the tombstone until it has everything the delete saw");
    const auto view = w.converge({"a", "b", "c"});
    check(itemOf(view, url).isEmpty(), "the item stays deleted on every device");
    return view;
}

QJsonObject removedNoteAfterCollection(World& w) {
    auto &a = w["a"], &b = w["b"];
    const QString url = w.urls[3], quote = "must stay deleted";
    w.wall += kHour;
    a.remove(url);
    b.note(url, quote, "Written, then removed with its highlight, offline");
    b.unhighlight(url, quote);
    b.save(url);
    w.publish("a");
    w.wall += 200 * kDayMs;
    w.compact("a");
    return w.converge({"a", "b"});
}

QJsonObject removedNoteThreeDevices(World& w) {
    auto &a = w["a"], &b = w["b"];
    auto& c = w.device("c");
    w.converge({"a", "b", "c"});
    const QString url = w.urls[2], quote = "order events by what each device has seen";
    w.wall += kMinute;
    c.note(url, quote, "c's note, removed later by b");
    w.publish("c"); w.pull("b");
    b.unhighlight(url, quote);
    w.publish("b");
    w.hidden["a"] = "dev-c";
    w.pull("a");
    w.hidden.clear();
    a.remove(url);
    w.publish("a");
    w.converge({"a", "b", "c"});
    w.wall += 200 * kDayMs;
    w.compact("a");
    return w.converge({"a", "b", "c"});
}

QJsonObject removedNoteArrivesLate(World& w) {
    auto &a = w["a"], &b = w["b"];
    w.device("c");
    auto& x = w.device("x");
    w.converge({"a", "b", "c", "x"});
    const QString url = "https://example.org/articles/late-note";
    b.save(url, "Late note"); b.highlight(url, "quote", 1);
    w.converge({"a", "b", "c", "x"});
    a.note(url, "quote", "Written on a, then removed with its highlight on b");
    w.publish("a"); w.pull("b");
    b.unhighlight(url, "quote");
    w.publish("b");
    w.hidden["x"] = w.hidden["c"] = "dev-a";
    w.pull("x");
    w.wall += kHour;
    x.remove(url);
    w.publish("x");
    w.pull("c");
    w.wall += 200 * kDayMs;
    w.compact("c");
    w.hidden.clear();
    return w.converge({"a", "b", "c", "x"});
}

QJsonObject compactionInterrupted(World& w) {
    auto& a = w["a"];
    const QString url = w.urls[0];
    w.wall += kHour;
    a.remove(url);
    w.converge({"a", "b"});
    w.wall += 200 * kDayMs;
    // 1. The snapshot lands but the reply is lost.
    w.fault = {.method = "PUT", .part = "/snap-", .done = true};
    w.fails("a", "compact", SyncError::Server);
    const auto pending = a.store.readLaterSyncState()->pendingSnapshot;
    check(!pending.isEmpty(), "the snapshot is recorded as pending");
    w.fault = {.method = "GET", .part = pending};
    w.fails("a", "publish", SyncError::Server);
    check(a.store.readLaterSyncState()->pendingSnapshot == pending, "a failed request leaves it pending");
    w.sync("a");
    w.pull("b");
    check(w.snapshot("a") == pending && w.joined("b", "a") == pending, "a adopts its unrecorded snapshot and announces it");
    a.save(url);
    w.converge({"a", "b"});
    // 2. The next snapshot is cut short under its final name: the retry replaces it.
    a.tag(url, "after");
    w.wall += kHour;
    w.fault = {.method = "PUT", .part = "/snap-", .cut = 200};
    w.fails("a", "compact", SyncError::Server);
    w.compact("a");
    w.device("c");
    const auto r = w.run("c", "sync");
    check(!r.failure && r.waiting.isEmpty(), "a new device reads the repaired snapshot: " + describe(r));
    return w.converge({"a", "b", "c"});
}

QJsonObject lateSnapshotUpload(World& w) {
    auto &a = w["a"], &b = w["b"];
    a.remove(w.urls[1]);
    w.converge({"a", "b"});
    w.wall += 200 * kDayMs;
    QByteArray held;
    QString at;
    const auto before = w.dav.before;
    w.dav.before = [&](const auto& request, const QString& path) -> std::optional<FakeWebDav::Response> {
        if (request.method != "PUT" || !path.contains("/snap-")) return std::nullopt;
        held = request.body; at = path;
        FakeWebDav::Response r; r.status = 504;
        return r;
    };
    w.fails("a", "compact", SyncError::Server);
    w.dav.before = before;
    w.sync("a");
    check(a.store.readLaterSyncState()->pendingSnapshot.isEmpty() && w.snapshot("a").isEmpty(), "a finds nothing at the pending name and forgets it");
    w.dav.put(at, held);
    w.pull("b");
    check(w.joined("b", "a").isEmpty(), "b does not join a snapshot no head announces");
    b.save(w.urls[1]);
    return w.converge({"a", "b"});
}

QJsonObject lostAuthorization(World& w) {
    auto& a = w["a"];
    a.tag(w.urls[0], "while signed out");
    const auto password = std::exchange(w.dav.password, "changed on the server");
    {
        WebDavClient revoked(w.dav.endpoint(), w.dav.username, password);
        ReadLaterDevice::Options options;
        options.now = [&] { return a.now(); };
        ReadLaterDevice device(a.store, revoked, options);
        const auto r = device.publish();
        check(r.failure.error == SyncError::Unauthorized && a.store.readLaterUnsent() == 1, "the edit waits in the outbox: " + describe(r));
    }
    return w.converge({"a", "b"});
}

const std::map<QString, Scenario>& scenarios() {
    static const std::map<QString, Scenario> all{
        {"offline_edits", offlineEdits}, {"interrupted_writes", interruptedWrites}, {"simultaneous_saves", simultaneousSaves},
        {"deleted_item", deletedItem}, {"stale_reconnect", staleReconnect}, {"resave_after_collection", resaveAfterCollection},
        {"repeat_compaction", repeatCompaction}, {"skewed_bootstrap", skewedBootstrap}, {"note_after_collection", noteAfterCollection},
        {"superseded_after_compaction", supersededAfterCompaction}, {"expiry_waits", expiryWaits},
        {"removed_note_after_collection", removedNoteAfterCollection}, {"removed_note_three_devices", removedNoteThreeDevices},
        {"removed_note_arrives_late", removedNoteArrivesLate}, {"compaction_interrupted", compactionInterrupted},
        {"late_snapshot_upload", lateSnapshotUpload}, {"lost_authorization", lostAuthorization}};
    return all;
}

}

class tst_readlaterscenarios : public QObject {
    Q_OBJECT
private slots:
    void endsWithTheExpectedLibrary_data() {
        QTest::addColumn<QString>("name");
        for (const auto& [name, run] : scenarios()) QTest::newRow(qPrintable(name)) << name;
        // One for every file the prototype wrote.
        QCOMPARE(QDir(RILL_FIXTURES_DIR "/readlater-sync/expected").entryList({"*.json"}).size(), scenarios().size());
    }
    void endsWithTheExpectedLibrary() {
        QFETCH(QString, name);
        const auto expected = readJson("expected/" + name + ".json");
        QVERIFY(!expected.isEmpty());
        QJsonObject view;
        World w;
        try {
            w.seed();
            view = scenarios().at(name)(w);
        } catch (const Failed& f) {
            QFAIL(qPrintable(f.why));
        }
        const auto differs = firstDifference(comparable(view), comparable(expected));
        QVERIFY2(differs.isEmpty(), qPrintable(differs));
    }

    // The prototype's device property through the real library: random edits on three devices with
    // skewed clocks, publishing, pulling and compacting in any order while requests fail, before or
    // after they take effect. With `cloned`, one library is copied half way and both go on under one
    // device id. All end with the same library; no failure is taken for a second installation and no
    // second installation goes unseen; every note a device kept is shown; and what each edit added to
    // links nobody deletes is there.
    void randomHistoriesConverge_data() {
        QTest::addColumn<int>("trials");
        QTest::addColumn<int>("failing");               // percent of requests
        QTest::addColumn<bool>("cloned");
        QTest::addColumn<bool>("copied");               // like cloned, to another path: Rill notices at the next sync
        QTest::addColumn<bool>("moved");                // libraries go to another place, the old ones are never opened again
        QTest::addColumn<bool>("wiped");                // the files at the location are deleted now and then
        QTest::newRow("reliable") << 12 << 0 << false << false << false << false;
        QTest::newRow("failing") << 24 << 15 << false << false << false << false;
        QTest::newRow("cloned") << 12 << 0 << true << false << false << false;
        QTest::newRow("cloned and failing") << 24 << 15 << true << false << false << false;
        QTest::newRow("copied and failing") << 24 << 15 << false << true << false << false;
        QTest::newRow("moved and failing") << 24 << 15 << false << false << true << false;
        QTest::newRow("moved, wiped and failing") << 24 << 15 << false << false << true << true;
    }
    void randomHistoriesConverge() {
        QFETCH(int, trials);
        QFETCH(int, failing);
        QFETCH(bool, cloned);
        QFETCH(bool, copied);
        QFETCH(bool, moved);
        QFETCH(bool, wiped);
        const int seed = qEnvironmentVariableIntValue("RILL_SYNC_SEED") ? qEnvironmentVariableIntValue("RILL_SYNC_SEED") : 5800;
        trials *= std::max(1, qEnvironmentVariableIntValue("RILL_SYNC_TRIALS"));
        int steps = 0, failures = 0, renamed = 0;
        for (int trial = 0; trial < trials; ++trial) {
            QRandomGenerator rng(quint32(seed * 1000 + trial));
            const auto one = [&](const QStringList& of) { return of.at(rng.bounded(of.size())); };
            const auto chance = [&](int percent) { return rng.bounded(100) < percent; };
            const auto label = QStringLiteral("seed %1, trial %2: ").arg(seed).arg(trial);
            World w;
            bool failures_on = failing > 0;
            bool failAfter = false;
            w.dav.before = [&](const auto&, const QString&) -> std::optional<FakeWebDav::Response> {
                failAfter = false;
                if (!failures_on || !chance(failing)) return std::nullopt;
                ++failures;
                if (chance(50)) { failAfter = true; return std::nullopt; }
                FakeWebDav::Response r; r.status = 503;
                return r;
            };
            w.dav.after = [&](const auto&, const QString&, auto& response) { if (failAfter) { response = {}; response.status = 503; } };
            QStringList names{"a", "b", "c"};
            QMap<QString, QString> homes{{"a", "a"}, {"b", "b"}, {"c", "c"}, {"twin", "twin"}};
            QMap<QString, QString> ids;
            for (const auto& n : names) { w.device(n, rng.bounded(-3, 4) * kHour); ids[n] = "dev-" + n; }
            QStringList urls;
            for (int i = 0; i < 4; ++i) urls << QStringLiteral("https://example.org/p/%1").arg(i);
            QSet<QString> kept;                          // "url tag" that no one removes
            const QString safe = "https://example.org/never-deleted";
            const auto run = [&](const QString& n, const QString& step) {
                w.active = n;
                auto& peer = w[n];
                WebDavClient client(w.dav.endpoint(), w.dav.username, w.dav.password);
                ReadLaterDevice::Options o;
                o.now = [&] { return peer.now(); };
                o.newDeviceId = [] { return "dev-" + QUuid::createUuid().toString(QUuid::Id128); };
                o.compactAfter = QList{1, 4, 8}.at(trial % 3);
                if (moved || copied) o.installation = homes[n];
                ReadLaterDevice device(peer.store, client, o, &w.memory[n]);
                ++steps;
                return step == "publish" ? device.publish() : step == "pull" ? device.pull() : step == "compact" ? device.compact() : device.sync();
            };
            const int length = rng.bounded(20, 60), cloneAt = cloned || copied ? rng.bounded(5, length - 5) : -1;
            for (int i = 0; i < length; ++i) {
                if (i == cloneAt) {
                    const auto from = one(names);
                    auto& twin = *(w.peers["twin"] = std::make_unique<Peer>(&w.wall, rng.bounded(-3, 4) * kHour));
                    QVERIFY(w[from].copyTo(twin.path()) && twin.open());
                    names << "twin";
                }
                const auto name = one(names);
                if (moved && chance(5)) {
                    auto next = std::make_unique<Peer>(&w.wall, w[name].skew);
                    QVERIFY(w[name].copyTo(next->path()) && next->open());
                    w.peers[name] = std::move(next);
                    w.memory[name] = {};
                    homes[name] = QStringLiteral("%1 %2").arg(name).arg(i);
                }
                if (wiped && chance(5)) w.dav.nodes = {{"", {true, {}, 0}}};
                auto& d = w[name];
                w.wall += rng.bounded(1, 600) * 1000;
                const QString url = one(urls);
                const QStringList quotes{"one", "two"};
                const int roll = rng.bounded(100);
                if (roll < 14) chance(50) ? d.save(url, one({"A", "B"})) : d.save(url) > 0;
                else if (roll < 22) d.read(url, chance(50));
                else if (roll < 28) d.star(url, chance(50));
                else if (roll < 36) chance(70) ? d.tag(url, one({"x", "Y", "z z"})) : d.untag(url, one({"x", "Y", "z z"}));
                else if (roll < 43) d.highlight(url, one(quotes), rng.bounded(50));
                else if (roll < 53) d.note(url, one(quotes), QStringLiteral("note %1").arg(rng.bounded(1000)));
                else if (roll < 56) d.unhighlight(url, one(quotes));
                else if (roll < 62) d.remove(url);
                else if (roll < 70) {
                    // Unique to this device and moment, so a lost or doubled op would show.
                    const QString tag = QStringLiteral("%1 %2").arg(name).arg(i);
                    if (!d.article(safe)) d.save(safe);
                    QVERIFY(d.tag(safe, tag));
                    kept << tag;
                } else {
                    // The scenarios cover the single steps; a clone needs sync(), which takes a new id.
                    const QString step = cloned || copied || moved || roll < 85 ? QString("sync") : one({"publish", "pull", "compact"});
                    if (chance(8)) w.wall += 200 * kDayMs;
                    const auto r = run(name, step);
                    QVERIFY2(!r.failure || r.failure.error == SyncError::Server, qPrintable(label + describe(r)));
                    renamed += r.newDeviceId;
                    if (!cloned && !copied && !moved) QVERIFY2(!r.newDeviceId, qPrintable(label + "a failure was taken for a second installation"));
                }
            }
            failures_on = false;
            // Two copies that never edited again may share the id; these have.
            for (const auto& n : std::as_const(names)) {
                if (!w[n].article(safe)) w[n].save(safe);
                QVERIFY(w[n].tag(safe, n + " last"));
                kept << n + " last";
            }
            for (int i = 0; i < 4; ++i)
                for (const auto& n : std::as_const(names)) {
                    const auto r = run(n, "sync");
                    QVERIFY2(!r.failure, qPrintable(label + n + ": " + describe(r)));
                    renamed += r.newDeviceId;
                    if (i == 3) QVERIFY2(r.waiting.isEmpty() && !r.newDeviceId, qPrintable(label + n + ": " + describe(r)));
                }
            QSet<QString> devices;
            for (const auto& n : std::as_const(names)) {
                devices << w[n].store.readLaterSyncState()->device;
                const auto differs = firstDifference(w["a"].view(), w[n].view());
                QVERIFY2(differs.isEmpty(), qPrintable(label + n + ": " + differs));
                const auto shown = firstDifference(w["a"].dump(), w[n].dump());
                QVERIFY2(shown.isEmpty(), qPrintable(label + n + " shows: " + shown));
            }
            QCOMPARE(devices.size(), names.size());      // no two share an id at the end
            const auto tags = w["a"].tags(safe);
            QVERIFY2(QSet<QString>(tags.begin(), tags.end()) == kept, qPrintable(label + tags.join(',') + " / " + QStringList(kept.values()).join(',')));
        }
        qInfo("%d trials, %d steps, %d failed requests, %d new device ids", trials, steps, failures, renamed);
        if (cloned || copied || moved) QVERIFY(renamed > 0);
    }
};

QTEST_GUILESS_MAIN(tst_readlaterscenarios)
#include "tst_readlaterscenarios.moc"
