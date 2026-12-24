#include "WindowsInstaller.h"
#include "OpenMark.h"
#include "Run.h"
#include "Signature.h"
#include "Version.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QTemporaryFile>
#include <QThread>
#include <QVersionNumber>

namespace {
// The installer keeps Rill in the folder `app`. An update runs the new installer without a window, which then only
// unpacks the new version. That waits in `new` until Rill quits, because Windows does not replace files in use. Then
// rill-swap.exe lets the two change places.
class WindowsInstaller : public Installer {
public:
    WindowsInstaller(const QString& folder, const QByteArray& key)
        : m_folder(folder), m_key(key), m_open(CreateMutexW(nullptr, FALSE, openMark(native(folder).toStdWString()).c_str())) {}
    ~WindowsInstaller() override {
        if (m_open) CloseHandle(m_open);
    }
    bool writable() const override { return QTemporaryFile(m_folder + "/XXXXXX.tmp").open(); }
    QString package(const QString& version) const override { return QStringLiteral("Rill-%1-windows-x64.exe").arg(version); }
    QString patch(const QString& version) const override {
        return QStringLiteral("Rill-%1-windows-x64-from-%2.patch").arg(version, rill::version());
    }
    QString lockFile() const override { return m_work + "/lock"; }
    QString downloadPath() const override { return m_work + "/Rill-setup.exe"; }
    bool verify(const QByteArray& checksums, const QByteArray& signature) const override {
        return isSigned(checksums, signature, m_key);
    }
    void cancel() override { m_cancelled = true; }
    // The installed version stays the one that runs until this process ends.
    bool has(const QString& version) override {
        const auto wanted = QVersionNumber::fromString(version);
        return QVersionNumber::fromString(rill::version()) >= wanted || number(m_new) >= wanted;
    }
    QString install(const QString& file, bool isPatch, const QString& version, const QByteArray&) override {
        if (isPatch) return QStringLiteral("there are no patches for Windows");
        QDir(m_part).removeRecursively();
        QString error;
        if (!runProgram(file, {QStringLiteral("/S"), QStringLiteral("/PREPARE")}, m_cancelled))
            error = QStringLiteral("the installer failed");
        else if (versionOf(m_part + Program, m_cancelled) != version)
            error = QStringLiteral("the new version does not start on this computer");
        else if (discardNew(); !rename(m_part, m_new))
            error = QStringLiteral("cannot write in Rill's folder");
        QDir(m_part).removeRecursively();
        if (error.isEmpty()) QFile::remove(file);
        return error;
    }
    QString waiting() override {
        QLockFile lock(lockFile());
        lock.setStaleLockTime(0);
        if (!QFileInfo::exists(m_work) || !lock.tryLock()) return {};
        const auto ready = number(m_new);
        if (ready > QVersionNumber::fromString(rill::version())) return ready.toString();
        if (m_cancelled) return {};
        discardNew();
        for (const QString& folder : {m_part, m_folder + "/old"}) QDir(folder).removeRecursively();
        QFile::remove(downloadPath());
        return {};
    }
    // rill-swap.exe checks what can change until this process is gone, such as another open Rill.
    QString finish(const QString&) override {
        m_cancelled = false;
        // Another process may have prepared a newer one. Without an answer, Rill only opens again.
        const QString version = versionOf(m_new + Program, m_cancelled, QDeadlineTimer(10000));
        if (version.isEmpty() && !m_reopen) return QStringLiteral("the prepared version is gone");
        // A copy, because the original is in the folder to be renamed.
        const QString swap = m_work + "/rill-swap.exe";
        QDir().mkpath(m_work);
        QFile::remove(swap);
        QFile::copy(m_folder + Swap, swap);
        QStringList arguments{QString::number(QCoreApplication::applicationPid()), native(m_folder), QStringLiteral("new"), version};
        if (m_reopen) arguments << QStringLiteral("--start") << m_arguments;
        return QProcess::startDetached(swap, arguments, m_folder) ? QString() : QStringLiteral("cannot start rill-swap.exe");
    }
    // finish() follows.
    bool reopen(const QStringList& arguments) override {
        m_arguments = arguments;
        m_reopen = QFileInfo::exists(m_folder + Swap);
        return m_reopen;
    }

private:
    static constexpr QLatin1StringView Program{"/bin/rill.exe"}, Swap{"/app/bin/rill-swap.exe"};
    static QString native(const QString& path) { return QDir::toNativeSeparators(path); }
    QVersionNumber number(const QString& folder) const {
        return QVersionNumber::fromString(versionOf(folder + Program, m_cancelled));
    }
    // By another name first: what is left if this is cut off must not look complete.
    void discardNew() const {
        const QString gone = m_work + "/gone";
        QDir(gone).removeRecursively();
        QDir().rename(m_new, gone);
        QDir(gone).removeRecursively();
    }
    // A virus scanner can keep files that were just written open for a moment.
    bool rename(const QString& from, const QString& to) const {
        for (int i = 0; i < 50 && !m_cancelled; ++i) {
            if (QDir().rename(from, to)) return true;
            QThread::msleep(200);
        }
        return false;
    }

    const QString m_folder;
    const QByteArray m_key;
    const QString m_work = m_folder + "/update", m_part = m_work + "/part", m_new = m_folder + "/new";
    const HANDLE m_open;
    QStringList m_arguments;
    bool m_reopen = false;
    std::atomic<bool> m_cancelled = false;
};
}

std::shared_ptr<Installer> windowsInstaller(const QString& folder, const QByteArray& publicKey) {
    return std::make_shared<WindowsInstaller>(folder, publicKey);
}

std::shared_ptr<Installer> installerForThisCopy(const QByteArray& publicKey) {
    // FOLDER/app/bin/rill.exe, with the uninstaller in FOLDER
    QDir folder(QFileInfo(QCoreApplication::applicationFilePath()).canonicalPath());
    if (!folder.cdUp() || folder.dirName() != u"app" || !folder.cdUp() || !folder.exists(QStringLiteral("uninstall-rill.exe"))) return nullptr;
    return windowsInstaller(folder.path(), publicKey);
}
