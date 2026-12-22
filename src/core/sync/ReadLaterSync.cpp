#include "ReadLaterSync.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QFileInfo>
#include <QSysInfo>
#include <QThread>
#include <QUuid>
#include <algorithm>
#include "Log.h"

namespace rill {

namespace {

SyncFailure failure(SyncError error, const char* message) { return {error, 0, 0, QString::fromUtf8(message)}; }
SyncFailure stopped() { return failure(SyncError::Cancelled, "Sync was stopped."); }
SyncFailure localFailure() {
    return failure(SyncError::LocalWrite, "The library could not be read or written. Check that the disk is not full.");
}
QString digest(const QStringList& parts) {
    return QString::fromLatin1(QCryptographicHash::hash(parts.join(u'\n').toUtf8(), QCryptographicHash::Sha256).toHex());
}
QString randomId() { return QUuid::createUuid().toString(QUuid::Id128); }

}

std::shared_ptr<Keyring> ReadLaterSync::platformKeyring() {
    return Keyring::platform(QStringLiteral("org.rill.Rill.ReadLaterSync"), QStringLiteral("Rill Read Later sync"));
}

QString ReadLaterSync::installationOf(const QString& databasePath) {
    // Hashed: the machine's id is not to be written down as it is.
    const QFileInfo file(databasePath);
    const QString path = file.canonicalFilePath().isEmpty() ? file.absoluteFilePath() : file.canonicalFilePath();
    return digest({QStringLiteral("rill read later sync"), QString::fromLatin1(QSysInfo::machineUniqueId()), path});
}

ReadLaterSync::ReadLaterSync(Store& store, std::shared_ptr<Keyring> keys, QObject* parent)
    : QObject(parent), m_store(store), m_keys(std::move(keys)), m_clock([] { return QDateTime::currentMSecsSinceEpoch(); }),
      m_memory(std::make_shared<ReadLaterDevice::Memory>()) {
    m_timer.setSingleShot(true);
    m_changed.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &ReadLaterSync::sync);
    connect(&m_changed, &QTimer::timeout, this, [this] {
        if (m_state == State::Idle && m_store.readLaterUnsent().value_or(0) > 0) sync();
    });
    // What sync itself applied comes back through these too, and leaves nothing unsent.
    connect(&m_store, &Store::articlesChanged, this, &ReadLaterSync::changedHere);
    connect(&m_store, &Store::tagsChanged, this, &ReadLaterSync::changedHere);
    connect(&m_store, &Store::highlightsChanged, this, &ReadLaterSync::changedHere);
}

ReadLaterSync::~ReadLaterSync() {
    for (const auto& job : std::as_const(m_jobs)) *job.cancel = true;
    if (m_thread) m_thread->wait();
    for (const auto& job : std::as_const(m_jobs).sliced(m_thread ? 1 : 0))
        if (job.kind == Job::Cleanup) job.work(job.cancel);
}

// ---- jobs -----------------------------------------------------------------------------------------

void ReadLaterSync::enqueue(Job::Kind kind, std::function<void(const CancelFlag&)> work, std::function<void(bool cancelled)> done) {
    m_jobs << Job{std::move(work), std::move(done), kind};
    runNext();
}

void ReadLaterSync::runNext() {
    if (m_thread || m_jobs.isEmpty()) return;
    const Job job = m_jobs.first();
    m_thread = QThread::create([work = job.work, cancel = job.cancel] { work(cancel); });
    m_thread->setParent(this);
    connect(m_thread, &QThread::finished, this, [this] {
        m_thread->deleteLater();
        m_thread = nullptr;
        const QPointer<ReadLaterSync> self(this);
        const Job over = m_jobs.takeFirst();
        over.done(*over.cancel);                // which may delete this object
        if (self) runNext();
    });
    m_thread->start();
}

// Stops the running job and all queued ones. Once this has returned no request starts: the client
// looks at the flag before each one, and one under way is over within its poll interval. The wait is
// bounded only because a keyring may be waiting for its owner, which comes before any request.
void ReadLaterSync::cancelJobs() {
    bool running = m_thread;
    for (const auto& job : std::as_const(m_jobs)) {
        if (job.kind != Job::Cleanup) *job.cancel = true;
        else if (&job == &m_jobs.constFirst()) running = false;      // nothing to wait for
    }
    if (running) m_thread->wait(2000);
}

