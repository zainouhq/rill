#include "Installer.h"
#include "MacRunning.h"
#include "Patch.h"
#include "Run.h"
#include "Signature.h"
#include "Version.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QStandardPaths>
#include <QSysInfo>
#include <QVersionNumber>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>

namespace {
// Prepares the new Rill.app in the caches folder and swaps it with the old one as the last Rill quits. Until then
// the browser engine can still start its helper from the old one.
class MacInstaller : public Installer {
public:
    MacInstaller(const QString& app, const QByteArray& key) : m_app(app), m_key(key) {}
    // A disk image and an app that belongs to someone else are not writable. The two apps can only change places
    // on the same volume.
    bool writable() const override {
        const auto device = [](const QString& path) {
            struct stat s;
            return stat(QFile::encodeName(path).constData(), &s) == 0 ? qint64(s.st_dev) : -1;
        };
        return QFileInfo(m_app).isWritable() && QFileInfo(QFileInfo(m_app).absolutePath()).isWritable()
               && device(m_app) == device(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation))
               && !QFileInfo::exists(m_dir + "/refused-" + rill::version());
    }
    // The download for this Mac's processor. It also replaces the universal copy, and Intel's on Apple silicon.
    QString package(const QString& version) const override {
        return QStringLiteral("Rill-%1-macos-%2.dmg").arg(version, processor());
    }
    // Patches are made for copies that already are that download.
    QString patch(const QString& version) const override {
        if (isUniversal() || QSysInfo::buildCpuArchitecture() != processor()) return {};
        return QStringLiteral("Rill-%1-macos-%2-from-%3.patch").arg(version, processor(), rill::version());
    }
    QString lockFile() const override { return m_dir + "/lock"; }
    QString downloadPath() const override { return m_dir + "/download"; }
    bool verify(const QByteArray& checksums, const QByteArray& signature) const override {
        return isSigned(checksums, signature, m_key);
    }
    void cancel() override { m_cancelled = true; }
    bool has(const QString& version) override {
        const auto wanted = QVersionNumber::fromString(version);
        return number(m_app) >= wanted || (number(m_ready) == wanted && isOurs(m_ready));
    }
    QString install(const QString& file, bool isPatch, const QString& version, const QByteArray&) override {
        const QString work = m_dir + "/new", app = work + "/Rill.app";
        clear(work);
        if (!QDir().mkpath(work)) return QStringLiteral("cannot write in the caches folder");
        QString error = isPatch ? applyPatch(m_app, file, app, &m_cancelled) : unpack(file, work, app);
        if (error.isEmpty() && (!isOurs(app) || number(app) != QVersionNumber::fromString(version)))
            error = QStringLiteral("the new app is not signed by Zainou s. r. o.");
        if (error.isEmpty() && versionOf(app + "/Contents/MacOS/Rill", m_cancelled) != version)
            error = QStringLiteral("the new version does not start on this Mac");
        if (error.isEmpty()) {
            QDir(m_ready).removeRecursively();
            if (!QDir().rename(app, m_ready)) error = QStringLiteral("cannot write in the caches folder");
        }
        clear(work);
        if (error.isEmpty()) QFile::remove(file);
        return error;
    }
    // Deletes anything else, such as the version that was replaced last time.
    QString waiting() override {
        if (!QFileInfo::exists(m_dir)) return {};
        QLockFile lock(lockFile());
        lock.setStaleLockTime(0);
        if (!lock.tryLock()) return {};
        const auto ready = number(m_ready);
        if (ready > number(m_app) && isOurs(m_ready)) return ready.toString();
        if (m_cancelled) return {};
        clear(m_dir + "/new");
        QDir(m_ready).removeRecursively();
        QFile::remove(downloadPath());
        return {};
    }
    QString finish(const QString& version) override {
        if (!QFileInfo::exists(m_ready)) return {};
        // Another process may be preparing a newer version, or have quit earlier and left the old one here. The
        // next start sorts it out.
        QLockFile lock(lockFile());
        lock.setStaleLockTime(0);
        m_cancelled = false;
        if (!lock.tryLock() || number(m_app) >= QVersionNumber::fromString(version)) return {};
        if (isOpenElsewhere(m_app)) return {};      // with another library
        if (number(m_ready) != QVersionNumber::fromString(version) || !isOurs(m_ready))
            return QStringLiteral("the prepared app was changed");
        if (renamex_np(QFile::encodeName(m_ready).constData(), QFile::encodeName(m_app).constData(), RENAME_SWAP) != 0) {
            const int error = errno;
            if (error == EPERM || error == EACCES) {
                // Offer the download page from now on, not the same restart again.
                QFile refused(m_dir + "/refused-" + rill::version());
                [[maybe_unused]] const bool noted = refused.open(QIODevice::WriteOnly);
                QDir(m_ready).removeRecursively();
            }
            return QString::fromLocal8Bit(std::strerror(error));
        }
        utimes(QFile::encodeName(m_app).constData(), nullptr);   // Launch Services notices the new version by the date
        return {};
    }
    bool reopen(const QStringList& arguments) override {
        QStringList open{QStringLiteral("-n"), QStringLiteral("-a"), m_app};
        if (!arguments.isEmpty()) open << QStringLiteral("--args") << arguments;
        return startAfterExit(QStringLiteral("/usr/bin/open"), open);
    }

private:
    // Not the one Rill was built for: Apple silicon runs Intel's programs too.
    static QString processor() {
        int arm = 0;
        size_t size = sizeof arm;
        const bool known = sysctlbyname("hw.optional.arm64", &arm, &size, nullptr, 0) == 0;
        return known && arm ? QStringLiteral("arm64") : QStringLiteral("x86_64");
    }
    bool isUniversal() const {
        QFile program(m_app + "/Contents/MacOS/Rill");
        return !program.open(QIODevice::ReadOnly) || program.read(4) == QByteArrayView("\xca\xfe\xba\xbe", 4);
    }
    bool run(const char* program, const QStringList& arguments, QString* output = nullptr) const {
        return runProgram(QLatin1String(program), arguments, m_cancelled, output);
    }
    QVersionNumber number(const QString& app) const {
        QString version;
        if (!run("/usr/bin/plutil", {"-extract", "CFBundleShortVersionString", "raw", app + "/Contents/Info.plist"}, &version)) return {};
        return QVersionNumber::fromString(version);
    }
    bool isOurs(const QString& app) const {
        return run("/usr/bin/codesign", {"--verify", "--deep", "--strict",
            R"(-R=anchor apple generic and certificate leaf[subject.OU] = "GVHT3UBJT7" and identifier "org.rill.Rill")", app});
    }
    QString unpack(const QString& image, const QString& work, const QString& app) const {
        const QString mount = work + "/image";
        if (!QDir().mkpath(mount)
            || !run("/usr/bin/hdiutil", {"attach", "-quiet", "-nobrowse", "-readonly", "-mountpoint", mount, image}))
            return QStringLiteral("cannot open the disk image");
        const bool copied = run("/usr/bin/ditto", {mount + "/Rill.app", app});
        detach(mount);
        return copied ? QString() : QStringLiteral("cannot copy the app from the disk image");
    }
    static void detach(const QString& mount) {
        static const std::atomic<bool> never = false;   // also when Rill is quitting
        const QString hdiutil = QStringLiteral("/usr/bin/hdiutil");
        if (!runProgram(hdiutil, {"detach", "-quiet", mount}, never)) runProgram(hdiutil, {"detach", "-quiet", "-force", mount}, never);
        QDir().rmdir(mount);
    }
    // A process that was killed can leave the disk image mounted in there.
    static void clear(const QString& work) {
        if (QFileInfo::exists(work + "/image")) detach(work + "/image");
        QDir(work).removeRecursively();
    }

    const QString m_app;
    const QByteArray m_key;
    const QString m_dir = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/org.rill.Rill/update";
    const QString m_ready = m_dir + "/Rill.app";
    std::atomic<bool> m_cancelled = false;
};
}

std::shared_ptr<Installer> installerForThisCopy(const QByteArray& publicKey) {
    // …/Rill.app/Contents/MacOS/Rill
    QDir app(QFileInfo(QCoreApplication::applicationFilePath()).canonicalPath());
    if (!app.cdUp() || !app.cdUp() || !app.path().endsWith(QLatin1String(".app"))) return nullptr;
    return std::make_shared<MacInstaller>(app.path(), publicKey);
}
