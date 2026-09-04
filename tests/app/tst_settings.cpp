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
};
QTEST_GUILESS_MAIN(tst_settings)
#include "tst_settings.moc"
