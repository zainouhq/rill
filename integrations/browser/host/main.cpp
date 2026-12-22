// rill-browser-host: the native messaging host of Rill's browser extension (docs/browser.md).
//
// A browser starts it for each saved tab, writes one request with the tab's address and reads one reply.
// It runs `rill save --stdin --json`, the documented command line, and never opens the library itself. The
// address goes to Rill's standard input: any user can list a process's arguments.
// Browsers add their own arguments (Chromium the extension's origin, Firefox the manifest and add-on ID).
// Options of its own come first, from the launcher that install.sh writes (--rill, --db) or one written by
// hand:
//   --rill PATH       the Rill to run; by default the one installed beside this host
//   --db PATH         a library other than Rill's default
//   --timeout SECONDS passed on to `rill save` (1-600), which otherwise waits up to 120 seconds
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <cstdio>
#include <sys/mman.h>
#include <unistd.h>
#include "NativeHost.h"

using namespace rill::browserhost;

namespace {
bool readExactly(char* data, size_t size) { return std::fread(data, 1, size, stdin) == size; }

int reply(const QJsonObject& message) {
    const QByteArray bytes = frame(message);
    const bool ok = std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stdout) == size_t(bytes.size());
    return ok && std::fflush(stdout) == 0 ? 0 : 1;
}

// The path of a file in memory that holds the address, for Rill's standard input. Empty: errno says why.
// Written before Rill starts, so a browser that stops this host at any moment cannot leave Rill with part
// of an address, as a pipe filled afterwards could.
QString addressFile(const QByteArray& address) {
    const int fd = ::memfd_create("rill-address", MFD_CLOEXEC);
    if (fd < 0 || ::write(fd, address.constData(), size_t(address.size())) != address.size()) return {};
    return QStringLiteral("/proc/self/fd/%1").arg(fd);   // QProcess opens it anew, so Rill reads from the start
}

// Rill is installed at a fixed place relative to this host (RILL_RELATIVE_PATH, from the install layout).
QString installedRill() { return QDir::cleanPath(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral(RILL_RELATIVE_PATH))); }
}

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    QString rill = installedRill(), db;
    int timeout = 0;
    const QStringList arguments = QCoreApplication::arguments();
    for (qsizetype i = 1; i + 1 < arguments.size(); i += 2) {
        const QString& option = arguments.at(i);
        const QString& value = arguments.at(i + 1);
        if (option == u"--rill") rill = value;
        else if (option == u"--db") db = value;
        else if (option == u"--timeout") timeout = qBound(0, value.toInt(), 600);   // Rill's range; 0: its default
        else break;   // the browser's own arguments
    }

    quint32 length = 0;
    if (!readExactly(reinterpret_cast<char*>(&length), sizeof length)) return 1;   // nothing to answer
    if (length > MaxRequestSize) return reply(failure(Error::BadRequest, QStringLiteral("The request is too large.")));
    QByteArray message(qsizetype(length), Qt::Uninitialized);
    if (length && !readExactly(message.data(), length)) return 1;

    QJsonObject error;
    const auto url = parseRequest(message, error);
    if (!url) return reply(error);

    // Missing, moved or not executable: say where the host looked.
    if (const QFileInfo program(rill); !program.isFile() || !program.isExecutable()) return reply(failure(Error::NoRill, rill));

    const QString input = addressFile(url->toUtf8());
    if (input.isEmpty()) return reply(failure(Error::Failed, qt_error_string()));

    QStringList args{QStringLiteral("save"), QStringLiteral("--json"), QStringLiteral("--stdin")};
    if (!db.isEmpty()) args << QStringLiteral("--db") << db;
    if (timeout > 0) args << QStringLiteral("--timeout") << QString::number(timeout);

    // Never deleted: deleting a QProcess kills it, and a save that outlasts our wait should still finish.
    auto* process = new QProcess;
    process->setProgram(rill);
    process->setArguments(args);
    process->setStandardInputFile(input);   // the browser's pipe is ours alone
    // A browser stops its host when the popup closes (Firefox sends SIGTERM). The save runs in its own
    // session, so it finishes regardless, and a reply nobody reads cannot kill it with SIGPIPE. Only this
    // host keeps the browser's pipes, so the browser sees the reply end when the host exits.
    process->setUnixProcessParameters(QProcess::UnixProcessFlag::CreateNewSession | QProcess::UnixProcessFlag::IgnoreSigPipe
                                      | QProcess::UnixProcessFlag::CloseFileDescriptors);
    process->start();

    RillResult result;
    if (!process->waitForStarted(10'000)) {
        result.started = false;
        result.startError = process->errorString();
    } else if (!process->waitForFinished(((timeout > 0 ? timeout : 120) + 15) * 1000)) {
        result.timedOut = true;
    } else {
        result.crashed = process->exitStatus() == QProcess::CrashExit;
        result.exitCode = process->exitCode();
        result.out = process->readAllStandardOutput();
        result.err = process->readAllStandardError();
    }
    return reply(replyFor(result));
}
