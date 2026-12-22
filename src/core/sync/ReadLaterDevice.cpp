#include "ReadLaterDevice.h"
#include <algorithm>
#include "Log.h"

namespace rill {

using namespace readlater;

namespace {

const QString kHead = QStringLiteral("head.json");
const QString kDevices = QStringLiteral("devices");

SyncFailure failure(SyncError error, const QString& message) { return {error, 0, 0, message}; }
SyncFailure localFailure() {
    return failure(SyncError::LocalWrite, QStringLiteral("The library could not be read or written. Check that the disk is not full."));
}
bool strong(const QString& etag) { return !etag.isEmpty() && !etag.startsWith(QLatin1String("W/")); }

// Segments among a folder's names, in the order to apply them.
QList<std::pair<qint64, qint64>> segmentsIn(const QStringList& names) {
    QList<std::pair<qint64, qint64>> out;
    for (const QString& n : names)
        if (const auto s = parseSegmentName(n); s && s->first >= 1 && s->second >= s->first && segmentName(s->first, s->second) == n) out << *s;
    std::sort(out.begin(), out.end());
    return out;
}

// Whether the files on the storage still hold everything this device published: its snapshot, then
// segments without a gap up to its last published op.
bool holdsPublished(const QSet<QString>& names, const ReadLaterSyncState& s) {
    qint64 have = 0;
    if (!s.snapshot.isEmpty()) {
        if (!names.contains(s.snapshot)) return false;
        have = parseSnapshotName(s.snapshot).value_or(0);
    }
    for (const auto& [first, last] : segmentsIn(names.values()))
        if (first <= have + 1) have = std::max(have, last);
    return have >= s.published;
}

// Failures that would meet every further request too, or that more requests would make worse.
bool endsRun(SyncError e) {
    switch (e) {
    case SyncError::Cancelled: case SyncError::Offline: case SyncError::Tls: case SyncError::Unauthorized:
    case SyncError::NoCredential: case SyncError::Throttled: case SyncError::LocalWrite: case SyncError::InvalidAddress:
    case SyncError::Redirected:
        return true;
    default:
        return false;
    }
}

// Failures that concern the files asked for and will most likely be the same next time.
bool concernsFiles(SyncError e) {
    switch (e) {
    case SyncError::Forbidden: case SyncError::MissingFolder: case SyncError::Locked: case SyncError::NotWebDav:
    case SyncError::TooLarge: case SyncError::Malformed: case SyncError::Refused:
        return true;
    default:
        return false;
    }
}

}

ReadLaterDevice::ReadLaterDevice(Store& store, ReadLaterTransport& transport, Options options, Memory* memory)
    : m_store(store), m_transport(transport), m_options(std::move(options)), m_memory(memory ? *memory : m_ownMemory) {}

void ReadLaterDevice::check(const SyncFailure& f) { if (f) throw Stop{f}; }
void ReadLaterDevice::saved(bool ok) { if (!ok) throw Stop{localFailure()}; }

ReadLaterSyncState ReadLaterDevice::state() const {
    auto s = m_store.readLaterSyncState();
    if (!s) throw Stop{localFailure()};
    return std::move(*s);
}

QString ReadLaterDevice::path(const QString& name, const QString& device) const {
    return kDevices + u'/' + (device.isEmpty() ? m_device : device) + u'/' + name;
}

void ReadLaterDevice::wait(const QString& device, Refusal refusal, const QString& message) {
    const Waiting w{device, refusal, message.left(300)};     // some of it is the other device's text
    if (!m_report.waiting.contains(w)) m_report.waiting << w;
}

bool ReadLaterDevice::refusedBefore(const QString& device, const QString& path, const QString& etag) {
    const auto it = m_memory.refused.constFind(path);
    if (it == m_memory.refused.cend() || etag.isEmpty() || it->first != etag) return false;
    wait(device, it->second.refusal, it->second.message);
    return true;
}

void ReadLaterDevice::refuse(const QString& device, const QString& path, const QString& etag, Refusal refusal, const QString& message) {
    wait(device, refusal, message);
    // Time or another file settles these two; the same bytes settle nothing else.
    if (!etag.isEmpty() && refusal != Refusal::Ahead && refusal != Refusal::Gap)
        m_memory.refused.insert(path, {etag, {device, refusal, message.left(300)}});
}

// ---- runs -----------------------------------------------------------------------------------------

ReadLaterDevice::Report ReadLaterDevice::run(const std::function<void()>& steps, bool takeNewId) {
    m_report = {};
    m_timeouts = 0;
    for (int attempt = 0;; ++attempt) {
        m_folder = false;
        m_ownNames.reset();
        try {
            m_device = state().device;
            steps();
        } catch (const Stop& stop) {
            m_report.failure = stop.failure;
        } catch (const OtherInstallation& other) {
            if (takeNewId && attempt < 2) {
                qCWarning(rillSync) << "Read Later sync: taking a new device id:" << other.why;
                try {
                    confirmPublished();          // what both installations hold and the other has sent
                } catch (const Stop& stop) {
                    m_report.failure = stop.failure;            // decided with everything known, at the next sync
                    return std::exchange(m_report, {});
                } catch (const OtherInstallation&) {}
                if (m_store.replaceReadLaterDevice(m_options.newDeviceId(), m_options.installation)) {
                    m_report.newDeviceId = true;
                    m_report.failure = {};
                    continue;
                }
                m_report.failure = localFailure();
            } else {
                m_report.failure = failure(SyncError::Duplicate, QStringLiteral("Another installation syncs as this device."));
            }
        }
        return std::exchange(m_report, {});
    }
}

ReadLaterDevice::Report ReadLaterDevice::publish() { return run([this] { publishAll(); }, false); }
ReadLaterDevice::Report ReadLaterDevice::pull() { return run([this] { pullAll(); }, false); }
ReadLaterDevice::Report ReadLaterDevice::compact() { return run([this] { compactAll(); }, false); }

ReadLaterDevice::Report ReadLaterDevice::sync() {
    return run([this] {
        checkIdentity();
        // Other devices refuse ops dated over a day ahead, and everything this device writes after
        // them. Unsent they can wait here; once published they would hold back later edits too.
        const auto clock = state().clock;
        bool unsent = false;
        const bool ahead = clock.ms > m_options.now() + kMaxClockAheadMs;
        if (ahead) {
            m_report.failure = failure(SyncError::ClockAhead, QStringLiteral("This device's clock was ahead when it made its latest changes. "
                                                                             "They are kept here until the clock reaches that date."));
        } else {
            // A full or read-only location still has other devices' changes to offer.
            try {
                publishAll();
            } catch (const Stop& stop) {
                if (endsRun(stop.failure.error)) throw;
                m_report.failure = stop.failure;
                unsent = true;
            }
        }
        pullAll();
        // Another device's unreadable folder is no reason to leave this one's files incomplete.
        if (ahead || unsent) return;
        const auto s = state();
        qint64 since = 0;
        if (m_ownNames) {
            const qint64 covered = parseSnapshotName(s.snapshot).value_or(0);
            for (const auto& [first, last] : segmentsIn(m_ownNames->values())) since += last > covered;
        }
        if (s.snapshotDue || (since >= m_options.compactAfter && !m_memory.snapshotTooLarge)) compactAll();
    }, true);
}

// A copy of the library (another machine, another path) must not write as the original does.
void ReadLaterDevice::checkIdentity() {
    if (m_options.installation.isEmpty()) return;
    const auto s = state();
    if (s.installation == m_options.installation) return;
    if (s.installation.isEmpty()) return saved(m_store.setReadLaterInstallation(m_options.installation));
    throw OtherInstallation{QStringLiteral("this library was made on another machine or at another path")};
}

// ---- the own folder -------------------------------------------------------------------------------

// The files in this device's folder. When files it published are gone (a wiped or replaced location),
// a fresh snapshot is due. With `prepare`, a missing folder is made.
QSet<QString> ReadLaterDevice::listOwn(bool prepare) {
    const auto listing = m_transport.list(kDevices + u'/' + m_device);
    check(listing.failure);
    QSet<QString> names;
    for (auto it = listing.entries.cbegin(); it != listing.entries.cend(); ++it)
        if (!it->folder) names.insert(it.key());
    if (listing.missing && state().headWritten) ownHeadGone();
    if (!listing.missing) reconcile(names);
    const auto s = state();
    if (!s.snapshotDue && (listing.missing ? s.published > 0 : !holdsPublished(names, s))) {
        qCWarning(rillSync) << "Read Later sync: files of this device are missing at the location; a snapshot replaces them";
        saved(m_store.markReadLaterFilesLost());
    }
    if (listing.missing && prepare) {
        check(m_transport.makeFolder(kDevices));
        check(m_transport.makeFolder(kDevices + u'/' + m_device));
    }
    m_folder = prepare || !listing.missing;
    m_ownNames = names;
    return names;
}

// Counts as published the unsent ops that already landed (a reply lost after the write): otherwise a
// device that read them would look like a second installation. With a copy of this library about, the
// two share the ops that waited when the copy was made; the ones the other has sent count as sent
// too, so that they do not go out again under the new id this library then takes.
void ReadLaterDevice::reconcile(const QSet<QString>& names) {
    for (;;) {
        const auto outbox = m_store.readLaterOutbox();
        saved(outbox.has_value());
        if (outbox->isEmpty()) return;
        const qint64 first = parseDot(outbox->first().value("dot").toString())->second;
        auto candidates = segmentsIn(names.values());
        std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) { return a.second > b.second; });   // the furthest first
        bool found = false;
        for (const auto& [from, to] : candidates) {
            if (from > first || to < first) continue;
            const auto got = m_transport.get(path(segmentName(from, to)), kMaxFileBytes);
            check(got.failure);
            if (got.missing) continue;
            const auto segment = decodeSegment(got.data, m_device);
            if (segment.refusal == Refusal::Newer) throw OtherInstallation{segment.error};
            if (!segment.ok() || segment.segment.first != from || segment.segment.last != to) continue;
            const auto landed = segment.segment.ops.mid(first - from);
            qsizetype shared = 0;
            while (shared < std::min(landed.size(), outbox->size()) && landed.at(shared) == outbox->at(shared)) ++shared;
            if (!shared) continue;
            saved(m_store.markReadLaterPublished(first + shared - 1));
            if (shared < landed.size())
                throw OtherInstallation{QStringLiteral("%1 goes on past the ops it shares with this library").arg(segmentName(from, to))};
            found = true;
            break;
        }
        if (found) continue;
        for (const QString& name : names) {
            // A snapshot covers only ops that were sent, so one past them is not this library's.
            if (parseSnapshotName(name).value_or(0) < first) continue;
            const auto got = m_transport.get(path(name), kMaxFileBytes);
            check(got.failure);
            if (got.missing) continue;
            const auto snapshot = decodeSnapshot(got.data, m_device);
            if (!snapshot.ok() && snapshot.refusal != Refusal::Newer) continue;
            if (const auto shared = snapshot.ok() ? sharedOps(*outbox, snapshot.snapshot.library) : 0)
                saved(m_store.markReadLaterPublished(first + shared - 1));
            throw OtherInstallation{QStringLiteral("%1 covers ops this library never sent").arg(name)};
        }
        return;
    }
}

