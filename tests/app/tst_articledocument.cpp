#include <QtTest>
#include <QTemporaryDir>
#include "reader/ArticleDocument.h"
#include "theme/ThemeProvider.h"

using namespace rill;
using namespace Qt::StringLiterals;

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
    void bionicLeavesMarkupIntact() {
        // A '>' inside a quoted attribute value does not end the tag; an unquoted apostrophe does not open a quote.
        QCOMPARE(bionicHtml("<img alt=\"a > b\" src=\"https://example.com/longname.png\"> words"),
                 "<img alt=\"a > b\" src=\"https://example.com/longname.png\"> <b class=\"rb\">wo</b>rds");
        QCOMPARE(bionicHtml("<a title=it's href=/x>link</a>"), "<a title=it's href=/x><b class=\"rb\">li</b>nk</a>");
        // Text that is not prose, or whose element would break with markup inside, passes through, nesting included.
        const QString kept = "<svg viewBox=\"0 0 10 10\"><text x=\"1\">Label text</text><svg><title>Inner</title></svg><desc>more</desc></svg>"
                             "<math><mi>sin</mi></math><textarea>raw <words></textarea><title>Page title</title>"
                             "<PRE><code>keep this</code> also</PRE><style>p > a { color: red }</style>"
                             "<script>if (a<b) x = '</p>';</script><!-- comment > words -->";
        QCOMPARE(bionicHtml(kept + " after"), kept + " <b class=\"rb\">af</b>ter");
        QCOMPARE(bionicHtml("<svg/> after"), "<svg/> <b class=\"rb\">af</b>ter");
        // A self-closing SVG title closes, also inside pre: the prose after it is still read.
        QCOMPARE(bionicHtml("<pre><svg><title/></svg></pre> after"), "<pre><svg><title/></svg></pre> <b class=\"rb\">af</b>ter");
        QCOMPARE(bionicHtml("a < b and more"), "a < b <b class=\"rb\">an</b>d <b class=\"rb\">mo</b>re");   // a lone '<' is text
        // Lengths are counted in code points, so a word outside the BMP is never split inside a surrogate pair.
        QCOMPARE(bionicHtml(u"\U00010330\U00010331\U00010332"_s), u"<b class=\"rb\">\U00010330\U00010331</b>\U00010332"_s);
        QCOMPARE(bionicHtml(u"\U00010330\U00010331"_s), u"\U00010330\U00010331"_s);
        // Combining marks stay with their letter.
        QCOMPARE(bionicHtml(u"nai\u0308ve"_s), u"<b class=\"rb\">na</b>i\u0308ve"_s);
        QCOMPARE(bionicHtml(u"ve\u0301ro"_s), u"<b class=\"rb\">ve\u0301</b>ro"_s);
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
    // Line spacing and column width: the defaults keep the classic look, the choices replace only
    // the body's line-height and the column's max-width.
    void cssAppliesLineSpacingAndColumnWidth_data() {
        QTest::addColumn<int>("lineHeight");
        QTest::addColumn<int>("measure");
        QTest::addColumn<QString>("bodyRule");
        QTest::addColumn<QString>("columnRule");
        const QString body = u"body { margin: 0; padding: 32px 24px 64px; font-family: \"Literata\", sans-serif; font-size: 19px; line-height: %1; }"_s;
        QTest::newRow("defaults") << 160 << 0 << body.arg("1.6") << u".rill-body { max-width: 680px; margin: 0 auto; overflow-wrap: anywhere; }"_s;
        QTest::newRow("tight 60") << 140 << 60 << body.arg("1.4") << u".rill-body { max-width: 60ch; margin: 0 auto; overflow-wrap: anywhere; }"_s;
        QTest::newRow("72") << 160 << 72 << body.arg("1.6") << u".rill-body { max-width: 72ch; margin: 0 auto; overflow-wrap: anywhere; }"_s;
        QTest::newRow("loose 84") << 180 << 84 << body.arg("1.8") << u".rill-body { max-width: 84ch; margin: 0 auto; overflow-wrap: anywhere; }"_s;
        QTest::newRow("fluid") << 180 << kMeasureFluid << body.arg("1.8") << u".rill-body { max-width: none; margin: 0 auto; overflow-wrap: anywhere; }"_s;
        QTest::newRow("hand-edited") << 145 << -7 << body.arg("1.45") << u".rill-body { max-width: 680px; margin: 0 auto; overflow-wrap: anywhere; }"_s;
    }
    void cssAppliesLineSpacingAndColumnWidth() {
        QFETCH(int, lineHeight);
        QFETCH(int, measure);
        QFETCH(QString, bodyRule);
        QFETCH(QString, columnRule);
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        ArticleDocumentOptions opt;
        opt.readingFont = "Literata"; opt.fontSize = 19; opt.lineHeight = lineHeight; opt.measure = measure;
        const QString css = articleCss(theme, opt);
        QVERIFY2(css.contains(bodyRule), qPrintable(css));
        QVERIFY2(css.contains(columnRule), qPrintable(css));
        QVERIFY(css.contains("line-height: 1.25"));          // headings keep their own spacing
        // Bionic Reading only adds markup: the same typography applies around it.
        opt.bionic = true;
        const QString doc = articleDocument("<p>Body text here</p>", {}, theme, opt);
        QVERIFY(doc.contains(bodyRule) && doc.contains(columnRule));
        QVERIFY(doc.contains("<b class=\"rb\">Bo</b>dy"));
    }
    void defaultOptionsKeepTheClassicColumn() {
        const ArticleDocumentOptions opt;
        QCOMPARE(opt.lineHeight, 160);
        QCOMPARE(opt.measure, kMeasureClassic);
    }
    // Quotes and table cells follow the text direction, so right-to-left articles read correctly.
    void cssFollowsTextDirection() {
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        const QString css = articleCss(theme, {});
        QVERIFY(css.contains("padding: 0; padding-inline-start: 16px; border-inline-start: 2px solid"));
        QVERIFY(css.contains("text-align: start;"));
        QVERIFY(!css.contains("border-left") && !css.contains("text-align: left"));
    }
    void cssFollowsThemeModeAndKeepsEmbedsInProportion() {
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        theme.setFontResolver([](const QString&) { return "TestSans"; });
        theme.setFallbackDark(true);
        QVERIFY(articleCss(theme, {}).contains(":root { color-scheme: dark; }"));
        theme.setFallbackDark(false);
        const QString css = articleCss(theme, {});
        QVERIFY(css.contains(":root { color-scheme: light; }"));
        // height:auto would squash an iframe to its 150 px default; tst_readerextractor renders the result.
        QVERIFY(css.contains("img, video { max-width: 100%; height: auto; }"));
        QVERIFY(css.contains("aspect-ratio: attr(width type(<number>)) / attr(height type(<number>))"));
    }
    void imagePolicyPrecedesArticleMarkup() {
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        ArticleDocumentOptions opt;
        opt.remoteImages = false;
        const QString html = "<img src='photo' alt='Mountain lake'>";
        const QString blocked = articleDocument(html, {}, theme, opt);
        QVERIFY(blocked.contains(html));
        QVERIFY(blocked.indexOf("img-src data:") > 0);
        QVERIFY(blocked.indexOf("img-src data:") < blocked.indexOf(html));
        QVERIFY(!blocked.contains("https:"));
        opt.loadImagesOnce = true;
        const QString once = articleDocument(html, {}, theme, opt);
        QVERIFY(once.contains("img-src data: http: https:"));
        QVERIFY(once.contains("script-src 'none'"));
    }
    void preservesLiteralLinkExamples() {
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        // Character references render the same text in attribute values and RCDATA.
        const QString literal = "<img alt='Use <link> for stylesheets' src='photo'><pre><textarea>raw <link> text</textarea></pre>";
        const QString encoded = "<img alt='Use &lt;link> for stylesheets' src='photo'><pre><textarea>raw &lt;link> text</textarea></pre>";
        ArticleDocumentOptions opt;
        opt.remoteImages = false;
        for (bool once : {false, true}) {
            opt.loadImagesOnce = once;
            const auto doc = articleDocument(literal + "<LINK rel='preconnect' href='https://example.test'>", {}, theme, opt);
            QVERIFY(doc.contains(encoded));
            QVERIFY(!doc.contains("rel='preconnect'"));
        }
        opt.remoteImages = true;
        QVERIFY(articleDocument(literal, {}, theme, opt).contains(literal));
    }
    // Whatever the tokenizer misreads, no link start tag or srcdoc attribute survives.
    void neutralizesRemainingLinkMarkup_data() {
        QTest::addColumn<QString>("html");
        QTest::newRow("abrupt comment") << u"<!--><LINK rel=preconnect href=https://a.test>"_s;
        QTest::newRow("dash comment") << u"<!---><link\trel=dns-prefetch href=//b.test>"_s;
        QTest::newRow("bang comment") << u"<!-- x --!><Link/rel=preload href=https://c.test>"_s;
        QTest::newRow("unclosed quote") << u"<img alt=\"x><link rel=preconnect href=https://d.test>"_s;
        QTest::newRow("xmp") << u"<xmp></textarea><link rel=preconnect href=https://e.test></xmp>"_s;
        QTest::newRow("noscript") << u"<noscript><link rel=preconnect href=https://f.test></noscript>"_s;
        QTest::newRow("raw text end") << u"<textarea></textarea\n><link rel=preconnect href=https://g.test>"_s;
        QTest::newRow("form feed") << u"<link\frel=preconnect href=https://h.test>"_s;
        QTest::newRow("end of input") << u"text <link"_s;
        QTest::newRow("srcdoc") << u"<iframe SrcDoc=\"&lt;link rel=preconnect href=https://i.test&gt;\"></iframe>"_s;
        QTest::newRow("srcdoc spaced") << u"<iframe srcdoc = '&#60;link rel=preconnect href=https://j.test>'></iframe>"_s;
    }
    void neutralizesRemainingLinkMarkup() {
        QFETCH(QString, html);
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        static const QRegularExpression linkTag(u"<link([\\t\\n\\f\\r /]|>|$)"_s, QRegularExpression::CaseInsensitiveOption);
        ArticleDocumentOptions opt;
        opt.remoteImages = false;
        for (bool once : {false, true}) {
            for (bool bionic : {false, true}) {
                opt.loadImagesOnce = once;
                opt.bionic = bionic;
                const QString doc = articleDocument(html, {}, theme, opt);
                const qsizetype body = doc.indexOf(u"<div class=\"rill-body\">"_s);
                QVERIFY(body > 0);
                const QString content = doc.sliced(body);
                QVERIFY2(!linkTag.match(content).hasMatch(), qPrintable(content));
                QVERIFY2(!content.contains(u"srcdoc"_s, Qt::CaseInsensitive), qPrintable(content));
                const qsizetype dns = doc.indexOf(u"<meta http-equiv=\"x-dns-prefetch-control\" content=\"off\">"_s);
                QVERIFY(dns > 0 && dns < body);
            }
        }
        // Automatic remote content keeps the feed's markup untouched.
        opt.remoteImages = true;
        opt.bionic = false;
        const QString automatic = articleDocument(html, {}, theme, opt);
        QVERIFY(automatic.contains(html));
        QVERIFY(!automatic.contains(u"x-dns-prefetch-control"_s));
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
