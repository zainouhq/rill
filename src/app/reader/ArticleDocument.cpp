#include "ArticleDocument.h"
#include "Url.h"
#include "parse/HtmlText.h"
#include <QSet>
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
// Text up to the element's end tag, as Chromium parses it with scripting on: noscript, xmp, iframe,
// noembed and noframes too, so an <img> written there is never collected or rewritten.
bool isRawText(const QString& name) {
    static const QStringList raw = {u"script"_s, u"style"_s, u"textarea"_s, u"title"_s, u"noscript"_s, u"xmp"_s,
                                    u"iframe"_s, u"noembed"_s, u"noframes"_s};
    return raw.contains(name);
}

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

// Character references in an attribute value: named ones ending in ';' and numeric ones.
QString decodeReferences(QStringView v) {
    if (!v.contains(u'&')) return v.toString();
    QString out;
    out.reserve(v.size());
    const qsizetype n = v.size();
    for (qsizetype i = 0; i < n;) {
        if (v[i] != u'&') { out += v[i++]; continue; }
        if (i + 1 < n && v[i + 1] == u'#') {
            const bool hex = i + 2 < n && (v[i + 2] == u'x' || v[i + 2] == u'X');
            qsizetype j = i + (hex ? 3 : 2);
            const qsizetype digits = j;
            char32_t code = 0;
            for (; j < n && v[j].unicode() < 128; ++j) {
                const auto digit = QByteArrayView(hex ? "0123456789abcdef" : "0123456789").indexOf(char(v[j].toLower().unicode()));
                if (digit < 0) break;
                code = std::min<char32_t>(code * (hex ? 16 : 10) + char32_t(digit), 0x110000);
            }
            if (j > digits) {
                if (code == 0 || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) code = 0xFFFD;
                out += QString::fromUcs4(&code, 1);
                i = j < n && v[j] == u';' ? j + 1 : j;
                continue;
            }
        } else {
            qsizetype j = i + 1;
            while (j < n && v[j].unicode() < 128 && v[j].isLetterOrNumber()) ++j;
            if (j > i + 1 && j < n && v[j] == u';') {
                const QString text = HtmlText::entity(v.sliced(i + 1, j - i - 1).toString());
                if (!text.isNull()) { out += text; i = j + 1; continue; }
            }
        }
        out += v[i++];
    }
    return out;
}

using Attributes = QList<std::pair<QString, QString>>;

// The attributes of a start tag, its name ending at `from`: lowercase names with decoded values.
// The first of a repeated name wins, as in HTML.
Attributes attributes(QStringView tag, qsizetype from) {
    Attributes out;
    const qsizetype n = tag.endsWith(u'>') ? tag.size() - 1 : tag.size();
    for (qsizetype i = from; i < n;) {
        while (i < n && (tag[i].isSpace() || tag[i] == u'/')) ++i;
        qsizetype s = i;
        while (i < n && !tag[i].isSpace() && tag[i] != u'/' && tag[i] != u'=') ++i;
        if (i == s) { if (i < n) ++i; continue; }
        const QString name = tag.sliced(s, i - s).toString().toLower();
        while (i < n && tag[i].isSpace()) ++i;
        QStringView value;
        if (i < n && tag[i] == u'=') {
            ++i;
            while (i < n && tag[i].isSpace()) ++i;
            if (i < n && (tag[i] == u'"' || tag[i] == u'\'')) {
                const QChar quote = tag[i++];
                s = i;
                while (i < n && tag[i] != quote) ++i;
                value = tag.sliced(s, i - s);
                if (i < n) ++i;
            } else {
                s = i;
                while (i < n && !tag[i].isSpace()) ++i;
                value = tag.sliced(s, i - s);
            }
        }
        if (std::none_of(out.cbegin(), out.cend(), [&](const auto& a) { return a.first == name; }))
            out.append({name, decodeReferences(value)});
    }
    return out;
}

QString attribute(const Attributes& attrs, QStringView name) {
    for (const auto& [key, value] : attrs) if (key == name) return value;
    return {};
}
bool hasAttribute(const Attributes& attrs, QStringView name) {
    return std::any_of(attrs.cbegin(), attrs.cend(), [&](const auto& a) { return a.first == name; });
}

