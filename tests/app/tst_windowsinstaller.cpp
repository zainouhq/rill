#include "Version.h"
#include "update/OpenMark.h"
#include "update/WindowsInstaller.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLibraryInfo>
#include <QLockFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <qt_windows.h>

// The installed folder is real, and fakerill stands in for Rill and its installer.
class TestWindowsInstaller : public QObject {
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> dir;
    QString folder;

    static void write(const QString& path, const QByteArray& data) {
        QVERIFY(QDir().mkpath(QFileInfo(path).path()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(data) == data.size());
    }
    static QString read(const QString& path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QStringLiteral("missing");
    }
    void place(const QString& name, const QString& version) const {
        write(folder + '/' + name + "/bin/version.txt", version.toUtf8());
        QVERIFY(QFile::copy(FAKE_RILL, folder + '/' + name + "/bin/rill.exe"));
        QVERIFY(QFile::copy(RILL_SWAP, folder + '/' + name + "/bin/rill-swap.exe"));
    }
    QString version(const QString& name) const { return read(folder + '/' + name + "/bin/version.txt"); }
    QString download(const QString& version) const {
        const QString file = folder + "/update/Rill-setup.exe";
        write(folder + "/update/version.txt", version.toUtf8());
        QFile::remove(file);
        return QFile::copy(FAKE_RILL, file) ? file : QString();
    }
    int swap(const QStringList& more = {}, qint64 pid = 0) const {
        return QProcess::execute(RILL_SWAP, QStringList{QString::number(pid), QDir::toNativeSeparators(folder), "new", "99.0.0"} + more);
    }

private slots:
    void initTestCase() {
        SetErrorMode(SEM_FAILCRITICALERRORS);      // no window about a file that is not a program
        // The programs in the test folders need Qt's libraries.
        qputenv("PATH", QDir::toNativeSeparators(QLibraryInfo::path(QLibraryInfo::BinariesPath)).toLocal8Bit() + ';' + qgetenv("PATH"));
    }
    void init() {
        dir = std::make_unique<QTemporaryDir>();
        QVERIFY(dir->isValid());
        folder = QFileInfo(dir->path()).canonicalFilePath() + QStringLiteral("/Žofia's Rill & co");
        place("app", rill::version());
    }

    void updatesWhenRillQuits() {
        const auto installer = windowsInstaller(folder, {});
        QVERIFY(installer->writable());
        QVERIFY(installer->has(rill::version()));
        QVERIFY(!installer->has("99.0.0"));
        const QString file = download("99.0.0");
        QCOMPARE(installer->downloadPath(), file);
        QCOMPARE(installer->install(file, false, "99.0.0", {}), QString());
        QVERIFY(!QFileInfo::exists(file));
        QVERIFY(installer->has("99.0.0"));
        QCOMPARE(version("app"), rill::version());
        QCOMPARE(installer->waiting(), "99.0.0");
        QCOMPARE(version("new"), "99.0.0");
    }
    void preparesNothingThatDoesNotFit() {
        const auto installer = windowsInstaller(folder, {});
        QVERIFY(!installer->install(download("98.0.0"), false, "99.0.0", {}).isEmpty());
        QVERIFY(!installer->install(download(""), false, "99.0.0", {}).isEmpty());
        write(folder + "/update/Rill-setup.exe", "not a program");
        QVERIFY(!installer->install(folder + "/update/Rill-setup.exe", false, "99.0.0", {}).isEmpty());
        QVERIFY(!QFileInfo::exists(folder + "/new"));
        QVERIFY(!QFileInfo::exists(folder + "/update/part"));
        // A failure keeps an update that is ready.
        place("new", "98.5.0");
        QVERIFY(!installer->install(download("98.0.0"), false, "99.0.0", {}).isEmpty());
        QCOMPARE(version("new"), "98.5.0");
        QCOMPARE(version("app"), rill::version());
    }
    void quittingStopsTheInstaller() {
        const auto installer = windowsInstaller(folder, {});
        const QString file = download("slow");
        installer->cancel();
        QElapsedTimer time;
        time.start();
        QVERIFY(!installer->install(file, false, "99.0.0", {}).isEmpty());
        QVERIFY(time.elapsed() < 10000);
        QVERIFY(!QFileInfo::exists(folder + "/update/part"));
    }
    void clearsWhatIsLeft() {
        place("new", "0.0.1");
        place("old", "0.0.1");
        place("update/part", "99.0.0");
        const QString file = download("99.0.0");
        {
            QLockFile other(folder + "/update/lock");      // another Rill is installing
            other.setStaleLockTime(0);
            QVERIFY(other.tryLock());
            // The lock belongs to this process, which QLockFile refuses all the same.
            QCOMPARE(windowsInstaller(folder, {})->waiting(), QString());
            QVERIFY(QFileInfo::exists(file));
        }
        QCOMPARE(windowsInstaller(folder, {})->waiting(), QString());
        for (const char* name : {"new", "old", "update/part", "update/Rill-setup.exe"})
            QVERIFY2(!QFileInfo::exists(folder + '/' + name), name);
        QCOMPARE(version("app"), rill::version());
    }

    void swaps() {
        place("new", "99.0.0");
        place("old", "0.0.1");
        QCOMPARE(swap(), 0);
        QCOMPARE(version("app"), "99.0.0");
        QCOMPARE(QDir(folder).entryList(QDir::Dirs | QDir::NoDotAndDotDot), QStringList{"app"});
        QCOMPARE(swap(), 1);                               // nothing is prepared
        QCOMPARE(version("app"), "99.0.0");
    }
    void bringsItsUninstaller() {
        place("new", "99.0.0");
        write(folder + "/uninstall-rill.exe", "old");
        write(folder + "/new/uninstaller", "new");
        QCOMPARE(swap(), 0);
        QCOMPARE(read(folder + "/uninstall-rill.exe"), "new");
        QVERIFY(!QFileInfo::exists(folder + "/app/uninstaller"));
    }
    void swapsOneAtATime() {
        place("new", "99.0.0");
        const HANDLE turn = CreateMutexW(nullptr, TRUE, (openMark(QDir::toNativeSeparators(folder).toStdWString()) + L"|swap").c_str());
        QProcess second;
        second.start(RILL_SWAP, {"0", QDir::toNativeSeparators(folder), "new", "99.0.0"});
        QVERIFY(second.waitForStarted());
        QVERIFY(!second.waitForFinished(3000));
        QCOMPARE(version("app"), rill::version());
        ReleaseMutex(turn);
        CloseHandle(turn);
        QVERIFY(second.waitForFinished());
        QCOMPARE(second.exitCode(), 0);
        QCOMPARE(version("app"), "99.0.0");
    }
    // Rill quits and swaps its update in while the installer waits for that.
    void theInstallerKeepsItsOwnVersion() {
        place("new", "98.0.0");
        place("setup", "99.0.0");
        QCOMPARE(QProcess::execute(RILL_SWAP, {"0", QDir::toNativeSeparators(folder), "new", "98.0.0"}), 0);
        QCOMPARE(version("app"), "98.0.0");
        place("new", "97.0.0");
        QCOMPARE(QProcess::execute(RILL_SWAP, {"0", QDir::toNativeSeparators(folder), "setup", "99.0.0"}), 0);
        QCOMPARE(version("app"), "99.0.0");
        QCOMPARE(QDir(folder).entryList(QDir::Dirs | QDir::NoDotAndDotDot), QStringList{"app"});
    }
    void restarts_data() {
        QTest::addColumn<QString>("prepared");
        QTest::newRow("into the new version") << "99.0.0";
        QTest::newRow("into the old one if the new one does not start") << "broken";
        QTest::newRow("into the old one if the new one does not answer") << "silent";
    }
    void restarts() {
        QFETCH(QString, prepared);
        place("new", prepared);
        if (prepared == u"broken") {
            QVERIFY(QFile::remove(folder + "/new/bin/rill.exe"));
            write(folder + "/new/bin/rill.exe", "not a program");
        }
        QCOMPARE(QProcess::execute(QCoreApplication::applicationFilePath(), {"--restart", folder}), 0);
        const QString opened = folder + "/app/bin/opened.txt";
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(opened), 20000);
        QCOMPARE(read(opened), "--db\nC:\\my library.db");
        QCOMPARE(version("app"), prepared == u"99.0.0" ? prepared : rill::version());
    }
    void finishesASwapThatWasCutOff() {
        QVERIFY(QDir().rename(folder + "/app", folder + "/old"));
        place("new", "99.0.0");
        QCOMPARE(swap(), 0);
        QCOMPARE(version("app"), "99.0.0");
    }
    void waitsForRillAndOpensItAgain() {
        place("new", "99.0.0");
        QProcess running;
        running.setWorkingDirectory(folder + "/app/bin");
        running.start(folder + "/app/bin/rill.exe", {"--wait"});
        QVERIFY(running.waitForReadyRead());
        const QStringList again{"--db", "C:\\Žofia's \"best\" library\\", "", "a\\\\\"b", "%PATH% & more"};
        QProcess helper;
        helper.start(RILL_SWAP, QStringList{QString::number(running.processId()), QDir::toNativeSeparators(folder), "new", "99.0.0", "--start"} + again);
        QVERIFY(helper.waitForStarted());
        QVERIFY(!helper.waitForFinished(1500));
        QCOMPARE(version("app"), rill::version());
        running.closeWriteChannel();
        QVERIFY(running.waitForFinished());
        QVERIFY(helper.waitForFinished(30000));
        QCOMPARE(helper.exitCode(), 0);
        const QString opened = folder + "/app/bin/opened.txt";
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(opened), 10000);
        QCOMPARE(version("app"), "99.0.0");
        QCOMPARE(read(opened), again.join('\n'));
    }
    void leavesAnOpenRillAlone() {
        place("new", "99.0.0");
        {
            const auto window = windowsInstaller(folder, {});
            QElapsedTimer time;
            time.start();
            QCOMPARE(swap({"--start"}), 3);
            QVERIFY(time.elapsed() < 5000);
        }
        QCOMPARE(version("app"), rill::version());
        QCOMPARE(version("new"), "99.0.0");
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(folder + "/app/bin/opened.txt"), 10000);   // it still restarts
        QCOMPARE(swap(), 0);                               // once nothing is open
        QCOMPARE(version("app"), "99.0.0");
    }
    // Something Rill does not know about, such as a terminal in the folder or the browser engine.
    void keepsTheOldVersionIfAFileIsInUse_data() {
        QTest::addColumn<QString>("used");
        QTest::newRow("installed") << "app";
        QTest::newRow("prepared") << "new";
    }
    void keepsTheOldVersionIfAFileIsInUse() {
        QFETCH(QString, used);
        place("new", "99.0.0");
        QProcess running;
        running.start(folder + '/' + used + "/bin/rill.exe", {"--wait"});
        QVERIFY(running.waitForReadyRead());
        QCOMPARE(swap(), 1);
        QCOMPARE(version("app"), rill::version());
        QCOMPARE(version("new"), "99.0.0");
        running.closeWriteChannel();
        QVERIFY(running.waitForFinished());
        QCOMPARE(swap(), 0);
        QCOMPARE(version("app"), "99.0.0");
    }

    // RFC 8032, test 1, as in tst_updatepatch.
    void signatures() {
        const QByteArray key = "MCowBQYDK2VwAyEA11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=";
        const QByteArray signature = QByteArray::fromHex("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555"
                                                         "fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
        const auto installer = windowsInstaller(folder, key);
        QVERIFY(installer->verify("", signature));
        QVERIFY(!installer->verify("x", signature));
        QVERIFY(!installer->verify("", {}));
    }
    void onlyInstalledCopiesUpdate() { QVERIFY(!installerForThisCopy({})); }
};

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    const QStringList arguments = app.arguments();
    if (arguments.value(1) == u"--restart") {      // as Rill does when it quits
        SetErrorMode(SEM_FAILCRITICALERRORS);
        const auto installer = windowsInstaller(arguments.value(2), {});
        return installer->reopen({"--db", "C:\\my library.db"}) && installer->finish("99.0.0").isEmpty() ? 0 : 1;
    }
    TestWindowsInstaller test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_windowsinstaller.moc"
