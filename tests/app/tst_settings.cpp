#include <QtTest>
#include <QTemporaryDir>
#include <QFileInfo>
#include "Settings.h"
#include "../OwnerOnlyFile.h"

class tst_settings : public QObject {
    Q_OBJECT
private slots:
    void macReaderDefaults() {
        QTemporaryDir dir;
        const QString path = dir.filePath("rill.conf");
        {
            Settings s(path, nullptr, Settings::ReadingDefaults::Mac);
            QCOMPARE(s.readingStyle(), "classic");
            QCOMPARE(s.readingMeasure(), 60);
            QVERIFY(s.readingTypographyIsDefault());
            QVERIFY(!s.storyThumbnails());
            s.setStoryThumbnails(true);
            s.setReadingStyle("editorial");
            s.setReadingMeasure(0);
        }
        Settings s(path, nullptr, Settings::ReadingDefaults::Mac);
        QCOMPARE(s.readingStyle(), "editorial");
        QCOMPARE(s.readingMeasure(), 0);
        QVERIFY(!s.readingTypographyIsDefault());
        s.resetReadingTypography();
        QCOMPARE(s.readingStyle(), "classic");
        QCOMPARE(s.readingMeasure(), 60);
        QVERIFY(s.storyThumbnails());
    }
    void defaults() {
        QTemporaryDir dir;
        Settings s(dir.path() + "/rill.conf");
        QCOMPARE(s.refreshIntervalMinutes(), 15);
        QCOMPARE(s.retentionDays(), 30);
        QCOMPARE(s.readingFont(), QString());
        QCOMPARE(s.readingStyle(), "editorial");
        QCOMPARE(s.readingFontSize(), 17);
        QCOMPARE(s.readingLineHeight(), 160);
        QCOMPARE(s.readingMeasure(), 0);          // the classic 680 px column
        QVERIFY(s.readingTypographyIsDefault());
        QVERIFY(!s.bionic());
        QVERIFY(!s.reduceMotion());
        QVERIFY(!s.compactList());
        QVERIFY(!s.showHidden());
        QVERIFY(s.notifications());
        QCOMPARE(s.accountsWidth(), 180);
        QCOMPARE(s.sidebarWidth(), 240);
        QCOMPARE(s.listWidth(), 320);
        QVERIFY(!s.sidebarCollapsed());
        QCOMPARE(s.viewMode(), 1);                // Unread
    }
    void compactListSurvivesRestartIndependentlyOfTypography() {
        QTemporaryDir dir;
        const QString path = dir.filePath("rill.conf");
        {
            Settings s(path);
            s.setReadingFont("Literata");
            s.setReadingFontSize(21);
            QSignalSpy changed(&s, &Settings::changed);
            s.setCompactList(true);
            s.setCompactList(true);
            QCOMPARE(changed.count(), 1);
        }
        {
            Settings s(path);
            QVERIFY(s.compactList());
            QCOMPARE(s.readingFont(), "Literata");
            QCOMPARE(s.readingFontSize(), 21);
            s.resetReadingTypography();
            QVERIFY(s.compactList());
            s.setCompactList(false);
        }
        QVERIFY(!Settings(path).compactList());
        for (const auto* value : {"off", "no", "2", "garbage", ""}) {
            QSettings raw(path, QSettings::IniFormat);
            raw.setValue("ui/compactList", value);
            raw.sync();
            QVERIFY(!Settings(path).compactList());
        }
        QSettings(path, QSettings::IniFormat).setValue("ui/compactList", " On ");
        QVERIFY(Settings(path).compactList());
    }
    void remoteImagesSurviveRestart() {
        QTemporaryDir dir;
        const QString path = dir.filePath("rill.conf");
        { QSettings old(path, QSettings::IniFormat); old.setValue("reading/fontSize", 21); }
        {
            Settings s(path);
            QVERIFY(s.remoteImages());   // existing configuration, before the preference existed
            QSignalSpy changed(&s, &Settings::changed);
            s.setRemoteImages(false);
            s.setRemoteImages(false);
            QCOMPARE(changed.count(), 1);
        }
        Settings reopened(path);
        QVERIFY(!reopened.remoteImages());
        QCOMPARE(reopened.readingFontSize(), 21);
    }
    // Offline copies of saved images are opt-in, and only the offered limits are taken.
    void offlineImagesAreOptIn() {
        QTemporaryDir dir;
        const QString path = dir.filePath("rill.conf");
        {
            Settings s(path);
            QVERIFY(!s.offlineImages());
            QCOMPARE(s.offlineImageLimitMB(), 250);
            QSignalSpy changed(&s, &Settings::changed);
            s.setOfflineImages(true);
            s.setOfflineImages(true);
            s.setOfflineImageLimitMB(500);
            s.setOfflineImageLimitMB(333);
            QCOMPARE(changed.count(), 2);
        }
        {
            Settings reopened(path);
            QVERIFY(reopened.offlineImages());
            QCOMPARE(reopened.offlineImageLimitMB(), 500);
        }
        { QSettings raw(path, QSettings::IniFormat); raw.setValue("reading/offlineImages", "off"); raw.setValue("reading/offlineImageLimit", 7); }
        Settings edited(path);
        QVERIFY(!edited.offlineImages());
        QCOMPARE(edited.offlineImageLimitMB(), 250);
    }
    // An existing configuration keeps its font and size and gets the classic spacing and column.
    void typographyUpgradesAndSurvivesRestart() {
        QTemporaryDir dir;
        const QString path = dir.filePath("rill.conf");
        { QSettings old(path, QSettings::IniFormat); old.setValue("reading/font", "Literata"); old.setValue("reading/fontSize", 21); }
        {
            Settings s(path);
            QCOMPARE(s.readingFont(), "Literata");
            QCOMPARE(s.readingStyle(), "classic");
            QCOMPARE(s.readingFontSize(), 21);
            QCOMPARE(s.readingLineHeight(), 160);
            QCOMPARE(s.readingMeasure(), 0);
            QVERIFY(!s.readingTypographyIsDefault());
            QSignalSpy changed(&s, &Settings::changed);
            s.setReadingLineHeight(180);
            s.setReadingLineHeight(180);
            s.setReadingMeasure(72);
            s.setReadingMeasure(72);
            QCOMPARE(changed.count(), 2);
        }
        {
            Settings s(path);
            QCOMPARE(s.readingLineHeight(), 180);
            QCOMPARE(s.readingMeasure(), 72);
            QCOMPARE(s.readingFont(), "Literata");
            QCOMPARE(s.readingFontSize(), 21);
            s.setReadingMeasure(-1);
        }
        QCOMPARE(Settings(path).readingMeasure(), -1);  // fluid
    }
    void readingStyleKeepsOverridesAcrossRestart() {
        QTemporaryDir dir;
        const QString path = dir.filePath("rill.conf");
        {
            Settings s(path);
            s.setReadingFont("Literata");
            s.setReadingFontSize(23);
            s.setReadingMeasure(84);
            s.setReadingLineHeight(145);
            s.setBionic(true);
        }
        {
            Settings s(path);
            QCOMPARE(s.readingStyle(), "editorial");
            QSignalSpy changed(&s, &Settings::changed);
            s.setReadingStyle("classic");
            s.setReadingStyle("classic");
            s.setReadingStyle("unknown");
            QCOMPARE(changed.count(), 1);
        }
        Settings s(path);
        QCOMPARE(s.readingStyle(), "classic");
        QCOMPARE(s.readingFont(), "Literata");
        QCOMPARE(s.readingFontSize(), 23);
        QCOMPARE(s.readingMeasure(), 84);
        QCOMPARE(s.readingLineHeight(), 145);
        QVERIFY(s.bionic());
        s.resetReadingTypography();
        QCOMPARE(Settings(path).readingStyle(), "editorial");
        QVERIFY(s.bionic());
    }
    void explicitlyClearedLegacyFamilyKeepsSans() {
        QTemporaryDir dir;
        const QString path = dir.filePath("rill.conf");
        { QSettings old(path, QSettings::IniFormat); old.setValue("reading/font", ""); }
        Settings s(path);
        QCOMPARE(s.readingStyle(), "classic");
        QVERIFY(!s.readingTypographyIsDefault());
        s.setReadingStyle("editorial");
        QVERIFY(s.readingTypographyIsDefault());
        QCOMPARE(Settings(path).readingStyle(), "editorial");
    }
    // Reset restores the article font, size, spacing and column in one change and leaves the rest.
    void resetTypographyRestoresDefaults() {
        QTemporaryDir dir;
        const QString path = dir.filePath("rill.conf");
        {
            Settings s(path);
            s.setReadingFont("Literata");
            s.setReadingStyle("classic");
            s.setReadingFontSize(21);
            s.setReadingLineHeight(140);
            s.setReadingMeasure(60);
            s.setBionic(true);
            s.setRemoteImages(false);
            QSignalSpy changed(&s, &Settings::changed);
            s.resetReadingTypography();
            QCOMPARE(changed.count(), 1);
            QVERIFY(s.readingTypographyIsDefault());
            s.resetReadingTypography();
            QCOMPARE(changed.count(), 1);                // nothing left to reset
        }
        Settings s(path);
        QCOMPARE(s.readingFont(), QString());
        QCOMPARE(s.readingStyle(), "editorial");
        QCOMPARE(s.readingFontSize(), 17);
        QCOMPARE(s.readingLineHeight(), 160);
        QCOMPARE(s.readingMeasure(), 0);
        QVERIFY(s.bionic());
        QVERIFY(!s.remoteImages());
    }
    void handEditedTypography_data() {
        QTest::addColumn<QVariant>("lineHeight");
        QTest::addColumn<QVariant>("measure");
        QTest::addColumn<int>("expectedLineHeight");
        QTest::addColumn<int>("expectedMeasure");
        QTest::newRow("choices") << QVariant(140) << QVariant(84) << 140 << 84;
        QTest::newRow("clamped spacing") << QVariant(500) << QVariant(60) << 200 << 60;
        QTest::newRow("tight spacing") << QVariant(10) << QVariant(-1) << 120 << -1;
        QTest::newRow("unknown width") << QVariant(160) << QVariant(66) << 160 << 0;
        QTest::newRow("garbage") << QVariant("loose") << QVariant("wide") << 160 << 0;
    }
    void handEditedTypography() {
        QFETCH(QVariant, lineHeight);
        QFETCH(QVariant, measure);
        QFETCH(int, expectedLineHeight);
        QFETCH(int, expectedMeasure);
        QTemporaryDir dir;
        const QString path = dir.filePath("rill.conf");
        { QSettings raw(path, QSettings::IniFormat); raw.setValue("reading/lineHeight", lineHeight); raw.setValue("reading/measure", measure); }
        Settings s(path);
        QCOMPARE(s.readingLineHeight(), expectedLineHeight);
        QCOMPARE(s.readingMeasure(), expectedMeasure);
        // A setter ignores widths the reader does not offer.
        s.setReadingMeasure(66);
        QCOMPARE(s.readingMeasure(), expectedMeasure);
    }
    void persistsAndRestrictsPermissions() {
        QTemporaryDir dir;
        const QString path = dir.path() + "/rill.conf";
        {
            Settings s(path);
            QSignalSpy spy(&s, &Settings::changed);
            s.setRefreshIntervalMinutes(30);
            s.setReadingFont("Literata");
            s.setBionic(true);
            s.setListWidth(400);
            s.setShowHidden(true);
            s.setShowHidden(true);
            s.setNotifications(true);
            s.setNotifications(false);
            QCOMPARE(spy.count(), 6);
        }
        Settings again(path);
        QCOMPARE(again.refreshIntervalMinutes(), 30);
        QCOMPARE(again.readingFont(), "Literata");
        QVERIFY(again.bionic());
        QCOMPARE(again.listWidth(), 400);
        QVERIFY(again.showHidden());
        QVERIFY(!again.notifications());
        verifyOwnerOnlyFile(path);
        again.setListWidth(430);
        verifyOwnerOnlyFile(path);   // a settings sync may replace the file
        QCOMPARE(Settings(path).listWidth(), 430);
    }
    void settingSameValueDoesNotEmit() {
        QTemporaryDir dir;
        Settings s(dir.path() + "/rill.conf");
        QSignalSpy spy(&s, &Settings::changed);
        s.setRetentionDays(30);
        QCOMPARE(spy.count(), 0);
    }
    void handEditedValuesAreClamped() {
        QTemporaryDir dir;
        const QString path = dir.path() + "/rill.conf";
        {
            QSettings raw(path, QSettings::IniFormat);
            raw.setValue("ui/viewMode", 7);
            raw.setValue("reading/fontSize", 0);
            raw.setValue("reading/remoteImages", "off");
            raw.setValue("sync/refreshIntervalMinutes", 999999);
            raw.setValue("sync/retentionDays", -5);
            raw.setValue("ui/accountsWidth", -10);
            raw.setValue("ui/sidebarWidth", 10000);
            raw.setValue("ui/listWidth", "wide");
        }
        Settings s(path);
        QCOMPARE(s.viewMode(), 2);
        QCOMPARE(s.readingFontSize(), 10);
        QVERIFY(!s.remoteImages());
        QCOMPARE(s.refreshIntervalMinutes(), 1440);
        QCOMPARE(s.retentionDays(), 0);
        QCOMPARE(s.accountsWidth(), 140);
        QCOMPARE(s.sidebarWidth(), 360);
        QCOMPARE(s.listWidth(), 320);   // not a number: the default
    }
    void dropsTheRememberedAccountsPane() {
        QTemporaryDir dir;
        const QString path = dir.path() + "/rill.conf";
        { QSettings raw(path, QSettings::IniFormat); raw.setValue("ui/accountsVisible", true); raw.setValue("ui/viewMode", 2); }
        Settings s(path);
        QSettings raw(path, QSettings::IniFormat);
        QVERIFY(!raw.contains("ui/accountsVisible"));
        QCOMPARE(s.viewMode(), 2);                // untouched without ui/startView
    }
    void migratesStartView_data() {
        QTest::addColumn<QVariant>("start");
        QTest::addColumn<int>("mode");
        QTest::newRow("unread") << QVariant(0) << 1;
        QTest::newRow("starred") << QVariant(1) << 2;
        QTest::newRow("read later") << QVariant(2) << 0;
        QTest::newRow("all") << QVariant(3) << 0;
        QTest::newRow("out of range") << QVariant(9) << 0;
        QTest::newRow("garbage") << QVariant("x") << 1;
    }
    void migratesStartView() {
        QFETCH(QVariant, start);
        QFETCH(int, mode);
        QTemporaryDir dir;
        const QString path = dir.path() + "/rill.conf";
        { QSettings raw(path, QSettings::IniFormat); raw.setValue("ui/startView", start); }
        {
            Settings s(path);
            QCOMPARE(s.viewMode(), mode);
        }
        QSettings raw(path, QSettings::IniFormat);
        QVERIFY(!raw.contains("ui/startView"));
        QCOMPARE(Settings(path).viewMode(), mode);
    }
    void viewModeWinsOverStaleStartView() {
        QTemporaryDir dir;
        const QString path = dir.path() + "/rill.conf";
        { QSettings raw(path, QSettings::IniFormat); raw.setValue("ui/startView", 1); raw.setValue("ui/viewMode", 0); }
        QCOMPARE(Settings(path).viewMode(), 0);
        QVERIFY(!QSettings(path, QSettings::IniFormat).contains("ui/startView"));
    }
    // QML changes the mode through App.viewMode, which keeps the sidebar and the list in step.
    void viewModeIsReadOnlyForQml() {
        const QMetaObject& mo = Settings::staticMetaObject;
        const int index = mo.indexOfProperty("viewMode");
        QVERIFY(index >= 0);
        const QMetaProperty p = mo.property(index);
        QVERIFY(p.isReadable());
        QVERIFY(!p.isWritable());
    }
    void settersClamp() {
        QTemporaryDir dir;
        Settings s(dir.path() + "/rill.conf");
        s.setViewMode(-1);
        QCOMPARE(s.viewMode(), 0);
        s.setReadingFontSize(100);
        QCOMPARE(s.readingFontSize(), 40);
        s.setRefreshIntervalMinutes(-30);
        QCOMPARE(s.refreshIntervalMinutes(), 0);
        s.setRetentionDays(100000);
        QCOMPARE(s.retentionDays(), 3650);
        s.setAccountsWidth(1000);
        QCOMPARE(s.accountsWidth(), 260);
        s.setSidebarWidth(0);
        QCOMPARE(s.sidebarWidth(), 180);
        s.setListWidth(100);
        QCOMPARE(s.listWidth(), 260);
        QSignalSpy spy(&s, &Settings::changed);
        s.setListWidth(50);   // clamps to the stored 260: no change
        QCOMPARE(spy.count(), 0);
    }
};
QTEST_GUILESS_MAIN(tst_settings)
#include "tst_settings.moc"
