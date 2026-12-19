#include <QtTest>
#include <QTemporaryDir>
#include <QFileInfo>
#include "Settings.h"

class tst_settings : public QObject {
    Q_OBJECT
private slots:
    void defaults() {
        QTemporaryDir dir;
        Settings s(dir.path() + "/rill.conf");
        QCOMPARE(s.refreshIntervalMinutes(), 15);
        QCOMPARE(s.retentionDays(), 30);
        QCOMPARE(s.readingFont(), QString());
        QCOMPARE(s.readingFontSize(), 17);
        QVERIFY(!s.bionic());
        QVERIFY(!s.reduceMotion());
        QVERIFY(!s.showHidden());
        QCOMPARE(s.accountsWidth(), 180);
        QCOMPARE(s.sidebarWidth(), 240);
        QCOMPARE(s.listWidth(), 320);
        QVERIFY(!s.sidebarCollapsed());
        QCOMPARE(s.viewMode(), 1);                // Unread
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
            QCOMPARE(spy.count(), 5);
        }
        Settings again(path);
        QCOMPARE(again.refreshIntervalMinutes(), 30);
        QCOMPARE(again.readingFont(), "Literata");
        QVERIFY(again.bionic());
        QCOMPARE(again.listWidth(), 400);
        QVERIFY(again.showHidden());
        const auto perms = QFileInfo(path).permissions();
        QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
        QVERIFY(perms.testFlag(QFileDevice::WriteOwner));
        QVERIFY(!perms.testFlag(QFileDevice::ReadGroup));
        QVERIFY(!perms.testFlag(QFileDevice::ReadOther));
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
