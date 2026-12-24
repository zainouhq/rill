#include "update/Patch.h"
#include "update/Run.h"
#include "update/Signature.h"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>

class TestUpdatePatch : public QObject {
    Q_OBJECT
    QTemporaryDir dir;
    QString at(const QString& path) const { return dir.filePath(path); }
    static void write(const QString& path, const QByteArray& data, bool program = false) {
        QVERIFY(QDir().mkpath(QFileInfo(path).path()));
        QFile::remove(path);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(data) == data.size());
        auto permissions = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther;
        if (program) permissions |= QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther;
        QVERIFY(file.setPermissions(permissions));
    }
    static QByteArray read(const QString& path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("missing");
    }
    static QByteArray noise(int size, quint32 seed) {
        QByteArray data(size, Qt::Uninitialized);
        QRandomGenerator generator(seed);
        for (char& c : data) c = char(generator.generate());
        return data;
    }
    // Every path with its kind, permissions and content.
    static QStringList listing(const QString& root) {
        QStringList all;
        QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QFileInfo info(it.next());
            const QString what = info.isSymLink() ? "-> " + info.readSymLink()
                               : info.isDir()     ? QStringLiteral("folder")
                                                  : QString::number(info.permissions(), 16) + ' ' + read(info.filePath()).toHex();
            all << QDir(root).relativeFilePath(info.filePath()) + ' ' + what;
        }
        all.sort();
        return all;
    }

