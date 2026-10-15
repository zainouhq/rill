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
        QCOMPARE(s.accountsWidth(), 180);
        QCOMPARE(s.sidebarWidth(), 240);
        QCOMPARE(s.listWidth(), 320);
        QVERIFY(!s.sidebarCollapsed());
        QVERIFY(!s.accountsVisible());
        QCOMPARE(s.startView(), 0);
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
            s.setAccountsVisible(true);
            QCOMPARE(spy.count(), 5);
        }
        Settings again(path);
        QCOMPARE(again.refreshIntervalMinutes(), 30);
        QCOMPARE(again.readingFont(), "Literata");
        QVERIFY(again.bionic());
        QCOMPARE(again.listWidth(), 400);
        QVERIFY(again.accountsVisible());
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
            raw.setValue("ui/startView", 4);
            raw.setValue("reading/fontSize", 0);
            raw.setValue("sync/refreshIntervalMinutes", 999999);
            raw.setValue("sync/retentionDays", -5);
            raw.setValue("ui/accountsWidth", -10);
            raw.setValue("ui/sidebarWidth", 10000);
            raw.setValue("ui/listWidth", "wide");
        }
        Settings s(path);
        QCOMPARE(s.startView(), 3);
        QCOMPARE(s.readingFontSize(), 10);
        QCOMPARE(s.refreshIntervalMinutes(), 1440);
        QCOMPARE(s.retentionDays(), 0);
        QCOMPARE(s.accountsWidth(), 140);
        QCOMPARE(s.sidebarWidth(), 360);
        QCOMPARE(s.listWidth(), 320);   // not a number: the default
    }
    void settersClamp() {
        QTemporaryDir dir;
        Settings s(dir.path() + "/rill.conf");
        s.setStartView(-1);
        QCOMPARE(s.startView(), 0);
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
