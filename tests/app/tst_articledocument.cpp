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
        // An empty element's end tag may say "/>" too. Plaintext is never prose; a comment ends at "<!-->".
        QCOMPARE(bionicHtml("<style></style/> after"), "<style></style/> <b class=\"rb\">af</b>ter");
        QCOMPARE(bionicHtml("<plaintext></plaintext> after"), "<plaintext></plaintext> after");
        QCOMPARE(bionicHtml("<!--> after"), "<!--> <b class=\"rb\">af</b>ter");
        // Prose continues where Chromium ends SVG or MathML: at an HTML element or the end of the element around it.
        QCOMPARE(bionicHtml("<svg><p>after</p>"), "<svg><p><b class=\"rb\">af</b>ter</p>");
        QCOMPARE(bionicHtml("<p><math><mrow>sin</p>after"), "<p><math><mrow>sin</p><b class=\"rb\">af</b>ter");
        // CDATA is text only inside them, up to its own end.
        QCOMPARE(bionicHtml("<svg><![CDATA[</svg>text]]>text</svg>after"), "<svg><![CDATA[</svg>text]]>text</svg><b class=\"rb\">af</b>ter");
        QCOMPARE(bionicHtml("<![CDATA[>after"), "<![CDATA[><b class=\"rb\">af</b>ter");
        QCOMPARE(bionicHtml("a < b and more"), "a < b <b class=\"rb\">an</b>d <b class=\"rb\">mo</b>re");   // a lone '<' is text
        // Lengths are counted in code points, so a word outside the BMP is never split inside a surrogate pair.
        QCOMPARE(bionicHtml(u"\U00010330\U00010331\U00010332"_s), u"<b class=\"rb\">\U00010330\U00010331</b>\U00010332"_s);
        QCOMPARE(bionicHtml(u"\U00010330\U00010331"_s), u"\U00010330\U00010331"_s);
        // Combining marks stay with their letter.
        QCOMPARE(bionicHtml(u"nai\u0308ve"_s), u"<b class=\"rb\">na</b>i\u0308ve"_s);
        QCOMPARE(bionicHtml(u"ve\u0301ro"_s), u"<b class=\"rb\">ve\u0301</b>ro"_s);
    }
    void youtubePlayer_data() {
        QTest::addColumn<QString>("link");
        QTest::addColumn<QString>("video");
        QTest::addColumn<bool>("upright");
        QTest::newRow("watch") << "https://www.youtube.com/watch?app=desktop&v=a-b_c1234XY&t=5s" << "a-b_c1234XY" << false;
        QTest::newRow("mobile") << "http://m.youtube.com/watch?v=a-b_c1234XY" << "a-b_c1234XY" << false;
        QTest::newRow("short link") << "https://youtu.be/a-b_c1234XY?si=x" << "a-b_c1234XY" << false;
        QTest::newRow("short") << "https://www.youtube.com/shorts/a-b_c1234XY" << "a-b_c1234XY" << true;
        QTest::newRow("live") << "https://youtube.com/live/a-b_c1234XY?feature=share" << "a-b_c1234XY" << false;
        QTest::newRow("channel") << "https://www.youtube.com/@name/videos" << "" << false;
        QTest::newRow("playlist") << "https://www.youtube.com/playlist?list=PLa-b_c1234XY" << "" << false;
        QTest::newRow("too long") << "https://youtu.be/a-b_c1234XYZ" << "" << false;
        QTest::newRow("markup") << "https://www.youtube.com/watch?v=\"><script>1" << "" << false;
        QTest::newRow("other site") << "https://example.com/watch?v=a-b_c1234XY" << "" << false;
        QTest::newRow("lookalike") << "https://www.youtube.com.example.com/watch?v=a-b_c1234XY" << "" << false;
        QTest::newRow("scheme") << "file://youtu.be/a-b_c1234XY" << "" << false;
    }
    void youtubePlayer() {
        QFETCH(QString, link);
        QFETCH(QString, video);
        QFETCH(bool, upright);
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        theme.setFontResolver([](const QString&) { return "TestSans"; });
        const QUrl url(link);
        const QString html = articleDocument("<p>Text</p>", url, theme, {});
        const QString player = "<iframe class=\"rill-player" + QString(upright ? " rill-upright" : "") + "\" title=\"YouTube\" "
            "src=\"https://www.youtube-nocookie.com/embed/" + video + "?fs=0\"></iframe>";
        QVERIFY(html.contains("<div class=\"rill-body\">" + (video.isEmpty() ? QString() : player) + "<p>Text</p></div>"));
        QCOMPARE(documentUrl(url), video.isEmpty() ? url : QUrl("https://org.rill.rill/"));
        if (link.startsWith("http")) QVERIFY(html.contains("<base href=\"" + url.toString(QUrl::FullyEncoded).toHtmlEscaped() + "\">"));
    }
    void youtubePlayerAppearsOnce() {
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        theme.setFontResolver([](const QString&) { return "TestSans"; });
        const QUrl url("https://www.youtube.com/watch?v=aaaaaaaaaaa");
        const auto frames = [&](const QString& body) { return articleDocument(body, url, theme, {}).count("<iframe"); };
        // The feed's own player of the video, which could start by itself, gives way to Rill's.
        for (const char* host : {"https://www.youtube.com", "//www.youtube-nocookie.com", "https://youtube.com"}) {
            const QString body = QString("<p>Before</p><iframe allow=\"autoplay\" src=\"%1/embed/aaaaaaaaaaa?autoplay=1&amp;mute=1\">x</iframe><p>After</p>").arg(host);
            QCOMPARE(frames(body), 1);
            const QString html = articleDocument(body, url, theme, {});
            QVERIFY(html.contains("<iframe class=\"rill-player\"") && !html.contains("autoplay") && html.contains("<p>After</p>"));
        }
        // So does one that hides the same player from a comparison of addresses.
        const QString hidden[]{
            "<iframe src=\"https://www.youtube-nocookie.com/embed/aaaaa\naaaaaa?autoplay=1\"></iframe>",
            "<iframe src=\"https:\\\\www.youtube.com\\embed\\aaaaaaaaaaa\"></iframe>",
            "<iframe srcdoc=\"&lt;iframe src='https://www.youtube.com/embed/aaaaaaaaaaa'>&lt;/iframe>\"></iframe>",
            "<iframe src=\"https://example.com/\" srcdoc=\"<p>x</p>\"></iframe>", "<iframe></iframe>",
            "<iframe src=\"\" data-src=\"https://www.youtube.com/embed/aaaaaaaaaaa\"></iframe>"};
        for (const QString& body : hidden) QVERIFY2(frames(body) == 1, qPrintable(body));
        for (const char* other : {"<iframe src=\"https://www.youtube.com/embed/bbbbbbbbbbb\"></iframe>", "<iframe src=\"//example.com/map?q=a b\"></iframe>",
                                  "<!-- <iframe src=\"https://www.youtube.com/embed/aaaaaaaaaaa\"></iframe> -->"})
            QCOMPARE(frames(other), 2);
        QVERIFY(articleDocument({}, url, theme, {}).contains("object-src 'none'"));
        QVERIFY(!articleDocument({}, QUrl("https://example.com/"), theme, {}).contains("object-src"));
        // Other articles keep the players they came with.
        QVERIFY(articleDocument("<iframe src=\"https://www.youtube.com/embed/aaaaaaaaaaa\"></iframe>", QUrl("https://example.com/"), theme, {})
                    .contains("<iframe src=\"https://www.youtube.com/embed/aaaaaaaaaaa\"></iframe>"));

        // The feed's picture of the video makes way for the player. Any other stays.
        const QString picture = "<p><img src=\"https://i2.ytimg.com/vi/%1/hqdefault.jpg\"></p><p>Text</p>";
        const auto shown = [&](const QString& id) { return articleDocument(picture.arg(id), url, theme, {}).contains("hqdefault"); };
        QVERIFY(!shown("aaaaaaaaaaa"));
        QVERIFY(shown("bbbbbbbbbbb"));
    }
    void youtubePlayerNeedsRemoteImages() {
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        theme.setFontResolver([](const QString&) { return "TestSans"; });
        ArticleDocumentOptions opt;
        opt.remoteImages = false;
        const QUrl url("https://youtu.be/aaaaaaaaaaa");
        const QString blocked = articleDocument("<p>Text</p>", url, theme, opt);
        QVERIFY(!blocked.contains("<iframe") && !blocked.contains("frame-src"));
        opt.loadImagesOnce = true;
        const QString once = articleDocument("<p>Text</p>", url, theme, opt);
        QVERIFY(once.contains("<iframe class=\"rill-player\""));
        QVERIFY(once.contains("; frame-src https://www.youtube-nocookie.com/embed/aaaaaaaaaaa\""));
        QVERIFY(!articleDocument("<p>Text</p>", QUrl("https://example.com/"), theme, opt).contains("frame-src"));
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
        QVERIFY(css.contains("figcaption, .byline, small { color: " + theme.foreground().name()));
        QVERIFY(css.contains("border-radius: 0"));
        ArticleDocumentOptions fallback;
        QVERIFY(articleCss(theme, fallback).contains("font-family: serif;"));
        fallback.editorial = false;
        QVERIFY(articleCss(theme, fallback).contains("font-family: \"TestSans\""));
    }
    void readingFamilyPrecedesThePreset() {
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        theme.setFontResolver([](const QString&) { return "TestSans"; });
        ArticleDocumentOptions opt;
        opt.readingFont = "Literata";
        QVERIFY(articleCss(theme, opt).contains("font-family: \"Literata\", serif;"));
        opt.editorial = false;
        QVERIFY(articleCss(theme, opt).contains("font-family: \"Literata\", sans-serif;"));
        opt.readingFont = "Name \"</style><p>not markup</p>";
        QVERIFY(!articleCss(theme, opt).contains("</style>"));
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
        opt.editorial = false;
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
        QVERIFY(css.contains("iframe:not([width]):not([height]) { width: 100%; height: auto; aspect-ratio: 16 / 9; }"));
    }
    void embedRatiosWorkWithoutTypedCssAttributes() {
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        const auto html = articleDocument("<iframe height=315 WIDTH='560' style='display:block'></iframe>"
                                          "<iframe width='100%' height='166'></iframe>"
                                          "<iframe width='200' height='300; color:red'></iframe>"
                                          "<iframe width='0' height='100'></iframe>", {}, theme, {});
        const auto css = html.first(html.indexOf("</style>"));
        QVERIFY(css.contains("iframe[width=\"560\"][height=\"315\"] { height: auto; aspect-ratio: 560 / 315; }"));
        QVERIFY(!css.contains("[height=\"166\"]") && !css.contains("color:red") && !css.contains("0 / 100"));
        QVERIFY(html.contains("style='display:block'"));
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
    // ---- highlights (RILL-55) ------------------------------------------------------------
    // The same sentence twice: a highlight of the second stays on the second while the text is
    // the same, follows it when text is added before, and is not placed when the text no longer
    // tells the two apart.
    void highlightStaysOnTheSecondOccurrence() {
        const QString sentence = u"The same sentence."_s;
        const QString text = u"Intro words here. "_s + sentence + u" Middle part between them. "_s + sentence + u" Closing words."_s;
        const qsizetype second = text.lastIndexOf(sentence);
        auto h = highlightAnchor(text, second, second + sentence.size());
        QCOMPARE(h.quote, sentence);
        QCOMPARE(h.prefix, highlightPrefix(text, second));
        QCOMPARE(h.prefix.size(), kHighlightContext);
        QCOMPARE(h.suffix, u" Closing words."_s);
        QCOMPARE(h.textHash, highlightTextHash(text));

        // Same text (typography, Bionic Reading, reopening offline): exactly where it was.
        auto at = placeHighlight(text, highlightTextHash(text), h);
        QVERIFY(at.placed);
        QVERIFY(!at.moved);
        QCOMPARE(at.start, second);

        // Re-extracted with a new first paragraph: the context finds the second sentence again.
        const QString longer = u"A new lead paragraph. "_s + text;
        at = placeHighlight(longer, highlightTextHash(longer), h);
        QVERIFY(at.placed);
        QVERIFY(at.moved);
        QCOMPARE(at.start, longer.lastIndexOf(sentence));
        QVERIFY(at.start != longer.indexOf(sentence));

        // Even when the new text puts the first occurrence at the old offset.
        QString moved = text;
        moved.insert(text.indexOf(sentence), QString(second - text.indexOf(sentence) - 1, u'x') + u" "_s);
        QCOMPARE(moved.indexOf(sentence), second);
        at = placeHighlight(moved, highlightTextHash(moved), h);
        QVERIFY(at.placed);
        QCOMPARE(at.start, moved.lastIndexOf(sentence));

        // Context that no longer tells the occurrences apart: not placed, never guessed.
        const QString ambiguous = u"Other. "_s + sentence + u" Other. "_s + sentence + u" Other."_s;
        at = placeHighlight(ambiguous, highlightTextHash(ambiguous), h);
        QVERIFY(!at.placed);
        // The quote gone: not placed.
        const QString gone = u"Intro words here. Middle part between them. Closing words."_s;
        QVERIFY(!placeHighlight(gone, highlightTextHash(gone), h).placed);
        // The only occurrence left is the first one, in its own context: not mistaken for the second.
        const QString firstOnly = u"Intro words here. "_s + sentence + u" Middle part between them. Closing remarks."_s;
        QVERIFY(!placeHighlight(firstOnly, highlightTextHash(firstOnly), h).placed);
    }
    void highlightNeedsEnoughContextOnceTheTextChanged() {
        const QString text = u"Alpha beta gamma. Quoted line. Delta epsilon zeta."_s;
        const qsizetype at = text.indexOf(u"Quoted line."_s);
        const auto h = highlightAnchor(text, at, at + 12);
        // Both sides keep their nearest words: found, and the new hash is to be stored.
        const QString edited = u"New: Alpha beta gamma. Quoted line. Delta epsilon, later."_s;
        auto placed = placeHighlight(edited, highlightTextHash(edited), h);
        QVERIFY(placed.placed);
        QCOMPARE(placed.start, edited.indexOf(u"Quoted line."_s));
        QVERIFY(placed.moved);
        // One side rewritten: what follows the quote is no longer known, so it is not placed.
        const QString oneSide = u"Alpha beta gamma. Quoted line. Something else entirely now."_s;
        QVERIFY(!placeHighlight(oneSide, highlightTextHash(oneSide), h).placed);
        // Both sides rewritten: the quote alone does not place it.
        const QString rewritten = u"Something new. Quoted line. Something else entirely now."_s;
        QVERIFY(!placeHighlight(rewritten, highlightTextHash(rewritten), h).placed);
        // A highlight of the whole text has no context to keep.
        const QString whole = u"Only this."_s;
        const auto all = highlightAnchor(whole, 0, whole.size());
        QVERIFY(all.prefix.isEmpty() && all.suffix.isEmpty());
        const QString same = u"Only this."_s;
        QVERIFY(placeHighlight(same, u"other"_s, all).placed);
        // A stale hash with offsets that no longer hold the quote falls back to the search.
        auto stale = h;
        stale.start += 3; stale.end += 3;
        placed = placeHighlight(text, highlightTextHash(text), stale);
        QVERIFY(placed.placed);
        QCOMPARE(placed.start, at);
        QVERIFY(placed.moved);
    }
    // A short quote is common: finding it in another passage with a little of the same context
    // around it is not enough to move a note there.
    void highlightShortQuoteNeedsMostOfItsContext() {
        const QString before = u"The meeting ran late. \u201CAre you coming?\u201D he said. \u201CYes.\u201D She smiled and left the room."_s;
        const qsizetype at = before.indexOf(u"Yes."_s);
        const auto h = highlightAnchor(before, at, at + 4);
        QVERIFY(h.prefix.size() == kHighlightContext && h.suffix.size() > 24);
        const QString after = u"A new opening paragraph. \u201CIs it done?\u201D he said. \u201CYes.\u201D He nodded at the plan."_s;
        QVERIFY(!placeHighlight(after, highlightTextHash(after), h).placed);
        // The same exchange with only the far end of its context changed is still found.
        const QString edited = u"The meeting ran very late. \u201CAre you coming?\u201D he said. \u201CYes.\u201D She smiled and went home."_s;
        const auto found = placeHighlight(edited, highlightTextHash(edited), h);
        QVERIFY(found.placed);
        QCOMPARE(found.start, edited.indexOf(u"Yes."_s));
    }
    // The highlighted occurrence removed, another with the same words after it left: not placed.
    void highlightIsNotTakenByAnotherOccurrenceSharingOneSide() {
        const QString text = u"Part one ends here now. Thanks for reading. Subscribe to the newsletter today. "
                             "Part two is something else. Thanks for reading. Subscribe to the newsletter today."_s;
        const qsizetype first = text.indexOf(u"Thanks for reading."_s);
        const auto h = highlightAnchor(text, first, first + 19);
        const QString partTwo = u"Part two is something else. Thanks for reading. Subscribe to the newsletter today."_s;
        QVERIFY(!placeHighlight(partTwo, highlightTextHash(partTwo), h).placed);
        // Two highlights, one per step; the first step goes. Neither lands on the other's place, and
        // the one whose place is left is still found there.
        const QString steps = u"Step one, open the lid. Press the button. Wait for the light. "
                              "Step two, close the lid. Press the button. Wait for the beep."_s;
        const qsizetype a = steps.indexOf(u"Press the button."_s), b = steps.lastIndexOf(u"Press the button."_s);
        auto one = highlightAnchor(steps, a, a + 17), two = highlightAnchor(steps, b, b + 17);
        one.id = 1; two.id = 2;
        const QString left = u"Intro. Step two, close the lid. Press the button. Wait for the beep."_s;
        const auto placed = placeHighlights(left, highlightTextHash(left), {one, two});
        QVERIFY(!placed[0].placed);
        QVERIFY(placed[1].placed);
        QCOMPARE(placed[1].start, left.indexOf(u"Press the button."_s));
    }
    // Its own place changed a little, another repeat of it left intact: two places keep enough of
    // its context, so neither takes the note.
    void highlightIsNotTakenWhenItsOwnPlaceChanged() {
        const QString text = u"Step one. Now close the lid. Press the button. Wait ten seconds, then open it. "
                             "Step two. Now close the lid. Press the button. Wait ten seconds, then open it again."_s;
        const qsizetype second = text.lastIndexOf(u"Press the button."_s);
        const auto h = highlightAnchor(text, second, second + 17);
        QString changed = text;
        changed.replace(text.lastIndexOf(u"close"_s), 5, u"shut"_s);
        QVERIFY(!placeHighlight(changed, highlightTextHash(changed), h).placed);
        // Changed the same way at both places: its own place is the one that keeps most, but the
        // other still keeps half of the context, so it is still not told apart.
        changed.replace(changed.indexOf(u"close"_s), 5, u"shut"_s);
        QVERIFY(!placeHighlight(changed, highlightTextHash(changed), h).placed);
    }
    // At the very start of the text there is no context before it: what follows must hold most of
    // its own for the highlight to move.
    void highlightAtAnEdgeNeedsMostOfTheOtherSide() {
        const QString text = u"Yes. He said it again and walked out of the hall without another word."_s;
        const auto h = highlightAnchor(text, 0, 4);
        QVERIFY(h.prefix.isEmpty());
        const QString other = u"He was asked again on Friday. Yes. He said it again and left."_s;
        QVERIFY(!placeHighlight(other, highlightTextHash(other), h).placed);
        const QString lead = u"A new first line. Yes. He said it again and walked out of the hall, quietly."_s;
        const auto found = placeHighlight(lead, highlightTextHash(lead), h);
        QVERIFY(found.placed);
        QCOMPARE(found.start, lead.indexOf(u"Yes."_s));
    }
    // A typo fixed elsewhere: its own place kept every character of its context, so it stays there
    // although a repeat of it elsewhere keeps half.
    void highlightKeepsItsUntouchedPlaceBesideASimilarOne() {
        const QString text = u"Step one. Now close the lid. Press the button. Wait ten seconds, then open it. "
                             "Step two. Now close the lid. Press the button. Wait ten seconds, then open it again. Teh end."_s;
        const qsizetype second = text.lastIndexOf(u"Press the button."_s);
        const auto h = highlightAnchor(text, second, second + 17);
        QString fixed = text;
        fixed.replace(u"Teh end."_s, u"The end."_s);
        const auto found = placeHighlight(fixed, highlightTextHash(fixed), h);
        QVERIFY(found.placed);
        QCOMPARE(found.start, fixed.lastIndexOf(u"Press the button."_s));
    }
    // A passage repeated word for word: the anchor keeps more context, so losing its own copy (or
    // changing text near it) does not give the note to the other.
    void highlightOnAVerbatimRepeatKeepsMoreContext() {
        const QString chorus = u"And we sang the line again and again, the same line we always sang, over and over, all night long together. "_s;
        const QString text = u"First verse with its own words. "_s + chorus + u"Second verse, other words entirely here. "_s
                             + u"Third verse with its own words. "_s + chorus + u"The end of the song."_s;
        const qsizetype second = text.lastIndexOf(u"the same line"_s);
        const auto h = highlightAnchor(text, second, second + 13);
        QVERIFY(h.prefix.size() > kHighlightContext);
        QCOMPARE(text.count(h.prefix + h.quote + h.suffix), 1);
        QVERIFY(placeHighlight(text, highlightTextHash(text), h).placed);          // the same text: exact
        // The second chorus gone: the first one is not its place.
        const QString gone = u"First verse with its own words. "_s + chorus + u"Second verse, other words entirely here. The end of the song."_s;
        QVERIFY(!placeHighlight(gone, highlightTextHash(gone), h).placed);
        // Text near the second chorus changed: not moved to the first either.
        QString near = text;
        near.replace(u"Third verse"_s, u"3rd verse"_s);
        const auto placed = placeHighlight(near, highlightTextHash(near), h);
        QVERIFY(!placed.placed || placed.start == near.lastIndexOf(u"the same line"_s));
        // Text added elsewhere: its own copy kept every character of its context, so it follows.
        const QString lead = u"A new opening line. "_s + text;
        const auto followed = placeHighlight(lead, highlightTextHash(lead), h);
        QVERIFY(followed.placed);
        QCOMPARE(followed.start, lead.lastIndexOf(u"the same line"_s));
        // A quote that occurs once keeps the usual context.
        const qsizetype verse = text.indexOf(u"other words"_s);
        QCOMPARE(highlightAnchor(text, verse, verse + 11).prefix.size(), kHighlightContext);
    }
    // Two highlights moved onto the same text: the one placed at its own offsets, or that kept more
    // of its context, keeps it; the other is listed as not found.
    void overlappingPlacementsKeepTheStrongerOne() {
        const QString text = u"Alpha beta gamma delta. Quoted words here. Epsilon zeta eta theta iota."_s;
        const qsizetype at = text.indexOf(u"Quoted words"_s);
        auto exact = highlightAnchor(text, at, at + 12);
        auto moved = exact;
        exact.id = 1; moved.id = 2;
        moved.start = 0; moved.end = 12; moved.textHash = u"older"_s;        // from an older text
        auto placed = placeHighlights(text, highlightTextHash(text), {moved, exact});
        QVERIFY(!placed[0].placed);
        QVERIFY(placed[1].placed && !placed[1].moved);
        // Both moved: the one with more context kept wins, in either order.
        const QString changed = u"New. "_s + text;
        auto weaker = exact;
        weaker.prefix = u"zz"_s + exact.prefix.mid(2);
        for (const bool swap : {false, true}) {
            const QList<HighlightRecord> list = swap ? QList<HighlightRecord>{weaker, exact} : QList<HighlightRecord>{exact, weaker};
            placed = placeHighlights(changed, highlightTextHash(changed), list);
            QCOMPARE(placed[swap ? 1 : 0].placed, true);
            QCOMPARE(placed[swap ? 0 : 1].placed, false);
        }
        // A chain of overlaps: the result is the same in every order.
        HighlightRecord a = exact, b = exact, c = exact;
        a.id = 11; b.id = 12; c.id = 13;
        b.quote = u"words here."_s; b.start = exact.start + 7; b.end = b.start + b.quote.size();
        b.prefix = text.mid(b.start - kHighlightContext, kHighlightContext).replace(0, 1, u"#"_s);
        b.suffix = text.mid(b.end, kHighlightContext);
        c.quote = u"here. Epsilon"_s; c.start = text.indexOf(c.quote); c.end = c.start + c.quote.size();
        c.prefix = text.mid(c.start - kHighlightContext, kHighlightContext).replace(0, 1, u"#"_s);
        c.suffix = text.mid(c.end, kHighlightContext);
        QList<QList<bool>> results;
        for (const auto& order : QList<QList<HighlightRecord>>{{a, b, c}, {a, c, b}, {b, a, c}, {b, c, a}, {c, a, b}, {c, b, a}}) {
            const auto chain = placeHighlights(changed, highlightTextHash(changed), order);
            QHash<qint64, bool> byId;
            for (qsizetype i = 0; i < order.size(); ++i) byId.insert(order[i].id, chain[i].placed);
            results.append({byId.value(11), byId.value(12), byId.value(13)});
        }
        for (const auto& r : results) QCOMPARE(r, results.first());
        // Whatever stays, no two placed highlights share text.
        const auto any = placeHighlights(changed, highlightTextHash(changed), {a, b, c});
        for (qsizetype i = 0; i < any.size(); ++i)
            for (qsizetype j = i + 1; j < any.size(); ++j)
                QVERIFY(!(any[i].placed && any[j].placed && any[i].start < any[j].end && any[j].start < any[i].end));
        // Moved with the same score onto the same text: neither is taken for the other.
        auto twin = exact;
        twin.id = 3;
        placed = placeHighlights(changed, highlightTextHash(changed), {exact, twin});
        QVERIFY(!placed[0].placed);
        QVERIFY(!placed[1].placed);
    }
    void highlightContextKeepsWholeCharacters() {
        // 31 characters, then an emoji (a surrogate pair) right where the context would cut it.
        const QString text = u"\U0001F600"_s + QString(31, u'a') + u"Quote"_s + QString(31, u'b') + u"\U0001F600"_s;
        const qsizetype at = text.indexOf(u"Quote"_s);
        const auto h = highlightAnchor(text, at, at + 5);
        QCOMPARE(h.prefix, QString(31, u'a'));
        QCOMPARE(h.suffix, QString(31, u'b'));
        QCOMPARE(QString::fromUtf8(h.prefix.toUtf8()), h.prefix);          // stores and reads back the same
        QCOMPARE(highlightPrefix(text, 0), QString());
        QCOMPARE(highlightSuffix(text, text.size()), QString());
    }
    void highlightCssAndScript() {
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        const QString css = articleCss(theme, {});
        QVERIFY(css.contains(u"mark.rill-hl"_s));
        QVERIFY(css.contains(u"mark.rill-hl.rill-note"_s));
        const QString script = highlightScript();
        QVERIFY(script.contains(u"window.rillHighlights = (function()"_s));
        for (const auto& name : {u"text:"_s, u"selection:"_s, u"apply:"_s, u"jump:"_s, u"clearSelection:"_s})
            QVERIFY2(script.contains(name), qPrintable(name));
    }
};
QTEST_GUILESS_MAIN(tst_articledocument)
#include "tst_articledocument.moc"
