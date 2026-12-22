#include <QtTest>
#include <QDir>
#include <QUrl>
#include "LaunchArgument.h"

class tst_launchargument : public QObject {
    Q_OBJECT
private slots:
    void libraryQueryDispatch() {
        QVERIFY(isLibraryQuery({"rill", "--db", "feeds", "status"}));
        QVERIFY(!isLibraryQuery({"rill", "--db", "status"}));
        QVERIFY(isLibraryQuery({"rill", "--account", "1", "--scope=feed:2", "--unread", "--limit", "search", "articles"}));
        QVERIFY(isLibraryQuery({"rill", "--show-hidden", "status"}));
        QVERIFY(!isLibraryQuery({"rill", "--limit", "5", "https://host/status"}));
        QVERIFY(!isLibraryQuery({"rill", "--", "status"}));
        QVERIFY(isLibraryQuery({"rill", "folders"}) && isLibraryQuery({"rill", "--json", "accounts"}));
    }
    void writeCommandDispatch() {
        for (const char* word : {"read", "unread", "star", "unstar", "save", "discover", "subscribe", "unsubscribe",
                                 "import", "export", "refresh", "sync", "open"}) {
            QVERIFY(isLibraryQuery({"rill", word}));
            QVERIFY(isWriteCommand({"rill", word}));
        }
        QVERIFY(isWriteCommand({"rill", "--yes", "--timeout", "5", "unsubscribe", "3"}));
        QVERIFY(isWriteCommand({"rill", "--title", "status", "subscribe", "https://example.org/feed"}));
        QVERIFY(isWriteCommand({"rill", "article", "3", "--full"}) && isWriteCommand({"rill", "--full", "article", "3"}));
        QVERIFY(!isWriteCommand({"rill", "article", "3"}) && !isWriteCommand({"rill", "status"}));
        QVERIFY(!isWriteCommand({"rill", "search", "--", "--full"}));
        QVERIFY(isWriteCommand({"rill", "--timeout", "5", "open", "42"}) && isWriteCommand({"rill", "open", "42", "--json"}));
        QVERIFY(isWriteCommand({"rill", "save", "--stdin"}) && isWriteCommand({"rill", "--stdin", "save"}));
        QVERIFY(!isLibraryQuery({"rill", "--", "open"}));   // still saves https://open
        // Launches keep their meaning: a URL, an OPML file, or a word after "--".
        QVERIFY(!isLibraryQuery({"rill", "https://example.org/save"}) && !isLibraryQuery({"rill", "--", "save"}));
        QVERIFY(!isLibraryQuery({"rill", "--import", "star.opml"}));
        QVERIFY(unknownCommand({"rill", "--yes", "help"}) == QStringLiteral("help"));
    }
    void unknownCommandWords() {
        QCOMPARE(unknownCommand({"rill", "help"}), QStringLiteral("help"));
        QCOMPARE(unknownCommand({"rill", "--width", "800", "status"}), QStringLiteral("status"));
        QCOMPARE(unknownCommand({"rill", "--import", "a.opml", "Feeds"}), QStringLiteral("Feeds"));
        QCOMPARE(unknownCommand({"rill", "-platform", "offscreen", "help"}), QStringLiteral("help"));
        for (const auto word : {"my_feed", "h\u00e9llo", "na\u00efve", " help", "help "})
            QCOMPARE(unknownCommand({"rill", word}), QString::fromUtf8(word));
        QVERIFY(isLibraryQuery({"rill", "--json=1", "status"}));
        // Qt removes some valued options itself, two-dash forms included and depending on the platform
        // (--name and --title on X11): their values must not be taken for a command.
        for (const QStringList& args : QList<QStringList>{{"rill", "--name", "feeds"}, {"rill", "--title", "status", "https://h/a"},
                                                         {"rill", "--jsn", "status"}, {"rill", "--reverse", "status"}})
            QVERIFY2(!isLibraryQuery(args), qPrintable(args.join(' ')));
        // URLs, dotted hosts, ports, paths, option values and anything after "--" keep the launch path.
        for (const QStringList& args : QList<QStringList>{{"rill"}, {"rill", "--", "help"}, {"rill", "example.org"},
                                                         {"rill", "intranet:8080"}, {"rill", "./help"}, {"rill", "a.opml"},
                                                         {"rill", "feed:https://h/f"}, {"rill", "--add", "help"},
                                                         {"rill", "--db=help"}, {"rill", "--help"},
                                                         {"rill", "-platform", "xcb"}, {"rill", "--platformtheme", "gtk3"},
                                                         {"rill", "-qwindowtitle", "Rill"}, {"rill", "-reverse", "help"}})
            QVERIFY2(unknownCommand(args).isEmpty(), qPrintable(args.join(' ')));
        for (const auto arg : {"search.opml", "feed://host/status", "https://host/articles", "--add", "--import"})
            QVERIFY(!isLibraryQuery({"rill", arg, "search"}));
    }
    void fileUriIsImportOpml() {
        const auto path = QDir::temp().filePath("Café A.opml");
        const LaunchArgument a = classifyLaunchArgument(QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded));
        QCOMPARE(a.kind, LaunchArgument::ImportOpml);
        QCOMPARE(a.value, path);
    }
    void localPathIsImportOpmlCaseInsensitive() {
        const auto path = QDir::temp().filePath("B.OPML");
        const LaunchArgument a = classifyLaunchArgument(QDir::toNativeSeparators(path));
        QCOMPARE(a.kind, LaunchArgument::ImportOpml);
        QCOMPARE(a.value, path);
    }
    void relativeOpmlPathIsMadeAbsolute() {
        // The running instance resolves paths against its own cwd, not the launcher's.
        const LaunchArgument a = classifyLaunchArgument("sub/feeds.opml");
        QCOMPARE(a.kind, LaunchArgument::ImportOpml);
        QCOMPARE(a.value, QDir::current().absoluteFilePath("sub/feeds.opml"));
    }
    void remoteOpmlUrlIsAddUrl() {
        const LaunchArgument a = classifyLaunchArgument("https://example.org/feeds.opml");
        QCOMPARE(a.kind, LaunchArgument::AddUrl);
        QCOMPARE(a.value, QString("https://example.org/feeds.opml"));
    }
    void feedDoubleSlashSchemeIsSubscribe() {
        const LaunchArgument a = classifyLaunchArgument("feed://example.org/rss");
        QCOMPARE(a.kind, LaunchArgument::Subscribe);
        QCOMPARE(a.value, QString("https://example.org/rss"));
    }
    void feedColonSchemeIsSubscribe() {
        const LaunchArgument a = classifyLaunchArgument("feed:https://example.org/rss");
        QCOMPARE(a.kind, LaunchArgument::Subscribe);
        QCOMPARE(a.value, QString("https://example.org/rss"));
    }
    void feedColonBareHostIsSubscribe() {
        const LaunchArgument a = classifyLaunchArgument("FEED:example.org/rss");
        QCOMPARE(a.kind, LaunchArgument::Subscribe);
        QCOMPARE(a.value, QString("https://example.org/rss"));
    }
    void emptyFeedLinkIsNone() {
        QCOMPARE(classifyLaunchArgument("feed:").kind, LaunchArgument::None);
        QCOMPARE(classifyLaunchArgument("feed://").kind, LaunchArgument::None);
    }
    void plainUrlIsAddUrlUnchanged() {
        const LaunchArgument a = classifyLaunchArgument("https://example.org/post");
        QCOMPARE(a.kind, LaunchArgument::AddUrl);
        QCOMPARE(a.value, QString("https://example.org/post"));
    }
    void schemelessUrlGetsHttps() {
        const LaunchArgument a = classifyLaunchArgument("example.org/post");
        QCOMPARE(a.kind, LaunchArgument::AddUrl);
        QCOMPARE(a.value, QString("https://example.org/post"));
    }
    void nonWebArgumentIsNone() {
        QCOMPARE(classifyLaunchArgument("file:///tmp/page.html").kind, LaunchArgument::None);
        QCOMPARE(classifyLaunchArgument("/tmp/notes.txt").kind, LaunchArgument::None);
        QCOMPARE(classifyLaunchArgument("javascript:alert(1)").kind, LaunchArgument::None);
        QCOMPARE(classifyLaunchArgument("ftp://example.org/x").kind, LaunchArgument::None);
    }
    void emptyIsNone() {
        const LaunchArgument a = classifyLaunchArgument("");
        QCOMPARE(a.kind, LaunchArgument::None);
    }
    void lineBreaksAreRejected() {
        QCOMPARE(classifyLaunchArgument("file:///tmp/a%0Ab.opml").kind, LaunchArgument::None);
        const auto r = classifyLaunchArgument("/tmp/a.opml\nadd https://evil.example/x");
        QCOMPARE(r.kind, LaunchArgument::None);
        QVERIFY(r.value.isEmpty());
    }
};
QTEST_GUILESS_MAIN(tst_launchargument)
#include "tst_launchargument.moc"
