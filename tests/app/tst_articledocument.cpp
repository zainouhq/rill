#include <QtTest>
#include <QTemporaryDir>
#include "reader/ArticleDocument.h"
#include "theme/ThemeProvider.h"

using namespace rill;

class tst_articledocument : public QObject {
    Q_OBJECT
private slots:
    void bionicBoldsWordPrefixes() {
        QCOMPARE(bionicHtml("hello"), "<b class=\"rb\">he</b>llo");                     // 5 letters → ceil(2.0) = 2
        QCOMPARE(bionicHtml("it is"), "it is");                                          // < 3 letters untouched
        QCOMPARE(bionicHtml("<p>reading mode</p>"), "<p><b class=\"rb\">rea</b>ding <b class=\"rb\">mo</b>de</p>");
        QCOMPARE(bionicHtml("<pre>keep this</pre> <code>x = 1;</code> <script>var a;</script> ok"),
                 "<pre>keep this</pre> <code>x = 1;</code> <script>var a;</script> ok");
        QCOMPARE(bionicHtml("<a href=\"https://example.com/longpath\">link</a>"),
                 "<a href=\"https://example.com/longpath\"><b class=\"rb\">li</b>nk</a>");   // attributes untouched
        QCOMPARE(bionicHtml("caf&eacute; naïve"), "<b class=\"rb\">ca</b>f&eacute; <b class=\"rb\">na</b>ïve");  // entities are word boundaries
    }
    void cssUsesThemeTokensAndOptions() {
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        theme.setFontResolver([](const QString&) { return "TestSans"; });
        ArticleDocumentOptions opt; opt.readingFont = "Literata"; opt.fontSize = 19;
        const QString css = articleCss(theme, opt);
        QVERIFY(css.contains("font-family: \"Literata\""));
        QVERIFY(css.contains("font-size: 19px"));
        QVERIFY(css.contains("line-height: 1.6"));
        QVERIFY(css.contains("max-width: 680px"));
        QVERIFY(css.contains(theme.background().name()));
        QVERIFY(css.contains(theme.accent().name()));
        QVERIFY(css.contains("border-radius: 0"));
        ArticleDocumentOptions fallback;
        QVERIFY(articleCss(theme, fallback).contains("font-family: \"TestSans\""));
    }
    void documentWrapsBodyWithBaseAndStyle() {
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        theme.setFontResolver([](const QString&) { return "TestSans"; });
        ArticleDocumentOptions opt;
        const QString doc = articleDocument("<p>Body text here</p>", QUrl("https://example.com/a/b"), theme, opt);
        QVERIFY(doc.startsWith("<!doctype html>"));
        QVERIFY(doc.contains("<base href=\"https://example.com/a/b\">"));
        QVERIFY(doc.contains("<style>"));
        QVERIFY(doc.contains("<p>Body text here</p>"));
        QVERIFY(!doc.contains("<script"));
        QVERIFY(doc.contains("<meta http-equiv=\"Content-Security-Policy\" content=\"script-src 'none'\">"));
        opt.bionic = true;
        QVERIFY(articleDocument("<p>Body text here</p>", QUrl(), theme, opt).contains("<b class=\"rb\">Bo</b>dy"));
    }
};
QTEST_GUILESS_MAIN(tst_articledocument)
#include "tst_articledocument.moc"
