// B on Hyprland: who gets the keyboard once the browser is open. The fake hyprctl answers from files that each
// test rewrites, and the link goes to this test instead of a browser.
#include <QtTest>
#include <QDesktopServices>
#include <QSaveFile>
#include <QTemporaryDir>
#include "AppController.h"
#include "Settings.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"

using namespace rill;

namespace {
const char* const kFakeHyprctl = R"(#!/bin/bash
here=${0%/*}
log() { printf '%s\n' "$*" >>"$here/log"; }
mode=
case "$*" in
    "-j clients") reply=clients ;;
    "-j activewindow") reply=active ;;
    "dispatch hl.dsp.focus"*) reply=lua ;;
    "dispatch focuswindow class:rill") reply=classic ;;
    *) exit 3 ;;
esac
text=$(<"$here/active")
[[ $reply == clients ]] && text=$(<"$here/clients")
log "$@"   # after reading, so a test that sees the call can change what the next one gets
[[ -e $here/$reply.mode ]] && mode=$(<"$here/$reply.mode")
case $mode in
    fail) echo "HYPRLAND_INSTANCE_SIGNATURE not set!"; exit 1 ;;
    garbage) echo '[[{"address": '; exit 0 ;;
    hang) echo $$ >"$here/hung.new"; mv "$here/hung.new" "$here/hung"; exec sleep 60 ;;
esac
case $reply in
    clients | active) printf '%s\n' "$text" ;;
    *)  # Rill is active now, or what the test says comes right after this dispatch
        next=$here/after.$(grep -c ^dispatch "$here/log")
        [[ -e $next ]] || next=$here/reader
        cp "$next" "$here/active.new"; mv "$here/active.new" "$here/active"; echo ok ;;
esac
)";

QByteArray window(const char* address, const char* windowClass) {
    return QByteArray(R"({"address": ")") + address + R"(", "class": ")" + windowClass + R"(", "title": "x", "focusHistoryID": 0})";
}
const QByteArray kRill = window("0x1", "rill");
const QByteArray kTerminal = window("0x2", "kitty");
const QByteArray kOldBrowser = window("0x3", "Fakefox");
const QByteArray kNewBrowser = window("0x10", "fakefox");
const QByteArray kRestoredBrowser = window("0x11", "fakefox");
const QByteArray kDeclaredBrowser = window("0x12", "other-class");   // named by StartupWMClass, not by its file
const QByteArray kNewTerminal = window("0x20", "kitty");
const QByteArray kEmptyWorkspace = "{}";
const QString kLink = "https://example.com/a";
}

class tst_browserfocus : public QObject {
    Q_OBJECT
    struct Env {
        QTemporaryDir dir;
        Store store;
        bool opened = store.open(":memory:");
        SyncEngine engine{store};
        Settings settings{dir.filePath("rill.conf")};
        ThemeProvider theme{dir.path()};
        std::unique_ptr<AppController> c = std::make_unique<AppController>(store, engine, settings, theme, nullptr);
        QByteArray path = qgetenv("PATH");
        Env() {
            QDir(dir.path()).mkpath("data/applications");
            write("hyprctl", kFakeHyprctl);
            QFile::setPermissions(dir.filePath("hyprctl"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            write("data/applications/fakefox.desktop", "[Desktop Entry]\nMimeType=text/html;x-scheme-handler/http;x-scheme-handler/https;\n");
            write("data/applications/org.other.Browser.desktop", "[Desktop Entry]\nStartupWMClass=other-class\nMimeType=x-scheme-handler/https;\n");
            write("data/applications/kitty.desktop", "[Desktop Entry]\nMimeType=x-scheme-handler/ssh;\n");
            write("reader", kRill);
            write("active", kRill);
            write("clients", "[" + kRill + "," + kTerminal + "," + kOldBrowser + "]");
            qputenv("PATH", dir.path().toUtf8() + ":" + path);
            qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
            qputenv("XDG_DATA_DIRS", dir.filePath("none").toUtf8());
        }
        ~Env() { qputenv("PATH", path); }
        void write(const QString& name, const QByteArray& text) {
            QSaveFile f(dir.filePath(name));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(text);
            QVERIFY(f.commit());
        }
        QStringList calls(const QString& start = {}) {
            QFile f(dir.filePath("log"));
            if (!f.open(QIODevice::ReadOnly)) return {};
            return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts).filter(QRegularExpression("^" + start));
        }
        int checks() { return int(calls("-j activewindow").size()); }
        int focused() { return int(calls("dispatch").size()); }
        bool checksOnce() {
            const int before = checks();
            return QTest::qWaitFor([&] { return checks() > before; });
        }
        // Rill has given up: hyprctl is not asked anything for several times the pause between checks.
        bool stopped(int ms = 500) {
            const auto before = calls().size();
            return !QTest::qWaitFor([&] { return calls().size() > before; }, ms);
        }
        bool stops() { return QTest::qWaitFor([&] { return stopped(); }, 15000); }
        qint64 hung() {
            QFile f(dir.filePath("hung"));
            return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed().toLongLong() : 0;
        }
    };
    static bool running(qint64 pid) { return QFile::exists("/proc/" + QString::number(pid)); }

    int m_opened = 0;
    std::function<void()> m_onOpen;   // what the browser does at once when it gets the link
public slots:
    void open(const QUrl&) { ++m_opened; if (m_onOpen) m_onOpen(); }
private slots:
    void initTestCase() {
#ifndef Q_OS_LINUX
        QSKIP("Hyprland runs on Linux");
#endif
        for (const char* scheme : {"http", "https"}) QDesktopServices::setUrlHandler(scheme, this, "open");
    }
    void init() { m_opened = 0; m_onOpen = {}; }

    void aBrowserThatHasToStartReturnsTheKeyboard_data() {
        QTest::addColumn<QByteArray>("browser");
        QTest::addColumn<bool>("lua");
        QTest::newRow("Lua dispatch") << kNewBrowser << true;
        QTest::newRow("classic dispatch") << kNewBrowser << false;
        QTest::newRow("class from StartupWMClass") << kDeclaredBrowser << true;
    }
    void aBrowserThatHasToStartReturnsTheKeyboard() {
        QFETCH(QByteArray, browser);
        QFETCH(bool, lua);
        Env e;
        if (!lua) e.write("lua.mode", "fail");
        e.c->openInBrowser(kLink, true);
        QCOMPARE(m_opened, 1);
        for (int i = 0; i < 5; ++i) QVERIFY(e.checksOnce());
        QCOMPARE(e.focused(), 0);
        e.write("active", browser);
        QTRY_COMPARE(e.focused(), lua ? 1 : 2);
        QCOMPARE(e.calls("dispatch").constLast(), lua ? R"(dispatch hl.dsp.focus({ window = "class:^(rill)$" }))" : "dispatch focuswindow class:rill");
        QVERIFY(e.stops());
        QCOMPARE(e.focused(), lua ? 1 : 2);
    }
    // A session that comes back in two windows shows the second one after Rill has the keyboard again.
    void eachRestoredWindowReturnsTheKeyboard() {
        Env e;
        e.write("after.1", kRestoredBrowser);
        e.c->openInBrowser(kLink, true);
        QVERIFY(e.checksOnce());
        e.write("active", kNewBrowser);
        QTRY_COMPARE(e.focused(), 2);
    }
    void aRunningBrowserReturnsTheKeyboard_data() {
        QTest::addColumn<QByteArray>("browser");
        QTest::newRow("in its window") << kOldBrowser;
        QTest::newRow("in a new window") << kNewBrowser;
    }
    void aRunningBrowserReturnsTheKeyboard() {
        QFETCH(QByteArray, browser);
        Env e;
        m_onOpen = [&] { e.write("active", browser); };
        e.c->openInBrowser(kLink, true);
        QTRY_COMPARE(e.focused(), 1);
        QVERIFY(e.stops());
        QCOMPARE(e.focused(), 1);
    }
    // A running browser can ask for the focus just after the first check.
    void aRunningBrowserMayTakeALittleLonger() {
        Env e;
        e.c->openInBrowser(kLink, true);
        QVERIFY(e.checksOnce());
        e.write("active", kOldBrowser);
        QTRY_COMPARE(e.focused(), 1);
        QVERIFY(e.stops());
        QCOMPARE(e.focused(), 1);
    }
    void thePersonKeepsTheWindowTheySwitchedTo_data() {
        QTest::addColumn<QByteArray>("active");
        QTest::addColumn<bool>("atOnce");   // before the first check
        QTest::newRow("another window") << kTerminal << false;
        QTest::newRow("another window at once") << kTerminal << true;
        QTest::newRow("a new window") << kNewTerminal << false;
        QTest::newRow("a new window at once") << kNewTerminal << true;
        QTest::newRow("an empty workspace") << kEmptyWorkspace << false;
        QTest::newRow("an empty workspace at once") << kEmptyWorkspace << true;
        QTest::newRow("an open browser window") << kOldBrowser << false;
    }
    void thePersonKeepsTheWindowTheySwitchedTo() {
        QFETCH(QByteArray, active);
        QFETCH(bool, atOnce);
        Env e;
        if (atOnce) m_onOpen = [&] { e.write("active", active); };
        e.c->openInBrowser(kLink, true);
        QVERIFY(e.checksOnce());
        if (!atOnce) {
            for (int i = 0; i < 6; ++i) QVERIFY(e.checksOnce());   // past the time a running browser needs
            e.write("active", active);
            QVERIFY(e.checksOnce());
        }
        QVERIFY(e.stopped());
        e.write("active", kNewBrowser);   // the browser is there at last, over the person's window
        QVERIFY(e.stopped());
        QCOMPARE(e.focused(), 0);
    }
    void thePersonKeepsTheBrowserOnceTheyGoToIt() {
        Env e;
        e.write("after.1", kNewBrowser);
        m_onOpen = [&] { e.write("active", kNewBrowser); };
        e.c->openInBrowser(kLink, true);
        QTRY_COMPARE(e.focused(), 1);
        QVERIFY(e.stops());
        QCOMPARE(e.focused(), 1);
    }
    void rillStopsAfterAFewSeconds() {
        Env e;
        QElapsedTimer time;
        time.start();
        e.c->openInBrowser(kLink, true);
        QVERIFY(QTest::qWaitFor([&] { return e.stopped(1500); }, 20000));
        QVERIFY2(time.elapsed() > 5000, qPrintable(QString::number(time.elapsed())));
        e.write("active", kNewBrowser);
        QVERIFY(e.stopped());
        QCOMPARE(e.focused(), 0);
    }
    // The browser starts with the first link and asks for the focus again when it gets the second one.
    void eachLinkThatWaitedReturnsTheKeyboard() {
        Env e;
        e.write("after.1", kNewBrowser);
        e.write("after.2", kNewBrowser);   // no link is left by then: the person went there
        e.c->openInBrowser(kLink, true);
        for (int i = 0; i < 3; ++i) QVERIFY(e.checksOnce());
        e.c->openInBrowser(kLink, true);
        QCOMPARE(m_opened, 2);
        QVERIFY(e.checksOnce());
        e.write("active", kNewBrowser);
        QTRY_COMPARE(e.focused(), 2);
        QVERIFY(e.stops());
        QCOMPARE(e.focused(), 2);
    }
    void pressingTwiceAsksOnce() {
        Env e;
        m_onOpen = [&] { e.write("active", kOldBrowser); };
        e.c->openInBrowser(kLink, true);
        e.c->openInBrowser(kLink, true);
        QTRY_COMPARE(e.focused(), 1);
        QVERIFY(e.stops());
        QCOMPARE(e.focused(), 1);
    }
    // The browser can start fast enough to cover a move that came before Rill would take the keyboard back.
    void theFirstMomentIsWatchedToo() {
        Env e;
        QElapsedTimer time;
        m_onOpen = [&] { time.start(); e.write("active", kTerminal); };
        e.c->openInBrowser(kLink, true);
        QVERIFY(e.checksOnce());
        if (time.elapsed() >= 300) QSKIP("This machine is too busy to look that early");
        e.write("active", kNewBrowser);
        QVERIFY(e.stops());
        QCOMPARE(e.focused(), 0);
    }
    void aBrokenHyprctlFocusesNothing_data() {
        QTest::addColumn<QString>("reply");
        QTest::addColumn<QByteArray>("mode");
        for (const char* reply : {"clients", "active"})
            for (const char* mode : {"fail", "garbage", "hang"})
                QTest::addRow("%s: %s", reply, mode) << QString(reply) << QByteArray(mode);
    }
    void aBrokenHyprctlFocusesNothing() {
        QFETCH(QString, reply);
        QFETCH(QByteArray, mode);
        Env e;
        e.write(reply + ".mode", mode);
        m_onOpen = [&] { e.write("active", kNewBrowser); };
        e.c->openInBrowser(kLink, true);
        QTRY_VERIFY(!e.calls(reply == "clients" ? "-j clients" : "-j activewindow").isEmpty());
        if (mode == "hang") {
            QTRY_VERIFY(e.hung());
            QTRY_VERIFY(!running(e.hung()));
        }
        QVERIFY(e.stopped());
        QCOMPARE(e.focused(), 0);
    }
    // By the time Rill gives up on it, the person may be elsewhere: no second try.
    void aDispatchThatHangsIsNotRepeated() {
        Env e;
        e.write("lua.mode", "hang");
        m_onOpen = [&] { e.write("active", kNewBrowser); };
        e.c->openInBrowser(kLink, true);
        QTRY_VERIFY(e.hung());
        QTRY_VERIFY(!running(e.hung()));
        QVERIFY(e.stops());
        QCOMPARE(e.focused(), 1);
    }
    void quittingLeavesNothingBehind_data() {
        QTest::addColumn<QString>("reply");
        QTest::newRow("before the first check") << "clients";
        QTest::newRow("during a check") << "active";
        QTest::newRow("during the dispatch") << "lua";
    }
    void quittingLeavesNothingBehind() {
        QFETCH(QString, reply);
        Env e;
        e.write(reply + ".mode", "hang");
        m_onOpen = [&] { e.write("active", kNewBrowser); };
        e.c->openInBrowser(kLink, true);
        QTRY_VERIFY(e.hung());
        QVERIFY(running(e.hung()));
        e.c.reset();
        QVERIFY(!running(e.hung()));
        QVERIFY(e.stopped());
    }
    void quittingBetweenChecksLeavesNothingBehind() {
        Env e;
        e.c->openInBrowser(kLink, true);
        QVERIFY(e.checksOnce());
        e.c.reset();
        e.write("active", kNewBrowser);
        QVERIFY(e.stopped());
        QCOMPARE(e.focused(), 0);
    }
    void openingInFrontEndsTheWait() {
        Env e;
        e.c->openInBrowser(kLink, true);
        QVERIFY(e.checksOnce());
        e.c->openInBrowser(kLink, false);
        e.write("active", kNewBrowser);
        QVERIFY(e.stopped());
        QCOMPARE(e.focused(), 0);
    }
    void openingInFrontLeavesTheFocusAlone() {
        Env e;
        m_onOpen = [&] { e.write("active", kNewBrowser); };
        e.c->openInBrowser(kLink, false);
        QCOMPARE(m_opened, 1);
        QVERIFY(e.stopped());
        QVERIFY(e.calls().isEmpty());
    }
};
QTEST_GUILESS_MAIN(tst_browserfocus)
#include "tst_browserfocus.moc"
