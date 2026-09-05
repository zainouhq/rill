#include <QtTest>
#include "LaunchArgument.h"

class tst_launchargument : public QObject {
    Q_OBJECT
private slots:
    void fileUriIsImportOpml() {
        const LaunchArgument a = classifyLaunchArgument("file:///tmp/a.opml");
        QCOMPARE(a.kind, LaunchArgument::ImportOpml);
        QCOMPARE(a.value, QString("/tmp/a.opml"));
    }
    void localPathIsImportOpmlCaseInsensitive() {
        const LaunchArgument a = classifyLaunchArgument("/tmp/B.OPML");
        QCOMPARE(a.kind, LaunchArgument::ImportOpml);
        QCOMPARE(a.value, QString("/tmp/B.OPML"));
    }
    void feedDoubleSlashSchemeIsAddUrl() {
        const LaunchArgument a = classifyLaunchArgument("feed://example.org/rss");
        QCOMPARE(a.kind, LaunchArgument::AddUrl);
        QCOMPARE(a.value, QString("https://example.org/rss"));
    }
    void feedColonSchemeIsAddUrl() {
        const LaunchArgument a = classifyLaunchArgument("feed:https://example.org/rss");
        QCOMPARE(a.kind, LaunchArgument::AddUrl);
        QCOMPARE(a.value, QString("https://example.org/rss"));
    }
    void plainUrlIsAddUrlUnchanged() {
        const LaunchArgument a = classifyLaunchArgument("https://example.org/post");
        QCOMPARE(a.kind, LaunchArgument::AddUrl);
        QCOMPARE(a.value, QString("https://example.org/post"));
    }
    void emptyIsNone() {
        const LaunchArgument a = classifyLaunchArgument("");
        QCOMPARE(a.kind, LaunchArgument::None);
    }
    void lineBreaksAreRejected() {
        const auto r = classifyLaunchArgument("/tmp/a.opml\nadd https://evil.example/x");
        QCOMPARE(r.kind, LaunchArgument::None);
        QVERIFY(r.value.isEmpty());
    }
};
QTEST_GUILESS_MAIN(tst_launchargument)
#include "tst_launchargument.moc"
