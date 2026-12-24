// Stands in for rill.exe and for Rill's installer in tst_windowsinstaller. Its version is in version.txt beside it.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTextStream>
#include <QThread>

static QString read(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

static bool write(const QString& path, const QString& text) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(text.toUtf8()) >= 0;
}

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    const QStringList arguments = app.arguments().sliced(1);
    const QString here = QCoreApplication::applicationDirPath(), version = read(here + "/version.txt");
    if (arguments == QStringList{"--version"}) {
        if (version == u"silent") QThread::sleep(30);
        QTextStream(stdout) << "rill " << version << '\n';
        return 0;
    }
    if (arguments == QStringList{"/S", "/PREPARE"}) {
        const QString bin = here + "/part/bin";
        if (version.isEmpty() || !QDir().mkpath(bin)) return 2;
        if (version == u"slow") QThread::sleep(30);
        return QFile::copy(app.applicationFilePath(), bin + "/rill.exe") && write(bin + "/version.txt", version) ? 0 : 2;
    }
    if (arguments.value(0) == u"--wait") {      // runs until its input ends
        QTextStream(stdout) << "waiting" << Qt::endl;
        QTextStream(stdin).readAll();
        return 0;
    }
    // Opened after an update: leave the arguments for the test.
    return write(here + "/opened.part", arguments.join('\n')) && QFile::rename(here + "/opened.part", here + "/opened.txt") ? 0 : 1;
}