// Re-reads the own folder before anyone is taken for a second installation.
void ReadLaterDevice::confirmPublished() {
    if (m_store.readLaterUnsent().value_or(1) == 0) return;
    const auto listing = m_transport.list(kDevices + u'/' + m_device);
    check(listing.failure);
    if (listing.missing) return;
    const auto names = listing.entries.keys();
    reconcile(QSet<QString>(names.begin(), names.end()));
}

// Writes over a file under this device's own name, after looking at what is there: only its own
// damaged attempt is replaced. Returns false when the same bytes are there already.
bool ReadLaterDevice::replaceOwn(const QString& file, const QByteArray& data, const QString& what,
                                 const std::function<Refusal(const QByteArray&)>& judge) {
    const auto got = m_transport.get(file, kMaxFileBytes);
    const bool oversized = got.failure.error == SyncError::TooLarge;         // never a file of ours
    if (!oversized) check(got.failure);
    using Condition = ReadLaterTransport::Condition;
    Condition condition{Condition::OnlyNew, {}};
    if (!got.missing) {
        if (!oversized) {
            if (got.data == data) return false;
            const Refusal refusal = judge(got.data);
            if (refusal == Refusal::Newer || refusal == Refusal::None)
                throw OtherInstallation{QStringLiteral("another %1 is there").arg(what)};
        }
        condition = strong(got.etag) ? Condition{Condition::Match, got.etag} : Condition{};
    }
    const auto put = m_transport.put(file, data, condition);
    check(put.failure);
    if (put.conflict) throw Stop{failure(SyncError::Refused, QStringLiteral("A sync file changed while it was being replaced."))};
    return true;
}

