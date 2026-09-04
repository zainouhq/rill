#include <QtTest>
#include "Version.h"

class tst_version : public QObject {
    Q_OBJECT
private slots:
    void versionIsSemver() {
        const QString v = rill::version();
        QCOMPARE(v.count('.'), 2);
        QVERIFY(v.startsWith("0."));
    }
};
QTEST_GUILESS_MAIN(tst_version)
#include "tst_version.moc"
