#pragma once
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <memory>

// Replaces the copy of Rill that is running: Rill.app, the AppImage or what the Windows installer put in place. Updater decides when, and holds
// lockFile() from has() until install() returns. has(), install() and waiting() may take minutes and run in
// a worker thread. Errors are English sentences for the log.
class Installer {
public:
    virtual ~Installer() = default;
    virtual bool writable() const = 0;
    // The release's files for this system. patch() turns the version that is running into `version`,
    // and is empty if no patch can.
    virtual QString package(const QString& version) const = 0;
    virtual QString patch(const QString& version) const = 0;
    virtual QString lockFile() const = 0;
    virtual QString downloadPath() const = 0;
    // Whether `signature` is the release key's for `checksums`.
    virtual bool verify(const QByteArray& checksums, const QByteArray& signature) const = 0;
    // Another process may have put this version or a newer one in place since this one started.
    virtual bool has(const QString& version) = 0;
    // Consumes `file`, which is package() or patch() with the right checksum. `sha256` is package()'s, in hex.
    virtual QString install(const QString& file, bool isPatch, const QString& version, const QByteArray& sha256) = 0;
    // An update that an earlier process prepared and that only finish() is missing for. Deletes what one that was
    // killed left behind.
    virtual QString waiting() = 0;
    // Called as Rill quits, after cancel() and with nothing else running.
    virtual QString finish(const QString&) { return {}; }
    // Makes has(), install() and waiting() fail soon, because quitting waits for them.
    virtual void cancel() {}
    // Starts this copy again with `arguments` once this process has ended.
    virtual bool reopen(const QStringList& arguments) = 0;
};

// null for a program that did not come from an AppImage, an app bundle or the Windows installer. `publicKey` is the
// release key in base64, as in data/update-key.pem.
std::shared_ptr<Installer> installerForThisCopy(const QByteArray& publicKey);
