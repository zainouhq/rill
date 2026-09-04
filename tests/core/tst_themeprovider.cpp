#include <QtTest>
#include <QFile>
#include <QTemporaryDir>
#include "theme/ThemeProvider.h"

using namespace rill;

static QString fixtureText() {
    QFile f(QStringLiteral(RILL_FIXTURES_DIR "/theme/colors.toml"));
    f.open(QIODevice::ReadOnly);
    return QString::fromUtf8(f.readAll());
}

static void writeTheme(const QString& stateDir, const QString& colorsToml, const QString& name) {
    QDir().mkpath(stateDir + "/theme");
    QFile c(stateDir + "/theme/colors.toml"); c.open(QIODevice::WriteOnly | QIODevice::Truncate); c.write(colorsToml.toUtf8()); c.close();
    QFile n(stateDir + "/theme.name"); n.open(QIODevice::WriteOnly | QIODevice::Truncate); n.write(name.toUtf8() + "\n"); n.close();
}

class tst_themeprovider : public QObject {
    Q_OBJECT
private slots:
    void parsesToml() {
        const auto map = ThemeProvider::parseColorsToml("# comment\nmode = \"dark\"\n\naccent = \"#509475\"\nbare = value\n");
        QCOMPARE(map.value("mode"), "dark");
        QCOMPARE(map.value("accent"), "#509475");
        QCOMPARE(map.value("bare"), "value");
        QCOMPARE(map.size(), 3);
    }
    void loadsOmarchyTheme() {
        QTemporaryDir dir;
        writeTheme(dir.path(), fixtureText(), "osaka-jade");
        ThemeProvider t(dir.path());
        t.setFontResolver([](const QString& alias) { return alias == "monospace" ? "TestMono" : "TestSans"; });
        QVERIFY(t.omarchy());
        QVERIFY(t.dark());
        QCOMPARE(t.themeName(), "osaka-jade");
        QCOMPARE(t.background(), QColor("#111c18"));
        QCOMPARE(t.accent(), QColor("#509475"));
        QCOMPARE(t.color("dark_background"), QColor("#0c1512"));
        QCOMPARE(t.color("darkBackground"), QColor("#0c1512"));
        QCOMPARE(t.fontFamily(), "TestMono");
        QCOMPARE(t.readingFontFamily(), "TestSans");
        t.setReadingFontOverride("Literata");
        QCOMPARE(t.readingFontFamily(), "Literata");
    }
    void fallsBackWhenMissing() {
        QTemporaryDir dir;
        ThemeProvider t(dir.path());
        t.setFontResolver([](const QString&) { return "X"; });
        QVERIFY(!t.omarchy());
        QVERIFY(t.dark());
        QVERIFY(t.background().lightness() < 100);
        t.setFallbackDark(false);
        QVERIFY(!t.dark());
        QVERIFY(t.background().lightness() > 200);
    }
    void reloadsWhenThemeChanges() {
        QTemporaryDir dir;
        writeTheme(dir.path(), fixtureText(), "osaka-jade");
        ThemeProvider t(dir.path());
        t.setFontResolver([](const QString&) { return "X"; });
        QSignalSpy spy(&t, &ThemeProvider::changed);
        QString other = fixtureText();
        other.replace("#509475", "#ff0000");
        other.replace("mode = \"dark\"", "mode = \"light\"");
        writeTheme(dir.path(), other, "flexoki-light");
        QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 3000);
        QCOMPARE(t.accent(), QColor("#ff0000"));
        QVERIFY(!t.dark());
        QCOMPARE(t.themeName(), "flexoki-light");
    }
    void withAlpha() {
        QTemporaryDir dir;
        ThemeProvider t(dir.path());
        const QColor c = t.withAlpha(QColor("#ffffff"), 0.25);
        // QColor stores alpha as a 16-bit fixed-point channel, so setAlphaF(0.25)/alphaF()
        // round-trips to ~0.2500038 rather than exactly 0.25 (qRound(0.25*65535)=16384,
        // 16384/65535.0=0.2500038...). This is inherent Qt behavior, not implementation-specific,
        // so a tight QCOMPARE would fail for any correct implementation of withAlpha().
        QVERIFY(qAbs(c.alphaF() - 0.25) < 0.001);
        QCOMPARE(c.red(), 255);
    }
};
QTEST_GUILESS_MAIN(tst_themeprovider)
#include "tst_themeprovider.moc"
