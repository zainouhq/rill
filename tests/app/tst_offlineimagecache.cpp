#include <QtTest>
#include <QDirIterator>
#include <QNetworkAccessManager>
#include <QProcess>
#include <QSqlQuery>
#include <QSslKey>
#include <QTcpServer>
#include <QTemporaryDir>
#include "../core/FakeHttpServer.h"
#include "FakeLookupImageCache.h"
#include "reader/ArticleDocument.h"
#include "reader/OfflineImageCache.h"
#include "store/Store.h"
#include "theme/ThemeProvider.h"
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace rill;
using namespace Qt::StringLiterals;

namespace {
// A GIF that QMimeDatabase recognizes, padded to `size` bytes so quotas are exact.
QByteArray gif(int size, char fill = 'x') {
    QByteArray data = QByteArray::fromBase64("R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==");
    return data + QByteArray(size - data.size(), fill);
}

QStringList filesUnder(const QString& dir) {
    QStringList out;
    QDirIterator it(dir, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) out << QDir(dir).relativeFilePath(it.next());
    out.sort();
    return out;
}

// Notes the images asked for, in order. The server can see parallel requests in another order.
class RecordingNetwork : public QNetworkAccessManager {
public:
    QStringList images;   // "a" for /img/a.gif
    QNetworkReply* last = nullptr;

protected:
    QNetworkReply* createRequest(Operation op, const QNetworkRequest& request, QIODevice* data) override {
        images << request.url().fileName().section(u'.', 0, 0);
        return last = QNetworkAccessManager::createRequest(op, request, data);
    }
};
}

class tst_offlineimagecache : public QObject {
    Q_OBJECT

    // One library per test: a Read Later account and two pages that share an image.
    struct Fixture {
        Store store;
        FakeHttpServer server;
        RecordingNetwork nam;
        QTemporaryDir dir;
        qint64 account = 0, feed = 0;
        std::unique_ptr<FakeLookupImageCache> cache;

        explicit Fixture(const QString& database = ":memory:") {
            if (!store.open(database)) qFatal("store");
            AccountRecord a; a.kind = "readlater"; a.name = "Read Later";
            account = store.addAccount(a);
            FeedRecord f; f.accountId = account; f.url = "rill:readlater"; f.title = "Read Later";
            feed = store.upsertFeed(f);
            for (const QString& name : {u"shared"_s, u"a"_s, u"b"_s, u"c"_s})
                server.routeStatic("/img/" + name + ".gif", 200, gif(1000, name[0].toLatin1()), {{"Content-Type", "image/gif"}});
            cache = std::make_unique<FakeLookupImageCache>(store, &nam, dir.filePath("images"));
        }
        QString url(const QString& path) const { return server.baseUrl() + path; }
        qint64 save(const QString& page, const QString& html, qint64 when) {
            const qint64 id = store.saveReadLater(feed, url(page), when);
            store.setReadLaterContent(id, page, {}, html);
            return id;
        }
        int imageRequests() const {
            return int(std::count_if(server.requests.cbegin(), server.requests.cend(), [](const auto& r) { return r.path.startsWith("/img/"); }));
        }
        // Images the server answers, and the markup showing them.
        QString images(const QStringList& names) {
            QString html;
            for (const QString& name : names) {
                server.routeStatic("/img/" + name + ".gif", 200, gif(1000), {{"Content-Type", "image/gif"}});
                html += "<img src='/img/" + name + ".gif'>";
            }
            return html;
        }
        bool stored(const QString& name) const { return !cache->localUrl(account, QUrl(url("/img/" + name + ".gif"))).isEmpty(); }
        // Answers a request the server holds.
        void answer(const QString& name) {
            for (qsizetype i = 0; i < server.held.size(); ++i)
                if (server.requests.at(i).path == "/img/" + name + ".gif") server.held.at(i)();
        }
        void answerAll() {
            server.holdResponses = false;
            for (const auto& send : std::as_const(server.held)) send();
        }
        bool settle() {
            if (cache->pendingDownloads() == 0) return true;
            QSignalSpy done(cache.get(), &OfflineImageCache::downloadsFinished);
            return done.wait(5000) && cache->pendingDownloads() == 0;
        }
        void turnOn(qint64 limit = 250 * 1024 * 1024) {
            cache->setLimit(limit);
            cache->setDownloadsAllowed(true);
            cache->setEnabled(true);
        }
        QString render(qint64 id) {
            const auto article = store.article(id);
            ArticleDocumentOptions opt;
            opt.localImage = [this](const QUrl& u) { return cache->localUrl(account, u).toString(); };
            ThemeProvider theme(dir.path());
            return articleDocument(article->contentHtml, QUrl(article->url), theme, opt);
        }
    };

    // For addresses in the local network. "localhost" plays the public site here, and the server's own
    // 127.0.0.1 goes to the real lookup and check.
    struct LocalFixture : Fixture {
        const QString local = server.baseUrl(), site = QString(local).replace("127.0.0.1", "localhost");
        LocalFixture() { cache->names = {{"localhost", {QHostAddress("9.9.9.9")}}}; }
        // A saved page on a website, with one image for each address.
        qint64 savePublic(const QStringList& addresses, qint64 when = 100) {
            const qint64 id = store.saveReadLater(feed, u"https://news.example/%1"_s.arg(when), when);
            store.setReadLaterContent(id, "Story", {}, markup(addresses));
            return id;
        }
        static QString markup(const QStringList& addresses) {
            QString html = "<p>Text</p>";
            for (const QString& a : addresses) html += "<img src='" + a + "'>";
            return html;
        }
        void redirect(const QString& from, const QString& to) { server.routeStatic(from, 302, {}, {{"Location", to}}); }
        bool has(const QString& address) const { return !cache->localUrl(account, normalizedImageUrl(QUrl(address))).isEmpty(); }
        QStringList takePaths() {
            QStringList out;
            for (const auto& r : std::exchange(server.requests, {})) out << r.path;
            out.sort();
            return out;
        }
    };

private slots:
#ifdef Q_OS_WIN
    void cleanHardLinkReopenKeepsOfflineImages() {
        QTemporaryDir root;
        const auto first = root.filePath("one.db"), alias = root.filePath("two.db"), other = root.filePath("other.db");
        const auto directory = [&](const QString& name) { return OfflineImageCache::directoryFor(root.path(), name); };
        qint64 id, account;
        QUrl image;
        {
            Fixture f(first);
            f.cache = std::make_unique<FakeLookupImageCache>(f.store, &f.nam, directory(first));
            id = f.save("/page", "<img src='/img/a.gif'>", 100);
            account = f.account;
            image = QUrl(f.url("/img/a.gif"));
            f.turnOn();
            QVERIFY(f.settle());
            QCOMPARE(f.cache->imageCount(), 1);
        }
        QVERIFY(!QFileInfo::exists(first + "-wal"));
        QVERIFY(CreateHardLinkW(qUtf16Printable(alias), qUtf16Printable(first), nullptr));
        QVERIFY(QFile(other).open(QIODevice::WriteOnly));
        QVERIFY(directory(first) != directory(other));
        Store store;
        QVERIFY(store.open(alias));
        OfflineImageCache offline(store, nullptr, directory(alias));
        offline.restore(true, false, 10000);
        const auto article = store.article(id);
        QVERIFY(article);
        const auto local = offline.localUrl(account, image);
        QVERIFY(!local.isEmpty());
        ArticleDocumentOptions opt;
        opt.localImage = [&](const QUrl& url) { return offline.localUrl(account, url).toString(); };
        ThemeProvider theme(root.path());
        QVERIFY(articleDocument(article->contentHtml, QUrl(article->url), theme, opt).contains(local.toString()));
        {
            auto copy = offline.open(local);
            QVERIFY(copy);
            QCOMPARE(copy->file->readAll(), gif(1000, 'a'));
        }
        offline.clear();
        QVERIFY(filesUnder(directory(first)).isEmpty());
        QVERIFY(filesUnder(directory(alias)).isEmpty());
    }
#endif

