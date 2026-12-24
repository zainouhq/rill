#include "Installer.h"
#include "Patch.h"
#include "Run.h"
#include "Signature.h"
#include "Version.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QStandardPaths>
#include <QVersionNumber>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
// Renames the new AppImage over the old one at once. Running copies keep the old file, which disappears with
// the last of them. The path stays the same, so launchers and the browser extension's host keep working.
class AppImageInstaller : public Installer {
public:
    AppImageInstaller(const QString& image, const QByteArray& key) : m_image(image), m_key(key) {}
    bool writable() const override {
        return QFileInfo(m_image).isWritable() && QFileInfo(QFileInfo(m_image).absolutePath()).isWritable();
    }
    QString package(const QString& version) const override { return QStringLiteral("Rill-%1-x86_64.AppImage").arg(version); }
    QString patch(const QString& version) const override {
        return QStringLiteral("Rill-%1-x86_64-from-%2.patch").arg(version, rill::version());
    }
    QString lockFile() const override {
        return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/rill/update.lock";
    }
    // Beside the image: only there can it be renamed over it. The fixed names leave one file at most.
    QString downloadPath() const override { return QFileInfo(m_image).absolutePath() + "/.rill-update.part"; }
    bool verify(const QByteArray& checksums, const QByteArray& signature) const override {
        return isSigned(checksums, signature, m_key);
    }
    bool has(const QString& version) override {
        return QVersionNumber::fromString(versionOf(m_image, m_cancelled)) >= QVersionNumber::fromString(version);
    }
    void cancel() override { m_cancelled = true; }
    QString waiting() override {
        if (!QFileInfo::exists(QFileInfo(lockFile()).absolutePath())) return {};
        QLockFile lock(lockFile());
        lock.setStaleLockTime(0);
        if (!lock.tryLock()) return {};
        QFile::remove(downloadPath());
        QFile::remove(patched());
        return {};
    }
    QString install(const QString& file, bool isPatch, const QString& version, const QByteArray& sha256) override {
        QString image = file;
        if (isPatch) {
            image = patched();
            QFile::remove(image);
            QString error = applyPatch(m_image, file, image, &m_cancelled);
            QCryptographicHash hash(QCryptographicHash::Sha256);
            QFile result(image);
            if (error.isEmpty() && (!result.open(QIODevice::ReadOnly) || !hash.addData(&result) || hash.result().toHex() != sha256))
                error = QStringLiteral("the patch does not fit this copy");
            if (!error.isEmpty()) {
                QFile::remove(image);
                return error;
            }
            QFile::remove(file);
        }
        const QString error = replace(image, version);
        if (!error.isEmpty()) QFile::remove(image);
        return error;
    }
    bool reopen(const QStringList& arguments) override { return startAfterExit(m_image, arguments); }

private:
    QString patched() const { return QFileInfo(m_image).absolutePath() + "/.rill-update.new"; }
    QString replace(const QString& image, const QString& version) {
        const QByteArray from = QFile::encodeName(image), to = QFile::encodeName(m_image);
        struct stat old;
        if (stat(to.constData(), &old) != 0 || chmod(from.constData(), old.st_mode & 07777) != 0)
            return QStringLiteral("cannot give the new file the old one's permissions");
        // A power cut must not leave an empty file under the old name.
        const int fd = open(from.constData(), O_RDONLY | O_CLOEXEC);
        const bool synced = fd >= 0 && fsync(fd) == 0;
        if (fd >= 0) close(fd);
        if (!synced) return QStringLiteral("cannot write the new file");
        if (const QString found = versionOf(image, m_cancelled); found != version)
            return QStringLiteral("the new version does not start on this system");
        if (rename(from.constData(), to.constData()) != 0) return QStringLiteral("cannot replace the AppImage");
        return {};
    }

    const QString m_image;
    const QByteArray m_key;
    std::atomic<bool> m_cancelled = false;
};
}

std::shared_ptr<Installer> installerForThisCopy(const QByteArray& publicKey) {
    // The runtime exports APPIMAGE and APPDIR to everything it starts, so they only count for a binary in that mount.
    const QString self = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
    const QString mount = QFileInfo(qEnvironmentVariable("APPDIR")).canonicalFilePath();
    const QFileInfo image(qEnvironmentVariable("APPIMAGE"));
    if (mount.isEmpty() || !self.startsWith(mount + '/') || !image.isFile()) return nullptr;
    return std::make_shared<AppImageInstaller>(image.canonicalFilePath(), publicKey);
}