// Another installation publishes as this device when the head on the storage is ahead of this
// library. The segments under names this library has yet to use are checked separately.
void ReadLaterDevice::checkOwnHead() {
    const auto s = state();
    const auto got = m_transport.get(path(kHead), kMaxHeadBytes, s.headEtag);
    check(got.failure);
    if (got.missing && s.headWritten) ownHeadGone();
    if (got.missing || got.notModified) return;
    const auto head = decodeHead(got.data, m_device);
    if (head.refusal == Refusal::Newer) throw OtherInstallation{head.error};
    if (head.ok() && head.head.seq > s.published)
        throw OtherInstallation{QStringLiteral("the head on the storage is at %1, this library at %2").arg(head.head.seq).arg(s.published)};
}

// The own head says how far this device id has got. Without it a restored backup cannot be told from
// the library that wrote it: it would publish new edits under numbers other devices have already seen
// and lose them everywhere. So the id ends here, and a snapshot under a new one brings everything back.
void ReadLaterDevice::ownHeadGone() {
    const auto location = m_transport.list({});
    check(location.failure);
    if (location.missing) throw Stop{failure(SyncError::MissingFolder, QStringLiteral("The sync folder is not on the server."))};
    throw OtherInstallation{QStringLiteral("the files of this device are gone from the location")};
}

