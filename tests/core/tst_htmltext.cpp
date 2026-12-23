#include <QtTest>
#include <QElapsedTimer>
#include "parse/HtmlText.h"

using namespace rill;

class tst_htmltext : public QObject {
    Q_OBJECT
private slots:
    void legacyHeaderAndBom() {
        QCOMPARE(HtmlText::decode("caf\xe9 \x80", "Windows-1252"), QStringLiteral("café €"));
        QCOMPARE(HtmlText::decode("\xcf\xf0\xe8\xe2\xe5\xf2", "cp1251"), QStringLiteral("Привет"));
        QCOMPARE(HtmlText::decode("\xef\xbb\xbf" "caf\xc3\xa9", "windows-1251"), QStringLiteral("café"));
    }
#ifndef Q_OS_WIN
    void legacyEncodings_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<QString>("text");
        QTest::newRow("ISO-8859-2") << QByteArray("\xb9koda \xbelu\xbb") << QStringLiteral("škoda žluť");
        QTest::newRow("windows-1250") << QByteArray("\x9akoda") << QStringLiteral("škoda");
        QTest::newRow("KOI8-R") << QByteArray("\xf0\xd2\xc9\xd7\xc5\xd4") << QStringLiteral("Привет");
        QTest::newRow("Shift_JIS") << QByteArray("\x93\xfa\x96{ \\~ \x87\x40") << QStringLiteral("日本 \\~ ①");
        QTest::newRow("x-sjis") << QByteArray("\x93\xfa\x96{") << QStringLiteral("日本");
        QTest::newRow("EUC-JP") << QByteArray("\xc6\xfc\xcb\xdc \\~") << QStringLiteral("日本 \\~");
        QTest::newRow("gb2312") << QByteArray("\xd6\xd0\xce\xc4 \\~") << QStringLiteral("中文 \\~");
        QTest::newRow("GBK") << QByteArray("\xd6\xd0\xce\xc4") << QStringLiteral("中文");
        QTest::newRow("Big5") << QByteArray("\xa4\xa4\xa4\xe5") << QStringLiteral("中文");
        QTest::newRow("EUC-KR") << QByteArray("\xc7\xd1\xb1\xdb \\~") << QStringLiteral("한글 \\~");
        QTest::newRow("ks_c_5601-1987") << QByteArray("\xc7\xd1\xb1\xdb") << QStringLiteral("한글");
    }
    void legacyEncodings() {
        QFETCH(QByteArray, bytes);
        QFETCH(QString, text);
        const QByteArray charset = QTest::currentDataTag();
        QCOMPARE(HtmlText::decodeCharset(bytes, charset), text);
        // Longer than any buffer the decoder may use.
        QCOMPARE(HtmlText::decodeCharset(bytes.repeated(5000), charset), text.repeated(5000));
    }
    void pageNamesItsEncoding() {
        const QByteArray word = "\xf0\xd2\xc9\xd7\xc5\xd4";
        const auto text = QStringLiteral("Привет");
        QVERIFY(HtmlText::decode("<head><meta charset=\"koi8-r\"></head>" + word, "").endsWith(text));
        QVERIFY(HtmlText::decode("<meta http-equiv=\"Content-Type\" content=\"text/html; charset=koi8-r\">" + word, "").endsWith(text));
        QVERIFY(HtmlText::decode("<meta charset=\"no-such\">caf\xc3\xa9", "").endsWith(QStringLiteral("café")));
    }
    void damagedLegacyTextKeepsTheRest() {
        const auto text = HtmlText::decodeCharset("\xd6\xd0\xff\xce\xc4 ok \xd6", "GBK");
        QVERIFY(text);
        QVERIFY2(text->startsWith(u'中') && text->contains(QStringLiteral("文 ok ")), qPrintable(*text));
    }