private slots:
    void init() {
        QVERIFY(dir.isValid());
        for (const QString& name : QDir(dir.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
            if (QFileInfo(at(name)).isDir()) QVERIFY(QDir(at(name)).removeRecursively());
            else QVERIFY(QFile::remove(at(name)));
        }
    }

    void aFile() {
        QByteArray data = noise(5'000'000, 1);
        write(at("old"), data, true);
        data.insert(1'000'000, "something new");         // everything after it moves
        data.replace(4'000'000, 1000, noise(1000, 2));
        write(at("new"), data, true);
        QCOMPARE(makePatch(at("old"), at("new"), at("patch")), QString());
        QVERIFY(QFileInfo(at("patch")).size() < 20'000);
        QCOMPARE(applyPatch(at("old"), at("patch"), at("made")), QString());
        QVERIFY(read(at("made")) == data);
        QVERIFY(QFileInfo(at("made")).isExecutable());
        QCOMPARE(read(at("old")).size(), 5'000'000);
    }
    void aFolder() {
        const QByteArray engine = noise(2'000'000, 3);
        write(at("old/Contents/engine"), engine, true);
        write(at("old/Contents/same"), "same", true);
        write(at("old/Contents/gone"), "gone");
        write(at("old/Contents/becomes-folder"), "file");
        write(at("old/Contents/folder/becomes-file/x"), "x");
        write(at("old/Contents/lib/A/lib"), "library");
        QVERIFY(QFile::link("A", at("old/Contents/lib/Current")));
        write(at("new/Contents/engine"), engine + "!", true);
        write(at("new/Contents/same"), "same");          // only its permissions change
        write(at("new/Contents/empty"), "");
        write(at("new/Contents/.hidden"), "hidden");
        write(at("new/Contents/becomes-folder/x"), "x");
        write(at("new/Contents/folder/becomes-file"), "file");
        write(at("new/Contents/lib/B/lib"), "library");
        QVERIFY(QFile::link("B", at("new/Contents/lib/Current")));
        QVERIFY(QFile::link("../nowhere", at("new/Contents/dangling")));
        QVERIFY(QDir().mkpath(at("new/Contents/nothing in here")));
        const QString before = QDir::currentPath();
        QVERIFY(QDir::setCurrent(dir.path()));
        QCOMPARE(makePatch("old", "new", "patch"), QString());
        QVERIFY(QFileInfo(at("patch")).size() < 20'000);
        QCOMPARE(applyPatch("old/", "patch", "made"), QString());
        QVERIFY(QDir::setCurrent(before));
        QCOMPARE(listing(at("made")), listing(at("new")));
        // Not over something that exists.
        QVERIFY(!applyPatch(at("old"), at("patch"), at("made")).isEmpty());
    }
    // macOS checks the pages of a program as it runs, which reading its content does not show.
    void aProgramThatRuns() {
        QFile self(QCoreApplication::applicationFilePath());
        QVERIFY(self.open(QIODevice::ReadOnly));
        const QByteArray program = self.readAll();
        write(at("new"), program, true);
        write(at("old"), program.first(program.size() / 2) + "changed" + program.sliced(program.size() / 2), true);
        QCOMPARE(makePatch(at("old"), at("new"), at("patch")), QString());
        QCOMPARE(applyPatch(at("old"), at("patch"), at("made")), QString());
        const std::atomic<bool> never = false;
        QString output;
        QVERIFY(runProgram(at("made"), {"-functions"}, never, &output));
        QVERIFY(output.contains("aProgramThatRuns"));
    }
    void refusesWhatDoesNotFit() {
        write(at("old"), noise(100'000, 4));
        write(at("new"), noise(100'000, 4) + "new");
        write(at("other"), noise(100'000, 5));
        QCOMPARE(makePatch(at("old"), at("new"), at("patch")), QString());
        QVERIFY(!applyPatch(at("other"), at("patch"), at("a")).isEmpty());
        QVERIFY(!applyPatch(at("missing"), at("patch"), at("b")).isEmpty());
        QVERIFY(!applyPatch(at("old"), at("old"), at("c")).isEmpty());
        const QByteArray whole = read(at("patch"));
        for (int size : {0, 4, 9, 20, int(whole.size()) - 1}) {
            write(at("cut"), whole.first(size));
            QFile::remove(at("d"));
            QVERIFY2(!applyPatch(at("old"), at("cut"), at("d")).isEmpty(), qPrintable(QString::number(size)));
        }
        std::atomic<bool> cancelled = true;
        QVERIFY(!applyPatch(at("old"), at("patch"), at("e"), &cancelled).isEmpty());
    }
    void leavesTheFolderAlone_data() {
        QTest::addColumn<QString>("path");
        for (const char* path : {"../outside", "/tmp/outside", "a/../../outside", "..", ""}) QTest::newRow(path) << path;
    }
    void leavesTheFolderAlone() {
        QFETCH(QString, path);
        QFile file(at("patch"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QDataStream out(&file);
        out.setVersion(QDataStream::Qt_6_0);
        out << quint32(0x52494c31) << quint32(2) << QString(".") << quint8(0) << path << quint8(0);
        file.close();
        QVERIFY(QDir().mkpath(at("old")));
        QVERIFY(applyPatch(at("old"), at("patch"), at("made")).startsWith("the patch is damaged"));
    }
    void warningsDoNotHideTheVersion() {
        write(at("program"), "#!/bin/sh\necho 'a library warns' >&2\necho \"rill 1.0.1\"\n", true);
        write(at("broken"), "#!/bin/sh\necho \"rill 1.0.1\"\nexit 1\n", true);
        std::atomic<bool> cancelled = false;
        QCOMPARE(versionOf(at("program"), cancelled), "1.0.1");
        QCOMPARE(versionOf(at("broken"), cancelled), QString());
        QCOMPARE(versionOf(at("absent"), cancelled), QString());
        cancelled = true;
        QElapsedTimer time;
        time.start();
        write(at("slow"), "#!/bin/sh\nexec sleep 30\n", true);
        QCOMPARE(versionOf(at("slow"), cancelled), QString());
        QVERIFY(time.elapsed() < 5000);
    }
    // Checking a signature or copying an app takes longer than one look at whether Rill is quitting.
    void slowPrograms() {
        std::atomic<bool> cancelled = false;
        QString output;
        QVERIFY(runProgram("/bin/sh", {"-c", "sleep 0.5; echo done; echo warning >&2"}, cancelled, &output));
        QCOMPARE(output, "done");
        QVERIFY(!runProgram("/bin/sh", {"-c", "sleep 0.5; exit 1"}, cancelled));
        QVERIFY(!runProgram("/bin/sh", {"-c", "sleep 0.5; kill -9 $$"}, cancelled));
        QVERIFY(!runProgram("/nonexistent/program", {}, cancelled));
        cancelled = true;
        QVERIFY(!runProgram("/bin/sleep", {"30"}, cancelled));
    }
    // A signature that openssl made, as scripts/assemble-release.sh does.
    void signatures() {
        const QByteArray key = "MCowBQYDK2VwAyEA11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=";
        // RFC 8032, test 1: this key and an empty message.
        const QByteArray signature = QByteArray::fromHex("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555"
                                                         "fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
        QCOMPARE(signature.size(), 64);
        QVERIFY(isSigned("", signature, key));
        QVERIFY(!isSigned("x", signature, key));
        QVERIFY(!isSigned("", signature.first(63), key));
        QVERIFY(!isSigned("", QByteArray(64, 0), key));
        QVERIFY(!isSigned("", {}, key));
        QVERIFY(!isSigned("", signature, {}));
        QVERIFY(!isSigned("", signature, "MCowBQYDK2VwAyEAbX4XnbsNAG5+GOXJNJAkUApm6ODZzXB5Gf/+7s7b9+4="));
        QVERIFY(!isSigned("", signature, QByteArray::fromBase64(key).last(32).toBase64()));
    }
};

QTEST_GUILESS_MAIN(TestUpdatePatch)
#include "tst_updatepatch.moc"