void ReadLaterDevice::checkOwnSegments(qint64 first, const QString& next, const QSet<QString>& names) {
    std::optional<QList<QJsonObject>> outbox;
    for (const auto& [from, to] : segmentsIn(names.values())) {
        const QString name = segmentName(from, to);
        if (to < first || name == next) continue;
        const auto got = m_transport.get(path(name), kMaxFileBytes);
        const bool oversized = got.failure.error == SyncError::TooLarge;
        if (!oversized) check(got.failure);
        if (got.missing) continue;
        const auto segment = oversized ? DecodedSegment{} : decodeSegment(got.data, m_device);
        if (segment.refusal == Refusal::Newer) throw OtherInstallation{segment.error};
        if (oversized || !segment.ok()) {
            // Its own earlier attempt, damaged, under another range than the retry writes: readers
            // would stop at it for good, so it goes.
            check(m_transport.remove(path(name)));
            continue;
        }
        if (!outbox) {
            outbox = m_store.readLaterOutbox();
            saved(outbox.has_value());
        }
        for (const auto& op : segment.segment.ops) {
            const qint64 at = parseDot(op.value("dot").toString())->second - first;
            if (at >= 0 && (at >= outbox->size() || outbox->at(at) != op))
                throw OtherInstallation{QStringLiteral("%1 holds other ops").arg(name)};
        }
    }
}

void ReadLaterDevice::writeHead() {
    if (!m_folder) {
        listOwn(true);          // also notices files that are gone
    }
    const auto s = state();
    Head head{s.published, s.context, s.clock.ms, s.clock.counter, m_options.now(), s.snapshot};
    if (s.published > 0) head.ctx[m_device] = s.published; else head.ctx.erase(m_device);      // not the unsent ones
    const QByteArray data = encodeHead(m_device, head);
    using Condition = ReadLaterTransport::Condition;
    ReadLaterTransport::Written put;
    put.conflict = true;
    // Some servers make an ETag of the time in seconds and the size. Two heads of one length within a
    // second would then share theirs, and a reader that got the first would never fetch the second.
    if (m_options.pause && m_memory.headWritten.isValid() && m_memory.headSize == data.size())
        if (const qint64 left = m_options.headIntervalMs - m_memory.headWritten.elapsed(); left > 0) m_options.pause(int(left));
    if (strong(s.headEtag)) put = m_transport.put(path(kHead), data, {Condition::Match, s.headEtag});
    else if (!s.headWritten) put = m_transport.put(path(kHead), data, {Condition::OnlyNew, {}});
    check(put.failure);
    if (put.conflict) {
        // The ETag is stale, weak or unknown (a lost reply, or a server that gives none). Write over
        // the head there only if it is not ahead of this library: then another installation is.
        const auto got = m_transport.get(path(kHead), kMaxHeadBytes);
        const bool oversized = got.failure.error == SyncError::TooLarge;
        if (!oversized) check(got.failure);
        Condition condition{Condition::OnlyNew, {}};
        if (!got.missing) {
            if (!oversized) {
                const auto theirs = decodeHead(got.data, m_device);
                if (theirs.refusal == Refusal::Newer) throw OtherInstallation{theirs.error};
                if (theirs.ok() && theirs.head.seq > s.published)
                    throw OtherInstallation{QStringLiteral("the head on the storage is at %1, this library at %2")
                                                .arg(theirs.head.seq).arg(s.published)};
            }
            condition = strong(got.etag) ? Condition{Condition::Match, got.etag} : Condition{};
        }
        put = m_transport.put(path(kHead), data, condition);
        check(put.failure);
        if (put.conflict) throw Stop{failure(SyncError::Refused, QStringLiteral("A sync file changed while it was being replaced."))};
    }
    m_memory.headWritten.start();
    m_memory.headSize = data.size();
    saved(m_store.setReadLaterHeadWritten(put.etag));
}

// ---- publishing -----------------------------------------------------------------------------------

void ReadLaterDevice::publishAll() {
    settlePendingSnapshot();
    const auto s = state();
    const auto unsent = m_store.readLaterUnsent();
    saved(unsent.has_value());
    if (!*unsent && !s.headDirty) return;
    auto names = listOwn(true);
    checkOwnHead();
    // An earlier run landed a segment, applied something or compacted without saying so. The head goes
    // first: a device that reads the next segment has then been able to see what it builds on.
    if (state().headDirty) writeHead();
    const auto last = state().seq;                       // edits made from now on go with the next sync
    bool any = false;
    while (state().published < last && publishSegment(names)) any = true;
    if (any) writeHead();
}

