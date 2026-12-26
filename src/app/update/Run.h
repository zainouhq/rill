#pragma once
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QProcess>
#include <atomic>

// Runs a program to its end in a worker thread. Returns whether it succeeded, with what it printed
// on standard output. Libraries and the system print warnings on the other one, which goes to the log.
inline bool runProgram(const QString& program, const QStringList& arguments, const std::atomic<bool>& cancelled,
                       QString* output = nullptr, QDeadlineTimer deadline = QDeadlineTimer::Forever) {
    QProcess process;
    process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    process.setStandardInputFile(QProcess::nullDevice());
    process.start(program, arguments, QIODevice::ReadOnly);
    while (!process.waitForFinished(200)) {
        if (process.state() == QProcess::NotRunning) break;
        if (!cancelled && !deadline.hasExpired()) continue;
        process.kill();
        process.waitForFinished(5000);
        return false;
    }
    if (output) *output = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
    // Not error() alone: it still says Timedout after a program that took longer than one wait above.
    return process.error() != QProcess::FailedToStart && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

// The version a copy of Rill gives, which also shows that it starts on this system.
inline QString versionOf(const QString& program, const std::atomic<bool>& cancelled,
                         QDeadlineTimer deadline = QDeadlineTimer::Forever) {
    QString output;
    if (!runProgram(program, {QStringLiteral("--version")}, cancelled, &output, deadline) || !output.startsWith(QLatin1String("rill "))) return {};
    return output.sliced(5);
}

#ifndef Q_OS_WIN
// Starts `program` once this process has ended.
inline bool startAfterExit(const QString& program, const QStringList& arguments) {
    QProcess process;
    process.setProgram(QStringLiteral("/bin/sh"));
    process.setArguments(QStringList{QStringLiteral("-c"),
                                     QStringLiteral("while kill -0 \"$0\" 2>/dev/null; do sleep 0.1; done; sleep 0.3; exec \"$@\""),
                                     QString::number(QCoreApplication::applicationPid()), program} + arguments);
    // An inherited descriptor would keep the old AppImage mounted, and a session of its own outlives a terminal's.
    process.setUnixProcessParameters(QProcess::UnixProcessFlag::CloseFileDescriptors | QProcess::UnixProcessFlag::CreateNewSession);
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    return process.startDetached();
}
#endif
