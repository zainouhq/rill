#include "Settings.h"
#include "Version.h"
#include "WhatsNew.h"
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {
const QString Changelog = QStringLiteral(R"(# Changes in Rill

## Next

- Not released.

## 0.10.0

- **Ten.** See [the guide](docs/building.md#windows).

### Good to know

- More.

## 0.9.1

## 0.9.0

- Nine.

## 0.8.0

- Eight.
)");

QStringList versions(const QVariantList& changes) {
    QStringList all;
    for (const QVariant& change : changes) all << change.toMap().value("version").toString();
    return all;
}
}

class TestWhatsNew : public QObject {
    Q_OBJECT
    QTemporaryDir dir;
    QString path;

    // The changes that a start of `version` offers. Each start reads the settings from the file.
    QStringList start(const QString& version, bool newLibrary = false) {
        Settings settings(path);
        WhatsNew whatsNew(Changelog, version);
        if (newLibrary) whatsNew.newLibrary(settings);
        whatsNew.start(settings);
        return versions(whatsNew.sinceUpdate());
    }

private slots:
    void init() { path = dir.filePath(QString(QTest::currentTestFunction()) + ".conf"); }

    void splitsTheChangelog() {
        QString text = Changelog;
        for (int i = 0; i < 2; ++i) {
            const QVariantList all = WhatsNew::between(text, {}, "0.10.0");
            QCOMPARE(versions(all), QStringList({"0.10.0", "0.9.0", "0.8.0"}));      // 0.9.1 has nothing to show
            const QString ten = all.first().toMap().value("text").toString();
            QVERIFY(ten.startsWith("- **Ten.**"));
            QVERIFY(ten.contains("### Good to know"));
            QVERIFY(ten.endsWith("- More."));
            QCOMPARE(all.at(1).toMap().value("text"), "- Nine.");
            text.replace("\n", "\r\n");              // a checkout on Windows
        }
        QCOMPARE(versions(WhatsNew::between(Changelog, "0.8.0", "0.10.0")), QStringList({"0.10.0", "0.9.0"}));
        QCOMPARE(versions(WhatsNew::between(Changelog, "0.8.0", "0.9.9")), QStringList({"0.9.0"}));
        QCOMPARE(versions(WhatsNew::between(Changelog, "0.10.0", "0.10.0")), QStringList());
        QCOMPARE(WhatsNew::between({}, {}, "1.0.0"), QVariantList());
    }
    void theBuiltInChangelogHasThisVersion() {
        const WhatsNew whatsNew;
        QCOMPARE(whatsNew.version(), rill::version());
        QVERIFY(versions(whatsNew.all()).contains("0.1.0"));
        QVERIFY(versions(whatsNew.all()).size() >= 6);
        QVERIFY(whatsNew.sinceUpdate().isEmpty());
    }
    void offersTheChangesOnceAfterAnUpdate() {
        QCOMPARE(start("0.8.0", true), QStringList());
        QCOMPARE(start("0.8.0"), QStringList());
        QCOMPARE(start("0.10.0"), QStringList({"0.10.0", "0.9.0"}));
        QCOMPARE(start("0.10.0"), QStringList());
    }
    void anOlderVersionIsNoUpdate() {
        QCOMPARE(start("0.10.0", true), QStringList());
        QCOMPARE(start("0.8.0"), QStringList());
        QCOMPARE(start("0.9.0"), QStringList({"0.9.0"}));
    }
    void aFirstInstallationIsNoUpdate() {
        QCOMPARE(start("0.10.0", true), QStringList());
        QCOMPARE(start("0.10.0"), QStringList());
        // Another library changes nothing about an update.
        Settings(path).setLastVersion("0.8.0");
        QCOMPARE(start("0.10.0", true), QStringList({"0.10.0", "0.9.0"}));
    }
    // From 0.1.7 or older, or with a file edited by hand.
    void anUnknownVersionBeforeOffersOnlyThisOne() {
        QCOMPARE(start("0.10.0"), QStringList({"0.10.0"}));
        Settings(path).setLastVersion("x");
        QCOMPARE(start("0.10.0"), QStringList({"0.10.0"}));
        Settings(path).setLastVersion({});
        QCOMPARE(start("0.9.1"), QStringList());
    }
    void seenEmptiesTheOffer() {
        Settings settings(path);
        WhatsNew whatsNew(Changelog, "0.10.0");
        QSignalSpy changed(&whatsNew, &WhatsNew::sinceUpdateChanged);
        whatsNew.start(settings);
        QCOMPARE(changed.size(), 1);
        whatsNew.seen();
        whatsNew.seen();
        QCOMPARE(changed.size(), 2);
        QCOMPARE(whatsNew.sinceUpdate(), QVariantList());
        QCOMPARE(versions(whatsNew.all()).size(), 3);
    }
    void linksToFilesLeadToTheProject() {
        const WhatsNew whatsNew;
        QCOMPARE(whatsNew.address("docs/building.md#windows-11-x64"), "https://github.com/zainouhq/rill/blob/master/docs/building.md#windows-11-x64");
        QCOMPARE(whatsNew.address("https://example.org/a?b=c%20d#e"), "https://example.org/a?b=c%20d#e");
    }
};

QTEST_GUILESS_MAIN(TestWhatsNew)
#include "tst_whatsnew.moc"