bool ReadLaterDevice::publishSegment(QSet<QString>& names) {
    const auto next = m_store.readLaterOutgoing();
    saved(next.has_value());
    if (next->data.isEmpty()) return false;
    checkOwnSegments(next->first, next->name, names);
    const QString file = path(next->name);
    using Condition = ReadLaterTransport::Condition;
    // A name already listed is looked at first: a server may ignore the condition and write over it.
    bool there = names.contains(next->name);
    if (!there) {
        const auto put = m_transport.put(file, next->data, {Condition::OnlyNew, {}});
        check(put.failure);
        there = put.conflict;
    }
    if (there)
        replaceOwn(file, next->data, QStringLiteral("segment"),
                   [&](const QByteArray& data) { return decodeSegment(data, m_device).refusal; });
    saved(m_store.markReadLaterPublished(next->last));
    names.insert(next->name);
    if (m_ownNames) m_ownNames->insert(next->name);
    return true;
}

// ---- pulling --------------------------------------------------------------------------------------

void ReadLaterDevice::pullAll() {
    settlePendingSnapshot();
    try {
        confirmPublished();
    } catch (const Stop& stop) {
        if (endsRun(stop.failure.error)) throw;            // otherwise the next publish settles it
    }
    const auto listing = m_transport.list(kDevices);
    check(listing.failure);
    {
        const auto s = state();
        const bool here = listing.entries.contains(m_device);
        m_folder = here;
        if (!here && s.headWritten) ownHeadGone();
        if (!here && !s.snapshotDue && s.published > 0) {
            qCWarning(rillSync) << "Read Later sync: this device's folder is missing at the location; a snapshot replaces it";
            saved(m_store.markReadLaterFilesLost());
        }
        // Without edits of its own a copy of the library would never publish and so never find out:
        // a restored backup would miss what this device sent since, without a word.
        if (here) {
            if (!m_ownNames) listOwn(false);            // and files of its own that are gone
            checkOwnHead();
        }
    }
    QStringList devices;
    for (auto it = listing.entries.cbegin(); it != listing.entries.cend(); ++it)
        if (it->folder && it.key() != m_device && validDeviceId(it.key())) devices << it.key();
    devices.sort();
    if (devices.size() > kMaxDevices) {
        wait({}, Refusal::Invalid, QStringLiteral("There are %1 devices; one sync reads %2 of them.").arg(devices.size()).arg(kMaxDevices));
        // Others each time: the ones left out may be those in use.
        const auto from = std::exchange(m_memory.firstDevice, (m_memory.firstDevice + kMaxDevices) % devices.size()) % devices.size();
        std::rotate(devices.begin(), devices.begin() + from, devices.end());
        devices.resize(kMaxDevices);
    }
    for (const QString& device : devices) {
        try {
            pullDevice(device);
        } catch (const Stop& stop) {
            // This device's files wait for the next sync, the others still apply.
            if (endsRun(stop.failure.error) || (stop.failure.error == SyncError::Timeout && ++m_timeouts > 1)) throw;
            if (concernsFiles(stop.failure.error)) wait(device, Refusal::Invalid, stop.failure.message);
            else if (!m_report.failure) m_report.failure = stop.failure;
        }
    }
    if (state().headDirty) writeHead();
}