// The widest (w) or densest (x) candidate of a srcset that is a web address.
QUrl largestCandidate(const QString& srcset, const QUrl& base) {
    QUrl best;
    double bestValue = -1;
    const qsizetype n = srcset.size();
    for (qsizetype i = 0; i < n;) {
        while (i < n && (srcset[i].isSpace() || srcset[i] == u',')) ++i;
        if (i >= n) break;
        const qsizetype s = i;
        while (i < n && !srcset[i].isSpace()) ++i;
        QString url = srcset.mid(s, i - s);
        QString descriptor;
        if (url.endsWith(u',')) {
            while (url.endsWith(u',')) url.chop(1);
        } else {
            const qsizetype d = i;
            int depth = 0;
            for (; i < n; ++i) {
                if (srcset[i] == u'(') ++depth;
                else if (srcset[i] == u')') --depth;
                else if (srcset[i] == u',' && depth <= 0) break;
            }
            descriptor = srcset.mid(d, i - d).trimmed();
        }
        double value = 1;
        for (const QString& token : descriptor.split(u' ', Qt::SkipEmptyParts)) {
            if (!token.endsWith(u'w') && !token.endsWith(u'x')) continue;
            bool ok = false;
            const double v = token.chopped(1).toDouble(&ok);
            if (ok && v > 0) value = v;
        }
        const QUrl candidate = normalizedImageUrl(base.resolved(QUrl(url)));
        if (!candidate.isEmpty() && value > bestValue) { best = candidate; bestValue = value; }
    }
    return best;
}

QUrl chosenImage(const Attributes& attrs, const QUrl& base) {
    const QString src = attribute(attrs, u"src").trimmed();
    if (!src.isEmpty())
        if (const QUrl url = normalizedImageUrl(base.resolved(QUrl(src))); !url.isEmpty()) return url;
    return largestCandidate(attribute(attrs, u"srcset"), base);
}

bool validAttributeName(const QString& name) {
    return !name.isEmpty() && std::all_of(name.cbegin(), name.cend(), [](QChar c) {
        return c.unicode() < 128 && (c.isLetterOrNumber() || c == u'-' || c == u'_' || c == u':' || c == u'.');
    });
}

// The <img> with its sources replaced by the stored copy. srcset and sizes go too, or Chromium
// would pick a candidate that has no copy; crossorigin and integrity, which a local copy cannot
// satisfy; and loading, so the copy loads with the page and a later eviction cannot break it.
QString localImageTag(const Attributes& attrs, const QString& local) {
    static const QStringList dropped = {u"src"_s, u"srcset"_s, u"sizes"_s, u"crossorigin"_s, u"integrity"_s, u"loading"_s};
    QString tag = u"<img"_s;
    for (const auto& [name, value] : attrs) {
        if (dropped.contains(name) || !validAttributeName(name)) continue;
        tag += u' ' + name;
        if (!value.isEmpty()) tag += u"=\""_s + value.toHtmlEscaped() + u'"';
    }
    return tag + u" src=\""_s + local.toHtmlEscaped() + u"\">"_s;
}

struct ImageSources {
    QUrl base;
    std::function<QString(const QUrl&)> local;
    QStringList* shown = nullptr;   // the local addresses written into the document
    bool collecting = false;        // documentImages(): `local` records, so only the main pass asks
};

qsizetype nameEnd(QStringView tag, qsizetype start) {
    qsizetype k = start;
    while (k < tag.size() && (tag[k].isLetterOrNumber() || tag[k] == u'-' || tag[k] == u':')) ++k;
    return k;
}

// Where raw text of `name` that started at `from` ends: at its end tag, "</name" followed by
// whitespace, '/' or '>' as Chromium ends it, not at "</namex". The end of `html` without one.
qsizetype rawTextEnd(const QString& html, const QString& name, qsizetype from) {
    const QString close = u"</"_s + name;
    for (qsizetype at = html.indexOf(close, from, Qt::CaseInsensitive); at >= 0; at = html.indexOf(close, at + 2, Qt::CaseInsensitive)) {
        const qsizetype after = at + close.size();
        if (after >= html.size()) return at;
        const QChar c = html[after];
        if (c == u'\t' || c == u'\n' || c == u'\f' || c == u'\r' || c == u' ' || c == u'/' || c == u'>') return at;
    }
    return html.size();
}

// Whether the <img> of the <picture> whose content starts at `from` shows a stored copy. Its
// <source> elements are then left out, so the copy is what the picture shows. An <img> in a
// comment, raw text or an inert <template> is not the picture's, as in the main pass.
bool pictureShowsCopy(const QString& html, qsizetype from, const ImageSources& images) {
    if (images.collecting) return false;
    const qsizetype n = html.size();
    QList<bool> templates;   // open <template>s: whether each is inert, as in the main pass
    int foreignDepth = 0;    // inside <svg> or <math>, where "/>" closes
    for (qsizetype i = html.indexOf(u'<', from); i >= 0 && i + 1 < n; i = html.indexOf(u'<', i)) {
        if (html[i + 1] == u'!' || html[i + 1] == u'?') { i = tagEnd(html, i); continue; }
        if (!html[i + 1].isLetter() && html[i + 1] != u'/') { ++i; continue; }
        const qsizetype end = tagEnd(html, i);
        const QStringView tag = QStringView(html).sliced(i, end - i);
        const bool closing = tag[1] == u'/', selfClosing = tag.endsWith(u"/>");
        const qsizetype start = closing ? 2 : 1, k = nameEnd(tag, start);
        const QString name = tag.sliced(start, k - start).toString().toLower();
        i = end;
        // Its end, or another picture's start (which bounds the walk, so many pictures stay linear).
        if (name == u"picture") return false;
        if ((name == u"svg" || name == u"math") && !selfClosing) foreignDepth = std::max(0, foreignDepth + (closing ? -1 : 1));
        const bool foreign = foreignDepth > 0;
        // As in HTML, "/>" closes neither raw text nor a template, except inside SVG and MathML.
        if (!closing && (!selfClosing || !foreign) && isRawText(name)) {
            i = rawTextEnd(html, name, i);
            continue;
        }
        if (name == u"template" && (!selfClosing || !foreign)) {
            if (!closing) templates.append(!hasAttribute(attributes(tag, k), u"shadowrootmode"));
            else if (!templates.isEmpty()) templates.removeLast();
        }
        if (!closing && !templates.contains(true) && name == u"img") {
            const QUrl url = chosenImage(attributes(tag, k), images.base);
            return !url.isEmpty() && !images.local(url).isEmpty();
        }
    }
    return false;
}

