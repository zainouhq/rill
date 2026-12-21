#include <QtTest>
#include <QFile>
#include <QTemporaryDir>
#include "theme/ThemeProvider.h"

using namespace rill;

static QString fixtureText() {
    QFile f(QStringLiteral(RILL_FIXTURES_DIR "/theme/colors.toml"));
    if (!f.open(QIODevice::ReadOnly)) qFatal("cannot open fixture %s", qPrintable(f.fileName()));
    return QString::fromUtf8(f.readAll());
}

static void writeTheme(const QString& stateDir, const QString& colorsToml, const QString& name) {
    QDir().mkpath(stateDir + "/theme");
    QFile c(stateDir + "/theme/colors.toml");
    if (!c.open(QIODevice::WriteOnly | QIODevice::Truncate)) qFatal("cannot write %s", qPrintable(c.fileName()));
    c.write(colorsToml.toUtf8()); c.close();
    QFile n(stateDir + "/theme.name");
    if (!n.open(QIODevice::WriteOnly | QIODevice::Truncate)) qFatal("cannot write %s", qPrintable(n.fileName()));
    n.write(name.toUtf8() + "\n"); n.close();
}

class tst_themeprovider : public QObject {
    Q_OBJECT
private slots:
    void desktopDefaultsSurviveReadingOverrides() {
        QTemporaryDir dir;
        ThemeProvider t(dir.path());
        QString sans = "System UI";
        t.setFontResolver([&](const QString& alias) { return alias == "monospace" ? QString("Mono") : sans; });
        t.setReadingFontOverride("Literata");
        QCOMPARE(t.fontFamily(), "Mono");
        QCOMPARE(t.systemFontFamily(), "System UI");
        QCOMPARE(t.readingFontFamily(), "Literata");
        sans = "New UI";
        t.reload();
        QCOMPARE(t.systemFontFamily(), "New UI");
        QCOMPARE(t.readingFontFamily(), "Literata");
        t.setReadingFontOverride({});
        QCOMPARE(t.readingFontFamily(), "New UI");
    }
    void followsSystemAppearanceAfterThemeRemoval() {
        QTemporaryDir dir;
        ThemeProvider t(dir.path());
        t.setFontResolver([](const QString& alias) { return alias; });
        QSignalSpy spy(&t, &ThemeProvider::changed);
        t.setFallbackDark(false);
        QCOMPARE(t.background(), QColor("#fafafa"));
        t.setFallbackDark(false);
        QCOMPARE(spy.count(), 1);
        writeTheme(dir.path(), fixtureText(), "osaka-jade");
        QTRY_VERIFY(t.omarchy());
        spy.clear();
        t.setFallbackDark(true);
        t.setFallbackDark(false);
        QCOMPARE(spy.count(), 0);
        QCOMPARE(t.background(), QColor("#111c18"));
        QVERIFY(QFile::remove(dir.filePath("theme/colors.toml")));
        QTRY_VERIFY(!t.omarchy());
        QCOMPARE(t.background(), QColor("#fafafa"));
        t.setFallbackDark(true);
        QCOMPARE(t.background(), QColor("#1e1e1e"));
    }
    void picksUpLateInstallAndLiveDesktopOverrides() {
        QTemporaryDir dir;
        const auto state = dir.filePath("state/omarchy/current");
        const auto config = dir.filePath("config");
        ThemeProvider t(state, config);
        QString family = "Original";
        t.setFontResolver([&](const QString&) { return family; });
        QVERIFY(!t.omarchy());
        QCOMPARE(t.textSize(), 12);
        writeTheme(state, fixtureText(), "osaka-jade");
        auto write = [](const QString& path, const QByteArray& data) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            QSaveFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(data), data.size());
            QVERIFY(file.commit());
        };
        write(state + "/theme/shell.toml", "[font]\nbase-size = 14\n");
        QTRY_VERIFY(t.omarchy());
        QCOMPARE(t.textSize(), 14);
        const auto shell = config + "/omarchy/shell.toml";
        write(shell, "[bar]\nbase-size = 20\n[font] # override\nbase-size = 16 # px\n");
        QTRY_COMPARE(t.textSize(), 16);
        write(shell, "[font]\nbase-size = 99\n");
        QTRY_COMPARE(t.textSize(), 14);
        family = "Changed";
        write(config + "/fontconfig/fonts.conf", "<fontconfig/>");
        QTRY_COMPARE(t.fontFamily(), family);
        QSignalSpy spy(&t, &ThemeProvider::changed);
        t.reload();
        QCOMPARE(spy.count(), 0);
    }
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
    void parsesQuotedTomlStrings() {
        const auto map = ThemeProvider::parseColorsToml(QString::fromUtf8(
            "\xEF\xBB\xBF" "mode = \"light\"\n"
            "accent = \"#7aa2f7\" # comment\n"
            "red = '#ff0000'\n"
            "green=\"#00ff00\"#c\n"
            "blue = #0000ff # bare\n"
            "broken = \"#123456\n"));
        QCOMPARE(map.value("mode"), "light");
        QCOMPARE(map.value("accent"), "#7aa2f7");
        QCOMPARE(map.value("red"), "#ff0000");
        QCOMPARE(map.value("green"), "#00ff00");
        QCOMPARE(map.value("blue"), "#0000ff");
        QVERIFY(!map.contains("broken"));
    }
    void invalidColourFallsBackToPalette() {
        QTemporaryDir dir;
        QString text = fixtureText();
        text.replace("accent = \"#509475\"", "accent = \"not-a-colour\"");
        writeTheme(dir.path(), text, "osaka-jade");
        ThemeProvider t(dir.path());
        t.setFontResolver([](const QString&) { return "X"; });
        QVERIFY(t.accent().isValid());
        QVERIFY(t.accent() != QColor("#ff00ff"));
        QCOMPARE(t.red(), QColor("#FF5345"));
    }
    void generatedLightThemeIsLight() {
        // Omarchy's colors.toml generated from an alacritty-only theme (Solarized Light): no mode,
        // no shaded or named tokens.
        QTemporaryDir dir;
        writeTheme(dir.path(),
                   "accent = \"#268bd2\"\nselection = \"#eee8d5\"\n\nbackground = \"#fdf6e3\"\nforeground = \"#657b83\"\n\n"
                   "color0 = \"#fdf6e3\"\ncolor1 = \"#dc322f\"\ncolor2 = \"#859900\"\ncolor3 = \"#b58900\"\ncolor4 = \"#268bd2\"\n"
                   "color5 = \"#d33682\"\ncolor6 = \"#2aa198\"\ncolor7 = \"#657b83\"\ncolor8 = \"#002b36\"\ncolor9 = \"#cb4b16\"\n"
                   "color10 = \"#586e75\"\ncolor11 = \"#657b83\"\ncolor12 = \"#839496\"\ncolor13 = \"#6c71c4\"\ncolor14 = \"#93a1a1\"\ncolor15 = \"#fdf6e3\"\n",
                   "solarized-light");
        ThemeProvider t(dir.path());
        t.setFontResolver([](const QString&) { return "X"; });
        QVERIFY(t.omarchy());
        QVERIFY(!t.dark());
        const int bg = qGray(t.background().rgb()), fg = qGray(t.foreground().rgb());
        QVERIFY(qGray(t.brightForeground().rgb()) < fg);           // unread titles: more contrast, not white
        for (const QColor& c : {t.darkBackground(), t.darkerBackground(), t.lighterBackground()}) {
            QVERIFY2(qGray(c.rgb()) < bg && qGray(c.rgb()) > 200, qPrintable(c.name()));
        }
        QVERIFY(qGray(t.darkerBackground().rgb()) < qGray(t.darkBackground().rgb()));
        // Solarized's bright black is a base tone darker than the foreground: not used for metadata.
        const int meta = qGray(t.darkForeground().rgb());
        QVERIFY2(meta > fg && meta < bg, qPrintable(t.darkForeground().name()));
        QCOMPARE(t.red(), QColor("#dc322f"));
        QCOMPARE(t.green(), QColor("#859900"));
        QCOMPARE(t.yellow(), QColor("#b58900"));
        QCOMPARE(t.blue(), QColor("#268bd2"));
        QCOMPARE(t.magenta(), QColor("#d33682"));
        QCOMPARE(t.cyan(), QColor("#2aa198"));
        QCOMPARE(t.accent(), QColor("#268bd2"));
    }
    void generatedDarkThemeIsDark() {
        QTemporaryDir dir;
        writeTheme(dir.path(),
                   "accent = \"#7aa2f7\"\nselection = \"#283457\"\nbackground = \"#1a1b26\"\nforeground = \"#c0caf5\"\n"
                   "color1 = \"#f7768e\"\ncolor8 = \"#414868\"\n", "generated-dark");
        ThemeProvider t(dir.path());
        t.setFontResolver([](const QString&) { return "X"; });
        QVERIFY(t.dark());
        QCOMPARE(t.red(), QColor("#f7768e"));
        QCOMPARE(t.darkForeground(), QColor("#414868"));
        QVERIFY(qGray(t.darkBackground().rgb()) < qGray(t.background().rgb()));
        QVERIFY(qGray(t.lighterBackground().rgb()) > qGray(t.background().rgb()));
        QVERIFY(qGray(t.brightForeground().rgb()) > qGray(t.foreground().rgb()));
    }
    void explicitModeWins() {
        QTemporaryDir dir;
        writeTheme(dir.path(), "mode = \"dark\"\nbackground = \"#eeeeee\"\nforeground = \"#111111\"\n", "odd");
        ThemeProvider t(dir.path());
        t.setFontResolver([](const QString&) { return "X"; });
        QVERIFY(t.dark());
    }
    void unchangedReadingFontDoesNotRestyle() {
        QTemporaryDir dir;
        ThemeProvider t(dir.path());
        t.setFontResolver([](const QString&) { return "X"; });
        QSignalSpy spy(&t, &ThemeProvider::changed);
        t.setReadingFontOverride("Literata");
        QCOMPARE(spy.count(), 1);
        t.setReadingFontOverride("Literata");
        QCOMPARE(spy.count(), 1);
        t.setReadingFontOverride("");
        QCOMPARE(spy.count(), 2);
        QCOMPARE(t.readingFontFamily(), "X");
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