void ReadLaterSync::cancelRequest() {
    for (const auto& job : std::as_const(m_jobs)) if (job.kind == Job::Request) *job.cancel = true;
}

// A connection for the worker, whose changes reach everything that listens to the library here.
std::shared_ptr<Store> ReadLaterSync::openLibrary() const {
    auto library = std::make_shared<Store>();
    if (!library->open(m_path)) return nullptr;
    library->setReadLaterClock(m_clock);
    connect(library.get(), &Store::articlesChanged, &m_store, &Store::articlesChanged);
    connect(library.get(), &Store::tagsChanged, &m_store, &Store::tagsChanged);
    connect(library.get(), &Store::highlightsChanged, &m_store, &Store::highlightsChanged);
    return library;
}

SyncFailure ReadLaterSync::usable() {
    if (m_path.isEmpty()) {
        const QString path = m_store.databasePath();
        if (path.isEmpty() || path == QLatin1String(":memory:"))
            return failure(SyncError::LocalWrite, "This library is not in a file, so it cannot sync.");
        if (m_installation.isEmpty()) m_installation = installationOf(path);
        m_path = path;
    }
    return {};
}

QString ReadLaterSync::slot(const ReadLaterLocation& location) const {
    return digest({location.endpoint, location.username, location.secretRef, m_installation});
}

// ---- state ----------------------------------------------------------------------------------------

void ReadLaterSync::setState(State state) {
    m_state = state;
    if (state != State::Idle && state != State::Waiting) { m_timer.stop(); m_nextAttempt = 0; }
    if (state != State::Idle) m_changed.stop();
    emit statusChanged();
}

void ReadLaterSync::schedule(qint64 delayMs) {
    m_timer.start(std::chrono::milliseconds(delayMs));
    m_nextAttempt = QDateTime::currentMSecsSinceEpoch() + delayMs;
}

ReadLaterSync::Status ReadLaterSync::status() const {
    Status out;
    out.state = m_state;
    if (!m_location) {
        out.failure = m_failure;
        return out;
    }
    out.endpoint = m_location->endpoint;
    out.username = m_location->username;
    out.connectedAt = m_location->connectedAt;
    out.lastSuccess = m_location->lastSuccess;
    out.nextAttempt = m_nextAttempt;
    out.failure = m_failure;
    out.waiting = m_waiting;
    out.unsent = int(m_store.readLaterUnsent().value_or(0));
    out.newDeviceId = m_newDeviceId;
    return out;
}

void ReadLaterSync::changedHere() {
    if (m_state == State::Idle && !m_changed.isActive()) m_changed.start(m_timing.changeMs);
}

void ReadLaterSync::start() {
    if (m_location || usable()) return;
    m_location = m_store.readLaterLocation();
    if (!m_location) return;
    schedule(m_timing.startMs);
    setState(State::Idle);
}

// ---- what the person asks for ---------------------------------------------------------------------

void ReadLaterSync::preview(const QString& endpoint, const QString& username, const QByteArray& password,
                            std::function<void(const ReadLaterPreview&)> done) {
    auto out = std::make_shared<ReadLaterPreview>();
    if ((out->failure = usable())) return done(*out);
    enqueue(Job::Request, [=, this](const CancelFlag& cancel) {
        WebDavClient client(endpoint, username, password, cancel);
        client.setLimits(m_limits);
        const auto probe = client.probe();
        out->endpoint = probe.endpoint;
        if ((out->failure = probe.failure)) return;
        out->folderExists = !probe.missing;
        const auto library = openLibrary();
        if (!library) { out->failure = localFailure(); return; }
        readLaterPreview(*library, client, m_clock(), *out);
    }, [=](bool cancelled) {
        if (cancelled && !out->failure) out->failure = stopped();
        done(*out);
    });
}

