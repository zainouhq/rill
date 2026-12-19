#include "ArticleDocument.h"
#include "Url.h"
#include <QStringList>
#include <QVarLengthArray>
#include <algorithm>

namespace rill {

using namespace Qt::StringLiterals;

namespace {

// Unitless, so nested text such as code and captions keeps the proportion at its own size. The
// range is Settings' own (reading/lineHeight).
QString lineHeightCss(int percent) { return QString::number(std::clamp(percent, 120, 200) / 100.0); }

QString measureCss(int measure) {
    if (measure == kMeasureFluid) return u"none"_s;
    if (measure > 0) return QString::number(measure) + u"ch"_s;
    return u"680px"_s;
}

}

QString articleCss(const ThemeProvider& theme, const ArticleDocumentOptions& opt) {
    const QString font = opt.readingFont.isEmpty() ? theme.readingFontFamily() : opt.readingFont;
    const QString bg = theme.background().name();
    const QString fg = theme.foreground().name();
    const QString bright = theme.brightForeground().name();
    const QString light = theme.lightForeground().name();
    const QString dark = theme.darkForeground().name();
    const QString accent = theme.accent().name();
    const QString codeBg = theme.darkBackground().name();
    const QString muted = theme.muted().name();
    const QString mono = theme.fontFamily();
    return QStringLiteral(R"CSS(
:root { color-scheme: %12; }
html { background: %1; color: %2; }
body { margin: 0; padding: 32px 24px 64px; font-family: "%3", sans-serif; font-size: %4px; line-height: %13; }
.rill-body { max-width: %14; margin: 0 auto; overflow-wrap: anywhere; }
h1, h2, h3, h4, h5, h6 { color: %5; line-height: 1.25; font-weight: 700; }
a { color: %6; text-decoration: none; border-bottom: 1px solid %6; }
a:hover { border-bottom-width: 2px; }
p, li { color: %2; }
img, video { max-width: 100%; height: auto; }
figure { max-width: 100%; margin: 1.5em 0; }
iframe { max-width: 100%; border: 0; }
iframe[width][height]:not([width*="%"]):not([height*="%"]) { height: auto; aspect-ratio: attr(width type(<number>)) / attr(height type(<number>)); }
iframe:not([width]):not([height]) { width: 100%; height: auto; aspect-ratio: 16 / 9; }
figcaption, .byline, small { color: %7; font-size: 0.9em; }
pre, code { font-family: "%8", monospace; background: %9; font-size: 0.9em; }
pre { padding: 12px 14px; overflow-x: auto; }
code { padding: 1px 4px; }
blockquote { margin: 1.5em 0; padding: 0; padding-inline-start: 16px; border-inline-start: 2px solid %10; color: %11; }
hr { border: 0; border-top: 1px solid %10; }
table { border-collapse: collapse; width: 100%; }
td, th { border: 1px solid %10; padding: 6px 8px; text-align: start; }
b.rb { font-weight: 700; }
* { border-radius: 0 !important; box-shadow: none !important; }
)CSS").arg(bg, fg, font, QString::number(opt.fontSize), bright, accent, dark, mono, codeBg, muted)
        .arg(light, theme.dark() ? QStringLiteral("dark") : QStringLiteral("light"), lineHeightCss(opt.lineHeight), measureCss(opt.measure));
}

namespace {

// Elements whose text is not prose, or where inserted markup would break them: SVG <text> and
// MathML tokens do not render a <b>, and raw-text elements would show it literally.
const QStringList kBionicSkip = {u"svg"_s, u"math"_s, u"script"_s, u"style"_s, u"textarea"_s, u"title"_s, u"code"_s, u"pre"_s};
bool isRawText(const QString& name) { return name == u"script" || name == u"style" || name == u"textarea" || name == u"title"; }

// Index just past the end of the comment or tag opening at `from`. A '>' inside a quoted attribute
// value does not end a tag, and a quote only opens a value right after '=', as in the HTML tokenizer.
qsizetype tagEnd(const QString& s, qsizetype from) {
    if (QStringView(s).sliced(from).startsWith(u"<!--")) {
        const qsizetype close = s.indexOf(u"-->"_s, from + 4);
        return close < 0 ? s.size() : close + 3;
    }
    QChar quote;
    bool afterEquals = false;
    for (qsizetype i = from + 1; i < s.size(); ++i) {
        const QChar c = s[i];
        if (!quote.isNull()) { if (c == quote) quote = QChar(); }
        else if (c == u'>') return i + 1;
        else if (c == u'=') afterEquals = true;
        else if (afterEquals && (c == u'"' || c == u'\'')) { quote = c; afterEquals = false; }
        else if (!c.isSpace()) afterEquals = false;
    }
    return s.size();
}

char32_t codePointAt(const QString& s, qsizetype i) {
    if (s[i].isHighSurrogate() && i + 1 < s.size() && s[i + 1].isLowSurrogate()) return QChar::surrogateToUcs4(s[i], s[i + 1]);
    return s[i].unicode();
}

bool isEntityChar(QChar c) { return c == u'#' || (c.unicode() < 128 && c.isLetterOrNumber()); }

QString transformHtml(const QString& html, bool bionic, bool blockLinks) {
    if (!bionic && !(blockLinks && html.contains(u"<link"_s, Qt::CaseInsensitive))) return html;
    QString out;
    out.reserve(html.size() + html.size() / 4);
    QString skipping;                       // element whose content passes through untouched
    int depth = 0;                          // and how deeply it is nested in itself
    const qsizetype n = html.size();
    qsizetype i = 0;
    while (i < n) {
        const QChar c = html[i];
        if (c == u'<' && i + 1 < n && (html[i + 1].isLetter() || html[i + 1] == u'/' || html[i + 1] == u'!' || html[i + 1] == u'?')) {
            const qsizetype end = tagEnd(html, i);
            const QStringView tag = QStringView(html).sliced(i, end - i);
            i = end;
            const bool closing = tag[1] == u'/', selfClosing = tag.endsWith(u"/>");
            const qsizetype nameStart = closing ? 2 : 1;
            qsizetype k = nameStart;
            while (k < tag.size() && (tag[k].isLetterOrNumber() || tag[k] == u'-' || tag[k] == u':')) ++k;
            const QString name = tag.sliced(nameStart, k - nameStart).toString().toLower();
            // Preconnect hints may open a socket before the interceptor sees a request.
            // Skip actual link elements, preserving literal examples in alt text and raw text.
            if (blockLinks && !closing && name == u"link") continue;
            out += tag;
            if (!closing && !selfClosing && isRawText(name)) {
                // Raw text can also occur inside a skipped block, e.g. a textarea in pre.
                const qsizetype close = html.indexOf(u"</"_s + name, i, Qt::CaseInsensitive);
                const qsizetype to = close < 0 ? n : close;
                out += QStringView(html).sliced(i, to - i);
                i = to;
            } else if (skipping.isEmpty()) {
                if (closing || selfClosing || !kBionicSkip.contains(name)) continue;
                skipping = name;
                depth = 1;
            } else if (name == skipping && !selfClosing && (depth += closing ? -1 : 1) == 0) {
                skipping.clear();
            }
            continue;
        }
        if (!bionic || !skipping.isEmpty()) { out += c; ++i; continue; }
        if (c == u'&') {                            // an entity is copied whole and ends a word
            qsizetype j = i + 1;
            while (j < n && isEntityChar(html[j])) ++j;
            const qsizetype to = (j > i + 1 && j < n && html[j] == u';') ? j + 1 : i + 1;
            out += QStringView(html).sliced(i, to - i);
            i = to;
            continue;
        }
        if (!QChar::isLetter(codePointAt(html, i))) { out += c; ++i; continue; }
        // A word: letters, each with the combining marks that follow it, measured in code points.
        QVarLengthArray<qsizetype, 32> letters;     // where each letter starts
        qsizetype j = i;
        while (j < n) {
            const char32_t cp = codePointAt(html, j);
            if (QChar::isLetter(cp)) letters.append(j);
            else if (!QChar::isMark(cp)) break;
            j += QChar::requiresSurrogates(cp) ? 2 : 1;
        }
        const QStringView word = QStringView(html).sliced(i, j - i);
        if (letters.size() < 3) {
            out += word;
        } else {
            const qsizetype split = letters[(letters.size() * 2 + 4) / 5] - i;    // after ceil(40 %) of the letters
            out += "<b class=\"rb\">"_L1 + word.first(split) + "</b>"_L1 + word.sliced(split);
        }
        i = j;
    }
    return out;
}

bool endsTagName(QChar c) { return c == u'\t' || c == u'\n' || c == u'\f' || c == u'\r' || c == u' ' || c == u'/' || c == u'>'; }

// Fails closed where the tokenizer above and Chromium's may disagree, e.g. on `<!-->`, raw text or
// an unterminated value: no link start tag and no srcdoc attribute name survives in any context.
// The character references render the same text in prose, attribute values and RCDATA such as
// textarea and title. Only raw text such as style or xmp would show them literally.
QString neutralizeConnectionHints(const QString& html) {
    if (!html.contains(u"<link"_s, Qt::CaseInsensitive) && !html.contains(u"srcdoc"_s, Qt::CaseInsensitive)) return html;
    QString out;
    out.reserve(html.size() + 64);
    const QStringView in(html);
    for (qsizetype i = 0; i < in.size();) {
        const QStringView rest = in.sliced(i);
        if (rest.startsWith(u"<link", Qt::CaseInsensitive) && (rest.size() == 5 || endsTagName(rest[5]))) {
            out += u"&lt;"_s;
            i += 1;
        } else if (rest.startsWith(u"srcdoc", Qt::CaseInsensitive)) {
            out += rest.first(3);
            out += rest[3] == u'd' ? u"&#100;"_s : u"&#68;"_s;
            i += 4;
        } else {
            out += in[i++];
        }
    }
    return out;
}

}

QString bionicHtml(const QString& html) {
    return transformHtml(html, true, false);
}

QString articleDocument(const QString& bodyHtml, const QUrl& baseUrl, const ThemeProvider& theme, const ArticleDocumentOptions& opt) {
    QString body = transformHtml(bodyHtml, opt.bionic, !opt.remoteImages);
    if (!opt.remoteImages) body = neutralizeConnectionHints(body);
    QString base;
    if (rill::isWebUrl(baseUrl)) base = "<base href=\"" + baseUrl.toString(QUrl::FullyEncoded).toHtmlEscaped() + "\">";
    // Page scripts are blocked by CSP; the reader's own script runs from the ApplicationWorld via
    // WebEngineScript, which page-level CSP does not govern.
    QString css = articleCss(theme, opt);
    QString policy = u"script-src 'none'"_s;
    QString hints;
    if (!opt.remoteImages) {
        // Anchors can otherwise resolve their hosts in advance. The article cannot turn this back on.
        hints = u"<meta http-equiv=\"x-dns-prefetch-control\" content=\"off\">"_s;
        // Embedded documents can load images under their own policy. Keep only inline
        // styling and local images, then grant HTTP(S) to images alone for this view.
        policy += u"; default-src 'none'; style-src 'unsafe-inline'; img-src data:"_s;
        if (opt.loadImagesOnce) policy += u" http: https:"_s;
        else css += uR"CSS(
img:not([src^="data:" i]):not([alt=""]) { min-height: 1.5em; min-width: 4em; outline: 1px dashed currentColor; }
img:not([alt])::after { content: "Image blocked"; }
)CSS"_s;
    }
    return QStringLiteral("<!doctype html><html><head><meta charset=\"utf-8\">"
                          "<meta http-equiv=\"Content-Security-Policy\" content=\"%4\">%5"
                          "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">%1<style>%2</style></head>"
                          "<body><div class=\"rill-body\">%3</div></body></html>")
        .arg(base, css, body, policy, hints);
}

}