QString transformHtml(const QString& html, bool bionic, bool blockLinks, const ImageSources* images = nullptr) {
    if (images && !html.contains(u"<img"_s, Qt::CaseInsensitive)) images = nullptr;
    if (!bionic && !images && !(blockLinks && html.contains(u"<link"_s, Qt::CaseInsensitive))) return html;
    QString out;
    out.reserve(html.size() + html.size() / 4);
    QString skipping;                       // element whose content passes through untouched
    int depth = 0;                          // and how deeply it is nested in itself
    bool dropSources = false;               // inside a <picture> whose image shows a stored copy
    QList<bool> templates;                  // open <template>s: whether each is inert (no shadowrootmode)
    int foreignDepth = 0;                   // inside <svg> or <math>, wherever they are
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
            if (images && closing && name == u"picture") dropSources = false;
            // HTML ignores "/>" on these, so <template/> and <textarea/> open as usual. Inside SVG
            // and MathML, also within <pre> or <code>, a self-closing tag really closes.
            if ((name == u"svg" || name == u"math") && !selfClosing) foreignDepth = std::max(0, foreignDepth + (closing ? -1 : 1));
            const bool foreign = foreignDepth > 0;
            if (images && name == u"template" && (!selfClosing || !foreign)) {
                if (!closing) templates.append(!hasAttribute(attributes(tag, k), u"shadowrootmode"));
                else if (!templates.isEmpty()) templates.removeLast();
            }
            if (images && !closing && !templates.contains(true)) {
                if (name == u"img") {
                    const Attributes attrs = attributes(tag, k);
                    const QUrl url = chosenImage(attrs, images->base);
                    if (const QString local = url.isEmpty() ? QString() : images->local(url); !local.isEmpty()) {
                        if (images->shown && !images->shown->contains(local)) images->shown->append(local);
                        out += localImageTag(attrs, local);
                        continue;
                    }
                } else if (name == u"picture" && !selfClosing) {
                    dropSources = pictureShowsCopy(html, i, *images);
                } else if (name == u"source" && dropSources && hasAttribute(attributes(tag, k), u"srcset")) {
                    continue;
                }
            }
            // Preconnect hints may open a socket before the interceptor sees a request.
            // Skip actual link elements, preserving literal examples in alt text and raw text.
            if (blockLinks && !closing && name == u"link") continue;
            out += tag;
            if (!closing && (!selfClosing || !foreign) && isRawText(name)) {
                // Raw text can also occur inside a skipped block, e.g. a textarea in pre.
                const qsizetype to = rawTextEnd(html, name, i);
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

QUrl normalizedImageUrl(const QUrl& url) {
    const QString scheme = url.scheme();
    if (!url.isValid() || (scheme != u"http" && scheme != u"https") || url.host().isEmpty() || !url.userInfo().isEmpty()) return {};
    QUrl out = url.adjusted(QUrl::RemoveFragment | QUrl::NormalizePathSegments);
    if (out.port() == (scheme == u"http" ? 80 : 443)) out.setPort(-1);
    if (out.path().isEmpty()) out.setPath(u"/"_s);
    return out;
}

QList<QUrl> documentImages(const QString& bodyHtml, const QUrl& baseUrl) {
    QList<QUrl> out;
    QSet<QUrl> seen;
    const ImageSources collect{baseUrl, [&](const QUrl& url) {
        if (!seen.contains(url)) { seen.insert(url); out.append(url); }
        return QString();
    }, nullptr, true};
    transformHtml(bodyHtml, false, false, &collect);
    return out;
}

QString articleDocument(const QString& bodyHtml, const QUrl& baseUrl, const ThemeProvider& theme, const ArticleDocumentOptions& opt) {
    const ImageSources local{baseUrl, opt.localImage, opt.shownCopies};
    QString body = transformHtml(bodyHtml, opt.bionic, !opt.remoteImages, opt.remoteImages && opt.localImage ? &local : nullptr);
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
