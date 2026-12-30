#include "../core/FakeHttpServer.h"
#include "Settings.h"
#include "update/Updater.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QNetworkAccessManager>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {
QByteArray sha256(const QByteArray& data) { return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex(); }

// Keeps what it was asked to do. The real ones have their own tests: tst_updatepatch and scripts/test-update.sh.
class FakeInstaller : public Installer {
public:
    explicit FakeInstaller(const QString& dir) : m_dir(dir) {}
    bool writable() const override { return canWrite; }
    QString package(const QString& v) const override { return "Rill-" + v + ".bin"; }
    QString patch(const QString& v) const override { return "Rill-" + v + "-from-1.0.0.patch"; }
    QString lockFile() const override { return m_dir + (noCaches ? "/rill.conf/update.lock" : "/update.lock"); }
    QString downloadPath() const override { return m_dir + "/cache/download"; }
    bool verify(const QByteArray& checksums, const QByteArray& signature) const override { return signature == "signed " + sha256(checksums); }
    bool has(const QString& v) override { return v == there; }
    QString install(const QString& path, bool isPatch, const QString& v, const QByteArray&) override {
        QFile file(path);
        const bool read = file.open(QIODevice::ReadOnly);
        calls << (isPatch ? "patch " : "full ") + v + ' ' + (read ? QString::fromUtf8(file.readAll()) : QStringLiteral("missing"));
        if (hold) release.acquire();
        return (isPatch && badPatch) || broken ? QStringLiteral("no") : QString();
    }
    QString waiting() override { return staged; }
    QString finish(const QString& v) override { calls << "finish " + v; return finishError; }
    bool reopen(const QStringList& arguments) override { calls << "reopen " + arguments.join(' '); return canReopen; }

    bool canWrite = true, badPatch = false, broken = false, hold = false, canReopen = false, noCaches = false;
    QString there, staged, finishError;
    QStringList calls;
    QSemaphore release;
private:
    const QString m_dir;
};
}

class TestUpdater : public QObject {
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> dir;
    std::unique_ptr<FakeHttpServer> server;
    std::unique_ptr<Settings> settings;
    std::shared_ptr<FakeInstaller> installer;
    std::unique_ptr<QNetworkAccessManager> nam;
    std::unique_ptr<Updater> updater;

    void release(const QString& v, bool patch = true, const QByteArray& changelog = {}) {
        QByteArray sums = sha256("all of " + v.toUtf8()) + "  Rill-" + v.toUtf8() + ".bin\n";
        if (patch) sums += sha256("a patch to " + v.toUtf8()) + "  Rill-" + v.toUtf8() + "-from-1.0.0.patch\n";
        if (!changelog.isEmpty()) sums += sha256(changelog) + "  CHANGELOG.md\n";
        const QString base = "/v" + v + '/';
        server->routeStatic(base + "CHANGELOG.md", 200, changelog);
        server->routeStatic("/latest/SHA256SUMS", 302, {}, {{"Location", server->baseUrl() + base + "SHA256SUMS"}});
        server->routeStatic(base + "SHA256SUMS", 200, sums);
        server->routeStatic(base + "SHA256SUMS.sig", 200, "signed " + sha256(sums));
        server->routeStatic(base + "Rill-" + v + ".bin", 200, "all of " + v.toUtf8());
        server->routeStatic(base + "Rill-" + v + "-from-1.0.0.patch", 200, "a patch to " + v.toUtf8());
    }
    QStringList paths() const {
        QStringList all;
        for (const auto& r : server->requests) all << r.path;
        return all;
    }
    void create() {
        updater = std::make_unique<Updater>(installer, server->baseUrl(), "1.0.0", *settings, *nam);
        updater->setArguments({"--db", "/x y.db"});
    }

    static QByteArray changelog(const QStringList& versions) {
        QByteArray all = "# Changes in Rill\n";
        for (const QString& v : versions) all += "\n## " + v.toUtf8() + "\n\n- What " + v.toUtf8() + " brings.\n";
        return all;
    }
    QStringList notes() const {
        QStringList versions;
        for (const QVariant& change : updater->notes()) versions << change.toMap().value("version").toString();
        return versions;
    }

    static void quit() {
        QMetaObject::invokeMethod(qApp, &QCoreApplication::quit, Qt::QueuedConnection);
        QCoreApplication::exec();
    }

private slots:
    void init() {
        dir = std::make_unique<QTemporaryDir>();
        server = std::make_unique<FakeHttpServer>();
        settings = std::make_unique<Settings>(dir->filePath("rill.conf"));
        installer = std::make_shared<FakeInstaller>(dir->path());
        nam = std::make_unique<QNetworkAccessManager>();
        create();
    }
    void cleanup() {
        updater.reset();
        nam.reset();
    }