void ReadLaterDevice::pullDevice(const QString& device) {
    const auto before = state();
    const auto got = m_transport.get(path(kHead, device), kMaxHeadBytes, before.heads.value(device));
    std::optional<Head> head;
    if (got.failure.error == SyncError::TooLarge) wait(device, Refusal::Invalid, QStringLiteral("head.json is too large"));
    else check(got.failure);
    if (got.notModified) return;                      // everything it announces was applied
    if (!got.failure && !got.missing) {
        const auto decoded = decodeHead(got.data, device);
        if (decoded.ok()) head = decoded.head;
        else wait(device, decoded.refusal, QStringLiteral("head.json: ") + decoded.error);
    }
    const auto listing = m_transport.list(kDevices + u'/' + device);
    check(listing.failure);
    if (head) {
        const auto seen = head->ctx.find(m_device);
        if (seen != head->ctx.end() && seen->second > before.published) {
            confirmPublished();
            if (const auto now = state().published; seen->second > now)
                throw OtherInstallation{QStringLiteral("%1 has seen op %2 of this device, which published %3").arg(device).arg(seen->second).arg(now)};
        }
    }
    QStringList files;
    for (auto it = listing.entries.cbegin(); it != listing.entries.cend(); ++it) if (!it->folder) files << it.key();
    const auto etagOf = [&](const QString& name) { return listing.entries.value(name).etag; };
    // Every snapshot a device announces is joined, not only after a gap: its compaction dropped what
    // its tombstones had seen, and the join drops the same here. Only without a readable head is the
    // newest file taken: an upload that landed after its writer gave up on it is announced nowhere.
    QString snapshot;
    if (head) {
        if (files.contains(head->snapshot)) snapshot = head->snapshot;
    } else {
        for (const QString& name : files) if (parseSnapshotName(name) && name > snapshot) snapshot = name;
    }
    bool complete = head && head->snapshot == snapshot;
    if (!snapshot.isEmpty() && before.joined.value(device) != snapshot) complete &= joinSnapshot(device, snapshot, etagOf(snapshot));
    for (const auto& [first, last] : segmentsIn(files)) {
        const auto context = state().context;
        const auto have = context.find(device);
        if (have != context.end() && last <= have->second) continue;
        const QString name = segmentName(first, last);
        if (applySegment(device, name, etagOf(name))) continue;
        complete = false;
        break;                                        // nothing after it: ops apply in their order
    }
    const auto after = state();
    const auto have = after.context.find(device);
    complete &= head && (have == after.context.end() ? 0 : have->second) >= head->seq;
    const QString seen = complete ? got.etag : QString();
    if (after.heads.value(device) != seen) saved(m_store.setReadLaterHeadSeen(device, seen));
}

bool ReadLaterDevice::joinSnapshot(const QString& device, const QString& name, const QString& etag) {
    const QString file = path(name, device);
    if (refusedBefore(device, file, etag)) return false;
    const auto got = m_transport.get(file, kMaxFileBytes);
    if (got.failure.error == SyncError::TooLarge) return refuse(device, file, etag, Refusal::Invalid, name + QStringLiteral(" is too large")), false;
    check(got.failure);
    if (got.missing) return false;
    auto result = m_store.joinReadLaterSnapshot(device, name, got.data);
    if (result.refusal == Refusal::Duplicate) {
        confirmPublished();
        result = m_store.joinReadLaterSnapshot(device, name, got.data);
        if (result.refusal == Refusal::Duplicate) throw OtherInstallation{result.error};
    }
    if (!result.ok && result.refusal == Refusal::None) throw Stop{localFailure()};
    if (!result.ok) return refuse(device, file, etag, result.refusal, result.error), false;
    m_report.applied += result.applied;
    return true;
}

bool ReadLaterDevice::applySegment(const QString& device, const QString& name, const QString& etag) {
    const QString file = path(name, device);
    if (refusedBefore(device, file, etag)) return false;
    // A gap needs no download to be seen.
    const auto context = state().context;
    const auto have = context.find(device);
    const qint64 next = (have == context.end() ? 0 : have->second) + 1;
    const auto range = parseSegmentName(name);
    if (range->first > next)
        return wait(device, Refusal::Gap, QStringLiteral("%1 starts at op %2; the next expected is %3.").arg(name).arg(range->first).arg(next)), false;
    const auto got = m_transport.get(file, kMaxFileBytes);
    if (got.failure.error == SyncError::TooLarge) return refuse(device, file, etag, Refusal::Invalid, name + QStringLiteral(" is too large")), false;
    check(got.failure);
    if (got.missing) return false;
    const auto decoded = decodeSegment(got.data, device);
    if (decoded.ok() && segmentName(decoded.segment.first, decoded.segment.last) != name)
        return refuse(device, file, etag, Refusal::Invalid, name + QStringLiteral(" does not match its name")), false;
    auto result = m_store.applyReadLaterSegment(device, got.data);
    if (result.refusal == Refusal::Duplicate) {
        confirmPublished();
        result = m_store.applyReadLaterSegment(device, got.data);
        if (result.refusal == Refusal::Duplicate) throw OtherInstallation{result.error};
    }
    if (!result.ok && result.refusal == Refusal::None) throw Stop{localFailure()};
    if (!result.ok) return refuse(device, file, etag, result.refusal, name + QStringLiteral(": ") + result.error), false;
    m_report.applied += result.applied;
    return true;
}

// ---- compaction -----------------------------------------------------------------------------------

