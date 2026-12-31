#pragma once
#include <QFuture>
#include <QObject>
#include <QTimer>
#include <QVariantMap>
#include <memory>
#include "ArrivedPages.h"
#include "sources/Source.h"
#include "sync/ReadLaterSync.h"

class AppController;

// Read Later sync as the window shows it (RILL-58): the connection, what its state means and what to do
// about it, the recovered notes, and the text of pages that arrive. AppController owns it as
// App.readLater. Until start() it answers "off" and does nothing, so a command that opens the library
// for a moment never syncs.
class ReadLaterController final : public QObject {
    Q_OBJECT
    // {available, reason, state, connected, endpoint, username, lastSuccess, nextAttempt, unsent,
    // problem, advice, waiting, newDevice, localOnly}. state: "off", "idle", "syncing", "waiting" (failed, will try
    // again) or "signIn". Times in milliseconds, 0 for none. waiting: sentences about other devices'
    // files that could not be used. localOnly: saved links that sync cannot carry.
    Q_PROPERTY(QVariantMap status READ status NOTIFY statusChanged)
    // What needs the person, in a few words for the footer; empty when nothing does.
    Q_PROPERTY(QString notice READ notice NOTIFY noticeChanged)
    // Whether that is about recovered notes.
    Q_PROPERTY(bool noticeIsNotes READ noticeIsNotes NOTIFY noticeChanged)
    // {url, id, quote, note, conflicts, dismissable, key}: notes that no saved page shows. A note that is
    // not dismissable is a copy too long for the note on its highlight, and goes with that highlight.
    // key stands for all of it as it was shown.
    Q_PROPERTY(QVariantList notes READ notes NOTIFY notesChanged)
    // Why `notes` may be incomplete; empty when it is not.
    Q_PROPERTY(QString notesError READ notesError NOTIFY notesChanged)
public:
    struct Options {
        std::shared_ptr<rill::Keyring> keys = rill::ReadLaterSync::platformKeyring();
        QString notesFile;                              // LocalNotes: attempts and seen notes
        rill::ReadLaterSync::Timing timing;
        ArrivedPages::Timing pages;
        bool refreshes = true;                          // whether feeds are refreshed by themselves
    };

    ReadLaterController(rill::Store& store, AppController& app);
    ~ReadLaterController() override;

    // Goes on with a connection made earlier. Without one there is no request and no keyring call.
    void start(const Options& options);
    rill::ReadLaterSync* sync() const { return m_sync.get(); }          // null before start()
    ArrivedPages* pages() const { return m_pages.get(); }
    // What a refresh of the feeds found out. Pages that wait for their text are fetched while there is a connection.
    void setOnline(bool online);

    QVariantMap status() const { return m_status; }
    QString notice() const { return m_notice; }
    bool noticeIsNotes() const { return m_noticeIsNotes; }
    QVariantList notes() const { return m_notes; }
    QString notesError() const { return m_notesError; }

    // What connecting would bring together. Writes nothing. previewReady() follows unless cancelled.
    Q_INVOKABLE void preview(const QString& endpoint, const QString& username, const QString& password);
    // With the endpoint a preview gave. connectFinished() follows unless cancelled.
    Q_INVOKABLE void connectTo(const QString& endpoint, const QString& username, const QString& password);
    // A new password for the same location. signInFinished() follows unless cancelled.
    Q_INVOKABLE void signIn(const QString& password);
    Q_INVOKABLE void cancelRequest();
    Q_INVOKABLE void syncNow();
    // An error, empty on success. Nothing is sent any more when it returns.
    Q_INVOKABLE QString disconnectLocation();
    // Reads the notes and the links that stay local again.
    Q_INVOKABLE void refresh();
    // The notes listed now have been shown: they no longer make a notice.
    Q_INVOKABLE void markNotesSeen();
    Q_INVOKABLE void copyNote(const QString& url, const QString& id);
    // An error, empty on success. Dismisses the note on every device, unless it is no longer the one
    // that `key` stands for: what another device wrote meanwhile has not been read.
    Q_INVOKABLE QString dismissNote(const QString& url, const QString& id, const QString& key);
    // A page a rule or another device saved was opened before its text was here: fetches it. pageFinished() follows.
    Q_INVOKABLE bool fetchPage(const QVariant& articleId);

    struct Export { QByteArray json; int items = 0, notes = 0, unreadable = 0; };
    // Everything in Read Later as rill-readlater-export JSON. Reads only: a snapshot will do.
    static rill::Result<Export> exportJson(const rill::Store& store);
    // Writes it to a file. A sentence for the person; "Error: …" when nothing was written.
    Q_INVOKABLE QString exportTo(const QString& path) const;

signals:
    void statusChanged();
    void noticeChanged();
    void notesChanged();
    // {error, advice, field} on failure, field being "address", "username" or "password"; otherwise
    // {endpoint, location (the same to read), lines, folderExists, here, there, both, devices}.
    void previewReady(const QVariantMap& preview);
    void connectFinished(const QString& error, const QString& advice, const QString& field);
    void signInFinished(const QString& error, const QString& advice);
    void pageFinished(const QVariant& articleId, const QString& error);
    void copyRequested(const QString& text);
    void message(const QString& text);

private:
    struct Found { QVariantList notes; QString error; int localOnly = 0; };
    static Found find(const rill::Store& store);
    void update();
    void changed();
    void take(const Found& found);
    void updateNotice();
    bool importing() const;
    QByteArray fingerprint() const;

    rill::Store& m_store;
    AppController& m_app;
    QString m_unavailable;
    QVariantMap m_status;
    QString m_notice, m_notesError;
    bool m_noticeIsNotes = false;
    QVariantList m_notes;
    int m_localOnly = 0;
    std::unique_ptr<LocalNotes> m_local;
    std::unique_ptr<ArrivedPages> m_pages;
    std::unique_ptr<rill::ReadLaterSync> m_sync;
    QTimer m_changed;
    QFuture<Found> m_reading;
    bool m_busy = false, m_readAgain = false;           // until its result is here, not only until it is read
    bool m_running = false;                             // a sync, whose end tells whether there is a connection
    QByteArray m_shown;                                 // the fingerprint `m_notes` was read at
    quint64 m_request = 0;
};
