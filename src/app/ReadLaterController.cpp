#include "ReadLaterController.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QLocale>
#include <QPointer>
#include <QSaveFile>
#include <QUrl>
#include <QtConcurrentRun>
#include <algorithm>
#include "AppController.h"

using namespace rill;
using State = ReadLaterSync::State;

namespace {

const QString kSeenNotes = QStringLiteral("seenNotes");
const QString kImporting = QStringLiteral("Wait for the import to finish, then try again.");

QString counted(qint64 n, const char* one, const char* many) {
    return QStringLiteral("%1 %2").arg(QLocale().toString(n), QString::fromLatin1(n == 1 ? one : many));
}

// What the person can do. The failure's own message says what happened.
QString advice(SyncError error, bool settingUp) {
    const auto text = [](const char* s) { return QString::fromUtf8(s); };
    switch (error) {
    case SyncError::None: case SyncError::Cancelled: return {};
    case SyncError::Offline:
        return settingUp ? text("Check the address and your connection, then try again.")
                         : text("Check your connection. Rill tries again by itself, and your changes wait here.");
    case SyncError::Timeout:
        return settingUp ? text("Try again in a moment.") : text("Rill tries again by itself, and your changes wait here.");
    case SyncError::Tls: return text("Check the address, the server's certificate and this computer's date and time.");
    case SyncError::Unauthorized:
        return settingUp ? text("Check both. Many servers want a separate app password here instead of your normal one.")
                         : text("Sign in again. Until then nothing is sent, and your changes wait here.");
    case SyncError::NoCredential:
        return settingUp ? text("Check that the system keyring is available and unlocked, then try again.")
                         : text("Unlock the system keyring and choose Sync now. If the password is gone, sign in again.");
    case SyncError::Forbidden: return text("Check on the server that this user may write to the folder.");
    case SyncError::MissingFolder:
        return settingUp ? text("Rill creates only the last folder of the address. Check the folders before it.")
                         : text("If it was moved or deleted, put it back, or disconnect and connect again. Everything saved here is kept.");
    case SyncError::Locked: return text("Another program is using it. Rill tries again by itself.");
    case SyncError::Throttled: return text("Rill waits and tries again by itself.");
    case SyncError::Server: return settingUp ? text("Try again later.") : text("Rill tries again by itself. If it goes on, look at the server.");
    case SyncError::StorageFull: return text("Free some space there. Your changes wait here.");
    case SyncError::Redirected: return text("Look up the current WebDAV address on the server. To change it here, disconnect and connect again.");
    case SyncError::NotWebDav: return text("Use the WebDAV address of the folder, which the server shows in its settings or help. It differs from the address you open in a browser.");
    case SyncError::TooLarge: case SyncError::Malformed: case SyncError::Refused:
        return settingUp ? text("Check that the address is the WebDAV address of a folder.")
                         : text("Rill tries again by itself. If it goes on, look at the folder on the server.");
    case SyncError::InvalidAddress: return {};
    case SyncError::LocalWrite: return settingUp ? QString() : text("Rill tries again by itself.");
    case SyncError::ClockAhead: return text("Check this computer's date and time.");
    case SyncError::Duplicate: return text("A copy of this library is in use elsewhere. Close Rill there, then choose Sync now.");
    }
    return {};
}

QString address(const QString& text) { return text.trimmed(); }

// Which field the person corrects.
QString fieldFor(const SyncFailure& failure) {
    return failure.error == SyncError::Unauthorized || failure.error == SyncError::NoCredential ? QStringLiteral("password")
                                                                                               : QStringLiteral("address");
}

// The transport would refuse these too, with one message for both and after a job has started.
std::pair<QString, QString> missingCredential(const QString& username, const QString& password) {
    const auto control = [](QChar c) { return c.unicode() < 32 || c.unicode() == 127; };
    if (username.isEmpty() || username.contains(u':') || std::any_of(username.begin(), username.end(), control))
        return {QStringLiteral("Enter the user name, without a colon."), QStringLiteral("username")};
    if (password.isEmpty() || std::any_of(password.begin(), password.end(), control))
        return {QStringLiteral("Enter the password."), QStringLiteral("password")};
    return {};
}

QStringList waitingLines(const QList<ReadLaterDevice::Waiting>& waiting) {
    using readlater::Refusal;
    // One device can have several files that wait. What to do about it counts most, a gap least: it is
    // often only what the other files leave.
    enum Kind { Newer, Ahead, Damaged, Gap };
    QHash<QString, Kind> devices;
    QStringList out;
    for (const auto& w : waiting) {
        if (w.device.isEmpty()) { out << w.message; continue; }         // about the location as a whole
        const Kind kind = w.refusal == Refusal::Newer ? Newer : w.refusal == Refusal::Ahead ? Ahead : w.refusal == Refusal::Gap ? Gap : Damaged;
        devices[w.device] = std::min(kind, devices.value(w.device, Gap));
    }
    const auto count = [&](Kind kind) { return int(std::count(devices.cbegin(), devices.cend(), kind)); };
    const auto add = [&](int n, const char* one, const char* many) {
        if (n == 1) out << QString::fromUtf8(one);
        else if (n > 1) out << QString::fromUtf8(many).arg(n);
    };
    add(count(Newer), "Another device writes files that need a newer Rill. Update Rill on this computer to get its changes.",
        "%1 other devices write files that need a newer Rill. Update Rill on this computer to get their changes.");
    add(count(Ahead), "Another device has changes dated more than a day ahead. Check the date there. They arrive here once that date has come.",
        "%1 other devices have changes dated more than a day ahead. Check the date there. They arrive here once that date has come.");
    add(count(Gap), "Some files of another device are not at the location yet. Rill looks for them at every sync.",
        "Some files of %1 other devices are not at the location yet. Rill looks for them at every sync.");
    add(count(Damaged), "Some files of another device cannot be used, so changes from it may be missing here. Rill looks again when they change.",
        "Some files of %1 other devices cannot be used, so changes from them may be missing here. Rill looks again when they change.");
    return out;
}

QString noteKey(const QVariantMap& note) {
    const QStringList parts{note.value("url").toString(), note.value("id").toString(), note.value("note").toString(),
                            note.value("conflicts").toStringList().join(u'\n')};
    return QString::fromLatin1(QCryptographicHash::hash(parts.join(u'\0').toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
}

QVariantMap row(const QString& url, const readlater::HighlightView& h) {
    QVariantMap note{{"url", url}, {"id", h.id}, {"quote", h.quote.value_or(QString())}, {"note", h.note.value_or(QString())},
                     {"conflicts", h.conflicts}, {"dismissable", true}};
    note["key"] = noteKey(note);
    return note;
}

}

ReadLaterController::ReadLaterController(Store& store, AppController& app) : m_store(store), m_app(app) {
    m_changed.setSingleShot(true);
    m_changed.setInterval(200);                         // a burst of edits is one update
    connect(&m_changed, &QTimer::timeout, this, &ReadLaterController::changed);
    connect(this, &ReadLaterController::copyRequested, &app, [&app](const QString& text) { app.copyText(text); });
    connect(this, &ReadLaterController::message, &app, &AppController::toast);
    update();
}

ReadLaterController::~ReadLaterController() {
    // It holds a connection to a library that this process is about to give up.
    m_reading.waitForFinished();
}

void ReadLaterController::start(const Options& options) {
    if (m_sync) return;
    const QString path = m_store.databasePath();
    if (path.isEmpty() || path == u":memory:") m_unavailable = QStringLiteral("This library is not in a file, so it cannot sync.");
    m_local = std::make_unique<LocalNotes>(options.notesFile);
    m_pages = std::make_unique<ArrivedPages>(m_store, *m_local, [app = &m_app](const auto& page, bool opened, auto done) {
        app->fetchArrivedPage(page, opened, std::move(done));
    }, options.pages);
    connect(m_pages.get(), &ArrivedPages::finished, this, [this](qint64 id, const QString& error) { emit pageFinished(itemKey(id), error); });
    m_sync = std::make_unique<ReadLaterSync>(m_store, options.keys);
    m_sync->setTiming(options.timing);
    connect(m_sync.get(), &ReadLaterSync::statusChanged, this, [this] {
        const auto status = m_sync->status();
        // The websites are asked once a sync has gone through: a computer that is offline waits.
        if (status.state == State::Syncing) m_running = true;
        else if (std::exchange(m_running, false)) {
            using enum SyncError;
            const auto error = status.failure.error;
            // A refused password says nothing about the connection.
            if (status.state != State::Off && error != Cancelled && error != Unauthorized && error != NoCredential)
                m_pages->setActive(!status.failure);
        }
        update();
        m_changed.start();
    });
    // Edits here change how much waits to be sent, and may end a note's reason to be listed.
    connect(&m_store, &Store::tagsChanged, &m_changed, qOverload<>(&QTimer::start));
    connect(&m_store, &Store::articlesChanged, &m_changed, qOverload<>(&QTimer::start));
    connect(&m_store, &Store::highlightsChanged, &m_changed, qOverload<>(&QTimer::start));
    m_sync->start();
    // The first sync or refresh tells whether there is a connection. Without either, a page does.
    if (!options.refreshes && m_sync->status().endpoint.isEmpty()) m_pages->tryConnection();
    update();
    if (!fingerprint().isEmpty()) refresh();            // notes outlive the connection
}

void ReadLaterController::setOnline(bool online) {
    if (m_pages) m_pages->setActive(online);
}

bool ReadLaterController::importing() const { return m_store.publishingImport(); }

// ---- status ---------------------------------------------------------------------------------------

void ReadLaterController::update() {
    const auto s = m_sync ? m_sync->status() : ReadLaterSync::Status{};
    const QString state = s.state == State::Syncing ? QStringLiteral("syncing") : s.state == State::SignInNeeded ? QStringLiteral("signIn")
                          : s.state == State::Waiting ? QStringLiteral("waiting") : s.state == State::Idle ? QStringLiteral("idle")
                                                                                                           : QStringLiteral("off");
    const bool failed = s.failure && s.failure.error != SyncError::Cancelled;
    QVariantMap status{{"available", m_sync && m_unavailable.isEmpty()}, {"reason", m_unavailable}, {"state", state},
                       {"connected", !s.endpoint.isEmpty()}, {"endpoint", QUrl(s.endpoint).toString()}, {"username", s.username},
                       {"lastSuccess", s.lastSuccess * 1000}, {"nextAttempt", s.nextAttempt}, {"unsent", s.unsent},
                       {"problem", failed ? s.failure.message : QString()},
                       {"advice", failed ? advice(s.failure.error, false) : QString()},
                       {"waiting", waitingLines(s.waiting)}, {"newDevice", s.newDeviceId}, {"localOnly", m_localOnly}};
    if (status != m_status) {
        m_status = std::move(status);
        emit statusChanged();
    }
    updateNotice();
}

void ReadLaterController::updateNotice() {
    const auto s = m_sync ? m_sync->status() : ReadLaterSync::Status{};
    using readlater::Refusal;
    const auto waits = [&](auto... refusals) {
        return std::any_of(s.waiting.begin(), s.waiting.end(), [&](const auto& w) { return ((w.refusal == refusals) || ...); });
    };
    qsizetype unseen = 0;
    if (m_local) {
        const auto seen = m_local->value(kSeenNotes);
        unseen = std::count_if(m_notes.begin(), m_notes.end(), [&](const QVariant& n) { return !seen.contains(n.toMap().value("key").toString()); });
    }
    QString notice;
    if (s.failure.error == SyncError::Unauthorized) notice = QStringLiteral("Read Later sync: sign in again");
    else if (s.failure.error == SyncError::NoCredential) notice = QStringLiteral("Read Later sync: no password in the keyring");
    else if (s.failure && s.failure.error != SyncError::Cancelled) notice = QStringLiteral("Read Later is not syncing");
    else if (waits(Refusal::Newer)) notice = QStringLiteral("Read Later sync: update Rill");
    else if (waits(Refusal::Invalid, Refusal::Unreadable)) notice = QStringLiteral("Read Later sync: some changes are missing");
    const bool aboutNotes = notice.isEmpty() && unseen;
    if (aboutNotes) notice = counted(unseen, "recovered note", "recovered notes");
    if (notice == m_notice) return;
    m_notice = notice;
    m_noticeIsNotes = aboutNotes;
    emit noticeChanged();
}

// ---- the connection -------------------------------------------------------------------------------

void ReadLaterController::preview(const QString& endpoint, const QString& username, const QString& password) {
    const auto request = ++m_request;
    const auto fail = [this](const QString& error, const QString& what, const QString& field) {
        emit previewReady({{"error", error}, {"advice", what}, {"field", field}});
    };
    if (!m_sync) return fail(QStringLiteral("Sync is not available here."), {}, QStringLiteral("address"));
    if (const auto [error, field] = missingCredential(username.trimmed(), password); !error.isEmpty()) return fail(error, {}, field);
    m_sync->cancelRequest();
    m_sync->preview(address(endpoint), username.trimmed(), password.toUtf8(), [=, this](const ReadLaterPreview& p) {
        if (request != m_request) return;
        if (p.failure) return fail(p.failure.message, advice(p.failure.error, true), fieldFor(p.failure));
        QStringList lines;
        if (!p.folderExists) lines << QStringLiteral("The folder does not exist yet. Connecting creates it.");
        if (p.there || p.devices) {
            lines << QStringLiteral("%1 saved here, %2 at the location, %3 on both sides.")
                         .arg(counted(p.here, "link", "links"), QLocale().toString(p.there), QLocale().toString(p.both));
            lines << (p.lastChange > 0 && p.devices
                          ? QStringLiteral("%1 there, last seen %2.").arg(counted(p.devices, "other device syncs", "other devices sync"),
                                QLocale().toString(QDateTime::fromMSecsSinceEpoch(p.lastChange), QLocale::ShortFormat))
                          : p.devices ? QStringLiteral("%1 there.").arg(counted(p.devices, "other device syncs", "other devices sync"))
                                      : QStringLiteral("No other device has synced there."));
        } else {
            lines << QStringLiteral("%1 saved here. Nothing has been synced to this location yet.").arg(counted(p.here, "link", "links"));
        }
        // A library that synced before goes on from there, and that includes deletions.
        lines << (!p.there && !p.devices ? QStringLiteral("Connecting sends what is saved here. Nothing changes on this computer.")
                  : m_store.readLaterSyncState()
                      ? QStringLiteral("Connecting brings both sides together. What was changed or deleted there since this library last synced is changed or deleted here too.")
                      : QStringLiteral("Connecting brings both sides together: every link is then on both, once, with the tags, highlights and notes of each."));
        lines << waitingLines(p.waiting);
        emit previewReady({{"endpoint", p.endpoint}, {"location", QUrl(p.endpoint).toString()}, {"lines", lines}, {"folderExists", p.folderExists}, {"here", p.here},
                           {"there", p.there}, {"both", p.both}, {"devices", p.devices}});
    });
}

void ReadLaterController::connectTo(const QString& endpoint, const QString& username, const QString& password) {
    const auto request = ++m_request;
    if (!m_sync) return emit connectFinished(QStringLiteral("Sync is not available here."), {}, QStringLiteral("address"));
    if (importing()) return emit connectFinished(kImporting, {}, QStringLiteral("address"));
    if (const auto [error, field] = missingCredential(username.trimmed(), password); !error.isEmpty())
        return emit connectFinished(error, {}, field);
    m_sync->connectTo(address(endpoint), username.trimmed(), password.toUtf8(), [=, this](const SyncFailure& f) {
        update();
        if (request != m_request) return;
        emit connectFinished(f ? f.message : QString(), advice(f.error, true), fieldFor(f));
    });
}

void ReadLaterController::signIn(const QString& password) {
    const auto request = ++m_request;
    if (!m_sync) return;
    if (password.isEmpty()) return emit signInFinished(QStringLiteral("Enter the password."), {});
    m_sync->signIn(password.toUtf8(), [=, this](const SyncFailure& f) {
        update();
        if (request == m_request) emit signInFinished(f ? f.message : QString(), advice(f.error, true));
    });
}

void ReadLaterController::cancelRequest() {
    ++m_request;
    if (m_sync) m_sync->cancelRequest();
}

void ReadLaterController::syncNow() {
    if (m_sync) m_sync->syncNow();
}

QString ReadLaterController::disconnectLocation() {
    if (!m_sync) return {};
    if (importing()) return kImporting;                 // it holds the library's writer
    ++m_request;
    m_sync->disconnectLocation([this](const SyncFailure& f) {
        if (f.error == SyncError::NoCredential)
            emit message(QStringLiteral("Read Later sync is off, but the system keyring did not remove the password. Remove “Rill Read Later sync” there yourself."));
        else if (!f) emit message(QStringLiteral("Read Later sync is off. Everything saved stays here."));
    });
    update();
    return m_sync->status().endpoint.isEmpty() ? QString() : QStringLiteral("The library could not be written, so sync is still set up. Try again.");
}

// ---- recovered notes ------------------------------------------------------------------------------

// Changes with everything find() depends on, except links only this library holds. Empty when sync has
// never been on: there are no notes then.
QByteArray ReadLaterController::fingerprint() const {
    const auto state = m_store.readLaterSyncState();
    if (!state) return {};
    QByteArray out = state->device.toUtf8() + ' ' + QByteArray::number(state->seq) + ' ' + state->snapshot.toUtf8();
    for (const auto& [device, seq] : state->context) out += '\n' + device.toUtf8() + ' ' + QByteArray::number(seq);
    return out;
}

ReadLaterController::Found ReadLaterController::find(const Store& store) {
    Found out;
    const auto links = store.readLaterLinks();
    if (links) out.localOnly = int(std::count_if(links->begin(), links->end(), [](const QString& url) { return !readlater::syncableLink(url); }));
    const auto view = store.readLaterSyncView();
    if (!view) {
        out.error = QStringLiteral("The recovered notes could not be read. They are still in the library: export Read Later to get what can be read.");
        return out;
    }
    for (const auto& item : view->recovered) for (const auto& h : item.notes) out.notes << row(item.url, h);
    for (const auto& item : view->deleted) for (const auto& h : item.recoverable) out.notes << row(item.url, h);
    // Copies that would make a note longer than one can be are on no page either.
    for (const auto& item : view->items)
        for (const auto& h : item.highlights) {
            const auto shown = readlater::shownNote(h);
            QStringList unseen;
            for (qsizetype i = 0; i < h.conflicts.size(); ++i)
                if (std::any_of(h.conflictDots.at(i).begin(), h.conflictDots.at(i).end(), [&](const QString& dot) { return !shown.dots.contains(dot); }))
                    unseen << h.conflicts.at(i);
            if (unseen.isEmpty()) continue;
            auto note = row(item.url, h);
            note["note"] = unseen.takeFirst();
            note["conflicts"] = unseen;
            note["dismissable"] = false;
            note["key"] = noteKey(note);
            out.notes << note;
        }
    return out;
}

void ReadLaterController::changed() {
    update();
    if (fingerprint() != m_shown) refresh();
}

void ReadLaterController::refresh() {
    if (!m_sync) return;
    if (m_busy) { m_readAgain = true; return; }
    m_shown = fingerprint();
    if (m_shown.isEmpty() || !m_unavailable.isEmpty()) {
        Found found;                                    // sync was never on
        if (const auto links = m_store.readLaterLinks())
            found.localOnly = int(std::count_if(links->begin(), links->end(), [](const QString& url) { return !readlater::syncableLink(url); }));
        return take(found);
    }
    // Every record of the library is read and merged, which takes a moment in a large one.
    m_busy = true;
    m_reading = QtConcurrent::run([path = m_store.databasePath()] {
        Store store;
        return store.openSnapshot(path) ? find(store) : Found{{}, QStringLiteral("The recovered notes could not be read. Try again."), 0};
    });
    m_reading.then(this, [this](const Found& found) {
        m_busy = false;
        // What was read before the latest change could bring a dismissed note back for a moment.
        if (std::exchange(m_readAgain, false)) refresh();
        else take(found);
    });
}

void ReadLaterController::take(const Found& found) {
    m_localOnly = found.localOnly;
    // After a failure the notes read before stay: an empty list would say there are none.
    const bool same = found.error == m_notesError && (!found.error.isEmpty() || found.notes == m_notes);
    if (!same) {
        m_notesError = found.error;
        if (found.error.isEmpty()) m_notes = found.notes;
        emit notesChanged();
    }
    if (!found.error.isEmpty()) m_shown.clear();
    update();
}

void ReadLaterController::markNotesSeen() {
    if (!m_local) return;
    QJsonObject seen;                                   // only what is listed: a dismissed note is forgotten
    for (const auto& note : std::as_const(m_notes)) seen[note.toMap().value("key").toString()] = true;
    m_local->set(kSeenNotes, seen);
    updateNotice();
}

void ReadLaterController::copyNote(const QString& url, const QString& id) {
    for (const auto& n : std::as_const(m_notes)) {
        const auto note = n.toMap();
        if (note.value("url").toString() != url || note.value("id").toString() != id) continue;
        QStringList parts;
        if (const auto quote = note.value("quote").toString(); !quote.isEmpty()) parts << u'“' + quote + u'”';
        if (const auto text = note.value("note").toString(); !text.isEmpty()) parts << text;
        parts << note.value("conflicts").toStringList() << url;
        emit copyRequested(parts.join(QStringLiteral("\n\n")));
        emit message(QStringLiteral("Note copied"));
        return;
    }
}

QString ReadLaterController::dismissNote(const QString& url, const QString& id, const QString& key) {
    if (importing()) return kImporting;
    const bool done = m_store.dismissReadLaterNote(url, id, [&](const auto& h) { return row(url, h).value("key") == key; });
    const auto gone = [&](const QVariant& n) {
        const auto note = n.toMap();
        return note.value("url") == url && note.value("id") == id && note.value("dismissable").toBool();
    };
    if (done && m_notes.removeIf(gone)) emit notesChanged();
    refresh();
    update();
    return done ? QString() : QStringLiteral("The note could not be dismissed. It may have changed meanwhile: look at the list again.");
}

bool ReadLaterController::fetchPage(const QVariant& articleId) { return m_pages && m_pages->fetchNow(articleId.toLongLong()); }

// ---- export ---------------------------------------------------------------------------------------

Result<ReadLaterController::Export> ReadLaterController::exportJson(const Store& store) {
    using R = Result<Export>;
    const auto read = store.readLaterExport();
    if (!read)
        return R::failure(store.outdated()
                              ? QStringLiteral("This library was last opened by an older Rill. Open it in Rill once, then export again.")
                              : QStringLiteral("Cannot read the library."));
    Export out;
    out.json = QJsonDocument(readlater::exportLibrary(read->view)).toJson(QJsonDocument::Indented);
    out.items = int(read->view.items.size());
    for (const auto& r : read->view.recovered) out.notes += int(r.notes.size());
    for (const auto& d : read->view.deleted) out.notes += int(d.recoverable.size());
    out.unreadable = read->unreadable;
    return R::success(out);
}

QString ReadLaterController::exportTo(const QString& path) const {
    // One moment of the library, whatever sync writes meanwhile.
    Store snapshot;
    const bool inFile = m_store.databasePath() != u":memory:";
    if (inFile && !snapshot.openSnapshot(m_store.databasePath())) return QStringLiteral("Error: Cannot read the library.");
    const auto result = exportJson(inFile ? snapshot : m_store);
    if (!result.ok) return QStringLiteral("Error: %1").arg(result.error);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return QStringLiteral("Error: cannot write %1").arg(path);
    if (file.write(result.value.json) != result.value.json.size() || !file.commit())
        return QStringLiteral("Error: cannot write %1: %2").arg(path, file.errorString());
    QString text = QStringLiteral("Exported %1").arg(counted(result.value.items, "saved link", "saved links"));
    if (result.value.notes) text += QStringLiteral(" and %1").arg(counted(result.value.notes, "recovered note", "recovered notes"));
    if (result.value.unreadable)
        text += QStringLiteral(". The sync data of %1 could not be read, so recovered notes may be missing")
                    .arg(counted(result.value.unreadable, "link", "links"));
    return text;
}
