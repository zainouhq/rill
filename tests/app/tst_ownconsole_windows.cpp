#include "OwnConsole.h"
#include <QProcess>
#include <QTest>

// The test starts itself with a console of its own, as Windows did for Rill before 24H2.
class TestOwnConsole : public QObject {
    Q_OBJECT
    static int start(QProcess& process, bool redirected) {
        process.setCreateProcessArgumentsModifier([redirected](QProcess::CreateProcessArguments* create) {
            create->flags = (create->flags & ~DWORD(CREATE_NO_WINDOW)) | CREATE_NEW_CONSOLE;
            create->startupInfo->dwFlags |= STARTF_USESHOWWINDOW;
            create->startupInfo->wShowWindow = SW_HIDE;
            if (!redirected) create->startupInfo->dwFlags &= ~DWORD(STARTF_USESTDHANDLES);
        });
        process.start(QCoreApplication::applicationFilePath(), {"--leave"});
        return process.waitForFinished() ? process.exitCode() : -1;
    }

private slots:
    void leavesNoClosedHandles() {
        QProcess process;
        QCOMPARE(start(process, false), 0);
    }
    void keepsRedirectedOutput() {
        QProcess process;
        QCOMPARE(start(process, true), 0);
        QCOMPARE(process.readAllStandardOutput(), "output");
        QCOMPARE(process.readAllStandardError(), "error");
    }
};

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    if (app.arguments().value(1) == u"--leave") {
        DWORD id;
        if (GetConsoleProcessList(&id, 1) != 1) return 1;
        leaveOwnConsole();
        if (GetConsoleProcessList(&id, 1)) return 2;
        for (const DWORD name : {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE})
            if (GetFileType(GetStdHandle(name)) == FILE_TYPE_UNKNOWN) return 3;
        return std::fputs("output", stdout) < 0 || std::fflush(stdout) || std::fputs("error", stderr) < 0 || std::fflush(stderr) ? 4 : 0;
    }
    TestOwnConsole test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_ownconsole_windows.moc"
