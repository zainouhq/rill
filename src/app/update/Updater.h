#pragma once
#include "Installer.h"
#include <QFuture>
#include <QLockFile>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <functional>

class QNetworkAccessManager;
class Settings;

// Looks for a newer release once a day, downloads it and hands it to the Installer. A release is a folder
// ADDRESS/v1.2.3/ whose SHA256SUMS names its files and is signed in SHA256SUMS.sig. ADDRESS/latest/SHA256SUMS
// redirects to the newest one.
class Updater : public QObject {
    Q_OBJECT
    // Available: a newer version that waits for install() or, without canInstall, for a download by hand.
    // Ready: a restart opens it. Offline and Current only answer the user.
    Q_PROPERTY(QString status READ status NOTIFY changed)         // the state's name in lower case
    Q_PROPERTY(QString version READ version NOTIFY changed)       // the newer one
    Q_PROPERTY(QString installed READ installed CONSTANT)
    Q_PROPERTY(bool canInstall READ canInstall NOTIFY changed)
    Q_PROPERTY(bool restarting READ restarting NOTIFY changed)    // as soon as nothing is busy
public:
    enum State { Idle, Checking, Current, Offline, Available, Downloading, Ready, Failed };
    Q_ENUM(State)
    Updater(std::shared_ptr<Installer> installer, const QString& address, const QString& installed,
            Settings& settings, QNetworkAccessManager& nam, QObject* parent = nullptr);
    ~Updater() override;

    State state() const { return m_state; }
    QString status() const;
    QString version() const { return m_version; }
    QString installed() const { return m_installed; }
    bool canInstall() const { return m_installer->writable(); }
    bool restarting() const { return m_restarting; }

    void start(int firstMs = 10000);
    // A restart waits while this is true. Call resume() when it may have changed.
    void setBusy(std::function<bool()> busy) { m_busy = std::move(busy); }
    void resume();
    // What the next copy starts with, for example its library.
    void setArguments(const QStringList& arguments) { m_arguments = arguments; }

    Q_INVOKABLE void check() { check(true); }
    Q_INVOKABLE void install();
    Q_INVOKABLE void restart();
    Q_INVOKABLE void openDownloads();

signals:
    void changed();

private:
    void check(bool asked);
    void tick();
    QNetworkReply* get(const QString& path);
    // Calls `done` with the body and the address after redirects, or offline().
    void read(const QString& path, std::function<void(QByteArray, QUrl)> done);
    void found(const QString& version, const QByteArray& checksums);
    void installFound();
    void download(bool isPatch);
    void run(std::function<QString()> work, std::function<void(QString)> done);
    void checked();
    void prepared();
    void stopReply();
    void offline();
    void fail(const QString& error);
    // Ends the work: Ready if there is a version to restart into, otherwise `state`.
    void settle(State state, const QString& version = {});
    void setState(State state, const QString& version);
    QByteArray checksum(const QString& name) const;

    std::shared_ptr<Installer> m_installer;   // shared with the worker threads
    const QString m_address, m_installed;
    Settings& m_settings;
    QNetworkAccessManager& m_nam;
    QTimer m_timer;
    QLockFile m_lock;
    std::function<bool()> m_busy = [] { return false; };
    QStringList m_arguments;
    QPointer<QNetworkReply> m_reply;
    QFuture<QString> m_work;
    State m_state = Idle;
    QString m_version;
    QString m_ready;                          // stays while a check or a newer download runs
    QByteArray m_checksums;
    bool m_asked = false;                     // the user waits for this check
    bool m_wanted = false;                    // the user chose m_ready, so it counts without automatic updates too
    bool m_restarting = false, m_reopening = false;
};
