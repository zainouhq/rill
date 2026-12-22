// The browser host (integrations/browser/host) as a browser runs it: one framed request on standard input,
// one framed reply on standard output. A fake Rill records what the host asks it to do.
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <cstring>
#include <csignal>
#include <unistd.h>
#include "NativeHost.h"

using namespace rill::browserhost;

namespace {
QByteArray framed(const QByteArray& json) {
    const quint32 length = quint32(json.size());
    QByteArray bytes(sizeof length, Qt::Uninitialized);
    std::memcpy(bytes.data(), &length, sizeof length);
    return bytes + json;
}

QByteArray request(const QString& url) {
    return QJsonDocument(QJsonObject{{"version", 1}, {"url", url}}).toJson(QJsonDocument::Compact);
}

// Reads one framed reply; empty when there was none.
QJsonObject unframe(const QByteArray& bytes) {
    if (bytes.size() < 4) return {};
    quint32 length = 0;
    std::memcpy(&length, bytes.constData(), sizeof length);
    if (bytes.size() != qsizetype(4 + length)) return {{"unframed", QString::fromUtf8(bytes)}};
    return QJsonDocument::fromJson(bytes.mid(4)).object();
}
}

class TestBrowserHost : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    QString m_rill;

    QString path(const QString& name) const { return m_dir.filePath(name); }
    QByteArray read(const QString& name) const {
        QFile f(path(name));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }

    // Runs the host like a browser: Chromium's argument after the host's own options.
    QJsonObject run(const QByteArray& input, const QString& mode, QStringList options = {}, int* exitCode = nullptr) {
        QProcess host;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("FAKE_RILL_MODE", mode);
        env.insert("FAKE_RILL_DIR", m_dir.path());
        host.setProcessEnvironment(env);
        if (!options.contains("--rill")) options.prepend(m_rill), options.prepend("--rill");
        host.start(RILL_BROWSER_HOST, options << "chrome-extension://defnchfghchileojeakfgljbkcclmgco/");
        if (!host.waitForStarted()) return {{"start", false}};
        host.write(input);
        host.closeWriteChannel();
        if (!host.waitForFinished(60000)) return {{"finished", false}};
        if (exitCode) *exitCode = host.exitCode();
        return unframe(host.readAllStandardOutput());
    }

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        m_rill = path("rill");
        // The fake records its arguments (one per line) and standard input, then answers as FAKE_RILL_MODE says.
        QVERIFY(QFile::copy(QStringLiteral(FAKE_RILL), m_rill));
        QVERIFY(QFile::setPermissions(m_rill, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    }

    void init() {
        for (const auto& name : {"args", "stdin", "session", "finished"}) QFile::remove(path(name));
    }

    void savesAndRelaysTheAcknowledgement_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("extracted");
        QTest::addColumn<QString>("id");
        QTest::addColumn<QString>("detail");
        QTest::newRow("extracted") << "extracted" << true << "7" << QString();   // WebEngine noise is no warning
        QTest::newRow("link only") << "link" << false << "8" << "Saved the link only: Network error 3";
        QTest::newRow("kept earlier copy") << "kept" << true << "9" << "Kept the earlier copy: Network error 1";
        QTest::newRow("a stray line before the answer") << "chatty" << true << "6" << QString();
    }
    void savesAndRelaysTheAcknowledgement() {
        QFETCH(QString, mode);
        QFETCH(bool, extracted);
        QFETCH(QString, id);
        QFETCH(QString, detail);
        int exitCode = -1;
        const auto reply = run(framed(request("https://example.org/post")), mode, {}, &exitCode);
        QCOMPARE(exitCode, 0);
        QCOMPARE(reply.value("version").toInt(), 1);
        QCOMPARE(reply.value("ok").toBool(), true);
        QCOMPARE(reply.value("id").toString(), id);
        QCOMPARE(reply.value("extracted").toBool(), extracted);
        QCOMPARE(reply.value("detail").toString(), detail);
    }

    // Other users can read a process's arguments (ps): the address goes to Rill's standard input instead.
    void keepsTheAddressOutOfTheArguments() {
        const QString url = QString::fromUtf8("https://bücher.example/čaj?q=ü&x='a'#frag");
        const auto reply = run(framed(request(url)), "extracted", {"--db", "/tmp/a library's.db", "--timeout", "45"});
        QVERIFY2(reply.value("ok").toBool(), qPrintable(QJsonDocument(reply).toJson()));
        QCOMPARE(QString::fromUtf8(read("args")),
                 QStringLiteral("save\n--json\n--stdin\n--db\n/tmp/a library's.db\n--timeout\n45\n"));
        // The address and nothing else from the browser's pipe, in a session of its own.
        QCOMPARE(QString::fromUtf8(read("stdin")), url);
        QVERIFY(read("session").trimmed().toLongLong() > 0);
        QVERIFY(read("session").trimmed().toLongLong() != qint64(getsid(0)));
    }

    // Rill accepts 1 to 600 seconds: anything else would make it refuse the command.
    void keepsTheTimeoutInRillsRange_data() {
        QTest::addColumn<QString>("given");
        QTest::addColumn<QByteArray>("passed");
        QTest::newRow("in range") << "45" << QByteArray("--timeout\n45\n");
        QTest::newRow("an hour") << "3600" << QByteArray("--timeout\n600\n");
        QTest::newRow("beyond an int") << "100000000000" << QByteArray();
        QTest::newRow("above the range") << "601" << QByteArray("--timeout\n600\n");
        QTest::newRow("negative") << "-5" << QByteArray();
        QTest::newRow("not a number") << "soon" << QByteArray();
    }
    void keepsTheTimeoutInRillsRange() {
        QFETCH(QString, given);
        QFETCH(QByteArray, passed);
        QVERIFY(run(framed(request("https://example.org/")), "extracted", {"--timeout", given}).value("ok").toBool());
        QCOMPARE(read("args"), "save\n--json\n--stdin\n" + passed);
    }

    void rejectsWhatIsNotAWebAddressWithoutRunningRill_data() {
        QTest::addColumn<QByteArray>("input");
        QTest::addColumn<QString>("error");
        QTest::newRow("file") << framed(request("file:///etc/passwd")) << Error::NotWeb;
        QTest::newRow("about") << framed(request("about:blank")) << Error::NotWeb;
        QTest::newRow("browser page") << framed(request("chrome://settings/")) << Error::NotWeb;
        QTest::newRow("javascript") << framed(request("javascript:alert(1)")) << Error::NotWeb;
        QTest::newRow("no host") << framed(request("https:///path")) << Error::NotWeb;
        QTest::newRow("line break") << framed(request("https://example.org/a\nb")) << Error::NotWeb;
        QTest::newRow("relative") << framed(request("/post")) << Error::NotWeb;
        QTest::newRow("no address") << framed("{\"version\":1}") << Error::BadRequest;
        QTest::newRow("number") << framed("{\"version\":1,\"url\":7}") << Error::BadRequest;
        QTest::newRow("newer extension") << framed("{\"version\":2,\"url\":\"https://example.org/\"}") << Error::BadRequest;
        QTest::newRow("not json") << framed("https://example.org/") << Error::BadRequest;
        QTest::newRow("array") << framed("[\"https://example.org/\"]") << Error::BadRequest;
    }
    void rejectsWhatIsNotAWebAddressWithoutRunningRill() {
        QFETCH(QByteArray, input);
        QFETCH(QString, error);
        int exitCode = -1;
        const auto reply = run(input, "extracted", {}, &exitCode);
        QCOMPARE(exitCode, 0);
        QCOMPARE(reply.value("ok").toBool(true), false);
        QCOMPARE(reply.value("error").toString(), error);
        QVERIFY(!QFile::exists(path("args")));
    }

    void refusesAnOversizedRequestUnread() {
        QByteArray huge(4, '\0');
        const quint32 length = MaxRequestSize + 1;
        std::memcpy(huge.data(), &length, sizeof length);
        const auto reply = run(huge, "extracted");
        QCOMPARE(reply.value("error").toString(), Error::BadRequest);
        QVERIFY(!QFile::exists(path("args")));
    }

    // Longer than a pipe or one command-line argument holds, the address still arrives whole.
    void refusesAnAddressTooLongToPass() {
        const QString longest = "https://example.org/" + QString(MaxUrlLength - 20, 'a');
        QVERIFY(run(framed(request(longest)), "extracted").value("ok").toBool());
        QCOMPARE(QString::fromUtf8(read("stdin")), longest);
        const auto reply = run(framed(request(longest + 'a')), "extracted");
        QCOMPARE(reply.value("error").toString(), Error::Failed);
        QCOMPARE(reply.value("detail").toString(), "The address is too long to save.");
    }

    void answersNothingToAnIncompleteRequest() {
        int exitCode = 0;
        const auto reply = run(framed(request("https://example.org/")).chopped(3), "extracted", {}, &exitCode);
        QVERIFY(reply.isEmpty());
        QCOMPARE(exitCode, 1);
        QVERIFY(!QFile::exists(path("args")));
    }

    void reportsWhatWentWrong_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<QString>("error");
        QTest::addColumn<QString>("detail");
        QTest::newRow("failed") << "failed" << Error::Failed << "No library at /tmp/x.db. Start Rill once, or import with rill --import FILE.";
        QTest::newRow("noise after the reason") << "noisyfailure" << Error::Failed << "No library at /tmp/x.db.";
        QTest::newRow("Rill gave up waiting") << "timedout" << Error::Timeout << "Timed out after 120 s. Rill may still finish the request.";
        QTest::newRow("Rill ran out of time") << "lockwait" << Error::Failed
                                              << "Timed out after 120 s. The link may be saved without its text: check Read Later, or save again.";
        QTest::newRow("before save, with usage") << "usage" << Error::Unsupported << "Unknown command: save.";
        QTest::newRow("before the command line") << "oldgui" << Error::Unsupported << "Unknown option 'json'.";
        QTest::newRow("garbled") << "garbled" << Error::Unsupported << "Rill answered in a format this host does not know.";
        QTest::newRow("newer output") << "version2" << Error::Unsupported << "Rill answered in a format this host does not know.";
        QTest::newRow("crash") << "crash" << Error::Failed << QString();
    }
    void reportsWhatWentWrong() {
        QFETCH(QString, mode);
        QFETCH(QString, error);
        QFETCH(QString, detail);
        const auto reply = run(framed(request("https://example.org/")), mode);
        QCOMPARE(reply.value("ok").toBool(true), false);
        QCOMPARE(reply.value("error").toString(), error);
        QCOMPARE(reply.value("detail").toString(), detail);
    }

    void namesTheRillItCannotRun() {
        const QString missing = path("missing/rill");
        const auto reply = run(framed(request("https://example.org/")), "extracted", {"--rill", missing});
        QCOMPARE(reply.value("error").toString(), Error::NoRill);
        QCOMPARE(reply.value("detail").toString(), missing);
        QVERIFY(!QFile::exists(path("args")));
        // There, but not a program: also not a Rill to run.
        const QString plain = path("not-executable");
        QFile file(plain);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        QCOMPARE(run(framed(request("https://example.org/")), "extracted", {"--rill", plain}).value("error").toString(), Error::NoRill);
        QCOMPARE(run(framed(request("https://example.org/")), "extracted", {"--rill", m_dir.path()}).value("error").toString(), Error::NoRill);
    }

    void looksForRillBesideItsInstallation() {
        // Built here, the host is not installed: Rill is not where the install layout puts it.
        QProcess host;
        host.start(RILL_BROWSER_HOST, {"chrome-extension://defnchfghchileojeakfgljbkcclmgco/"});
        QVERIFY(host.waitForStarted());
        host.write(framed(request("https://example.org/")));
        host.closeWriteChannel();
        QVERIFY(host.waitForFinished());
        const auto reply = unframe(host.readAllStandardOutput());
        QCOMPARE(reply.value("error").toString(), Error::NoRill);
        QVERIFY(reply.value("detail").toString().endsWith("/bin/rill"));
    }

    // The browser stops the host when the popup closes. The save must still finish.
    void aSaveOutlivesTheHost() {
        QProcess host;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("FAKE_RILL_MODE", "slow");
        env.insert("FAKE_RILL_DIR", m_dir.path());
        host.setProcessEnvironment(env);
        host.start(RILL_BROWSER_HOST, {"--rill", m_rill, "chrome-extension://defnchfghchileojeakfgljbkcclmgco/"});
        QVERIFY(host.waitForStarted());
        host.write(framed(request("https://example.org/")));
        host.closeWriteChannel();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path("session")), 10000);
        ::kill(pid_t(host.processId()), SIGTERM);   // as Firefox does; Chromium closes the pipes
        QVERIFY(host.waitForFinished());
        QCOMPARE(host.exitStatus(), QProcess::CrashExit);
        // Its reply goes nowhere, but the fake writes after it.
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path("finished")), 10000);
        QCOMPARE(read("stdin"), QByteArray("https://example.org/"));
    }

    // A save that outlasts the wait still gets a reply, and is left to finish.
    void repliesWhenRillTakesTooLong() {
        QElapsedTimer timer;
        timer.start();
        int exitCode = -1;
        const auto reply = run(framed(request("https://example.org/")), "hang", {"--timeout", "1"}, &exitCode);
        QCOMPARE(reply.value("error").toString(), Error::Timeout);
        QCOMPARE(exitCode, 0);
        QVERIFY(timer.elapsed() < 25000);
        QVERIFY(QFile::exists(path("args")));
    }

    void framesInNativeByteOrder() {
        const QByteArray bytes = frame(QJsonObject{{"ok", true}});
        quint32 length = 0;
        std::memcpy(&length, bytes.constData(), sizeof length);
        QCOMPARE(qsizetype(length), bytes.size() - 4);
        QCOMPARE(bytes.mid(4), QByteArray("{\"ok\":true}"));
    }

    void clipsLongDiagnostics() {
        RillResult result;
        result.exitCode = 1;
        result.err = QByteArray(5000, 'x') + '\n';
        const auto reply = replyFor(result);
        QCOMPARE(reply.value("detail").toString().size(), MaxDetailLength);
    }

    // Rill is there but would not start (for example a file it cannot execute): the system's reason.
    void reportsWhyRillDidNotStart() {
        RillResult result;
        result.started = false;
        result.startError = "Resource error (fork failure): Argument list too long";
        const auto reply = replyFor(result);
        QCOMPARE(reply.value("error").toString(), Error::Failed);
        QCOMPARE(reply.value("detail").toString(), result.startError);
    }
};

QTEST_GUILESS_MAIN(TestBrowserHost)
#include "tst_browserhost.moc"
