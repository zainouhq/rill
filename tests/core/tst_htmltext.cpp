#include <QtTest>
#include "parse/HtmlText.h"

using namespace rill;

class tst_htmltext : public QObject {
    Q_OBJECT
private slots:
    void stripsTags() {
        QCOMPARE(HtmlText::toPlainText("<p>Hello <b>world</b></p>"), "Hello world");
    }
    void blockTagsBecomeSpaces() {
        QCOMPARE(HtmlText::toPlainText("<p>One</p><p>Two</p><br>Three"), "One Two Three");
    }
    void dropsScriptAndStyle() {
        QCOMPARE(HtmlText::toPlainText("<style>p{}</style>A<script>x()</script>B"), "AB");
    }
    void decodesEntities() {
        QCOMPARE(HtmlText::toPlainText("a &amp; b &lt;c&gt; &quot;d&quot; &#39;e&#39; &#x41; &#66; &nbsp;f"),
                 "a & b <c> \"d\" 'e' A B f");
    }
    void collapsesWhitespace() {
        QCOMPARE(HtmlText::toPlainText("  a \n\n  b\t c  "), "a b c");
    }
    void summaryTruncatesOnWordBoundaryWithEllipsis() {
        const QString html = "<p>The quick brown fox jumps over the lazy dog</p>";
        QCOMPARE(HtmlText::summary(html, 20), "The quick brown fox…");
    }
    void summaryReturnsWholeShortText() {
        QCOMPARE(HtmlText::summary("<p>Short</p>", 300), "Short");
    }
};
QTEST_GUILESS_MAIN(tst_htmltext)
#include "tst_htmltext.moc"