void ReadLaterSync::connectTo(const QString& endpoint, const QString& username, const QByteArray& password, Done done) {
    if (const auto f = usable()) return done(f);
    if (m_location) return done(failure(SyncError::Refused, "Turn sync off before connecting to another location."));
    auto result = std::make_shared<SyncFailure>();
    auto location = std::make_shared<ReadLaterLocation>();
    location->username = username;
    location->secretRef = randomId();
    ++m_connecting;
    enqueue(Job::Request, [=, this](const CancelFlag& cancel) {
        WebDavClient client(endpoint, username, password, cancel);
        client.setLimits(m_limits);
        const auto probe = client.probe();
        if ((*result = probe.failure)) return;
        if (probe.missing && (*result = client.makeFolder({}))) return;
        location->endpoint = probe.endpoint;
        location->connectedAt = m_clock() / 1000;
        const auto library = openLibrary();
        if (*cancel) { *result = stopped(); return; }
        // Two connections at once, or another process: the first one stays, with its password.
        if (library && library->readLaterLocation()) { *result = failure(SyncError::Refused, "This library is connected already."); return; }
        // The library first: stopped in between, this is a connection that asks to sign in, not a
        // password left behind that nothing points to.
        if (!library || !library->connectReadLater(*location, randomId(), m_installation)) { *result = localFailure(); return; }
        if (m_keys->write(slot(*location), password)) {
            // Turned off meanwhile: undone here, because the app may be gone before the answer arrives.
            if (!*cancel || !library->disconnectReadLater()) return;
            m_keys->remove(slot(*location));
            *result = stopped();
            return;
        }
        library->disconnectReadLater();
        *result = failure(SyncError::NoCredential, "The system keyring did not store the password, so sync stays off.");
    }, [=, this](bool cancelled) {
        --m_connecting;
        if (!*result && cancelled) {
            // It was made in the moment before: undone the same way as any other.
            m_location = *location;
            return disconnectLocation([=](const SyncFailure& f) { done(f ? f : stopped()); });
        }
        if (!*result) {
            m_location = *location;
            m_memory = std::make_shared<ReadLaterDevice::Memory>();
            m_failure = {};
            m_waiting.clear();
            m_failures = 0;
            m_newDeviceId = false;
            setState(State::Idle);
            sync();
        }
        const auto undone = m_connecting ? QList<Done>{} : std::exchange(m_undone, {});
        done(*result);
        for (const auto& tell : undone) tell({});
    });
}

void ReadLaterSync::signIn(const QByteArray& password, Done done) {
    if (!m_location) return done(failure(SyncError::Refused, "Sync is off."));
    auto result = std::make_shared<SyncFailure>();
    enqueue(Job::Request, [=, this, location = *m_location](const CancelFlag& cancel) {
        WebDavClient client(location.endpoint, location.username, password, cancel);
        client.setLimits(m_limits);
        if ((*result = client.probe().failure)) return;
        if (*cancel) { *result = stopped(); return; }
        // Not every keyring replaces an entry in place.
        m_keys->remove(slot(location));
        if (!m_keys->write(slot(location), password))
            *result = failure(SyncError::NoCredential, "The system keyring did not store the password.");
    }, [=, this, ref = m_location->secretRef](bool cancelled) {
        if (cancelled && !*result) *result = stopped();
        if (!*result && m_location && m_location->secretRef == ref) {
            m_failure = {};
            m_failures = 0;
            if (!m_syncQueued) setState(State::Idle);
            sync();
        }
        done(*result);
    });
}

void ReadLaterSync::disconnectLocation(Done done) {
    if (!done) done = [](const SyncFailure&) {};
    cancelJobs();
    if (!m_location) {
        if (!m_connecting) return done({});
        m_undone << done;                       // connectTo() is on its way back, and undoes itself
        return;
    }
    if (!m_store.disconnectReadLater()) {
        m_failure = localFailure();
        m_timer.stop();
        m_nextAttempt = 0;
        setState(State::Waiting);
        const auto undone = std::exchange(m_undone, {});
        done(m_failure);
        for (const auto& tell : undone) tell(localFailure());
        return;
    }
    const auto location = *std::exchange(m_location, std::nullopt);
    m_failure = {};
    m_waiting.clear();
    setState(State::Off);
    auto removed = std::make_shared<bool>(false);
    enqueue(Job::Cleanup, [=, this](const CancelFlag&) { *removed = m_keys->remove(slot(location)); }, [=, this](bool) {
        const auto f = *removed ? SyncFailure{} : failure(SyncError::NoCredential, "Sync is off, but the system keyring did not remove the password.");
        const auto undone = std::exchange(m_undone, {});
        done(f);
        for (const auto& tell : undone) tell(f);
    });
}

