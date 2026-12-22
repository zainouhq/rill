#pragma once
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <atomic>
#include <functional>
#include <memory>
#include "ReadLaterDevice.h"
#include "WebDavClient.h"
#include "sources/Keyring.h"
#include "store/Store.h"

class QThread;

namespace rill {

// Keeps this library's Read Later in step with a WebDAV location the person controls (RILL-58).
// Nothing runs and no address is contacted until connectTo(); without a connection start() does
// nothing. Lives on the thread of `store` and does its work, one job at a time, on a worker thread
// with its own connection to the library, so it needs a library in a file.
//
// The password is only ever in the system keyring and in the memory of a running request. Its slot
// there is bound to the address, the user name, this machine and the library's path: a copy of the
// library finds none and stays silent until someone signs in to it.
class ReadLaterSync final : public QObject {
    Q_OBJECT
public:
    enum class State {
        Off,             // not connected: no requests at all
        Idle,            // connected; the next sync is timed
        Syncing,
        Waiting,         // the last sync failed; the next attempt is timed
        SignInNeeded,    // the server refused the password, or the keyring has none: waits for signIn()
    };
    Q_ENUM(State)
    struct Status {
        State state = State::Off;
        QString endpoint, username;
        qint64 connectedAt = 0, lastSuccess = 0;        // seconds; 0 for never
        qint64 nextAttempt = 0;                         // milliseconds; 0 when none is timed
        SyncFailure failure;                            // of the last sync; none after a good one
        QList<ReadLaterDevice::Waiting> waiting;        // other devices' files that could not be used
        int unsent = 0;                                 // changes made here that wait to be sent
        bool newDeviceId = false;                       // this session found its id in use elsewhere
    };
    struct Timing {
        int startMs = 5'000;                            // from start() to the first sync
        int pollMs = 5 * 60'000;
        int changeMs = 10'000;                          // from a change here to sending it
        int retryMs = 30'000, retryMaxMs = 60 * 60'000; // doubles with every failure in a row
        int headMs = ReadLaterDevice::kHeadIntervalMs;  // between two heads of one length
    };
    using Done = std::function<void(const SyncFailure&)>;

    static std::shared_ptr<Keyring> platformKeyring();
    static QString installationOf(const QString& databasePath);

    explicit ReadLaterSync(Store& store, std::shared_ptr<Keyring> keys = platformKeyring(), QObject* parent = nullptr);
    // Ends a running job and waits for it: no request outlives this object. A call to the keyring
    // cannot be ended, only waited for (at most half a minute). A password still to be removed after
    // disconnectLocation() is removed here.
    ~ReadLaterSync() override;

    // Goes on with a connection made earlier. Call once the library is open.
    void start();
    Status status() const;

    // What connecting would bring together. Writes nothing, here or there, and stores nothing.
    void preview(const QString& endpoint, const QString& username, const QByteArray& password,
                 std::function<void(const ReadLaterPreview&)> done);
    // Checks the address and the password, creates the last folder of the address if it is missing,
    // stores the connection and starts the first sync. Use the endpoint a preview returned: the server
    // may have named another one. Only while not connected.
    void connectTo(const QString& endpoint, const QString& username, const QByteArray& password, Done done);
    // A new password for the same location and user, checked before it is stored.
    void signIn(const QByteArray& password, Done done);
    // Ends a running or queued preview, connectTo or signIn: its callback answers Cancelled, and a
    // connection just made is undone.
    void cancelRequest();
    // Now, whatever the timing says; also tries a refused password again.
    void syncNow();
    // Ends a running request, forgets the location and removes the password. When it returns, nothing
    // is sent any more. The library, its unsent changes and the files at the location stay; connecting
    // again goes on where this stopped. A connection being made is ended too. `done` tells whether the
    // password is gone. If the library cannot be written the connection stays, without a next sync, and
    // this can be called again.
    void disconnectLocation(Done done = {});

    void setTiming(const Timing& timing) { m_timing = timing; }
    // For tests. The clock is called on the worker thread too.
    void setClock(std::function<qint64()> clock) { m_clock = std::move(clock); }
    void setInstallation(const QString& installation) { m_installation = installation; }
    void setLimits(const WebDavClient::Limits& limits) { m_limits = limits; }

signals:
    void statusChanged();

private:
    using CancelFlag = WebDavClient::CancelFlag;
    struct Job {
        std::function<void(const CancelFlag&)> work;    // on the worker
        std::function<void(bool cancelled)> done;       // back here, always, unless this object is gone
        enum Kind { Request, Sync, Cleanup } kind;      // Request: a preview, connectTo or signIn
        CancelFlag cancel = std::make_shared<std::atomic_bool>(false);
    };
    void enqueue(Job::Kind kind, std::function<void(const CancelFlag&)> work, std::function<void(bool cancelled)> done);
    void runNext();
    void cancelJobs();
    std::shared_ptr<Store> openLibrary() const;
    void sync();
    void finishSync(const ReadLaterDevice::Report& report);
    void changedHere();
    void schedule(qint64 delayMs);
    void setState(State state);
    QString slot(const ReadLaterLocation& location) const;
    SyncFailure usable();

    Store& m_store;
    std::shared_ptr<Keyring> m_keys;
    Timing m_timing;
    WebDavClient::Limits m_limits;
    std::function<qint64()> m_clock;
    QString m_installation, m_path;
    std::shared_ptr<ReadLaterDevice::Memory> m_memory;
    std::optional<ReadLaterLocation> m_location;
    State m_state = State::Off;
    SyncFailure m_failure;
    QList<ReadLaterDevice::Waiting> m_waiting;
    bool m_newDeviceId = false, m_syncQueued = false, m_again = false;
    int m_connecting = 0;                               // calls of connectTo() without an answer yet
    QList<Done> m_undone;                               // told once the cancelled ones have been undone
    int m_failures = 0;                                 // in a row
    QTimer m_timer, m_changed;
    qint64 m_nextAttempt = 0;
    QList<Job> m_jobs;                                  // the first one runs while m_thread is set
    QThread* m_thread = nullptr;
};

}