    void normalizesAddresses() {
        const QUrl base("https://example.com/posts/one.html");
        QCOMPARE(normalizedImageUrl(QUrl("HTTPS://Example.COM:443/a/../img.png#frag")), QUrl("https://example.com/img.png"));
        QCOMPARE(normalizedImageUrl(QUrl("http://example.com:80")), QUrl("http://example.com/"));
        QCOMPARE(normalizedImageUrl(QUrl("http://example.com:8080/x.png")), QUrl("http://example.com:8080/x.png"));
        QVERIFY(normalizedImageUrl(QUrl("https://user:pw@example.com/x.png")).isEmpty());
        QVERIFY(normalizedImageUrl(QUrl("file:///etc/passwd")).isEmpty());
        QVERIFY(normalizedImageUrl(QUrl("data:image/gif;base64,AAAA")).isEmpty());
        QVERIFY(normalizedImageUrl(QUrl("rill-image:/1/abc")).isEmpty());
        // Relative sources, references in attributes and the largest srcset candidate.
        const QString html = R"(<p>Text</p><img src="../img/a.png?x=1&amp;y=2#top"><IMG SRC='/img/a.png?x=1&#38;y=2'>
            <img src="data:image/gif;base64,AAAA" srcset="/s.png 300w, /l.png 1200w, /m.png 600w">
            <img srcset="/one.png, /two.png 2x"><img alt="none"><textarea><img src="/raw.png"></textarea>
            <!-- <img src="/comment.png"> --><picture><source srcset="/wide.webp"><img src="/fallback.png"></picture>
            <noscript><img src="/noscript.png"></noscript><xmp><img src="/xmp.png"></xmp><iframe><img src="/frame.png"></iframe>
            <template><div><img src="/template.png"></div></template><template shadowrootmode="open"><img src="/shadow.png"></template>
            <picture><!-- <img src="/picture-comment.png"> --><textarea><img src="/picture-raw.png"></textarea>
            <template><img src="/picture-template.png"></template></picture>
            <textarea/><img src="/after-textarea-slash.png"></textarea><template/><img src="/after-template-slash.png"></template>
            <noscript>a </noscriptx><img src="/after-prefix.png"></noscript><svg><title/></svg><img src="/after-svg.png">
            <pre><svg><title/></svg></pre><img src="/after-pre-svg.png">)";
        QCOMPARE(documentImages(html, base), (QList<QUrl>{QUrl("https://example.com/img/a.png?x=1&y=2"), QUrl("https://example.com/l.png"),
                                                          QUrl("https://example.com/two.png"), QUrl("https://example.com/fallback.png"),
                                                          QUrl("https://example.com/shadow.png"), QUrl("https://example.com/after-svg.png"),
                                                          QUrl("https://example.com/after-pre-svg.png")}));
        QVERIFY(documentImages("<img src=\"/a.png\">", QUrl()).isEmpty());   // nothing to resolve against
    }

    void downloadsOnlyVisibleImages_data() {
        QTest::addColumn<QString>("body");
        QTest::addColumn<QString>("reader");
        const QString visible = u"<img src='/img/b.gif'>"_s;
        const QString textarea = u"<textarea>--><img src='/img/a.gif'></textarea>"_s;
        QTest::newRow("abrupt comment") << u"<!-->" + textarea + visible << QString();
        QTest::newRow("dash comment") << u"<!--->" + textarea + visible << QString();
        QTest::newRow("bang comment") << u"<!-- text --!>" + textarea + visible << QString();
        // A quote in <?...>, <!...> or </ ...> does not hide the '>' that ends it.
        for (const QString& open : {u"<?x"_s, u"<!x"_s, u"</ x"_s, u"</é"_s})
            QTest::newRow(qPrintable("quote after " + open))
                << open + u" y=\"><textarea>\"><img src='/img/a.gif'></textarea>" + visible << QString();
        // Only a value's first character can open a quote.
        QTest::newRow("quote inside a value") << u"<p title=a=\">"_s + textarea + visible << QString();
        QTest::newRow("no-break space is a name") << u"<p \u00a0=\"><img src='/img/a.gif'>\">"_s + visible << QString();
        QTest::newRow("no-break space is a value") << u"<p title=\u00a0\">"_s + textarea + visible << QString();
        QTest::newRow("quote in a tag name") << u"<p=\">"_s + textarea + visible << QString();
        // Plaintext runs to EOF, even past a literal end tag. The same page's reader HTML is parsed next.
        QTest::newRow("plaintext") << u"<plaintext></plaintext><img src='/img/a.gif'>"_s << visible;
        QTest::newRow("foreignObject") << u"<svg><foreignObject width='100' height='100'>"
                                          u"<textarea/><img src='/img/a.gif'></textarea>"_s
                                          + visible + u"</foreignObject></svg>" << QString();
        QTest::newRow("nested SVG") << u"<svg><foreignObject><svg><title/></svg><template/>"
                                       u"<img src='/img/a.gif'></template></foreignObject><title/></svg>"_s
                                       + visible << QString();
        QTest::newRow("unclosed foreignObject") << u"<svg><foreignObject></svg></foreignObject>"
                                                   u"<textarea/><img src='/img/a.gif'></textarea>"_s
                                                   + visible << QString();
    }

    void downloadsOnlyVisibleImages() {
        QFETCH(QString, body);
        QFETCH(QString, reader);
        Fixture f;
        const auto id = f.save("/page", body, 100);
        if (!reader.isEmpty()) QVERIFY(f.store.setReaderHtml(id, f.url("/page"), reader));
        f.turnOn();
        QVERIFY(f.settle());
        QCOMPARE(f.imageRequests(), 1);
        QCOMPARE(f.server.requests.first().path, u"/img/b.gif"_s);
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/b.gif"))).isEmpty());
    }

    // What Chromium shows of an image at each place inside SVG and MathML: the b images, never the a ones.
    // Each row was checked against Chrome's own parse.
    void svgAndMathMatchChromium_data() {
        QTest::addColumn<QString>("html");
        const QString hidden = u"<title/><img src='/a.png'></title>"_s, shown = u"<img src='/b.png'>"_s;
        const QString text = u"<textarea><img src='/a.png'></textarea>"_s;
        // An HTML element directly inside SVG or MathML ends it, so "/>" no longer closes what follows.
        QTest::newRow("img in SVG") << u"<svg><g>"_s + shown + hidden;
        QTest::newRow("p in SVG") << u"<svg><p>text</p>"_s + hidden + shown + u"</svg>";
        QTest::newRow("div in MathML") << u"<math><mrow><div>"_s + hidden + shown;
        QTest::newRow("font with color") << u"<svg><font COLOR=red>"_s + hidden + shown;
        QTest::newRow("plain font stays SVG") << u"<svg><font size2=1><title/>"_s + shown + u"</svg>" + hidden;
        QTest::newRow("end of p in SVG") << u"<svg></p>"_s + hidden + shown;
        QTest::newRow("end of the element around it") << u"<p><span><svg><g></span>"_s + hidden + shown;
        // Their own elements only look like HTML's: no raw text, and no inert template.
        QTest::newRow("SVG style, script and template") << u"<svg><style/><script/><textarea/><template><title/></template>"_s + shown;
        QTest::newRow("image in SVG style") << u"<svg><style>"_s + shown + u"</style></svg>";
        QTest::newRow("slash in a value") << u"<svg a=/><title/>"_s + shown + hidden;
        // CDATA is text up to ]]> there, and a comment up to the first > in HTML.
        QTest::newRow("CDATA in SVG") << u"<svg><![CDATA[ > <img src='/a.png'> <title> ]]></svg>"_s + hidden + shown;
        QTest::newRow("CDATA in MathML") << u"<math><mi><![CDATA[><img src='/a.png'>]]></mi></math>"_s + hidden + shown;
        QTest::newRow("CDATA in HTML") << u"<svg><desc><p><![CDATA[>"_s + shown + u"]]></p></desc></svg>" + hidden;
        // Inside desc, title and foreignObject children follow HTML rules again.
        for (const QString& name : {u"desc"_s, u"title"_s, u"foreignObject"_s})
            QTest::newRow(qPrintable("SVG " + name)) << u"<svg><"_s + name + u'>' + hidden + text + shown + u"</" + name + u"><title/></svg>" + hidden;
        QTest::newRow("open p in foreignObject") << u"<svg><foreignObject><p></foreignObject></svg>"_s + hidden + shown;
        // Unless Chromium closes that p, or another element, by itself.
        const QString inside = u"</foreignObject><title/>"_s + shown + u"</svg>" + hidden;
        for (const QString& html : {u"<h3>1</h4>"_s, u"<h1>1<h2>2</h2>"_s, u"<a>1<a>2</a>"_s, u"<b><p>1</b>2</p>"_s, u"<table><table></table>"_s,
                                    u"<table><tr><td>1<td><p>2</table>"_s, u"<button>1<button>2</button>"_s, u"<form>1<form>2</form>"_s, u"<dl><dt>1<dd>2</dl>"_s})
            QTest::newRow(qPrintable("closed " + html)) << u"<svg><foreignObject>"_s + html + inside;
        QTest::newRow("cell ends SVG") << u"<table><svg><foreignObject><td></td></foreignObject>"_s + hidden + shown;
        QTest::newRow("open math in foreignObject") << u"<svg><foreignObject><math></foreignObject></math>"_s + hidden + shown;
        QTest::newRow("open math in desc") << u"<svg><desc><math></desc></math><title/>"_s + shown + hidden;
        QTest::newRow("open list item in desc") << u"<svg><desc><ul><li>1<li>2</ul></desc><title/>"_s + shown + u"</svg>" + hidden;
        // So do MathML's token elements, except for mglyph and malignmark.
        for (const QString& name : {u"mi"_s, u"mo"_s, u"mn"_s, u"ms"_s, u"mtext"_s})
            QTest::newRow(qPrintable("MathML " + name)) << u"<math><"_s + name + u'>' + hidden + shown + u"</" + name + u"><title/></math>" + hidden;
        QTest::newRow("mglyph in mtext") << u"<math><mtext><mglyph><title/></mglyph>"_s + shown + u"</mtext></math>" + hidden;
        QTest::newRow("desc in MathML") << u"<math><desc><title/>"_s + shown + u"</desc></math>" + hidden;
        // An svg directly inside MathML is a MathML element, so its foreignObject does not switch to HTML.
        QTest::newRow("svg in math") << u"<math><svg><foreignObject><title/>"_s + shown + u"</foreignObject></svg></math>" + hidden;
        QTest::newRow("svg in mtext") << u"<math><mtext><svg><foreignObject>"_s + hidden + shown + u"</foreignObject><title/></svg></mtext></math>" + hidden;
        // annotation-xml follows HTML rules with an HTML encoding. Otherwise only its svg is SVG.
        QTest::newRow("HTML annotation") << u"<math><annotation-xml encoding='Text/HTML'>"_s + hidden + shown + u"</annotation-xml></math>" + hidden;
        QTest::newRow("XHTML annotation") << u"<math><annotation-xml encoding=application/xhtml+xml>"_s + hidden + shown;
        QTest::newRow("other annotation") << u"<math><annotation-xml encoding=MathML><title/>"_s + shown + u"</annotation-xml></math>" + hidden;
        QTest::newRow("svg in annotation") << u"<math><annotation-xml><svg><desc>"_s + hidden + shown + u"</desc><title/></svg></annotation-xml></math>" + hidden;
        QTest::newRow("annotation-xml in SVG") << u"<div><svg><annotation-xml></div>"_s + hidden + shown;
        for (const int levels : {64, 65, 500}) {
            const QString open = u"<svg><foreignObject>"_s.repeated(levels), close = u"</foreignObject></svg>"_s.repeated(levels);
            QTest::newRow(qPrintable(u"nested %1 deep"_s.arg(levels))) << open + hidden + u"<svg><title/></svg>" + shown + close + hidden;
        }
    }

    void svgAndMathMatchChromium() {
        QFETCH(QString, html);
        const QUrl base("https://example.com/post");
        QCOMPARE(documentImages(html, base), QList<QUrl>{QUrl("https://example.com/b.png")});
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        ArticleDocumentOptions opt;
        opt.localImage = [](const QUrl& url) { return u"rill-image:"_s + url.path(); };
        QStringList shown;
        opt.shownCopies = &shown;
        const QString doc = articleDocument(html, base, theme, opt);
        QCOMPARE(shown, QStringList{u"rill-image:/b.png"_s});
        QCOMPARE(doc.count("<img src=\"rill-image:/b.png\">"), 1);
        QCOMPARE(doc.count("<img src='/a.png'>"), html.count("<img src='/a.png'>"));
    }

    // Hostile markup takes time in proportion to its size, whichever part of the scanner it aims at. The
    // attributes took over 70 seconds here. The limit leaves room for a busy machine.
    void hostileMarkupStaysFast_data() {
        QTest::addColumn<QString>("html");
        const auto filled = [](const QString& part, qsizetype size = 500000) { return part.repeated(size / part.size()); };
        QString attributes;
        for (int i = 0; attributes.size() < 500000; ++i) attributes += u" a"_s + QString::number(i);
        QTest::newRow("attributes") << u"<img"_s + attributes + u'>';
        QTest::newRow("unmatched end tags") << filled(u"<math>"_s) + filled(u"</svg>"_s) + filled(u"</math>"_s);
        QTest::newRow("pictures in deep SVG") << filled(u"<svg>"_s) + filled(u"<picture><g>"_s);
        QTest::newRow("open shadow roots") << filled(u"<template shadowrootmode=open>"_s) + filled(u"<picture><br>"_s) + filled(u"</template>"_s);
        QTest::newRow("open lists") << u"<svg><desc>"_s + filled(u"<b>"_s) + filled(u"<li></b>"_s) + filled(u"<p></i></svg>"_s);
        QTest::newRow("sources") << filled(u"<picture>"_s + u"<source srcset=/s>"_s.repeated(50) + u"<img src=/b.png></picture>"_s);
    }

    void hostileMarkupStaysFast() {
        QFETCH(QString, html);
        html += u"</template><img src='/b.png'>"_s;
        const QUrl base("https://example.com/post"), visible("https://example.com/b.png");
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        ArticleDocumentOptions opt;
        opt.localImage = [&](const QUrl& url) { return url == visible ? u"rill-image:/1/b"_s : QString(); };
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(documentImages(html, base), QList<QUrl>{visible});
        const auto images = timer.restart();
        const QString doc = articleDocument(html, base, theme, opt);
        const auto document = timer.elapsed();
        QVERIFY(doc.contains(R"(<img src="rill-image:/1/b">)"));
        QVERIFY(!doc.contains("<source"));   // none is left beside a stored copy
        qInfo("images %lld ms, document %lld ms", static_cast<long long>(images), static_cast<long long>(document));
        QVERIFY(images < 10000);
        QVERIFY(document < 10000);
    }

    // Deep nesting ends in the right place, and end tags and pictures inside thousands of levels do not each
    // walk all of them (that took over 10 seconds here).
    void deepNestingStaysFast() {
        const QUrl base("https://example.com/post");
        const QList<QUrl> visible{QUrl("https://example.com/b.png")};
        const QString hidden = u"<textarea/><img src='/a.png'></textarea>"_s, shown = u"<img src='/b.png'>"_s;
        for (const int levels : {64, 65, 500})
            QCOMPARE(documentImages(u"<svg>"_s.repeated(levels) + u"</svg>"_s.repeated(levels) + hidden + shown, base), visible);

        QElapsedTimer timer;
        timer.start();
        const QString endTags = u"<math>"_s.repeated(100000) + u"</svg>"_s.repeated(100000) + u"</math>"_s.repeated(100000);
        QCOMPARE(documentImages(endTags + hidden + shown, base), visible);
        QVERIFY2(timer.elapsed() < 3000, qPrintable(QString::number(timer.elapsed())));

        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        ArticleDocumentOptions opt;
        opt.localImage = [&](const QUrl& url) { return url == visible.first() ? u"rill-image:/1/b"_s : QString(); };
        const QString pictures = u"<svg>"_s.repeated(50000) + u"<picture><g>"_s.repeated(50000);
        timer.restart();
        const QString doc = articleDocument(pictures + shown, base, theme, opt);
        QVERIFY2(timer.elapsed() < 3000, qPrintable(QString::number(timer.elapsed())));
        QVERIFY(doc.contains(R"(<img src="rill-image:/1/b">)"));
    }

    // A page's images are those of its stored text, then those only its reader text has, each once and in
    // document order. A fill claims space in that order, and a lower limit takes the last of them first.
    void collectsBothStoredTextsInOrder() {
        Fixture f;
        const QStringList names{u"a"_s, u"b"_s, u"c"_s, u"d"_s, u"e"_s, u"f"_s};
        for (const QString& name : names) f.server.routeStatic("/img/" + name + ".gif", 200, gif(1000), {{"Content-Type", "image/gif"}});
        const QString text = R"(<img src="/img/a.gif"><img srcset="/img/small.gif 300w, /img/b.gif 1200w">
            <img src="/img/a.gif#again"><picture><source srcset="/img/wide.gif"><img src="/img/c.gif"></picture>
            <img srcset="/img/b.gif">)";
        const QString readerText = R"(<img src="/img/d.gif"><img src="/posts/../img/c.gif">
            <picture><source srcset="/img/a.gif"><img srcset="/img/small.gif 1x, /img/e.gif 2x"></picture>
            <img src="/img/d.gif#again"><img srcset="/img/a.gif 2x"><img src="/img/f.gif"><img src="/img/b.gif">)";
        const auto id = f.save("/page", text, 100);
        QVERIFY(f.store.setReaderHtml(id, f.url("/page"), readerText));
        const auto stored = [&] {
            QStringList out;
            for (const QString& name : names) if (!f.cache->localUrl(f.account, QUrl(f.url("/img/" + name + ".gif"))).isEmpty()) out << name;
            return out;
        };
        QCOMPARE(f.cache->pageKeys(id).size(), names.size());
        f.turnOn();
        QVERIFY(f.settle());
        QCOMPARE(stored(), names);
        QCOMPARE(f.imageRequests(), names.size());   // each once, and neither a smaller candidate nor a <source>
        for (qsizetype kept = names.size() - 1; kept >= 0; --kept) {
            f.cache->setLimit(kept * 1000 + 999);
            QCOMPARE(stored(), names.first(kept));
        }

        // A fill keeps the first images that fit, across both texts.
        f.cache->setEnabled(false);
        f.turnOn(4500);
        QVERIFY(f.settle());
        QCOMPARE(stored(), names.first(4));
        // An image over the size limit is left out and takes no other image's place.
        f.server.routeStatic("/img/b.gif", 200, gif(1001), {{"Content-Type", "image/gif"}});
        f.cache->setEnabled(false);
        f.cache->setMaxImageBytes(1000);
        f.turnOn(4500);
        QVERIFY(f.settle());
        QCOMPARE(stored(), (QStringList{u"a"_s, u"c"_s, u"d"_s, u"e"_s}));
        // Opening the page makes room for its missing image, within the limit.
        f.cache->cachePage(id);
        QVERIFY(f.settle());
        QCOMPARE(f.cache->sizeBytes(), 4000);
        QVERIFY(stored().contains(u"f"_s));
    }

    // Two stored texts with thousands of different images each took about 10 seconds here to compare. The
    // limit leaves room for a busy machine.
    void collectingManyImagesStaysFast() {
        Fixture f;
        const auto images = [](QChar list) {
            QString html;
            for (int i = 0; i < 20000; ++i) html += u"<img src='/"_s + list + QString::number(i) + u".png'>";
            return html;
        };
        const auto id = f.save("/page", images(u'a'), 100);
        QVERIFY(f.store.setReaderHtml(id, f.url("/page"), images(u'b')));
        QElapsedTimer timer;
        timer.start();
        const auto count = f.cache->pageKeys(id).size();
        const auto elapsed = timer.elapsed();
        QCOMPARE(count, 40000);
        QVERIFY2(elapsed < 3000, qPrintable(QString::number(elapsed)));
    }

    void rendersStoredCopiesOnly() {
        const QUrl base("https://example.com/post");
        QTemporaryDir dir;
        ThemeProvider theme(dir.path());
        ArticleDocumentOptions opt;
        opt.localImage = [](const QUrl& u) {
            return u.path() == u"/kept.png" ? u"rill-image:/1/k"_s : u.path() == u"/hidden.png" ? u"rill-image:/1/h"_s : QString();
        };
        QStringList shown;
        opt.shownCopies = &shown;
        const QString html = R"(<img alt="A &quot;lake&quot;" src="/kept.png" srcset="/kept-2x.png 2x" sizes="50vw" width=10 )"
                             R"(crossorigin="anonymous" integrity="sha384-x" loading="lazy">)"
                             R"(<img src="/other.png" srcset="/other-2x.png 2x">)"
                             R"(<picture><source srcset="/kept.webp" type="image/webp"><img src="/kept.png"></picture>)"
                             R"(<picture><source srcset="/other.webp"><img src="/other.png"></picture><video><source src="/v.mp4"></video>)"
                             // An image the picture only names in hidden markup: no copy shown, the sources stay.
                             R"(<picture><source srcset="/hidden.webp"><!-- <img src="/hidden.png"> -->)"
                             R"(<template><img src="/hidden.png"></template><textarea><img src="/hidden.png"></textarea></picture>)"
                             // A shadow root closing inside an inert template, or a <?...> bogus comment, hides it all the same.
                             R"(<picture><source srcset="/hidden2.webp"><template><template shadowrootmode="open"></template>)"
                             R"(<img src="/hidden.png"></template><?x <img src="/hidden.png">?></picture>)"
                             // A self-closing SVG title does not hide the picture's own image.
                             R"(<picture><svg><title/></svg><source srcset="/kept-svg.webp"><img src="/kept.png"></picture>)"
                             // Also when the picture itself is inside the SVG.
                             R"(<svg><picture><title/><source srcset="/in-svg.webp"><img src="/kept.png"></picture></svg>)"
                             R"(<picture><source srcset="/foreign.webp"><svg><foreignObject><textarea/>)"
                             R"(<img src="/hidden.png"></textarea></foreignObject></svg><img src="/other.png"></picture>)"
                             R"(<picture><source srcset="/literal.webp"><plaintext><img src="/hidden.png">)";
        const QString doc = articleDocument(html, base, theme, opt);
        QVERIFY2(doc.contains(R"(<img alt="A &quot;lake&quot;" width="10" src="rill-image:/1/k">)"), qPrintable(doc));
        QVERIFY(doc.contains(R"(<img src="/other.png" srcset="/other-2x.png 2x">)"));
        QVERIFY(!doc.contains("kept.webp"));
        QVERIFY(doc.contains(R"(<source srcset="/other.webp">)"));
        QVERIFY(doc.contains(R"(<source src="/v.mp4">)"));
        QVERIFY(!doc.contains("kept-2x"));
        QVERIFY(doc.contains(R"(<source srcset="/hidden.webp">)"));
        QVERIFY(doc.contains(R"(<source srcset="/hidden2.webp">)"));
        QVERIFY(!doc.contains("kept-svg.webp"));
        QVERIFY(!doc.contains("in-svg.webp"));
        QVERIFY(doc.contains(R"(<source srcset="/foreign.webp">)"));
        QVERIFY(doc.contains(R"(<source srcset="/literal.webp">)"));
        QVERIFY(!doc.contains("rill-image:/1/h"));
        QCOMPARE(shown, QStringList{u"rill-image:/1/k"_s});            // once, though shown twice
        // With remote images blocked a stored copy is never shown either.
        opt.remoteImages = false;
        QVERIFY(!articleDocument(html, base, theme, opt).contains("rill-image:"));
    }

    // The issue's scenario: save two pages sharing an image, read both offline, exceed a small
    // quota, delete one page and clear the cache.
    void savedPagesWorkOfflineWithinTheLimit() {
        Fixture f;
        const qint64 first = f.save("/first", "<p>First text</p><img src=\"/img/shared.gif\"><img src=\"/img/a.gif\">", 100);
        const qint64 second = f.save("/second", "<p>Second text</p><img src=\"/img/shared.gif\"><img src=\"/img/b.gif\">", 200);
        f.turnOn(2500);
        QVERIFY(f.settle());
        // Newest save first, so the second page fills the cache and the first page's own image
        // does not fit. The shared image is stored and fetched once, like the browser would ask.
        QCOMPARE(f.imageRequests(), 3);
        for (const auto& r : f.server.requests) {
            QCOMPARE(r.headers.value("referer"), f.server.baseUrl() + "/");
            QCOMPARE(r.headers.value("user-agent"), u"Rill"_s);
            QVERIFY(!r.headers.contains("cookie"));
        }
        QCOMPARE(f.cache->imageCount(), 2);
        QCOMPARE(f.cache->sizeBytes(), 2000);
        QVERIFY(f.cache->localUrl(f.account, QUrl(f.url("/img/a.gif"))).isEmpty());

        // Opening the first page makes room for its image. The copy it shares stays.
        f.cache->cachePage(first);
        QVERIFY(f.settle());
        QCOMPARE(f.imageRequests(), 4);
        QVERIFY(f.cache->sizeBytes() <= 2500);
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/a.gif"))).isEmpty());
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/shared.gif"))).isEmpty());
        QVERIFY(f.cache->localUrl(f.account, QUrl(f.url("/img/b.gif"))).isEmpty());

        // Offline: the server is gone. Both pages keep their text, and the first shows its copies.
        const int before = f.imageRequests();
        f.server.fallback = [](const FakeHttpServer::Request&) { FakeHttpServer::Response r; r.status = 500; return r; };
        for (const QString& name : {u"shared"_s, u"a"_s, u"b"_s}) f.server.routeStatic("/img/" + name + ".gif", 500, {});
        const QString firstDoc = f.render(first), secondDoc = f.render(second);
        QVERIFY(firstDoc.contains("First text"));
        QVERIFY(secondDoc.contains("Second text"));
        QCOMPARE(firstDoc.count("src=\"rill-image:"), 2);
        QCOMPARE(secondDoc.count("src=\"rill-image:"), 1);          // the shared copy
        QVERIFY(secondDoc.contains("/img/b.gif"));                  // evicted: left as it was
        auto copy = f.cache->open(f.cache->localUrl(f.account, QUrl(f.url("/img/a.gif"))));
        QVERIFY(copy);
        QCOMPARE(copy->mimeType, "image/gif");
        QCOMPARE(copy->file->readAll(), gif(1000, 'a'));
        QCOMPARE(f.imageRequests(), before);

        // Deleting the first page removes its own copy and keeps the shared one.
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().first()));
        QVERIFY(q.exec(QStringLiteral("DELETE FROM articles WHERE id = %1").arg(first)));
        f.cache->removeOrphans();
        QVERIFY(f.cache->localUrl(f.account, QUrl(f.url("/img/a.gif"))).isEmpty());
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/shared.gif"))).isEmpty());
        QCOMPARE(f.cache->imageCount(), 1);
        // A WebEngine job may still be reading the removed image. Windows can
        // refuse to unlink it until that job releases its device.
        QVERIFY(copy->file->seek(0));
        QCOMPARE(copy->file->readAll(), gif(1000, 'a'));
        copy.reset();
        QCOMPARE(filesUnder(f.cache->directory()).size(), 1);

        // Clearing leaves nothing, the text stays, and nothing is downloaded again by itself.
        const int generation = f.cache->generation();
        f.cache->clear();
        QCOMPARE(f.cache->imageCount(), 0);
        QCOMPARE(f.cache->sizeBytes(), 0);
        QVERIFY(f.cache->generation() != generation);
        QVERIFY(filesUnder(f.cache->directory()).isEmpty());
        QVERIFY(f.render(second).contains("Second text"));
        QVERIFY(!f.render(second).contains("rill-image:"));
        QTest::qWait(50);
        QCOMPARE(f.cache->pendingDownloads(), 0);
    }

    void fillFollowsSaveOrder_data() {
        QTest::addColumn<QString>("order");
        for (const char* order : {"sab", "sba", "asb", "abs", "bsa", "bas"})
            QTest::newRow(order) << QString::fromLatin1(order);
    }

    void foregroundPageDoesNotWaitForStalledFill() {
        Fixture f;
        f.server.routeStatic("/img/wanted.gif", 200, gif(1000), {{"Content-Type", "image/gif"}});
        const auto wanted = f.save("/wanted", "<img src='/img/wanted.gif'>", 100);
        f.save("/newest", "<img src='/img/a.gif'><img src='/img/b.gif'><img src='/img/c.gif'><img src='/img/shared.gif'>", 200);
        f.server.holdResponses = true;
        QSignalSpy finished(&f.nam, &QNetworkAccessManager::finished);
        f.turnOn();
        const auto& requests = f.server.requests;
        const auto first = [](const auto& r) { return r.path == "/img/a.gif"; };
        QTRY_VERIFY(f.server.held.size() >= 3 && std::any_of(requests.cbegin(), requests.cend(), first));
        f.server.holdResponses = false;
        const auto stalled = std::find_if(requests.cbegin(), requests.cend(), first) - requests.cbegin();
        for (qsizetype i = 0; i < f.server.held.size(); ++i)
            if (i != stalled) f.server.held[i]();
        QTRY_VERIFY(finished.size() >= 2);
        QCOMPARE(f.cache->imageCount(), 0);
        f.cache->cachePage(wanted);
        QTRY_VERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/wanted.gif"))).isEmpty());
        QCOMPARE(f.cache->imageCount(), 1);
        f.server.held[stalled]();
        QVERIFY(f.settle());
        QCOMPARE(f.imageRequests(), 5);
        QCOMPARE(f.cache->imageCount(), 5);
    }

    void fillFollowsSaveOrder() {
        QFETCH(QString, order);
        Fixture f;
        const auto first = f.save("/first", "<img src='/img/shared.gif'><img src='/img/a.gif'>", 100);
        const auto second = f.save("/second", "<img src='/img/shared.gif'><img src='/img/b.gif'>", 200);
        f.server.holdResponses = true;
        QSignalSpy finished(&f.nam, &QNetworkAccessManager::finished);
        f.turnOn(2000);
        QTRY_COMPARE(f.server.held.size(), 3);
        for (const auto name : order) {
            const auto it = std::find_if(f.server.requests.cbegin(), f.server.requests.cend(),
                                         [name](const auto& r) { return r.path.startsWith(u"/img/"_s + name); });
            QVERIFY(it != f.server.requests.cend());
            f.server.held.at(it - f.server.requests.cbegin())();
            QVERIFY(finished.wait(5000));
        }
        QVERIFY(f.settle());
        QCOMPARE(f.cache->sizeBytes(), 2000);
        QCOMPARE(f.render(second).count("rill-image:"), 2);
        QCOMPARE(f.render(first).count("rill-image:"), 1);

        // Reading the older page can now evict the newer page's non-shared image.
        f.server.holdResponses = false;
        f.cache->cachePage(first);
        QVERIFY(f.settle());
        QCOMPARE(f.imageRequests(), 4);
        QCOMPARE(f.render(first).count("rill-image:"), 2);
        QCOMPARE(f.render(second).count("rill-image:"), 1);
    }

    // Pages opened during a fill go ahead of it in the order they were opened, each in its own order. Every
    // image is fetched once, whether it was running, queued by the fill, queued by the other page or new.
    void openedPagesGoAheadOfTheFill() {
        Fixture f;
        f.server.holdResponses = true;
        const auto second = f.save("/second", f.images({u"s1"_s, u"s2"_s}), 100);
        const auto first = f.save("/first", f.images({u"p1"_s, u"n4"_s, u"p2"_s, u"n1"_s, u"p1"_s, u"p3"_s})
                                            + "<img src='/img/p2.gif#again'>", 200);
        f.save("/newest", f.images({u"n0"_s, u"n1"_s, u"n2"_s, u"n3"_s, u"n4"_s, u"n5"_s}), 300);
        f.turnOn();
        QTRY_COMPARE(f.nam.images, (QStringList{u"n0"_s, u"n1"_s, u"n2"_s}));
        QCOMPARE(f.cache->pendingDownloads(), 11);

        f.cache->cachePage(first);
        QCOMPARE(f.nam.images.last(), u"p1"_s);
        QCOMPARE(f.cache->pendingDownloads(), 11);
        f.store.setReadLaterContent(second, "Second", {}, f.images({u"s2"_s, u"p3"_s, u"new"_s, u"s1"_s, u"n2"_s}));
        f.cache->cachePage(second);
        f.cache->cachePage(first);            // again: nothing is left to move
        QCOMPARE(f.cache->pendingDownloads(), 12);

        // The page took over n1, which no longer waits for the fill's n0.
        QTRY_COMPARE(f.server.held.size(), 4);
        f.answer(u"n1"_s);
        QTRY_VERIFY(f.stored(u"n1"_s));
        QCOMPARE(f.cache->imageCount(), 1);
        f.answerAll();
        QVERIFY(f.settle());
        QCOMPARE(f.nam.images, (QStringList{u"n0"_s, u"n1"_s, u"n2"_s, u"p1"_s, u"n4"_s, u"p2"_s, u"p3"_s,
                                            u"s2"_s, u"new"_s, u"s1"_s, u"n3"_s, u"n5"_s}));
        QCOMPARE(f.cache->imageCount(), 12);
    }

    // The fill finds the cache full and gives up its queue. The opened page's images stay and make room.
    void openedPageOutlivesAFullFill() {
        Fixture f;
        f.server.holdResponses = true;
        const auto page = f.save("/page", f.images({u"p1"_s, u"p2"_s, u"p3"_s, u"p4"_s}), 100);
        f.save("/newest", f.images({u"n0"_s, u"n1"_s, u"n2"_s, u"n3"_s, u"n4"_s}), 200);
        f.turnOn(2500);
        QTRY_COMPARE(f.nam.images.size(), 3);
        f.cache->cachePage(page);
        QTRY_COMPARE(f.server.held.size(), 4);
        for (const QString& name : {u"n0"_s, u"n1"_s, u"n2"_s}) f.answer(name);
        QTRY_COMPARE(f.cache->pendingDownloads(), 4);   // p4 was still queued, before n3 and n4
        QVERIFY(f.stored(u"n0"_s) && f.stored(u"n1"_s));
        f.answerAll();
        QVERIFY(f.settle());
        QCOMPARE(f.nam.images, (QStringList{u"n0"_s, u"n1"_s, u"n2"_s, u"p1"_s, u"p2"_s, u"p3"_s, u"p4"_s}));
        QCOMPARE(f.cache->imageCount(), 2);   // two of the page's own: which ones depends on the replies
        QVERIFY(!f.stored(u"n0"_s) && !f.stored(u"n1"_s));
    }

    // An opened page that is removed takes its waiting images along, except those another page shows.
    void removingAnOpenedPageDropsItsQueue() {
        Fixture f;
        f.server.holdResponses = true;
        const auto page = f.save("/page", f.images({u"p1"_s, u"n4"_s, u"p2"_s}), 100);
        f.save("/newest", f.images({u"n0"_s, u"n1"_s, u"n2"_s, u"n3"_s, u"n4"_s}), 200);
        f.turnOn();
        QTRY_COMPARE(f.nam.images.size(), 3);
        f.cache->cachePage(page);
        QCOMPARE(f.cache->pendingDownloads(), 7);
        const auto before = f.cache->pageKeys(page);
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().first()));
        QVERIFY(q.exec(QStringLiteral("DELETE FROM articles WHERE id = %1").arg(page)));
        f.cache->pageChanged(page, before);
        QCOMPARE(f.cache->pendingDownloads(), 5);
        f.answerAll();
        QVERIFY(f.settle());
        QCOMPARE(f.nam.images, (QStringList{u"n0"_s, u"n1"_s, u"n2"_s, u"p1"_s, u"n4"_s, u"n3"_s}));
        QCOMPARE(f.cache->imageCount(), 5);
    }

    // Turned off with an opened page's images still queued: nothing more is asked for. Turned on again,
    // every image is fetched.
    void turningOffDropsAnOpenedPagesQueue() {
        Fixture f;
        f.server.holdResponses = true;
        const auto page = f.save("/page", f.images({u"p1"_s, u"p2"_s}), 100);
        f.save("/newest", f.images({u"n0"_s, u"n1"_s, u"n2"_s, u"n3"_s}), 200);
        f.turnOn();
        f.cache->cachePage(page);
        QTRY_COMPARE(f.server.held.size(), 4);
        f.cache->setEnabled(false);
        QCOMPARE(f.cache->pendingDownloads(), 0);
        f.cache->cachePage(page);
        QCOMPARE(f.nam.images.size(), 4);
        f.answerAll();
        f.nam.images.clear();
        f.cache->setEnabled(true);
        QCOMPARE(f.cache->pendingDownloads(), 6);
        QCOMPARE(f.cache->imageCount(), 0);
        QVERIFY(f.settle());
        QCOMPARE(f.nam.images, (QStringList{u"n0"_s, u"n1"_s, u"n2"_s, u"n3"_s, u"p1"_s, u"p2"_s}));
        QCOMPARE(f.cache->imageCount(), 6);
    }

    // Moving each queued image to the front, or putting a new one there, went through the queue every time.
    // The limit leaves room for a busy machine.
    void openingAPageWithManyImagesStaysFast_data() {
        QTest::addColumn<bool>("queued");
        QTest::newRow("queued by a fill") << true;
        QTest::newRow("new, behind a long fill") << false;
    }

    void openingAPageWithManyImagesStaysFast() {
        QFETCH(bool, queued);
        constexpr int kImages = 20000;
        const auto html = [](QChar list) {
            QString out;
            for (int i = 0; i < kImages; ++i) out += u"<img src='/img/"_s + list + QString::number(i) + u".gif'>";
            return out;
        };
        Fixture f;
        f.server.holdResponses = true;
        const auto page = f.save("/page", queued ? html(u'p') : QString(), 100);
        f.save("/newest", queued ? u"<img src='/img/n0.gif'><img src='/img/n1.gif'><img src='/img/n2.gif'>"_s : html(u'n'), 200);
        f.turnOn();
        QTRY_COMPARE(f.nam.images.size(), 3);
        QCOMPARE(f.cache->pendingDownloads(), queued ? kImages + 3 : kImages);
        if (!queued) f.store.setReadLaterContent(page, "Page", {}, html(u'p'));
        QElapsedTimer timer;
        timer.start();
        f.cache->cachePage(page);
        const auto elapsed = timer.elapsed();
        qInfo("%lld ms", static_cast<long long>(elapsed));
        QCOMPARE(f.cache->pendingDownloads(), queued ? kImages + 3 : 2 * kImages);
        QCOMPARE(f.nam.images, (QStringList{u"n0"_s, u"n1"_s, u"n2"_s, u"p0"_s}));
        QVERIFY2(elapsed < 3000, qPrintable(QString::number(elapsed)));
    }

    void readingOrRemovingAPageWhileAFillWaits_data() {
        QTest::addColumn<bool>("dropNewer");
        QTest::newRow("promote finished image") << false;
        QTest::newRow("cancel preceding image") << true;
    }

    void readingOrRemovingAPageWhileAFillWaits() {
        QFETCH(bool, dropNewer);
        Fixture f;
        const auto older = f.save("/first", "<img src='/img/a.gif'>", 100);
        const auto newer = f.save("/second", "<img src='/img/b.gif'>", 200);
        f.server.holdResponses = true;
        QSignalSpy finished(&f.nam, &QNetworkAccessManager::finished);
        f.turnOn(1000);
        QTRY_COMPARE(f.server.held.size(), 2);
        const int a = f.server.requests.first().path == "/img/a.gif" ? 0 : 1;
        f.server.held[a]();
        QVERIFY(finished.wait(5000));
        QCOMPARE(f.cache->imageCount(), 0);   // newest save still has first claim
        if (dropNewer) {
            const auto before = f.cache->pageKeys(newer);
            f.store.setReadLaterContent(newer, "Newer", {}, "<p>No image</p>");
            f.cache->pageChanged(newer, before);
        } else {
            f.cache->cachePage(older);
            QCOMPARE(f.render(older).count("rill-image:"), 1);
        }
        f.server.held[1 - a]();
        QVERIFY(f.settle());
        QCOMPARE(f.imageRequests(), 2);
        QCOMPARE(f.render(older).count("rill-image:"), 1);
        QCOMPARE(f.render(newer).count("rill-image:"), 0);
    }

    void evictsTheLeastRecentlyUsedCopy() {
        Fixture f;
        const qint64 oldest = f.save("/x", "<img src=\"/img/a.gif\">", 100);
        f.save("/y", "<img src=\"/img/b.gif\">", 200);
        f.save("/z", "<img src=\"/img/c.gif\">", 300);
        f.turnOn(2000);
        QVERIFY(f.settle());
        QCOMPARE(f.cache->imageCount(), 2);
        // Filling never evicts: the oldest page's image did not fit and was not kept.
        QVERIFY(f.cache->localUrl(f.account, QUrl(f.url("/img/a.gif"))).isEmpty());
        QTest::qWait(20);
        QVERIFY(f.cache->open(f.cache->localUrl(f.account, QUrl(f.url("/img/c.gif")))));   // c is shown again
        QTest::qWait(20);                                       // and a is stored later still
        f.cache->cachePage(oldest);
        QVERIFY(f.settle());
        QCOMPARE(f.cache->sizeBytes(), 2000);
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/a.gif"))).isEmpty());
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/c.gif"))).isEmpty());
        QVERIFY(f.cache->localUrl(f.account, QUrl(f.url("/img/b.gif"))).isEmpty());
        // A lower limit evicts at once, and an image larger than the limit is never kept.
        f.cache->setLimit(1000);
        QCOMPARE(f.cache->imageCount(), 1);
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/a.gif"))).isEmpty());
        f.cache->setLimit(500);
        f.cache->setRetryDelay(0);
        f.cache->cachePage(oldest);
        QVERIFY(f.settle());
        QCOMPARE(f.cache->imageCount(), 0);
        QVERIFY(filesUnder(f.cache->directory()).isEmpty());
    }

    // A fill stores the newest saves first, and they also count as the most recently used: a lower
    // limit takes the oldest page's copy first.
    void fillKeepsNewestSavesLongest() {
        Fixture f;
        f.save("/x", "<img src=\"/img/a.gif\">", 100);
        f.save("/y", "<img src=\"/img/b.gif\">", 200);
        f.save("/z", "<img src=\"/img/c.gif\">", 300);
        f.turnOn(3000);
        QVERIFY(f.settle());
        QCOMPARE(f.cache->imageCount(), 3);
        f.cache->setLimit(2000);
        QVERIFY(f.cache->localUrl(f.account, QUrl(f.url("/img/a.gif"))).isEmpty());
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/b.gif"))).isEmpty());
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/c.gif"))).isEmpty());
        // The order survives a restart: it is the files' modification time.
        f.cache.reset();
        f.cache = std::make_unique<FakeLookupImageCache>(f.store, &f.nam, f.dir.filePath("images"));
        f.cache->setEnabled(true);
        f.cache->setLimit(1000);
        QVERIFY(f.cache->localUrl(f.account, QUrl(f.url("/img/b.gif"))).isEmpty());
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/c.gif"))).isEmpty());
    }

    void readingAnOlderCopyUpdatesEvictionOrderAcrossRestart() {
        Fixture f;
        f.save("/x", "<img src='/img/a.gif'>", 100);
        f.save("/y", "<img src='/img/b.gif'>", 200);
        f.turnOn(2000);
        QVERIFY(f.settle());
        const QUrl older(f.url("/img/a.gif")), newer(f.url("/img/b.gif"));
        QTest::qWait(20);
        {
            const auto copy = f.cache->open(f.cache->localUrl(f.account, older));
            QVERIFY(copy);
            QVERIFY(!copy->file->isWritable());
            QCOMPARE(copy->file->readAll(), gif(1000, 'a'));
        }
        f.cache = std::make_unique<FakeLookupImageCache>(f.store, &f.nam, f.dir.filePath("images"));
        f.cache->restore(true, false, 2000);
        f.cache->setLimit(1000);
        QVERIFY(!f.cache->localUrl(f.account, older).isEmpty());
        QVERIFY(f.cache->localUrl(f.account, newer).isEmpty());
        const auto kept = f.cache->open(f.cache->localUrl(f.account, older));
        QVERIFY(kept);
        QCOMPARE(kept->file->readAll(), gif(1000, 'a'));
    }

    // A re-save forgets the copies its new text dropped, unless another page still shows them.
    // When the library cannot be read, nothing is removed.
    void resavesForgetDroppedImages() {
        Fixture f;
        const qint64 first = f.save("/first", "<img src=\"/img/shared.gif\"><img src=\"/img/a.gif\">", 100);
        f.save("/second", "<img src=\"/img/shared.gif\">", 200);
        f.turnOn();
        QVERIFY(f.settle());
        QCOMPARE(f.cache->imageCount(), 2);
        const QSet<QString> before = f.cache->pageKeys(first);
        QCOMPARE(before.size(), 2);
        f.store.setReadLaterContent(first, "First", {}, "<p>Text only</p><img src=\"/img/b.gif\">");
        f.cache->pageChanged(first, before);
        QVERIFY(f.settle());
        QVERIFY(f.cache->localUrl(f.account, QUrl(f.url("/img/a.gif"))).isEmpty());
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/shared.gif"))).isEmpty());
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/b.gif"))).isEmpty());
        QCOMPARE(filesUnder(f.cache->directory()).size(), 2);

        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().first()));
        QVERIFY(q.exec("ALTER TABLE accounts RENAME TO accounts_gone"));
        f.cache->removeOrphans();
        f.cache->pageChanged(first, f.cache->pageKeys(first) + before);
        QCOMPARE(f.cache->imageCount(), 2);
        QVERIFY(q.exec("ALTER TABLE accounts_gone RENAME TO accounts"));
    }

    // Animated PNG is a kind of PNG: kept, and served as one. An https page sends no referrer to a
    // plain http image host.
    void keepsAnimatedPngWithoutDowngradedReferrer() {
        Fixture f;
        QByteArray apng = QByteArray::fromHex("89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c489");
        apng += QByteArray::fromHex("00000008") + "acTL" + QByteArray::fromHex("0000000100000000") + QByteArray(4, '\0');
        apng += QByteArray(200, '\0');
        f.server.routeStatic("/img/moving.png", 200, apng, {{"Content-Type", "image/apng"}});
        const qint64 id = f.store.saveReadLater(f.feed, "https://secure.example/story", 100);
        f.store.setReadLaterContent(id, "Secure", {}, "<img src=\"" + f.url("/img/moving.png") + "\">");
        f.turnOn();
        QVERIFY(f.settle());
        QCOMPARE(f.cache->imageCount(), 1);
        const auto copy = f.cache->open(f.cache->localUrl(f.account, QUrl(f.url("/img/moving.png"))));
        QVERIFY(copy);
        QCOMPARE(copy->mimeType, "image/png");
        QCOMPARE(f.server.requests.size(), 1);
        QVERIFY(!f.server.requests.first().headers.contains("referer"));
    }

    // At startup the walk goes a few pages at a time. It removes what no page shows, and a clear
    // meanwhile ends it without removing anything; either way it says when it is done.
    void removesOrphansInSteps() {
        Fixture f;
        QList<qint64> pages;
        for (int i = 0; i < 60; ++i) pages << f.save("/p" + QString::number(i), "<img src=\"/img/shared.gif\">", 100 + i);
        const qint64 own = f.save("/own", "<img src=\"/img/a.gif\">", 50);
        f.turnOn();
        QVERIFY(f.settle());
        QCOMPARE(f.cache->imageCount(), 2);
        QSqlQuery q(QSqlDatabase::database(QSqlDatabase::connectionNames().first()));
        QVERIFY(q.exec(QStringLiteral("DELETE FROM articles WHERE id = %1").arg(own)));
        bool done = false;
        f.cache->removeOrphansInSteps([&] { done = true; });
        QCOMPARE(f.cache->imageCount(), 2);                     // nothing yet: it waits for the event loop
        QTRY_VERIFY(done);
        QCOMPARE(f.cache->imageCount(), 1);
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/shared.gif"))).isEmpty());

        QVERIFY(q.exec(QStringLiteral("DELETE FROM articles WHERE id = %1").arg(pages.last())));
        f.save("/own", "<img src=\"/img/a.gif\">", 50);
        f.cache->fillSavedPages();
        QVERIFY(f.settle());
        QCOMPARE(f.cache->imageCount(), 2);
        done = false;
        f.cache->removeOrphansInSteps([&] { done = true; });
        f.cache->clear();
        QTRY_VERIFY(done);
        QCOMPARE(f.cache->imageCount(), 0);
    }

    // A re-save that drops an image still on its way stops that download: nothing is kept.
    void resavesStopDroppedDownloads() {
        Fixture f;
        const qint64 page = f.save("/page", "<img src=\"/img/a.gif\"><img src=\"/img/b.gif\">", 100);
        f.turnOn();
        QCOMPARE(f.cache->pendingDownloads(), 2);                 // sent, not yet answered
        const QSet<QString> before = f.cache->pageKeys(page);
        f.store.setReadLaterContent(page, "Page", {}, "<img src=\"/img/b.gif\">");
        f.cache->pageChanged(page, before);
        QCOMPARE(f.cache->pendingDownloads(), 1);
        QVERIFY(f.settle());
        QTest::qWait(50);
        QCOMPARE(f.cache->imageCount(), 1);
        QVERIFY(f.cache->localUrl(f.account, QUrl(f.url("/img/a.gif"))).isEmpty());
        QVERIFY(!f.cache->localUrl(f.account, QUrl(f.url("/img/b.gif"))).isEmpty());
        QCOMPARE(filesUnder(f.cache->directory()).size(), 1);
    }

    void blockedImagesAreNeverFetched() {
        Fixture f;
        const qint64 page = f.save("/page", "<img src=\"/img/a.gif\">", 100);
        f.cache->setDownloadsAllowed(false);
        f.cache->setEnabled(true);
        f.cache->fillSavedPages();
        f.cache->cachePage(page);
        QTest::qWait(100);
        QCOMPARE(f.cache->pendingDownloads(), 0);
        QCOMPARE(f.imageRequests(), 0);
        // Remote images turned off mid-download: the download stops and nothing is kept.
        f.cache->setDownloadsAllowed(true);
        QCOMPARE(f.cache->pendingDownloads(), 1);
        f.cache->setDownloadsAllowed(false);
        QCOMPARE(f.cache->pendingDownloads(), 0);
        QTest::qWait(100);
        QCOMPARE(f.cache->imageCount(), 0);
        QVERIFY(filesUnder(f.cache->directory()).isEmpty());
        // Off: nothing is fetched either, even with remote images on.
        Fixture g;
        g.save("/page", "<img src=\"/img/a.gif\">", 100);
        g.cache->setDownloadsAllowed(true);
        g.cache->fillSavedPages();
        QTest::qWait(100);
        QCOMPARE(g.imageRequests(), 0);
    }

    void failedDownloadsLeaveNoFiles() {
        Fixture f;
        f.server.routeStatic("/img/missing.gif", 404, gif(100));
        f.server.routeStatic("/img/page.gif", 200, "<html><body>Not an image</body></html>", {{"Content-Type", "image/gif"}});
        // Bytes of no known type, though the server calls them a GIF.
        f.server.routeStatic("/img/junk.gif", 200, QByteArray(300, '\0'), {{"Content-Type", "image/gif"}});
        f.server.route("/img/endless.gif", [](const FakeHttpServer::Request&) {
            FakeHttpServer::Response r; r.body = gif(1000); r.streamIntervalMs = 5; r.headers = {{"Content-Type", "image/gif"}}; return r; });
        QTcpServer closed;
        QVERIFY(closed.listen(QHostAddress::LocalHost));
        const QString refused = QStringLiteral("http://127.0.0.1:%1/img/refused.gif").arg(closed.serverPort());
        closed.close();
        f.cache->setMaxImageBytes(4096);
        const qint64 page = f.save("/page", "<p>Kept</p><img src=\"/img/missing.gif\"><img src=\"/img/page.gif\"><img src=\"/img/junk.gif\"><img src=\"/img/endless.gif\">"
                                            "<img src=\"" + refused + "\">", 100);
        f.turnOn();
        QVERIFY(f.settle());
        QCOMPARE(f.cache->imageCount(), 0);
        QCOMPARE(f.cache->sizeBytes(), 0);
        QVERIFY2(filesUnder(f.cache->directory()).isEmpty(), qPrintable(filesUnder(f.cache->directory()).join(", ")));
        // A failure is not retried at once; after the delay the next attempt stores the image once.
        const int attempts = f.imageRequests();
        f.cache->cachePage(page);
        QVERIFY(f.settle());
        QCOMPARE(f.imageRequests(), attempts);
        f.server.routeStatic("/img/missing.gif", 200, gif(100), {{"Content-Type", "image/gif"}});
        f.cache->setRetryDelay(0);
        f.cache->cachePage(page);
        QVERIFY(f.settle());
        QCOMPARE(f.cache->imageCount(), 1);
        QCOMPARE(filesUnder(f.cache->directory()).size(), 1);
        f.cache->cachePage(page);
        QVERIFY(f.settle());
        QCOMPARE(f.cache->imageCount(), 1);
        QCOMPARE(f.render(page).count("rill-image:"), 1);
    }

    void clearingStopsDownloadsInFlight() {
        Fixture f;
        f.save("/page", "<img src=\"/img/a.gif\"><img src=\"/img/b.gif\">", 100);
        f.turnOn();
        QVERIFY(f.cache->pendingDownloads() > 0);
        f.cache->clear();
        QCOMPARE(f.cache->pendingDownloads(), 0);
        QTest::qWait(200);
        QCOMPARE(f.cache->imageCount(), 0);
        QVERIFY(filesUnder(f.cache->directory()).isEmpty());
        // Turning the cache off deletes its copies.
        f.cache->fillSavedPages();
        QVERIFY(f.settle());
        QCOMPARE(f.cache->imageCount(), 2);
        f.cache->setEnabled(false);
        QCOMPARE(f.cache->imageCount(), 0);
        QVERIFY(filesUnder(f.cache->directory()).isEmpty());
    }

    void clearingWhileAnImageIsInUse() {
        Fixture f;
        const auto page = f.save("/page", "<img src='/img/a.gif'>", 100);
        f.turnOn();
        QVERIFY(f.settle());
        const auto url = f.cache->localUrl(f.account, QUrl(f.url("/img/a.gif")));
        auto first = f.cache->open(url);
        auto second = f.cache->open(url);
        QVERIFY(first && second);
        f.cache->clear();
        QVERIFY(!f.cache->open(url));
        first.reset();
        QCOMPARE(second->file->readAll(), gif(1000, 'a'));
        second.reset();
        QVERIFY(filesUnder(f.cache->directory()).isEmpty());
        f.cache->cachePage(page);
        QVERIFY(f.settle());
        QCOMPARE(f.imageRequests(), 2);
        QVERIFY(f.cache->open(url));
    }

    void copiesBelongToTheirAccountAndLibrary() {
        Fixture f;
        f.save("/page", "<img src=\"/img/a.gif\">", 100);
        f.turnOn();
        QVERIFY(f.settle());
        const QUrl image(f.url("/img/a.gif"));
        const QUrl local = f.cache->localUrl(f.account, image);
        QCOMPARE(local.scheme(), u"rill-image"_s);
        QVERIFY(f.cache->localUrl(f.account + 1, image).isEmpty());
        QVERIFY(f.cache->open(local));
        for (const QString& bad : {u"rill-image:/%1/../../etc/passwd"_s, u"rill-image:/%1/"_s, u"rill-image:/0/x"_s, u"https://example.com/a.gif"_s})
            QVERIFY(!f.cache->open(QUrl(bad.contains("%1") ? bad.arg(f.account) : bad)));
        QVERIFY(OfflineImageCache::directoryFor("/c", "/a/rill.db") != OfflineImageCache::directoryFor("/c", "/b/rill.db"));
        QVERIFY(OfflineImageCache::directoryFor("/c", "/a/rill.db").startsWith("/c/"));

        // A fresh start keeps complete copies, forgets leftovers of an interrupted write and drops
        // copies of accounts that are gone.
        const QString dir = f.cache->directory();
        QFile junk(dir + "/" + QString::number(f.account) + "/" + QFileInfo(f.cache->open(local)->file->fileName()).fileName() + ".AbCdEf");
        QVERIFY(junk.open(QIODevice::WriteOnly));
        junk.write("partial");
        junk.close();
        QVERIFY(QDir().mkpath(dir + "/999"));
        QFile stale(dir + "/999/" + QFileInfo(f.cache->open(local)->file->fileName()).fileName());
        QVERIFY(stale.open(QIODevice::WriteOnly));
        stale.write(gif(100));
        stale.close();
        f.cache.reset();
        f.cache = std::make_unique<FakeLookupImageCache>(f.store, &f.nam, dir);
        QCOMPARE(f.cache->imageCount(), 2);
        QVERIFY(!junk.exists());
        f.cache->setEnabled(true);
        f.cache->removeOrphans();
        QCOMPARE(f.cache->imageCount(), 1);
        QVERIFY(!stale.exists());
        QVERIFY(!f.cache->localUrl(f.account, image).isEmpty());

        // A copy deleted behind the cache's back is forgotten, not served or recreated empty.
        const QString path = f.cache->open(f.cache->localUrl(f.account, image))->file->fileName();
        QVERIFY(QFile::remove(path));
        QVERIFY(!f.cache->open(f.cache->localUrl(f.account, image)));
        QVERIFY(!QFile::exists(path));
        QCOMPARE(f.cache->imageCount(), 0);
        QCOMPARE(f.cache->sizeBytes(), 0);
    }

    void neverAsksALocalAddressForAWebsitesImage_data() {
        QTest::addColumn<QString>("image");       // %1 is the server's port
        QTest::addColumn<QStringList>("answer");  // for localhost, which plays the public site unless it is given
        QTest::addColumn<QStringList>("asked");   // what may reach the server
        const QStringList real{"real"}, none;
        QTest::newRow("IPv4") << "http://127.0.0.1:%1/img/a.gif" << none << none;
        QTest::newRow("IPv4 as a number") << "http://2130706433:%1/img/a.gif" << none << none;
        QTest::newRow("mapped") << "http://[::ffff:127.0.0.1]:%1/img/a.gif" << none << none;
        QTest::newRow("name of this computer") << "http://localhost:%1/img/a.gif" << real << none;
        QTest::newRow("name of a device") << "http://localhost:%1/img/a.gif" << QStringList{"192.168.1.1"} << none;
        QTest::newRow("one of several addresses") << "http://localhost:%1/img/a.gif" << QStringList{"9.9.9.9", "fd12::1"} << none;
        QTest::newRow("name without an address") << "http://localhost:%1/img/a.gif" << QStringList{""} << none;
        QTest::newRow("redirect") << "http://localhost:%1/inside" << none << QStringList{"/inside"};
        QTest::newRow("second redirect") << "http://localhost:%1/twice" << none << QStringList{"/inside", "/twice"};
    }

    void neverAsksALocalAddressForAWebsitesImage() {
        QFETCH(QString, image); QFETCH(QStringList, answer); QFETCH(QStringList, asked);
        LocalFixture f;
        f.redirect("/inside", f.local + "/img/a.gif");
        f.redirect("/twice", f.site + "/inside");
        const QString port = QString::number(QUrl(f.local).port());
        image = image.arg(port);
        if (answer == QStringList{"real"}) f.cache->names.clear();
        else if (!answer.isEmpty()) {
            auto& addresses = f.cache->names["localhost"] = {};
            for (const QString& a : answer) if (!a.isEmpty()) addresses << QHostAddress(a);
        }
        const auto page = f.savePublic({image});
        f.turnOn();
        QVERIFY(f.settle());
        QCOMPARE(f.takePaths(), asked);
        // Opening the page does not help: the image is not from the page's own server.
        f.cache->cachePage(page);
        QVERIFY(f.settle());
        QCOMPARE(f.takePaths(), asked);
        QCOMPARE(f.cache->imageCount(), 0);
        QVERIFY(filesUnder(f.cache->directory()).isEmpty());
        // The refusal holds nothing up, and is not remembered.
        f.cache->names = {{"localhost", {QHostAddress("9.9.9.9")}}};
        f.savePublic({f.site + "/img/b.gif"}, 200);
        f.cache->fillSavedPages();
        QVERIFY(f.settle());
        QVERIFY(f.has(f.site + "/img/b.gif"));
    }

    void neverAsksThisComputersIPv6Address() {
        QTcpServer v6;
        if (!v6.listen(QHostAddress::LocalHostIPv6)) QSKIP("no IPv6 here");
        LocalFixture f;
        const auto page = f.savePublic({u"http://[::1]:%1/img/a.gif"_s.arg(v6.serverPort())});
        f.turnOn();
        QVERIFY(f.settle());
        f.cache->cachePage(page);
        QVERIFY(f.settle());
        QVERIFY(!v6.waitForNewConnection(100));
        QVERIFY(f.nam.images.isEmpty());
    }

    // A page from the reader's own server keeps its images, once the reader opens it: those with the same
    // scheme, host and port. The fill before that asks for none, and does not delay them either.
    void anOpenedPageMayAskItsOwnServer() {
        LocalFixture f;
        FakeHttpServer other;                     // the same device, another port
        other.routeStatic("/img/other.gif", 200, gif(1000), {{"Content-Type", "image/gif"}});
        f.redirect("/moved", "/img/b.gif");
        f.redirect("/away", other.baseUrl() + "/img/other.gif");
        const auto page = f.save("/page", f.markup({"/img/a.gif", "/moved", "/away", other.baseUrl() + "/img/other.gif",
                                                    QString(f.local).replace("http:", "https:") + "/img/c.gif", f.site + "/img/shared.gif"}), 100);
        f.turnOn();
        QVERIFY(f.settle());
        QCOMPARE(f.takePaths(), QStringList("/img/shared.gif"));
        QCOMPARE(f.cache->imageCount(), 1);
        f.cache->cachePage(page);
        QVERIFY(f.settle());
        QCOMPARE(f.takePaths(), (QStringList{"/away", "/img/a.gif", "/img/b.gif", "/moved"}));
        QVERIFY(other.requests.isEmpty());
        QVERIFY(f.has(f.local + "/img/a.gif") && f.has(f.local + "/moved"));
        QCOMPARE(f.cache->imageCount(), 3);
    }

    // The page is opened while the fill still looks the name up: the page's rule holds, and the image is
    // fetched once. The same for a redirect that waits for its lookup.
    void openingAPageWhileItsImageIsLookedUp_data() {
        QTest::addColumn<bool>("redirect");
        QTest::newRow("first request") << false;
        QTest::newRow("redirect") << true;
    }

    void openingAPageWhileItsImageIsLookedUp() {
        QFETCH(bool, redirect);
        for (const bool own : {true, false}) {
            LocalFixture f;
            f.redirect("/inside", f.local + "/img/a.gif");
            f.cache->names.insert("127.0.0.1", {QHostAddress::LocalHost});
            const QString address = redirect ? f.site + "/inside" : f.local + "/img/a.gif";
            const auto page = own ? f.save("/page", f.markup({address}), 100) : f.savePublic({address});
            f.cache->holdLookups = true;
            QSignalSpy done(f.cache.get(), &OfflineImageCache::downloadsFinished);
            f.turnOn();
            if (redirect) {
                f.cache->held.takeFirst()();
                QTRY_COMPARE(f.cache->lookedUp, (QStringList{"localhost", "127.0.0.1"}));
            }
            QCOMPARE(f.cache->held.size(), 1);
            QCOMPARE(f.cache->pendingDownloads(), 1);
            f.cache->cachePage(page);
            f.cache->cachePage(page);
            QCOMPARE(f.cache->pendingDownloads(), 1);
            QCOMPARE(f.cache->held.size(), 1);
            f.cache->held.first()();
            f.cache->held.first()();              // an answer counts once
            QTRY_COMPARE(f.cache->pendingDownloads(), 0);
            QCOMPARE(done.size(), 1);
            QCOMPARE(f.cache->imageCount(), own ? 1 : 0);
            QCOMPARE(f.server.requests.size(), int(redirect) + int(own));
        }
    }

    // Two pages want an image, and only the second comes from the image's server. Wherever the image is on
    // its way when that page is opened, it is fetched.
    void theSecondPageMayOwnTheImage_data() {
        QTest::addColumn<bool>("queued");
        QTest::newRow("being looked up") << false;
        QTest::newRow("queued") << true;
    }

    void theSecondPageMayOwnTheImage() {
        QFETCH(bool, queued);
        LocalFixture f;
        QStringList images;
        for (int i = 0; queued && i < 4; ++i) images << f.site + u"/img/x%1.gif"_s.arg(i);   // these take every slot
        f.cache->restore(true, true, 100000);
        f.cache->names.insert("127.0.0.1", {QHostAddress::LocalHost});
        f.cache->holdLookups = true;
        const auto first = f.savePublic(images + QStringList{f.local + "/img/a.gif"});
        const auto second = f.save("/page", f.markup({"/img/a.gif"}), 200);
        f.cache->cachePage(first);
        f.cache->cachePage(second);
        QCOMPARE(f.cache->pendingDownloads(), images.size() + 1);
        f.cache->holdLookups = false;
        for (const auto& answer : std::exchange(f.cache->held, {})) answer();
        QVERIFY(f.settle());
        QVERIFY(f.has(f.local + "/img/a.gif"));
        QCOMPARE(f.takePaths().count("/img/a.gif"), 1);
    }

    // Whatever ends the downloads during a lookup: its answer starts nothing, also when the same image is
    // being looked up again by then.
    void stoppingDuringALookup_data() {
        QTest::addColumn<QString>("how");
        for (const char* how : {"clear", "turn off", "block images", "delete the page"}) QTest::newRow(how) << QString::fromLatin1(how);
    }

    void stoppingDuringALookup() {
        QFETCH(QString, how);
        LocalFixture f;
        f.redirect("/moved", f.site + "/img/b.gif");
        const QStringList images{f.site + "/moved", f.site + "/img/a.gif"};
        const auto page = f.savePublic(images);
        f.cache->holdLookups = true;
        f.turnOn();
        QCOMPARE(f.cache->held.size(), 2);
        f.cache->held.takeFirst()();                                        // one waits before its redirect
        QTRY_COMPARE(f.cache->held.size(), 2);
        QCOMPARE(f.takePaths(), QStringList("/moved"));
        const auto old = std::exchange(f.cache->held, {});
        QSignalSpy done(f.cache.get(), &OfflineImageCache::downloadsFinished);
        if (how == "clear") f.cache->clear();
        else if (how == "turn off") f.cache->setEnabled(false);
        else if (how == "block images") f.cache->setDownloadsAllowed(false);
        else {
            const auto before = f.cache->pageKeys(page);
            f.store.setReadLaterContent(page, "Story", {}, "<p>No images</p>");
            f.cache->pageChanged(page, before);
            f.store.setReadLaterContent(page, "Story", {}, f.markup(images));
        }
        QCOMPARE(f.cache->pendingDownloads(), 0);
        QCOMPARE(done.size(), 1);
        for (const auto& answer : old) answer();
        // The same images again. The old answers are not theirs.
        f.cache->setDownloadsAllowed(true);
        f.cache->setEnabled(true);
        f.cache->fillSavedPages();
        QCOMPARE(f.cache->pendingDownloads(), 2);
        for (const auto& answer : old) answer();
        QTest::qWait(100);
        QCOMPARE(f.takePaths(), QStringList());
        QCOMPARE(f.cache->imageCount(), 0);
        f.cache->holdLookups = false;
        for (const auto& answer : std::exchange(f.cache->held, {})) answer();
        QVERIFY(f.settle());
        QCOMPARE(f.takePaths(), (QStringList{"/img/a.gif", "/img/b.gif", "/moved"}));
        QCOMPARE(f.cache->imageCount(), 2);
    }

    void destroyedDuringALookup() {
        for (const bool real : {true, false}) {
            LocalFixture f;
            f.savePublic({f.site + "/img/a.gif"});
            if (real) f.cache->names.clear();
            f.turnOn();
            QCOMPARE(f.cache->pendingDownloads(), 1);
            f.cache.reset();
            QTest::qWait(100);
            QVERIFY(f.server.requests.isEmpty());
        }
    }

    // Lookups that never end give their places back, and the images get their turn when the page is opened.
    // Meanwhile a page the reader opens has a place of its own.
    void lookupsWithoutAnAnswerAreGivenUp() {
        LocalFixture f;
        QStringList images;
        for (int i = 0; i < 6; ++i) {
            images << f.site + u"/img/x%1.gif"_s.arg(i);
            f.server.routeStatic(QUrl(images.last()).path(), 200, gif(1000), {{"Content-Type", "image/gif"}});
        }
        const auto page = f.savePublic(images, 200);
        const auto own = f.save("/page", f.markup({"/img/a.gif"}), 100);
        f.cache->holdLookups = true;
        f.turnOn();
        QCOMPARE(f.cache->held.size(), 3);
        f.cache->cachePage(own);
        QTRY_VERIFY(f.has(f.local + "/img/a.gif"));
        QCOMPARE(f.cache->pendingDownloads(), 6);
        f.cache->clear();
        f.cache->held.clear();
        QCOMPARE(f.takePaths(), QStringList("/img/a.gif"));
        f.cache->setLookupTimeout(20);
        f.cache->fillSavedPages();
        QVERIFY(f.settle());
        QCOMPARE(f.cache->held.size(), 6);
        for (const auto& answer : f.cache->held) answer();                  // too late
        QCOMPARE(f.cache->pendingDownloads(), 0);
        QVERIFY(f.server.requests.isEmpty());
        f.cache->setLookupTimeout(30000);
        f.cache->holdLookups = false;
        f.cache->cachePage(page);
        QVERIFY(f.settle());
        QCOMPARE(f.cache->imageCount(), 6);
    }

    // A request that ends while its redirect is looked up is no failed download either, first in the fill or not.
    void aRequestEndingDuringALookupIsTriedOnOpening_data() {
        QTest::addColumn<bool>("first");
        QTest::newRow("first") << true;
        QTest::newRow("behind another") << false;
    }

    void aRequestEndingDuringALookupIsTriedOnOpening() {
        QFETCH(bool, first);
        LocalFixture f;
        f.redirect("/moved", f.site + "/img/a.gif");
        const auto page = f.savePublic({f.site + "/moved"});
        f.cache->holdLookups = true;
        if (!first) f.savePublic({f.site + "/img/b.gif"}, 200);
        f.turnOn();
        f.cache->held.takeLast()();
        QTRY_COMPARE(f.cache->held.size(), first ? 1 : 2);
        f.nam.last->abort();
        QCOMPARE(f.cache->pendingDownloads(), first ? 0 : 2);
        f.cache->held.takeLast()();
        if (!first) f.cache->held.takeFirst()();
        QVERIFY(f.settle());
        QCOMPARE(f.takePaths(), first ? QStringList("/moved") : (QStringList{"/img/b.gif", "/moved"}));
        f.cache->holdLookups = false;
        f.cache->cachePage(page);
        QVERIFY(f.settle());
        QVERIFY(f.has(f.site + "/moved"));
    }

    // Names answer in any order, but the newest save still has the first claim on the space.
    void lookupsInAnotherOrderKeepTheFillsOrder() {
        LocalFixture f;
        f.savePublic({f.site + "/img/a.gif"}, 100);
        f.savePublic({f.site + "/img/b.gif"}, 200);
        f.cache->holdLookups = true;
        f.turnOn(1000);
        QCOMPARE(f.cache->held.size(), 2);
        QSignalSpy finished(&f.nam, &QNetworkAccessManager::finished);
        f.cache->held[1]();
        QVERIFY(finished.wait(5000));
        QCOMPARE(f.cache->imageCount(), 0);
        f.cache->held[0]();
        QVERIFY(f.settle());
        QVERIFY(f.has(f.site + "/img/b.gif"));
        QCOMPARE(f.cache->imageCount(), 1);
    }

    // Five redirects are followed and no sixth, and none from https to http.
    void redirectsKeepTheirLimits() {
        LocalFixture f;
        for (int i = 6; i > 0; --i) f.redirect(u"/hop%1"_s.arg(i), i == 1 ? u"/img/a.gif"_s : u"/hop%1"_s.arg(i - 1));
        f.savePublic({f.site + "/hop5", f.site + "/hop6"});
        f.turnOn();
        QVERIFY(f.settle());
        QVERIFY(f.has(f.site + "/hop5"));
        QCOMPARE(f.cache->imageCount(), 1);
        for (const auto& r : f.server.requests) QCOMPARE(r.headers.value("user-agent"), u"Rill"_s);
        QCOMPARE(f.takePaths().count("/img/a.gif"), 1);

        QProcess openssl;
        openssl.setWorkingDirectory(f.dir.path());
        openssl.start("openssl", {"req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes", "-keyout", "key", "-out", "crt",
                                  "-days", "2", "-subj", "/CN=localhost"});
        if (!openssl.waitForFinished(20000) || openssl.exitCode() != 0) QSKIP("needs openssl");
        QFile key(f.dir.filePath("key"));
        QVERIFY(key.open(QIODevice::ReadOnly));
        auto tls = QSslConfiguration::defaultConfiguration();
        tls.setLocalCertificateChain(QSslCertificate::fromPath(f.dir.filePath("crt")));
        tls.setPrivateKey(QSslKey(&key, QSsl::Ec));
        FakeHttpServer secure(tls);
        connect(&f.nam, &QNetworkAccessManager::sslErrors, this, [](QNetworkReply* reply) { reply->ignoreSslErrors(); });
        const QString https = QString(secure.baseUrl()).replace("127.0.0.1", "localhost");
        secure.routeStatic("/img/s.gif", 200, gif(1000), {{"Content-Type", "image/gif"}});
        secure.routeStatic("/down", 302, {}, {{"Location", f.site + "/img/b.gif"}});
        f.redirect("/up", https + "/img/s.gif");
        f.redirect("/updown", https + "/down");
        f.savePublic({https + "/down", f.site + "/up", f.site + "/updown"}, 200);
        f.cache->fillSavedPages();
        QVERIFY(f.settle());
        QVERIFY(f.has(f.site + "/up"));
        QCOMPARE(f.cache->imageCount(), 2);
        QVERIFY(!f.takePaths().contains("/img/b.gif"));
        QCOMPARE(secure.requests.size(), 3);
    }
};

QTEST_GUILESS_MAIN(tst_offlineimagecache)
#include "tst_offlineimagecache.moc"