// A compaction stopped between uploading its snapshot and recording it. If the snapshot is on the
// storage, other devices may already have joined it: adopt it, which drops the same parts here, and
// announce it. If it never landed, forget it. A request that fails leaves it pending.
void ReadLaterDevice::settlePendingSnapshot() {
    const QString name = state().pendingSnapshot;
    if (name.isEmpty()) return;
    const auto got = m_transport.get(path(name), kMaxFileBytes);
    const bool oversized = got.failure.error == SyncError::TooLarge;
    if (!oversized) check(got.failure);
    if (!got.missing) {
        if (!oversized) {
            const auto adopted = m_store.adoptReadLaterSnapshot(name, got.data);
            if (adopted.ok) return;
            if (adopted.refusal == Refusal::Newer) throw OtherInstallation{adopted.error};
            // The bytes are the ones this library wrote, so what refuses them is the library.
            if (snapshotNameMatches(name, got.data)) throw Stop{localFailure()};
        }
        check(m_transport.remove(path(name)));            // its own upload, cut short
    }
    saved(m_store.forgetReadLaterSnapshot());
}

void ReadLaterDevice::compactAll() {
    settlePendingSnapshot();
    const auto tooLarge = [] {
        return Stop{failure(SyncError::TooLarge, QStringLiteral("This library is too large to be written to the sync folder as a whole, so other devices may miss part of it."))};
    };
    if (m_memory.snapshotTooLarge) throw tooLarge();          // not made again before the next start
    std::optional<ReadLaterOutgoing> snapshot;
    for (int attempt = 0; attempt < 3 && !snapshot; ++attempt) {
        publishAll();                                     // a snapshot covers only published ops
        snapshot = m_store.prepareReadLaterSnapshot(m_options.maxSnapshotBytes, m_options.retentionMs);
        if (!snapshot && m_store.readLaterUnsent().value_or(0) == 0) throw Stop{localFailure()};
    }
    if (!snapshot) return;                                // edits keep coming: the next sync tries again
    if (snapshot->data.isEmpty()) {
        qCWarning(rillSync) << "Read Later sync: the library is too large for a snapshot; its segments stay";
        m_memory.snapshotTooLarge = true;                 // making it again costs as much as making it
        if (state().snapshotDue) throw tooLarge();
        return;
    }
    if (!m_folder) listOwn(true);
    const QString previous = state().snapshot;
    const QString file = path(snapshot->name);
    using Condition = ReadLaterTransport::Condition;
    const auto put = m_transport.put(file, snapshot->data, {Condition::OnlyNew, {}});
    check(put.failure);
    if (put.conflict)
        replaceOwn(file, snapshot->data, QStringLiteral("snapshot"), [&](const QByteArray& data) {
            // The name is a hash of the intended bytes, so other bytes there are a failed upload.
            const auto refusal = decode(data, QStringLiteral("snapshot"), m_device).refusal;
            return refusal == Refusal::Newer ? refusal : Refusal::Unreadable;
        });
    const auto adopted = m_store.adoptReadLaterSnapshot(snapshot->name, snapshot->data);
    if (!adopted.ok) throw Stop{localFailure()};
    if (m_ownNames) m_ownNames->insert(snapshot->name);
    writeHead();
    m_report.compacted = true;
    removeCovered(snapshot->name, snapshot->data, previous);
}

// Removes own segments every active device has applied, and older snapshots. A device silent past the
// retention no longer holds them back: it joins the snapshot when it returns.
void ReadLaterDevice::removeCovered(const QString& snapshot, const QByteArray& data, const QString& previous) {
    // The only step that destroys anything, so the server must hand back what replaces it first.
    const auto stored = m_transport.get(path(snapshot), kMaxFileBytes);
    if (stored.failure.error != SyncError::TooLarge) check(stored.failure);
    if (stored.failure || stored.missing || stored.data != data) {
        saved(m_store.markReadLaterFilesLost());          // written again at the next sync
        throw Stop{failure(SyncError::Malformed, QStringLiteral("The server did not keep a sync file as it was written."))};
    }
    qint64 lowest = parseSnapshotName(snapshot).value_or(0);
    const auto listing = m_transport.list(kDevices);
    check(listing.failure);
    for (auto it = listing.entries.cbegin(); it != listing.entries.cend(); ++it) {
        if (!it->folder || it.key() == m_device || !validDeviceId(it.key())) continue;
        const auto got = m_transport.get(path(kHead, it.key()), kMaxHeadBytes);
        if (!concernsFiles(got.failure.error)) check(got.failure);
        if (got.missing) continue;
        const auto head = got.failure ? DecodedHead{} : decodeHead(got.data, it.key());
        if (got.failure || !head.ok()) { lowest = 0; continue; }          // no telling what it has applied
        if (m_options.now() - head.head.updatedMs > m_options.retentionMs) continue;
        const auto seen = head.head.ctx.find(m_device);
        lowest = std::min(lowest, seen == head.head.ctx.end() ? 0 : seen->second);
    }
    for (const QString& name : listOwn(false)) {
        if (const auto segment = parseSegmentName(name)) {
            if (segment->second > lowest) continue;
        } else if (parseSnapshotName(name)) {
            if (name == snapshot) continue;
            if (name != previous) {
                // Not one this library announced: an upload it gave up on, or a newer Rill's.
                const auto got = m_transport.get(path(name), kMaxFileBytes);
                if (got.failure.error != SyncError::TooLarge) check(got.failure);
                if (!got.failure && decode(got.data, QStringLiteral("snapshot"), m_device).refusal == Refusal::Newer)
                    throw OtherInstallation{QStringLiteral("a newer Rill wrote %1").arg(name)};
            }
        } else {
            continue;
        }
        check(m_transport.remove(path(name)));
        if (m_ownNames) m_ownNames->remove(name);
    }
}