#endif
    void unknownCharsetIsNoText() {
        QVERIFY(!HtmlText::decodeCharset("text", "no-such-charset"));
        QVERIFY(!HtmlText::decodeCharset("text", ""));
    }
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
    void decodesFullEntitySet() {
        QCOMPARE(HtmlText::toPlainText("caf&eacute; f&uuml;r Gr&uuml;&szlig;e &laquo;x&raquo; &middot; &bull; &times; &frac12; &AMP; &Omega;&hearts; &rarr;"),
                 QString::fromUtf8("café für Grüße «x» · • × ½ & Ω♥ →"));
        QCOMPARE(HtmlText::toPlainText("soft&shy;hyphen &unknown; AT&T"), "softhyphen &unknown; AT&T");
        QCOMPARE(HtmlText::entity("eacute"), QString::fromUtf8("é"));
        QCOMPARE(HtmlText::entity("Eacute"), QString::fromUtf8("É"));
        QCOMPARE(HtmlText::entity("lang"), QString(QChar(0x27E8)));
        QVERIFY(HtmlText::entity("nosuch").isNull());
    }
    void numericReferencesFollowHtml5() {
        const QString fffd(QChar(0xFFFD));
        QCOMPARE(HtmlText::toPlainText("a&#0;b"), "a" + fffd + "b");                       // no NUL
        QCOMPARE(HtmlText::toPlainText("a&#xD800;b"), "a" + fffd + "b");                   // no lone surrogate
        QCOMPARE(HtmlText::toPlainText("a&#x110000;b&#99999999999;c"), "a" + fffd + "b" + fffd + "c");
        QCOMPARE(HtmlText::toPlainText("&#x80;&#150;&#x9F;"), QString::fromUtf8("€–Ÿ"));  // windows-1252
        QCOMPARE(HtmlText::toPlainText("&#x1F600;"), QString::fromUtf8("\xF0\x9F\x98\x80"));
    }
    void unclosedScriptIsDroppedInLinearTime() {
        QCOMPARE(HtmlText::toPlainText("<p>a</p><script>var secret = 1;"), "a");
        QCOMPARE(HtmlText::toPlainText("a<STYLE type=x>p{}</Style >b<script src=x/>c"), "abc");
        QString many;
        for (int i = 0; i < 20000; ++i) many += "<script>xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx ";
        QString lts;
        for (int i = 0; i < 80000; ++i) lts += "<!-- ";
        QElapsedTimer t;
        t.start();
        QCOMPARE(HtmlText::toPlainText(many), "");
        QCOMPARE(HtmlText::toPlainText("x " + lts), "x");
        QVERIFY2(t.elapsed() < 500, qPrintable(QString("took %1 ms").arg(t.elapsed())));
    }
    void commentsAndQuotedAttributesDontLeak() {
        QCOMPARE(HtmlText::toPlainText("<p>a</p><!-- a > b --><p>c</p>"), "a c");
        QCOMPARE(HtmlText::toPlainText("<!--[if mso]><style>.x{}</style><![endif]-->Hello"), "Hello");
        QCOMPARE(HtmlText::toPlainText("<img alt=\"a > b\" title='c > d' src=\"x\">text"), "text");
        QCOMPARE(HtmlText::toPlainText("<p class=it's>kept</p> after"), "kept after");
        QCOMPARE(HtmlText::toPlainText("a < b and c > d"), "a < b and c > d");
        QCOMPARE(HtmlText::toPlainText("truncated <a href=\"https://exa"), "truncated");
    }
    void moreBlockTagsSeparateWords() {
        QCOMPARE(HtmlText::toPlainText("<dl><dt>Term</dt><dd>Def</dd></dl><hr>After<nav>Nav</nav><aside>Side</aside>"
                                       "<main>Main</main><table><caption>Cap</caption></table><details>Det</details>"),
                 "Term Def After Nav Side Main Cap Det");
    }
    void literalNbspCollapses() {
        QCOMPARE(HtmlText::toPlainText(QString::fromUtf8("a\xC2\xA0\xC2\xA0 b")), "a b");
    }
    void titleTextOnlyStripsHtmlTags() {
        QCOMPARE(HtmlText::titleText("Why vector<int> beats list<T>"), "Why vector<int> beats list<T>");
        QCOMPARE(HtmlText::titleText("<b>Bold</b> and <em>em</em> &amp; 1 < 2"), "Bold and em & 1 < 2");
        QCOMPARE(HtmlText::toPlainText("Why vector<int> beats"), "Why vector beats");     // HTML content: a tag
    }
    void summaryDoesNotSplitSurrogatePair() {
        const QString emoji = QString::fromUtf8("\xF0\x9F\x98\x80");
        const QString sum = HtmlText::summary(QString(299, 'a') + emoji + "bbb");
        QCOMPARE(sum, QString(299, 'a') + QStringLiteral("…"));
        QCOMPARE(QString::fromUtf8(sum.toUtf8()), sum);
    }
};
QTEST_GUILESS_MAIN(tst_htmltext)
#include "tst_htmltext.moc"
