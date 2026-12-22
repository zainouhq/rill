#pragma once
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QString>
#include <functional>
#include "ReadLaterMerge.h"
#include "ReadLaterTransport.h"
#include "store/Store.h"

namespace rill {

// This library as one device at the sync location: the protocol around the files of
// docs/superpowers/specs/read-later-sync.md (RILL-58), ported from the prototype's Device
// (tests/fixtures/readlater-sync/rlsync.py). It writes only below devices/<own id>/ and never edits
// a segment or a snapshot. Each step records in the library, in one transaction, what the next one
// needs, so the process may die between any two requests and the next sync goes on from there:
// - a segment that landed but was not recorded is found under its name with the same ops;
// - a head that was not written stays marked;
// - a snapshot is recorded before its upload, and adopted or forgotten afterwards.
// Local edits may be made at any time, through this Store or another connection. Blocking.
class ReadLaterDevice {
public:
    static constexpr qint64 kMaxHeadBytes = 1024 * 1024;
    static constexpr qint64 kMaxFileBytes = 32 * 1024 * 1024;        // a segment or a snapshot
    static constexpr int kHeadIntervalMs = 1100;                     // see Options::pause
    static constexpr int kMaxDevices = 200;

    struct Options {
        QString installation;                           // see schema version 9; empty skips the check
        std::function<qint64()> now;                    // milliseconds
        std::function<QString()> newDeviceId;
        int compactAfter = 8;                           // own segments since the last snapshot
        qint64 retentionMs = readlater::kRetentionMs;
        qint64 maxSnapshotBytes = kMaxFileBytes;        // lower only in tests
        // Waits on this thread, less when sync is cancelled, so that two heads of one length are at least
        // headIntervalMs apart. Without it nothing waits.
        std::function<void(int ms)> pause;
        int headIntervalMs = kHeadIntervalMs;
    };
    // Files of another device that apply nothing for now, and why.
    struct Waiting {
        QString device;
        readlater::Refusal refusal = readlater::Refusal::None;
        QString message;
        bool operator==(const Waiting&) const = default;
    };
    // What one run leaves for the next in the same process.
    struct Memory {
        // Files already refused, by path and ETag: they are not fetched again until they change.
        QHash<QString, std::pair<QString, Waiting>> refused;
        QElapsedTimer headWritten;       // since the last write of the own head, and how long that was
        qsizetype headSize = 0;
        qsizetype firstDevice = 0;       // where to go on when there are too many devices for one sync
        bool snapshotTooLarge = false;
    };
    struct Report {
        SyncFailure failure;             // what kept this run from finishing; other steps may still have run
        QList<Waiting> waiting;
        int applied = 0;                 // changes taken from other devices
        // This library goes on under a new device id: another installation uses the old one, or the
        // files under it are gone and a restored backup could not tell what they held.
        bool newDeviceId = false;
        bool compacted = false;
    };

    ReadLaterDevice(Store& store, ReadLaterTransport& transport, Options options, Memory* memory = nullptr);

    // Publish, pull, and compact when it is time.
    Report sync();
    // The steps of sync() on their own, for the scenarios. Another installation found under this
    // device id is a failure (Duplicate) here; sync() takes a new id instead.
    Report publish();
    Report pull();
    Report compact();

private:
    struct Stop { SyncFailure failure; };                // ends the step; thrown and caught in this class only
    struct OtherInstallation { QString why; };           // the device id is in use elsewhere

    Report run(const std::function<void()>& steps, bool takeNewId);
    void checkIdentity();
    void publishAll();
    bool publishSegment(QSet<QString>& names);
    void pullAll();
    void pullDevice(const QString& device);
    bool joinSnapshot(const QString& device, const QString& name, const QString& etag);
    bool applySegment(const QString& device, const QString& name, const QString& etag);
    void compactAll();
    void removeCovered(const QString& snapshot, const QByteArray& data, const QString& previous);
    void settlePendingSnapshot();
    void writeHead();
    void checkOwnHead();
    [[noreturn]] void ownHeadGone();
    void checkOwnSegments(qint64 first, const QString& next, const QSet<QString>& names);
    QSet<QString> listOwn(bool prepare);
    void reconcile(const QSet<QString>& names);
    void confirmPublished();
    bool replaceOwn(const QString& path, const QByteArray& data, const QString& what,
                    const std::function<readlater::Refusal(const QByteArray&)>& judge);

    ReadLaterSyncState state() const;
    QString path(const QString& name, const QString& device = {}) const;
    void wait(const QString& device, readlater::Refusal refusal, const QString& message);
    bool refusedBefore(const QString& device, const QString& path, const QString& etag);
    void refuse(const QString& device, const QString& path, const QString& etag, readlater::Refusal refusal, const QString& message);
    static void check(const SyncFailure& failure);
    static void saved(bool ok);

    Store& m_store;
    ReadLaterTransport& m_transport;
    Options m_options;
    Memory m_ownMemory;
    Memory& m_memory;
    Report m_report;
    bool m_folder = false;               // the own folder is known to exist
    QString m_device;                    // the id this run works under
    std::optional<QSet<QString>> m_ownNames;    // the own folder's files, once listed
    int m_timeouts = 0;
};

// What connecting would bring together, read without writing anything on either side.
struct ReadLaterPreview {
    SyncFailure failure;
    QString endpoint;                    // where the location answered
    bool folderExists = false;           // connecting creates it otherwise
    int here = 0, there = 0;             // saved links in this library and at the location
    int both = 0;                        // links on both sides, which become one item each
    int devices = 0;                     // other devices that have written there
    qint64 lastChange = 0;               // the latest of their heads, in milliseconds
    QList<ReadLaterDevice::Waiting> waiting;    // files that could not be read, so `there` may be low
};
// Reads the location's files into memory and compares them with the library's saved links.
void readLaterPreview(const Store& store, ReadLaterTransport& transport, qint64 nowMs, ReadLaterPreview& out);

}