// ---- preview --------------------------------------------------------------------------------------

void readLaterPreview(const Store& store, ReadLaterTransport& transport, qint64 nowMs, ReadLaterPreview& out) {
    const auto links = store.readLaterLinks();
    if (!links) { out.failure = localFailure(); return; }
    out.here = int(links->size());
    if (!out.folderExists) return;
    const auto self = store.readLaterSyncState();
    const auto listing = transport.list(kDevices);
    if (listing.failure) { out.failure = listing.failure; return; }
    Library library;
    QStringList devices;
    for (auto it = listing.entries.cbegin(); it != listing.entries.cend(); ++it)
        if (it->folder && validDeviceId(it.key())) devices << it.key();
    devices.sort();
    if (devices.size() > ReadLaterDevice::kMaxDevices) {
        out.waiting << ReadLaterDevice::Waiting{{}, Refusal::Invalid, QStringLiteral("There are %1 devices; only %2 were counted.").arg(devices.size()).arg(ReadLaterDevice::kMaxDevices)};
        devices.resize(ReadLaterDevice::kMaxDevices);
    }
    for (const QString& device : devices) {
        const QString folder = kDevices + u'/' + device;
        const auto wait = [&](Refusal refusal, const QString& message) { out.waiting << ReadLaterDevice::Waiting{device, refusal, message.left(300)}; };
        const auto files = transport.list(folder);
        if (files.failure) { out.failure = files.failure; return; }
        if (!self || self->device != device) ++out.devices;
        QString snapshot;
        const auto got = transport.get(folder + u'/' + kHead, ReadLaterDevice::kMaxHeadBytes);
        if (got.failure && got.failure.error != SyncError::TooLarge) { out.failure = got.failure; return; }
        const auto head = decodeHead(got.data, device);
        if (!got.failure && !got.missing && head.ok()) {
            if (files.entries.contains(head.head.snapshot)) snapshot = head.head.snapshot;
            if (!self || self->device != device) out.lastChange = std::max(out.lastChange, head.head.updatedMs);
        } else {
            if (!got.missing) wait(head.refusal, QStringLiteral("head.json: ") + head.error);
            for (auto it = files.entries.cbegin(); it != files.entries.cend(); ++it)
                if (parseSnapshotName(it.key()) && it.key() > snapshot) snapshot = it.key();
        }
        const auto fetch = [&](const QString& name) -> std::optional<QByteArray> {
            auto file = transport.get(folder + u'/' + name, ReadLaterDevice::kMaxFileBytes);
            if (file.failure.error == SyncError::TooLarge) { wait(Refusal::Invalid, name + QStringLiteral(" is too large")); return std::nullopt; }
            if (file.failure) { out.failure = file.failure; return std::nullopt; }
            if (file.missing) return std::nullopt;
            return std::move(file.data);
        };
        if (!snapshot.isEmpty()) {
            const auto data = fetch(snapshot);
            if (out.failure) return;
            if (data) {
                const auto decoded = decodeSnapshot(*data, device, nowMs);
                if (decoded.ok()) library = join(library, decoded.snapshot.library);
                else wait(decoded.refusal, snapshot + QStringLiteral(": ") + decoded.error);
            }
        }
        for (const auto& [first, last] : segmentsIn(files.entries.keys())) {
            const qint64 have = library.ctx.count(device) ? library.ctx.at(device) : 0;
            if (last <= have) continue;
            const QString name = segmentName(first, last);
            if (first > have + 1) { wait(Refusal::Gap, name + QStringLiteral(" has nothing before it")); break; }
            const auto data = fetch(name);
            if (out.failure) return;
            if (!data) break;
            const auto decoded = decodeSegment(*data, device, nowMs);
            if (!decoded.ok()) { wait(decoded.refusal, name + QStringLiteral(": ") + decoded.error); break; }
            for (const auto& op : decoded.segment.ops)
                if (parseDot(op.value("dot").toString())->second > have) applyOp(library, op);
        }
    }
    for (const auto& item : view(library).items) {
        ++out.there;
        out.both += links->contains(item.url);
    }
}

}