    void installsWithThePatch() {
        release("1.0.1");
        updater->start(0);
        QTRY_COMPARE(updater->state(), Updater::Ready);
        QCOMPARE(updater->version(), "1.0.1");
        QCOMPARE(installer->calls, QStringList{"patch 1.0.1 a patch to 1.0.1"});
        QVERIFY(!paths().contains("/v1.0.1/Rill-1.0.1.bin"));
        // Not again today, also not in the next copy.
        QVERIFY(QDateTime::currentSecsSinceEpoch() - settings->lastUpdateCheck() < 60);
        create();
        server->requests.clear();
        updater->start(0);
        QTest::qWait(100);
        QCOMPARE(paths(), QStringList());
    }
    void saysWhatIsNew() {
        settings->setAutomaticUpdates(false);
        release("1.0.2", true, changelog({"1.0.2", "1.0.1", "1.0.0", "0.9.0"}));
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Available);
        QCOMPARE(notes(), QStringList({"1.0.2", "1.0.1"}));
        QCOMPARE(updater->notes().first().toMap().value("text"), "- What 1.0.2 brings.");
        updater->install();
        QTRY_COMPARE(updater->state(), Updater::Ready);
        QCOMPARE(notes(), QStringList({"1.0.2", "1.0.1"}));
        // A later version that fails leaves the ready one with its own changes.
        release("1.0.3", false, changelog({"1.0.3"}));
        installer->broken = true;
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Available);
        QCOMPARE(notes(), QStringList({"1.0.3"}));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Cannot install Rill 1.0.3"));
        updater->install();
        QTRY_VERIFY(installer->calls.last().startsWith("full 1.0.3"));
        QTRY_COMPARE(updater->state(), Updater::Ready);
        QCOMPARE(updater->version(), "1.0.2");
        QCOMPARE(notes(), QStringList({"1.0.2", "1.0.1"}));
        // One that does not say what is new gets no part of the changes.
        release("1.0.4");
        installer->broken = false;
        updater->check();
        QTRY_COMPARE(updater->version(), "1.0.4");
        updater->install();
        QTRY_COMPARE(updater->state(), Updater::Ready);
        QCOMPARE(notes(), QStringList());
    }
    void asksForTheSameChangesOnce() {
        settings->setAutomaticUpdates(false);
        release("1.0.1", true, changelog({"1.0.1"}));
        const auto checkAgain = [this] {
            server->requests.clear();
            updater->check();
            QTRY_COMPARE(updater->state(), Updater::Available);
        };
        checkAgain();
        QVERIFY(paths().contains("/v1.0.1/CHANGELOG.md"));
        checkAgain();
        QVERIFY(!paths().contains("/v1.0.1/CHANGELOG.md"));
        QCOMPARE(notes(), QStringList{"1.0.1"});
        release("1.0.1");                                   // now without them
        checkAgain();
        QCOMPARE(notes(), QStringList());
    }
    void slowChangesDoNotHoldUpTheUpdate() {
        release("1.0.1", true, changelog({"1.0.1"}));
        server->route("/v1.0.1/CHANGELOG.md", [](const auto&) {
            FakeHttpServer::Response endless;
            endless.body = "x";
            endless.streamIntervalMs = 10;
            return endless;
        });
        updater->setNotesTimeout(200);
        updater->start(0);
        QTRY_COMPARE(updater->state(), Updater::Ready);
        QCOMPARE(notes(), QStringList());
    }
    void installsWhateverIsWrongWithItsChanges_data() {
        QTest::addColumn<int>("problem");
        QTest::newRow("missing") << 0;
        QTest::newRow("damaged") << 1;
        QTest::newRow("cut off") << 2;
        QTest::newRow("too large") << 3;
        QTest::newRow("of another version") << 4;
        QTest::newRow("not a changelog") << 5;
    }
    void installsWhateverIsWrongWithItsChanges() {
        QFETCH(int, problem);
        const QByteArray good = changelog({"1.0.1", "1.0.0"});
        release("1.0.1", true, problem == 3 ? good + QByteArray(2 * 1024 * 1024, 'x') : problem == 4 ? changelog({"1.0.0"})
                                             : problem == 5 ? QByteArray("\xff\xfe\0 ##", 6) : good);
        const QString path = "/v1.0.1/CHANGELOG.md";
        if (problem == 0) server->routeStatic(path, 404, "Download not found");
        if (problem == 1) server->routeStatic(path, 200, good + "x");
        if (problem == 2) server->route(path, [good](const auto&) {
            FakeHttpServer::Response cut;
            cut.body = good;
            cut.cutAfter = 30;
            return cut;
        });
        updater->start(0);
        QTRY_COMPARE(updater->state(), Updater::Ready);
        QVERIFY(paths().contains(path));
        QCOMPARE(installer->calls, QStringList{"patch 1.0.1 a patch to 1.0.1"});
        QCOMPARE(notes(), QStringList());
    }
    void switchingOffWhileTheChangesArrive() {
        release("1.0.1", true, changelog({"1.0.1"}));
        server->route("/v1.0.1/CHANGELOG.md", [](const auto&) {
            FakeHttpServer::Response endless;
            endless.body = "x";
            endless.streamIntervalMs = 10;
            return endless;
        });
        updater->start(0);
        QTRY_VERIFY(paths().contains("/v1.0.1/CHANGELOG.md"));
        settings->setAutomaticUpdates(false);
        QTRY_COMPARE(updater->state(), Updater::Idle);
        QCOMPARE(installer->calls, QStringList());
        QCOMPARE(settings->lastUpdateCheck(), 0);
    }
    void fallsBackToTheWholeFile_data() {
        QTest::addColumn<int>("problem");
        QTest::newRow("no patch from this version") << 0;
        QTest::newRow("patch does not fit") << 1;
        QTest::newRow("patch damaged") << 2;
        QTest::newRow("patch missing") << 3;
    }
    void fallsBackToTheWholeFile() {
        QFETCH(int, problem);
        release("1.0.1", problem != 0);
        installer->badPatch = problem == 1;
        const QString patch = "/v1.0.1/Rill-1.0.1-from-1.0.0.patch";
        if (problem == 2) server->routeStatic(patch, 200, "a patch to 1.0.2");
        if (problem == 3) server->routeStatic(patch, 404, "Download not found");
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Ready);
        QCOMPARE(installer->calls.last(), "full 1.0.1 all of 1.0.1");
        QCOMPARE(installer->calls.size(), problem == 1 ? 2 : 1);
    }
    void refusesWhatIsNotSigned_data() {
        QTest::addColumn<int>("problem");
        QTest::newRow("wrong signature") << 0;
        QTest::newRow("another version's list") << 1;
        QTest::newRow("damaged download") << 2;
        QTest::newRow("installation fails") << 3;
    }
    void refusesWhatIsNotSigned() {
        QFETCH(int, problem);
        release("1.0.1", false);
        if (problem == 0) server->routeStatic("/v1.0.1/SHA256SUMS.sig", 200, "signed " + sha256("other"));
        if (problem == 1) {
            // An old list with its valid signature under a new number.
            const QByteArray old = sha256("all of 1.0.0") + "  Rill-1.0.0.bin\n";
            server->routeStatic("/v1.0.1/SHA256SUMS", 200, old);
            server->routeStatic("/v1.0.1/SHA256SUMS.sig", 200, "signed " + sha256(old));
        }
        if (problem == 2) server->routeStatic("/v1.0.1/Rill-1.0.1.bin", 200, "all of 1.0.2");
        installer->broken = problem == 3;
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Cannot install Rill 1.0.1"));
        updater->start(0);
        QTRY_COMPARE(updater->state(), Updater::Failed);
        QCOMPARE(updater->version(), "1.0.1");
        QCOMPARE(installer->calls.size(), problem == 3 ? 1 : 0);
        QVERIFY(!QFile::exists(installer->downloadPath()));
        // What does not work on this system is not downloaded again every day, but on request and after a week.
        if (problem == 3) {
            const qsizetype calls = installer->calls.size();
            settings->setLastUpdateCheck(0);
            create();
            server->requests.clear();
            QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Cannot install Rill 1.0.1"));
            updater->start(0);
            QTRY_COMPARE(updater->state(), Updater::Failed);
            QVERIFY(!paths().contains("/v1.0.1/Rill-1.0.1.bin"));
            QCOMPARE(installer->calls.size(), calls);
            QVERIFY(settings->lastUpdateCheck() > 0);
            QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Cannot install Rill 1.0.1"));
            updater->check();
            QTRY_VERIFY(paths().contains("/v1.0.1/Rill-1.0.1.bin"));
            QTRY_COMPARE(updater->state(), Updater::Failed);
            settings->setFailedUpdate("1.0.1", QDateTime::currentSecsSinceEpoch() - 8 * 24 * 60 * 60);
            settings->setLastUpdateCheck(0);
            create();
            server->requests.clear();
            QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Cannot install Rill 1.0.1"));
            updater->start(0);
            QTRY_VERIFY(paths().contains("/v1.0.1/Rill-1.0.1.bin"));
            QTRY_COMPARE(updater->state(), Updater::Failed);
            create();
        } else {
            QCOMPARE(settings->failedUpdate(), QString());
        }
        // The next good release still arrives.
        release("1.0.2");
        installer->broken = false;
        updater->start(0);
        settings->setLastUpdateCheck(0);
        QTRY_COMPARE(updater->state(), Updater::Ready);
        QCOMPARE(updater->version(), "1.0.2");
    }
    void aLostConnectionIsNotAFailure() {
        release("1.0.1");
        for (const QString& name : {QStringLiteral("Rill-1.0.1.bin"), QStringLiteral("Rill-1.0.1-from-1.0.0.patch")})
            server->route("/v1.0.1/" + name, [](const auto&) {
                FakeHttpServer::Response cut;
                cut.body = "all of 1.0.1";
                cut.cutAfter = 4;
                return cut;
            });
        updater->start(0);
        QTRY_VERIFY(paths().contains("/v1.0.1/Rill-1.0.1.bin"));
        QTRY_COMPARE(updater->state(), Updater::Idle);
        QCOMPARE(installer->calls, QStringList());
        QCOMPARE(settings->lastUpdateCheck(), 0);       // tried again today
        QCOMPARE(settings->failedUpdate(), QString());
        QVERIFY(!QFile::exists(installer->downloadPath()));
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Offline);
        release("1.0.1");
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Ready);
    }
    void followsARedirectWithoutAHost() {
        release("1.0.1");
        server->routeStatic("/latest/SHA256SUMS", 302, {}, {{"Location", "/v1.0.1/SHA256SUMS"}});
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Ready);
    }
    void neverGoesBack() {
        release("1.0.0");
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Current);
        release("0.9.9");
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Current);
        // Another process already installed it.
        release("1.0.1");
        installer->there = "1.0.1";
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Ready);
        QCOMPARE(installer->calls, QStringList());
    }
    void offlineIsQuietUnlessAsked() {
        server->routeStatic("/latest/SHA256SUMS", 502, "Download unavailable");
        updater->start(0);
        QTRY_COMPARE(server->requests.size(), 1);
        QTRY_COMPARE(updater->state(), Updater::Idle);
        QCOMPARE(settings->lastUpdateCheck(), 0);       // tried again soon
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Offline);
        // An update that is ready stays ready.
        release("1.0.1");
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Ready);
        server->routeStatic("/latest/SHA256SUMS", 502, "Download unavailable");
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Ready);
        QCOMPARE(updater->version(), "1.0.1");
    }
    void onlyAnnouncesWhenSwitchedOff() {
        settings->setAutomaticUpdates(false);
        release("1.0.1");
        updater->start(0);
        QTest::qWait(100);
        QCOMPARE(server->requests.size(), 0);
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Available);
        QVERIFY(updater->canInstall());
        QCOMPARE(installer->calls, QStringList());
        updater->install();
        QTRY_COMPARE(updater->state(), Updater::Ready);
        // The switch looks for a version at once.
        release("1.0.2");
        settings->setAutomaticUpdates(true);
        QTRY_COMPARE(updater->version(), "1.0.2");
        QTRY_COMPARE(updater->state(), Updater::Ready);
    }
    void switchingOffStopsADownload() {
        release("1.0.1", false);
        server->route("/v1.0.1/Rill-1.0.1.bin", [](const auto&) {
            FakeHttpServer::Response endless;
            endless.body = "x";
            endless.streamIntervalMs = 10;
            return endless;
        });
        updater->start(0);
        QTRY_COMPARE(updater->state(), Updater::Downloading);
        QTRY_VERIFY(paths().contains("/v1.0.1/Rill-1.0.1.bin"));
        settings->setAutomaticUpdates(false);
        QTRY_COMPARE(updater->state(), Updater::Idle);
        QVERIFY(!QFile::exists(installer->downloadPath()));
    }
    void saysWhenItCannotReplaceItself() {
        installer->canWrite = false;
        release("1.0.1");
        updater->start(0);
        QTRY_COMPARE(updater->state(), Updater::Available);
        QVERIFY(!updater->canInstall());
        updater->install();
        QCOMPARE(updater->state(), Updater::Available);
        QCOMPARE(installer->calls, QStringList());
    }
    void oneProcessInstallsAtATime() {
        release("1.0.1");
        QLockFile other(installer->lockFile());
        QVERIFY(other.lock());
        updater->start(0);
        QTRY_VERIFY(paths().contains("/v1.0.1/SHA256SUMS.sig"));
        QTRY_COMPARE(updater->state(), Updater::Idle);
        QCOMPARE(installer->calls, QStringList());
        QCOMPARE(settings->lastUpdateCheck(), 0);
        other.unlock();
        updater->check();
        QTRY_COMPARE(updater->state(), Updater::Ready);
        QVERIFY(other.tryLock());
    }
    void restartWaitsForTheFeeds() {
        installer->staged = "1.0.1";
        installer->canReopen = false;                   // a real one would end the test
        settings->setAutomaticUpdates(false);
        updater->start(60000);
        QTRY_COMPARE(updater->state(), Updater::Ready);
        bool busy = true;
        updater->setBusy([&busy] { return busy; });
        updater->restart();
        QVERIFY(updater->restarting());
        QCOMPARE(installer->calls, QStringList());
        updater->resume();
        QCOMPARE(installer->calls, QStringList());
        busy = false;
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("cannot start again"));
        updater->resume();
        QCOMPARE(installer->calls, QStringList{"reopen --db /x y.db"});
        QCOMPARE(updater->state(), Updater::Ready);
        QVERIFY(!updater->restarting());
        // Only one copy is started, even if quitting takes a while.
        installer->calls.clear();
        installer->canReopen = true;
        updater->restart();
        updater->resume();
        QCOMPARE(installer->calls.size(), 1);
    }
    void anUnfinishedNewerVersionKeepsTheReadyOne_data() {
        QTest::addColumn<bool>("download");
        QTest::newRow("quit during a check") << false;
        QTest::newRow("quit during a download") << true;
    }
    void anUnfinishedNewerVersionKeepsTheReadyOne() {
        QFETCH(bool, download);
        installer->staged = "1.0.1";
        updater->start(60000);
        QTRY_COMPARE(updater->state(), Updater::Ready);
        release("1.0.2", false);
        server->route(download ? "/v1.0.2/Rill-1.0.2.bin" : "/latest/SHA256SUMS", [](const auto&) {
            FakeHttpServer::Response endless;
            endless.body = "x";
            endless.streamIntervalMs = 10;
            return endless;
        });
        updater->check();
        if (download) QTRY_VERIFY(QFile::exists(installer->downloadPath()));
        QCOMPARE(updater->state(), download ? Updater::Downloading : Updater::Checking);
        quit();
        QCOMPARE(installer->calls, QStringList{"finish 1.0.1"});
        QVERIFY(!QFile::exists(installer->downloadPath()));
        QLockFile other(installer->lockFile());
        QVERIFY(other.tryLock());
    }
    void saysThatItCannotWork() {
        // Without a caches folder an update never works, which is not the same as another Rill at work.
        QVERIFY(QFile(dir->filePath("rill.conf")).open(QIODevice::ReadWrite));
        installer->noCaches = true;
        create();
        release("1.0.1");
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("cannot write in the caches folder"));
        updater->start(0);
        QTRY_COMPARE(updater->state(), Updater::Failed);
        QVERIFY(settings->lastUpdateCheck() > 0);
    }
    void anErrorAsRillQuitsIsShownAtTheNextStart() {
        installer->staged = "1.0.1";
        installer->finishError = "not permitted";
        settings->setLastUpdateCheck(QDateTime::currentSecsSinceEpoch());
        updater->start(60000);
        QTRY_COMPARE(updater->state(), Updater::Ready);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Cannot install Rill 1.0.1 - not permitted"));
        quit();
        QCOMPARE(settings->lastUpdateCheck(), 0);
    }
    void quittingInstallsOnlyWhatIsWanted() {
        installer->staged = "1.0.1";
        updater->start(60000);
        QTRY_COMPARE(updater->state(), Updater::Ready);
        settings->setAutomaticUpdates(false);
        quit();
        QCOMPARE(installer->calls, QStringList());
        settings->setAutomaticUpdates(true);
        QTRY_COMPARE(updater->state(), Updater::Ready);
        quit();
        QCOMPARE(installer->calls, QStringList{"finish 1.0.1"});
    }
};

QTEST_GUILESS_MAIN(TestUpdater)
#include "tst_updater.moc"