void ReadLaterSync::syncNow() {
    if (m_location) sync();
}

// ---- syncing --------------------------------------------------------------------------------------

void ReadLaterSync::sync() {
    if (!m_location) return;
    if (m_syncQueued) { m_again = true; return; }
    if (m_store.publishingImport()) {
        // It holds the library's writer: every step here would wait for it and fail.
        connect(&m_store, &Store::importReleased, this, &ReadLaterSync::sync, Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
        return;
    }
    m_syncQueued = true;
    setState(State::Syncing);
    auto report = std::make_shared<ReadLaterDevice::Report>();
    auto gone = std::make_shared<bool>(false);
    enqueue(Job::Sync, [=, this, location = *m_location, memory = m_memory, headMs = m_timing.headMs](const CancelFlag& cancel) {
        const auto library = openLibrary();
        if (!library) { report->failure = localFailure(); return; }
        // Another process may have turned sync off.
        const auto stored = library->readLaterLocation();
        if ((*gone = !stored || stored->secretRef != location.secretRef)) return;
        const auto password = m_keys->read(slot(location));
        if (password.isEmpty()) {
            report->failure = failure(SyncError::NoCredential, "The system keyring has no password for the sync location, or is locked.");
            return;
        }
        WebDavClient client(location.endpoint, location.username, password, cancel);
        client.setLimits(m_limits);
        ReadLaterDevice::Options options;
        options.installation = m_installation;
        options.now = m_clock;
        options.newDeviceId = randomId;
        options.headIntervalMs = headMs;
        options.pause = [cancel](int ms) {
            for (; ms > 0 && !*cancel; ms -= WebDavClient::kCancelPollMs) QThread::msleep(WebDavClient::kCancelPollMs);
        };
        *report = ReadLaterDevice(*library, client, std::move(options), memory.get()).sync();
        if (!report->failure) library->setReadLaterSynced(m_clock() / 1000);
    }, [=, this, ref = m_location->secretRef](bool cancelled) {
        m_syncQueued = false;
        if (cancelled) { m_again = false; return; }         // by disconnectLocation(), which said what is next
        if (!m_location || m_location->secretRef != ref) return;        // turned off meanwhile
        if (*gone) {
            m_location.reset();
            return setState(State::Off);
        }
        finishSync(*report);
    });
}

void ReadLaterSync::finishSync(const ReadLaterDevice::Report& report) {
    m_failure = report.failure;
    m_waiting = report.waiting;
    m_newDeviceId |= report.newDeviceId;
    if (!m_failure) {
        m_failures = 0;
        m_location->lastSuccess = m_clock() / 1000;
        schedule(m_timing.pollMs);
        setState(State::Idle);
        // An edit made while it ran waits no longer than any other.
        if (m_store.readLaterUnsent().value_or(0) > 0) changedHere();
    } else {
        qCInfo(rillSync) << "Read Later sync failed:" << int(m_failure.error) << m_failure.status << m_failure.message;
        ++m_failures;
        const qint64 backoff = std::min<qint64>(m_timing.retryMaxMs, qint64(m_timing.retryMs) << std::min(m_failures - 1, 20));
        const qint64 delay = std::max(backoff, qint64(m_failure.retryAfter) * 1000);
        if (m_failure.error == SyncError::Unauthorized) {
            // Asking again with a password the server has refused only gets the account locked.
            setState(State::SignInNeeded);
        } else if (m_failure.error == SyncError::NoCredential) {
            // Nothing was sent. A locked keyring is unlocked sooner or later, so look again.
            setState(State::SignInNeeded);
            schedule(std::max<qint64>(delay, m_timing.pollMs));
            emit statusChanged();
        } else {
            schedule(delay);
            setState(State::Waiting);
        }
    }
    if (std::exchange(m_again, false)) sync();
}

}
