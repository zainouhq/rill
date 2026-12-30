#include "ArticleDocument.h"
#include "Url.h"
#include "YouTube.h"
#include "parse/HtmlText.h"
#include <QCryptographicHash>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QVarLengthArray>
#include <algorithm>
#include <tuple>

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

// Quote a family as one CSS string, also inside an HTML style element.
QString cssFamily(QString family) {
    family.replace(u'\\', u"\\\\"_s).replace(u'"', u"\\\""_s).replace(u'<', u"\\3c "_s);
    family.replace(u'\n', u' ').replace(u'\r', u' ').replace(u'\f', u' ');
    return u'"' + family + u'"';
}

}

QString articleCss(const ThemeProvider& theme, const ArticleDocumentOptions& opt) {
    QString font = opt.editorial ? u"serif"_s : u"sans-serif"_s;
    if (!opt.readingFont.isEmpty()) font.prepend(cssFamily(opt.readingFont) + u", "_s);
    else if (!opt.editorial) font.prepend(cssFamily(theme.systemFontFamily()) + u", "_s);
    const QString bg = theme.background().name();
    const QString fg = theme.foreground().name();
    const QString bright = theme.brightForeground().name();
    const QString light = theme.lightForeground().name();
    const QString accent = theme.accent().name();
    const QString codeBg = theme.darkBackground().name();
    const QString muted = theme.muted().name();
    const QString mono = cssFamily(theme.fontFamily());
    return QStringLiteral(R"CSS(
:root { color-scheme: %12; }
html { background: %1; color: %2; }
body { margin: 0; padding: 32px 24px 64px; font-family: %3; font-size: %4px; line-height: %13; }
.rill-body { max-width: %7; margin: 0 auto; overflow-wrap: anywhere; }
/* The body supplies the top inset. Follow first children through Reader
   wrappers, leaving the spacing inside all subsequent sections alone. */
.rill-body :first-child:not(.rill-body :not(:first-child) *) { margin-block-start: 0; }
h1, h2, h3, h4, h5, h6 { color: %5; line-height: 1.25; font-weight: 700; }
h1 { font-size: 1.5em; }
h2 { font-size: 1.3em; }
a { color: %6; text-decoration: none; border-bottom: 1px solid %6; }
a:hover { border-bottom-width: 2px; }
p, li { color: %2; }
img, video { max-width: 100%; height: auto; }
figure { max-width: 100%; margin: 1.5em 0; }
iframe { max-width: 100%; border: 0; }
iframe:not([width]):not([height]) { width: 100%; height: auto; aspect-ratio: 16 / 9; }
iframe.rill-player { display: block; margin: 0 auto 1.5em; }
iframe.rill-player.rill-upright { width: clamp(200px, 45vh, 100%); aspect-ratio: 9 / 16; }
figcaption, .byline, small { color: %2; font-size: 0.9em; }
pre, code { font-family: %8, monospace; background: %9; font-size: 0.9em; }
pre { padding: 12px 14px; overflow-x: auto; }
code { padding: 1px 4px; }
blockquote { margin: 1.5em 0; padding: 0; padding-inline-start: 16px; border-inline-start: 2px solid %10; color: %11; }
hr { border: 0; border-top: 1px solid %10; }
table { border-collapse: collapse; width: 100%; }
td, th { border: 1px solid %10; padding: 6px 8px; text-align: start; }
b.rb { font-weight: 700; }
mark.rill-hl { background: color-mix(in srgb, %6 32%, transparent); color: inherit; }
mark.rill-hl.rill-note { border-bottom: 2px solid %6; }
mark.rill-hl.rill-hl-focus { background: color-mix(in srgb, %6 60%, transparent); }
* { border-radius: 0 !important; box-shadow: none !important; }
)CSS").arg(bg, fg, font, QString::number(opt.fontSize), bright, accent, measureCss(opt.measure), mono, codeBg, muted,
           light, theme.dark() ? QStringLiteral("dark") : QStringLiteral("light"), lineHeightCss(opt.lineHeight));
}

namespace {

// Text up to the element's end tag, as Chromium parses it with scripting on: noscript, xmp, iframe,
// noembed and noframes too, so an <img> written there is never collected or rewritten.
bool isRawText(const QString& name) {
    static const QStringList raw = {u"script"_s, u"style"_s, u"textarea"_s, u"title"_s, u"noscript"_s, u"xmp"_s,
                                    u"iframe"_s, u"noembed"_s, u"noframes"_s};
    return raw.contains(name);
}

// The whitespace of HTML markup. QChar::isSpace() also accepts others, such as a no-break space, which can be
// part of an attribute's name or value.
bool isHtmlSpace(QChar c) { return c == u' ' || c == u'\t' || c == u'\n' || c == u'\f' || c == u'\r'; }

// Only an ASCII letter starts a tag name.
bool startsTagName(QChar c) { return c.unicode() < 128 && c.isLetter(); }

struct TagEnd {
    qsizetype end;              // just past the comment or tag
    bool selfClosing = false;   // it ends in "/>", whose slash is not part of a value
};

// Where the comment or tag opening at `from` ends, by the states of the HTML tokenizer: only an attribute
// value can hold a '>', and only between the quotes it starts with.
TagEnd tagEnd(const QString& s, qsizetype from) {
    if (QStringView(s).sliced(from).startsWith(u"<!--")) {
        // HTML also ends comments abruptly at <!--> or <!--->, and accepts --!> in place of -->.
        const QStringView body = QStringView(s).sliced(from + 4);
        for (qsizetype i = body.indexOf(u'>'); i >= 0; i = body.indexOf(u'>', i + 1)) {
            const QStringView before = body.first(i);
            if (before.isEmpty() || before == u"-" || before.endsWith(u"--") || before.endsWith(u"--!"))
                return {from + 4 + i + 1};
        }
        return {s.size()};
    }
    // A declaration, <?...> or </ without a name is a comment too, up to the first '>' even in quotes.
    const qsizetype name = from + (from + 1 < s.size() && s[from + 1] == u'/' ? 2 : 1);
    if (name < s.size() && !startsTagName(s[name])) {
        const qsizetype close = s.indexOf(u'>', name);
        return {close < 0 ? s.size() : close + 1};
    }
    enum { Name, Between, Attribute, AfterAttribute, BeforeValue, Value } state = Name;
    QChar quote;
    for (qsizetype i = name; i < s.size(); ++i) {
        const QChar c = s[i];
        if (!quote.isNull()) {
            if (c == quote) { quote = QChar(); state = Between; }
        } else if (c == u'>') {
            return {i + 1, state != Value && s[i - 1] == u'/'};
        } else if (state == BeforeValue && (c == u'"' || c == u'\'')) {
            quote = c;
        } else if (isHtmlSpace(c)) {
            if (state == Attribute) state = AfterAttribute;
            else if (state == Name || state == Value) state = Between;
        } else if (state == BeforeValue || state == Value) {
            state = Value;
        } else if (c == u'/') {
            state = Between;
        } else if (c == u'=' && (state == Attribute || state == AfterAttribute)) {
            state = BeforeValue;
        } else if (state != Name) {
            state = Attribute;
        }
    }
    return {s.size()};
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
    QSet<QString> seen;
    const qsizetype n = tag.endsWith(u'>') ? tag.size() - 1 : tag.size();
    for (qsizetype i = from; i < n;) {
        while (i < n && (isHtmlSpace(tag[i]) || tag[i] == u'/')) ++i;
        qsizetype s = i;
        while (i < n && !isHtmlSpace(tag[i]) && tag[i] != u'/' && tag[i] != u'=') ++i;
        if (i == s) { if (i < n) ++i; continue; }
        const QString name = tag.sliced(s, i - s).toString().toLower();
        while (i < n && isHtmlSpace(tag[i])) ++i;
        QStringView value;
        if (i < n && tag[i] == u'=') {
            ++i;
            while (i < n && isHtmlSpace(tag[i])) ++i;
            if (i < n && (tag[i] == u'"' || tag[i] == u'\'')) {
                const QChar quote = tag[i++];
                s = i;
                while (i < n && tag[i] != quote) ++i;
                value = tag.sliced(s, i - s);
                if (i < n) ++i;
            } else {
                s = i;
                while (i < n && !isHtmlSpace(tag[i])) ++i;
                value = tag.sliced(s, i - s);
            }
        }
        const qsizetype known = seen.size();
        seen.insert(name);
        if (seen.size() > known) out.append({name, decodeReferences(value)});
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
};

bool endsTagName(QChar c) { return isHtmlSpace(c) || c == u'/' || c == u'>'; }

// Where raw text of `name` that started at `from` ends: at its end tag, "</name" followed by
// whitespace, '/' or '>' as Chromium ends it, not at "</namex". The end of `html` without one.
qsizetype rawTextEnd(const QString& html, const QString& name, qsizetype from) {
    const QString close = u"</"_s + name;
    for (qsizetype at = html.indexOf(close, from, Qt::CaseInsensitive); at >= 0; at = html.indexOf(close, at + 2, Qt::CaseInsensitive)) {
        const qsizetype after = at + close.size();
        if (after >= html.size()) return at;
        if (endsTagName(html[after])) return at;
    }
    return html.size();
}

using Names = QSet<QString>;

// Which elements are open where a scan is in the markup, as far as it takes to tell HTML from SVG and
// MathML like Chromium's tree builder: there "/>" closes an element, nothing is raw text, and CDATA exists.
// It leaves out some repairs of misnested HTML, such as reopening <b> after </p>, so after those the two can
// still differ.
class MarkupContext {
public:
    struct Tag {
        QString name;
        qsizetype attributesStart;
        bool closing;
        bool opens;          // a start tag whose "/>", if any, does not close it
        bool opensText;      // raw text or plaintext follows, possibly empty
        qsizetype textEnd;   // where it ends, or the end of the tag without any
    };

    // articleDocument()'s <body>, which nothing closes, and its .rill-body, which a stray </div> does.
    MarkupContext() { push(u"body"_s, Html); push(u"div"_s, Html); }

    bool inForeignSubtree() const { return open.last().foreign; }
    bool inInertTemplate() const { return open.last().inert; }
    // Whether <![CDATA[ opens text rather than a comment.
    bool allowsCdata() const { return open.last().space != Html; }

    Tag read(const QString& html, qsizetype from, const TagEnd& ends) {
        const QStringView tag = QStringView(html).sliced(from, ends.end - from);
        const bool closing = tag[1] == u'/';
        const qsizetype start = closing ? 2 : 1;
        qsizetype k = start;
        while (k < tag.size() && !endsTagName(tag[k])) ++k;
        const QString name = tag.sliced(start, k - start).toString().toLower();
        if (closing) {
            close(name);
            return {name, k, true, false, false, ends.end};
        }
        if (!followsHtmlRules(name)) {
            if (!endsForeign(name, tag, k)) {
                if (!ends.selfClosing) pushForeign(name, open.last().space, tag, k);
                return {name, k, false, !ends.selfClosing, false, ends.end};
            }
            leaveForeign();
        }
        if (name == u"svg" || name == u"math") {
            if (!ends.selfClosing) push(name, name == u"svg" ? Svg : Math);
            return {name, k, false, !ends.selfClosing, false, ends.end};
        }
        // Plaintext has no end tag. Even a literal </plaintext> is part of the text.
        const bool plaintext = name == u"plaintext", text = plaintext || isRawText(name);
        openHtml(name, name == u"template" && !hasAttribute(attributes(tag, k), u"shadowrootmode"));
        return {name, k, false, true, text, plaintext ? html.size() : text ? rawTextEnd(html, name, ends.end) : ends.end};
    }

private:
    enum Space { Html, Svg, Math };

    // Every field that would take a walk through the open elements is kept with the element instead, so
    // reading a tag takes the same time at any depth. Each index is of the innermost such element, counting
    // this one, or -1.
    struct Element {
        QString name;
        Space space;
        bool htmlChildren;       // an integration point: start tags inside it follow HTML rules
        bool foreign, inert;     // inside SVG or MathML, or an inert template
        bool ended;              // by its end tag, while a block inside it stays open
        qsizetype outer;         // the next element out with the same name, among HTML or among other ones
        qsizetype html;          // an HTML element
        qsizetype scope;         // one that hides those around it from end tags such as </p> and </div>
        qsizetype special;       // one that hides them from the other end tags
        qsizetype item;          // one that hides them from a new list item
        qsizetype table;         // a table or template, which table parts belong to
    };
    QList<Element> open;
    QHash<QString, qsizetype> innermost[2];   // by name, among HTML elements and among the others

    qsizetype find(const QString& name, bool foreign = false) const { return innermost[foreign].value(name, -1); }

    void push(const QString& name, Space space, bool htmlChildren = false, bool inert = false) {
        static const Names scope = {u"applet"_s, u"caption"_s, u"marquee"_s, u"object"_s, u"table"_s, u"td"_s, u"template"_s, u"th"_s};
        static const Names special = {u"address"_s, u"article"_s, u"aside"_s, u"blockquote"_s, u"button"_s, u"center"_s, u"colgroup"_s,
            u"dd"_s, u"details"_s, u"dir"_s, u"div"_s, u"dl"_s, u"dt"_s, u"fieldset"_s, u"figcaption"_s, u"figure"_s, u"footer"_s,
            u"form"_s, u"h1"_s, u"h2"_s, u"h3"_s, u"h4"_s, u"h5"_s, u"h6"_s, u"header"_s, u"hgroup"_s, u"li"_s, u"listing"_s,
            u"main"_s, u"menu"_s, u"nav"_s, u"ol"_s, u"p"_s, u"pre"_s, u"search"_s, u"section"_s, u"select"_s, u"summary"_s,
            u"tbody"_s, u"tfoot"_s, u"thead"_s, u"tr"_s, u"ul"_s};
        const qsizetype at = open.size();
        const Element* parent = at ? &open.last() : nullptr;
        const auto nearest = [&](qsizetype Element::*field, bool here) { return here ? at : parent ? parent->*field : -1; };
        const bool foreign = space != Html;
        const bool hides = foreign ? htmlChildren || (space == Math && name == u"annotation-xml") : scope.contains(name);
        const bool isSpecial = hides || (!foreign && special.contains(name));
        qsizetype& last = innermost[foreign].tryEmplace(name, -1).iterator.value();
        open.append({name, space, htmlChildren, foreign || (parent && parent->foreign), inert || (parent && parent->inert), false, last,
                     nearest(&Element::html, !foreign), nearest(&Element::scope, hides), nearest(&Element::special, isSpecial),
                     nearest(&Element::item, isSpecial && name != u"address" && name != u"div" && name != u"p"),
                     nearest(&Element::table, !foreign && (name == u"table" || name == u"template"))});
        last = at;
    }
    // Ends the element at `at`, if any, and all inside it.
    void closeFrom(qsizetype at) {
        if (at < 0) return;
        while (open.size() > at || open.last().ended) {
            const Element& in = open.last();
            if (!in.ended) innermost[in.space != Html][in.name] = in.outer;
            open.removeLast();
        }
    }
    void closeInScope(const QString& name) {
        if (const qsizetype at = find(name); at >= 0 && at >= open.last().scope) closeFrom(at);
    }

    // Chromium gives foreignObject its capital only where the innermost element is SVG, and compares that way:
    // an end tag inside MathML does not end the SVG one around it.
    static QString foreignName(const QString& name, Space space) {
        return space == Svg && name == u"foreignobject" ? u"foreignObject"_s : name;
    }
    void pushForeign(const QString& name, Space space, QStringView tag, qsizetype k) {
        static const Names svg = {u"foreignobject"_s, u"desc"_s, u"title"_s}, math = {u"mi"_s, u"mo"_s, u"mn"_s, u"ms"_s, u"mtext"_s};
        bool htmlChildren = (space == Svg ? svg : math).contains(name);
        if (space == Math && name == u"annotation-xml") {
            const QString encoding = attribute(attributes(tag, k), u"encoding").toLower();
            htmlChildren = encoding == u"text/html" || encoding == u"application/xhtml+xml";
        }
        push(foreignName(name, space), space, htmlChildren);
    }
    // Whether the start tag `name` is read as HTML here, where it can also start an <svg> or <math>.
    bool followsHtmlRules(const QString& name) const {
        if (!allowsCdata()) return true;
        const Element& in = open.last();
        if (in.name == u"annotation-xml" && in.space == Math && name == u"svg") return true;
        if (!in.htmlChildren) return false;
        return in.space == Svg || in.name == u"annotation-xml" || (name != u"mglyph" && name != u"malignmark");
    }
    // The start tags that end SVG and MathML instead of adding an element to them.
    static bool endsForeign(const QString& name, QStringView tag, qsizetype k) {
        static const Names names = {u"b"_s, u"big"_s, u"blockquote"_s, u"body"_s, u"br"_s, u"center"_s, u"code"_s, u"dd"_s, u"div"_s,
            u"dl"_s, u"dt"_s, u"em"_s, u"embed"_s, u"h1"_s, u"h2"_s, u"h3"_s, u"h4"_s, u"h5"_s, u"h6"_s, u"head"_s, u"hr"_s,
            u"i"_s, u"img"_s, u"li"_s, u"listing"_s, u"menu"_s, u"meta"_s, u"nobr"_s, u"ol"_s, u"p"_s, u"pre"_s, u"ruby"_s,
            u"s"_s, u"small"_s, u"span"_s, u"strong"_s, u"strike"_s, u"sub"_s, u"sup"_s, u"table"_s, u"tt"_s, u"u"_s,
            u"ul"_s, u"var"_s};
        if (name != u"font") return names.contains(name);
        const Attributes attrs = attributes(tag, k);
        return hasAttribute(attrs, u"color") || hasAttribute(attrs, u"face") || hasAttribute(attrs, u"size");
    }
    void leaveForeign() {
        while (open.last().space != Html && !open.last().htmlChildren) closeFrom(open.size() - 1);
    }

    static bool isTablePart(const QString& name) {
        static const Names names = {u"caption"_s, u"colgroup"_s, u"tbody"_s, u"td"_s, u"tfoot"_s, u"th"_s, u"thead"_s, u"tr"_s};
        return names.contains(name);
    }
    static bool isHeading(const QString& name) { return name.size() == 2 && name[0] == u'h' && name[1] >= u'1' && name[1] <= u'6'; }
    // The innermost of `names`, or `from` when that is further in.
    qsizetype innermostOf(std::initializer_list<QStringView> names, qsizetype from = -1) const {
        for (const QStringView name : names) from = std::max(from, find(name.toString()));
        return from;
    }

    void openHtml(const QString& name, bool inert) {
        static const Names empty = {u"area"_s, u"base"_s, u"basefont"_s, u"bgsound"_s, u"br"_s, u"col"_s, u"embed"_s, u"frame"_s,
            u"hr"_s, u"image"_s, u"img"_s, u"input"_s, u"keygen"_s, u"link"_s, u"meta"_s, u"param"_s, u"source"_s, u"track"_s,
            u"wbr"_s, u"html"_s, u"head"_s, u"body"_s, u"frameset"_s};   // the last four are ignored in a body
        static const Names endParagraph = {u"address"_s, u"article"_s, u"aside"_s, u"blockquote"_s, u"center"_s, u"dd"_s, u"details"_s,
            u"dialog"_s, u"dir"_s, u"div"_s, u"dl"_s, u"dt"_s, u"fieldset"_s, u"figcaption"_s, u"figure"_s, u"footer"_s, u"form"_s,
            u"h1"_s, u"h2"_s, u"h3"_s, u"h4"_s, u"h5"_s, u"h6"_s, u"header"_s, u"hgroup"_s, u"hr"_s, u"li"_s, u"listing"_s,
            u"main"_s, u"menu"_s, u"nav"_s, u"ol"_s, u"p"_s, u"plaintext"_s, u"pre"_s, u"search"_s, u"section"_s, u"summary"_s,
            u"table"_s, u"ul"_s, u"xmp"_s};
        const auto endItem = [this](const QString& item) {
            if (const qsizetype at = find(item); at >= 0 && at >= open.last().item) closeFrom(at);
        };
        if (name == u"li") endItem(name);
        if (name == u"dd" || name == u"dt") { endItem(u"dd"_s); endItem(u"dt"_s); }
        if (endParagraph.contains(name) && find(u"p"_s) > find(u"button"_s)) closeInScope(u"p"_s);
        // These do not nest in themselves.
        if (isHeading(name) && isHeading(open.last().name)) closeFrom(open.size() - 1);
        if (name == u"option" && open.last().name == name) closeFrom(open.size() - 1);
        if (name == u"a" || name == u"nobr" || name == u"button") closeHtml(name);
        if (name == u"select" && find(name) > open.last().scope) return closeHtml(name);
        if (name == u"form" && find(name) > find(u"template"_s)) return;
        if (name == u"table" && open.last().table > innermostOf({u"td", u"th", u"caption", u"template"})) closeFrom(open.last().table);
        if (isTablePart(name)) {
            // Ignored outside a table. In one it ends all but the row and row group it belongs in.
            qsizetype around = open.last().table;
            if (around < 0) return;
            const bool cell = name == u"td" || name == u"th";
            if (cell || name == u"tr") around = innermostOf({u"tbody", u"thead", u"tfoot"}, around);
            if (cell) around = innermostOf({u"tr"}, around);
            closeFrom(around + 1);
        }
        if (!empty.contains(name)) push(name, Html, false, inert);
    }

    void close(const QString& name) {
        if (name == u"body") return;
        if (allowsCdata()) {
            if (name == u"p" || name == u"br") leaveForeign();
            else if (const qsizetype at = find(foreignName(name, open.last().space), true); at > open.last().html) return closeFrom(at);
        }
        closeHtml(name);
    }
    void closeHtml(const QString& name) {
        static const Names formatting = {u"a"_s, u"b"_s, u"big"_s, u"code"_s, u"em"_s, u"font"_s, u"i"_s, u"nobr"_s, u"s"_s, u"small"_s,
            u"strike"_s, u"strong"_s, u"tt"_s, u"u"_s};
        const qsizetype at = isHeading(name) ? innermostOf({u"h1", u"h2", u"h3", u"h4", u"h5", u"h6"}) : find(name);
        if (at < 0) return;
        const Element& in = open.last();
        const qsizetype limit = name == u"template" ? 0 : name == u"table" || isTablePart(name) ? in.table
                              : open[at].special == at ? in.scope : in.special;
        if (at >= limit) return closeFrom(at);
        if (at < in.scope || !formatting.contains(name)) return;
        open[at].ended = true;
        innermost[false][name] = open[at].outer;
    }
};

struct Embeds {
    bool drop = false;       // leave out every frame, and text that is never shown: for browsers without frames or
                             // scripts, or in a template
    QSet<QString> rules;     // the proportions of those kept, in CSS
};

// Qt 6.9 WebEngine cannot use typed CSS attr() values in aspect-ratio. Keep
// author styles and percentage heights intact. Only digits can enter the CSS.
void addEmbedRatio(const Attributes& attrs, QSet<QString>& rules) {
    const auto pixels = [](const QString& value) {
        return value.size() <= 9 && std::all_of(value.cbegin(), value.cend(), [](QChar c) {
            return c >= u'0' && c <= u'9';
        }) && value.toUInt() > 0;
    };
    const auto width = attribute(attrs, u"width"), height = attribute(attrs, u"height");
    if (pixels(width) && pixels(height))
        rules.insert(u"iframe[width=\"%1\"][height=\"%2\"] { height: auto; aspect-ratio: %1 / %2; }\n"_s.arg(width, height));
}

// Takes the ranges, in order, out of `text` in one move of what follows the first.
void removeRanges(QString& text, const QList<std::pair<qsizetype, qsizetype>>& ranges) {
    if (ranges.isEmpty()) return;
    QChar* const data = text.data();
    qsizetype to = ranges.first().first;
    for (qsizetype i = 0; i < ranges.size(); ++i) {
        const qsizetype from = ranges[i].first + ranges[i].second;
        const qsizetype end = i + 1 < ranges.size() ? ranges[i + 1].first : text.size();
        std::copy(data + from, data + end, data + to);
        to += end - from;
    }
    text.truncate(to);
}

QString transformHtml(const QString& html, bool bionic, bool blockLinks, const ImageSources* images = nullptr,
                      Embeds* embeds = nullptr) {
    if (images && !html.contains(u"<img"_s, Qt::CaseInsensitive)) images = nullptr;
    if (embeds && !embeds->drop && !html.contains(u"<iframe", Qt::CaseInsensitive)) embeds = nullptr;
    if (!bionic && !images && !embeds && !(blockLinks && html.contains(u"<link"_s, Qt::CaseInsensitive))) return html;
    QString out;
    out.reserve(html.size() + html.size() / 4);
    // Bionic leaves alone text that is not prose, or whose element would break with markup inside: SVG
    // <text> and MathML tokens do not render a <b>, and raw text would show it literally.
    QString skipping;                       // the <code> or <pre> it is in
    int depth = 0;                          // and how deeply that is nested in itself
    // A <picture> whose own <img> shows a stored copy loses its <source> elements, so the copy is what it
    // shows. Those before the <img> are already written then, and are taken out again.
    enum { NoPicture, BeforeImage, ShowsCopy } picture = NoPicture;
    QList<std::pair<qsizetype, qsizetype>> sources;   // where in `out` each of those is, and its length
    QSet<QString> shown;
    if (images && images->shown) shown = QSet<QString>(images->shown->cbegin(), images->shown->cend());
    MarkupContext markup;
    const qsizetype n = html.size();
    qsizetype i = 0;
    while (i < n) {
        const QChar c = html[i];
        if (c == u'<' && i + 1 < n && (startsTagName(html[i + 1]) || html[i + 1] == u'/' || html[i + 1] == u'!' || html[i + 1] == u'?')) {
            const qsizetype from = i;
            if (markup.allowsCdata() && QStringView(html).sliced(i).startsWith(u"<![CDATA[")) {
                const qsizetype close = html.indexOf(u"]]>"_s, i + 9);
                i = close < 0 ? n : close + 3;
                out += QStringView(html).sliced(from, i - from);
                continue;
            }
            const TagEnd ends = tagEnd(html, i);
            const QStringView tag = QStringView(html).sliced(i, ends.end - i);
            i = ends.end;
            if (tag[1] == u'!' || tag[1] == u'?') { out += tag; continue; }
            const auto [name, k, closing, opens, opensText, textEnd] = markup.read(html, from, ends);
            if (closing && name == u"picture") picture = NoPicture;
            if (embeds && embeds->drop && (name == u"iframe" || name == u"html" || name == u"body" || (opensText && (name.startsWith(u"no") || markup.inInertTemplate())))) {
                if (opensText) i = textEnd;
                continue;
            }
            if (embeds && !closing && name == u"iframe") addEmbedRatio(attributes(tag, k), embeds->rules);
            if (images && !closing && !markup.inInertTemplate()) {
                if (name == u"img") {
                    const Attributes attrs = attributes(tag, k);
                    const QUrl url = chosenImage(attrs, images->base);
                    const QString local = url.isEmpty() ? QString() : images->local(url);
                    if (picture == BeforeImage) {
                        picture = local.isEmpty() ? NoPicture : ShowsCopy;
                        if (!local.isEmpty()) removeRanges(out, sources);
                    }
                    if (!local.isEmpty()) {
                        if (images->shown && !shown.contains(local)) { shown.insert(local); images->shown->append(local); }
                        out += localImageTag(attrs, local);
                        continue;
                    }
                } else if (name == u"picture" && opens) {
                    picture = BeforeImage;
                    sources.clear();
                } else if (name == u"source" && picture != NoPicture && hasAttribute(attributes(tag, k), u"srcset")) {
                    if (picture == ShowsCopy) continue;
                    sources.append({out.size(), tag.size()});
                }
            }
            // Preconnect hints may open a socket before the interceptor sees a request.
            // Skip actual link elements, preserving literal examples in alt text and raw text.
            if (blockLinks && !closing && name == u"link") continue;
            out += tag;
            if (opensText) {
                // Raw text can also occur inside a skipped block, e.g. a textarea in pre.
                out += QStringView(html).sliced(i, textEnd - i);
                i = textEnd;
            } else if (skipping.isEmpty()) {
                if (closing || ends.selfClosing || (name != u"code" && name != u"pre")) continue;
                skipping = name;
                depth = 1;
            } else if (name == skipping && !ends.selfClosing && (depth += closing ? -1 : 1) == 0) {
                skipping.clear();
            }
            continue;
        }
        if (embeds && embeds->drop && markup.inInertTemplate()) { ++i; continue; }
        if (!bionic || !skipping.isEmpty() || markup.inForeignSubtree()) { out += c; ++i; continue; }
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

// Fails closed where the tokenizer above and Chromium's may disagree, e.g. on raw text or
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
    }};
    transformHtml(bodyHtml, false, false, &collect);
    return out;
}

bool showsText(const QString& html) {
    Embeds text{true, {}};
    return !HtmlText::toPlainText(transformHtml(html, false, false, nullptr, &text)).isEmpty();
}

QUrl documentUrl(const QUrl& baseUrl) {
    // The bundle identifier in lower case, the form YouTube asks applications to name themselves in.
    return youtubeVideo(baseUrl) ? QUrl(u"https://org.rill.rill/"_s) : baseUrl;
}

namespace {

QString playerHtml(const YouTubeVideo& video) {
    return u"<iframe class=\"rill-player%1\" title=\"YouTube\" src=\"https://www.youtube-nocookie.com/embed/%2\" allow=\"fullscreen\"></iframe>"_s
        .arg(video.upright ? u" rill-upright"_s : QString(), video.id);
}

// The picture FeedParser put before a video's description. The player shows it itself.
QString withoutPicture(const QString& html, const YouTubeVideo& video) {
    static const QRegularExpression picture(u"^<p><img src=\"https?://[a-z0-9]+\\.ytimg\\.com/vi/([^/\"]+)/[^\"]*\"></p>"_s);
    const auto match = picture.match(html);
    return match.hasMatch() && match.capturedView(1) == video.id ? html.sliced(match.capturedLength()) : html;
}

}

QString articleDocument(const QString& bodyHtml, const QUrl& baseUrl, const ThemeProvider& theme, const ArticleDocumentOptions& opt) {
    const ImageSources local{baseUrl, opt.localImage, opt.shownCopies};
    const YouTubeVideo video = opt.remoteImages || opt.loadImagesOnce ? youtubeVideo(baseUrl) : YouTubeVideo();
    Embeds embeds{bool(video), {}};
    QString body = transformHtml(bodyHtml, opt.bionic, !opt.remoteImages, opt.remoteImages && opt.localImage ? &local : nullptr, &embeds);
    if (!opt.remoteImages) body = neutralizeConnectionHints(body);
    if (video) {
        // A frame that the scan took for text, or that came together where it removed something, must not load either.
        // The feed's html and body tags would only give their attributes to the elements that hold the player.
        static const QRegularExpression dropped(u"<(?=(?:iframe|html|body)[\\s/>])"_s, QRegularExpression::CaseInsensitiveOption);
        body = withoutPicture(body, video).replace(dropped, u"&lt;"_s);
        // Nor may the feed put the player in a shadow tree, whose styles could hide it in full screen. In a text the
        // entity still reads as the letter, in the name of an attribute it does not.
        static const QRegularExpression shadow(u"(shadowrootmod)e"_s, QRegularExpression::CaseInsensitiveOption);
        body.replace(shadow, u"\\1&#101;"_s);
        body.prepend(playerHtml(video));
    }
    QString base;
    if (rill::isWebUrl(baseUrl)) base = "<base href=\"" + baseUrl.toString(QUrl::FullyEncoded).toHtmlEscaped() + "\">";
    // Page scripts are blocked by CSP; the reader's own script runs from the ApplicationWorld via
    // WebEngineScript, which page-level CSP does not govern.
    QString css = articleCss(theme, opt);
    for (const auto& rule : std::as_const(embeds.rules)) css += rule;
    QString policy = u"script-src 'none'"_s;
    // Nothing but the player, not even through a redirect or the older ways to put one in a page.
    if (video) policy += u"; object-src 'none'; frame-src https://www.youtube-nocookie.com/embed/"_s + video.id;
    // Styles from elsewhere could arrive while the player fills the screen, after the feed's were switched off.
    if (video && opt.remoteImages) policy += u"; style-src 'unsafe-inline'"_s;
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

// ---- highlights ------------------------------------------------------------------------------

QString highlightTextHash(const QString& text) {
    return QString::fromLatin1(QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha1).toHex());
}

QString highlightPrefix(const QString& text, qsizetype start, qsizetype reach) {
    start = std::clamp<qsizetype>(start, 0, text.size());
    qsizetype from = std::max<qsizetype>(0, start - reach);
    if (from > 0 && from < start && text[from].isLowSurrogate()) ++from;
    return text.mid(from, start - from);
}

QString highlightSuffix(const QString& text, qsizetype end, qsizetype reach) {
    end = std::clamp<qsizetype>(end, 0, text.size());
    qsizetype to = std::min<qsizetype>(text.size(), end + reach);
    if (to < text.size() && to > end && text[to - 1].isHighSurrogate()) --to;
    return text.mid(end, to - end);
}

HighlightRecord highlightAnchor(const QString& text, qsizetype start, qsizetype end, const QString& textHash) {
    HighlightRecord h;
    h.start = start;
    h.end = end;
    h.quote = text.mid(start, end - start);
    for (qsizetype reach = kHighlightContext;; reach *= 2) {
        h.prefix = highlightPrefix(text, start, reach);
        h.suffix = highlightSuffix(text, end, reach);
        const bool whole = h.prefix.size() >= start && h.suffix.size() >= text.size() - end;
        if (whole || reach >= kHighlightMaxContext || text.count(h.prefix + h.quote + h.suffix) <= 1) break;
    }
    h.textHash = textHash.isEmpty() ? highlightTextHash(text) : textHash;
    return h;
}

namespace {
qsizetype commonSuffix(QStringView a, QStringView b) {
    qsizetype n = 0;
    while (n < a.size() && n < b.size() && a[a.size() - 1 - n] == b[b.size() - 1 - n]) ++n;
    return n;
}
qsizetype commonPrefix(QStringView a, QStringView b) {
    qsizetype n = 0;
    while (n < a.size() && n < b.size() && a[n] == b[n]) ++n;
    return n;
}
}

HighlightPlacement placeHighlight(const QString& text, const QString& textHash, const HighlightRecord& h) {
    HighlightPlacement out;
    const qsizetype length = h.quote.size();
    if (length == 0) return out;
    const QStringView view(text);
    if (h.textHash == textHash && h.start >= 0 && h.end == h.start + length && h.end <= text.size()
        && view.sliced(h.start, length) == h.quote) {
        out.placed = true;
        out.start = h.start;
        out.end = h.end;
        return out;
    }
    // The text changed: score each occurrence of the quote by how much of its context survives.
    // Every occurrence that keeps half of it is a candidate; the highlight goes to the only one, and
    // only if that one also keeps enough on each side. Two candidates mean it cannot tell which.
    const qsizetype context = h.prefix.size() + h.suffix.size();
    // Context longer than usual means the passage was repeated word for word: only all of it tells
    // its own copy from the other.
    const bool repeated = h.prefix.size() > kHighlightContext || h.suffix.size() > kHighlightContext;
    const qsizetype needed = repeated ? context
                                      : std::min<qsizetype>(context, std::max<qsizetype>(kHighlightMinContext, (context + 1) / 2));
    // At the start or end of the text one side has little or no context: the other must keep most
    // of its own.
    const qsizetype most = kHighlightContext * 3 / 4;
    qsizetype neededBefore = std::min<qsizetype>(h.prefix.size(), kHighlightMinContext);
    qsizetype neededAfter = std::min<qsizetype>(h.suffix.size(), kHighlightMinContext);
    if (h.prefix.size() < kHighlightMinContext) neededAfter = std::min<qsizetype>(h.suffix.size(), most);
    if (h.suffix.size() < kHighlightMinContext) neededBefore = std::min<qsizetype>(h.prefix.size(), most);
    qsizetype bestAt = -1, best = 0, wholeAt = -1;
    bool bothSides = false;
    int candidates = 0, whole = 0;
    for (qsizetype at = text.indexOf(h.quote); at >= 0; at = text.indexOf(h.quote, at + 1)) {
        const qsizetype before = commonSuffix(h.prefix, view.first(at));
        const qsizetype after = commonPrefix(h.suffix, view.sliced(at + length));
        if (before + after < needed) continue;
        if (before + after == context) { ++whole; wholeAt = at; }   // all of its context, untouched
        ++candidates;
        bestAt = at;
        best = before + after;
        bothSides = before >= neededBefore && after >= neededAfter;
    }
    // The one place that kept every character of its context is its own, whatever else came close.
    if (whole == 1) { bestAt = wholeAt; best = context; bothSides = true; candidates = 1; }
    if (candidates != 1 || bestAt < 0 || !bothSides) return out;
    out.placed = true;
    out.moved = true;
    out.start = bestAt;
    out.end = bestAt + length;
    out.score = best;
    return out;
}

QList<HighlightPlacement> placeHighlights(const QString& text, const QString& textHash, const QList<HighlightRecord>& highlights) {
    QList<HighlightPlacement> out;
    out.reserve(highlights.size());
    for (const auto& h : highlights) out.append(placeHighlight(text, textHash, h));
    // Exact placements always stand. A moved one stays only if it overlaps none of them and kept
    // more of its context than every other moved one it overlaps: the same answer in any order.
    const auto overlap = [](const HighlightPlacement& a, const HighlightPlacement& b) { return a.start < b.end && b.start < a.end; };
    QList<bool> keep(out.size(), false);
    for (qsizetype i = 0; i < out.size(); ++i) {
        const auto& p = out[i];
        if (!p.placed) continue;
        keep[i] = true;
        if (!p.moved) continue;
        for (qsizetype j = 0; j < out.size() && keep[i]; ++j) {
            const auto& q = out[j];
            if (j == i || !q.placed || !overlap(p, q)) continue;
            if (!q.moved || q.score >= p.score) keep[i] = false;
        }
    }
    for (qsizetype i = 0; i < out.size(); ++i) if (!keep[i]) out[i] = HighlightPlacement();
    return out;
}

QString highlightScript() {
    // Runs in the ApplicationWorld: it shares the DOM but not the page's globals, and the
    // document's script-src 'none' does not govern it. rill-document names the render. An element
    // with id="rillHighlights" in the article (or a frame by that name, whose properties throw when
    // read) also shows up as window.rillHighlights: only the script's own object counts. The body is the article's: a stray closing tag in it can end
    // .rill-body early, and the text after it is still the article's.
    return QStringLiteral(R"JS((function() { try { return typeof window.rillHighlights.apply === 'function'; } catch (e) { return false; } })() ? window.rillHighlights : (window.rillHighlights = (function() {
  const skip = new Set(['script','style','noscript','template','textarea','select','svg','math','iframe','object','embed','video','audio','canvas','title']);
  const block = new Set(['address','article','aside','blockquote','br','caption','dd','details','dialog','div','dl','dt','fieldset',
    'figcaption','figure','footer','form','h1','h2','h3','h4','h5','h6','header','hgroup','hr','img','li','main','nav','ol','p',
    'pre','section','summary','table','tbody','td','tfoot','th','thead','tr','ul']);
  const structural = new Set(['table','tbody','thead','tfoot','tr','colgroup','ul','ol','dl']);
  const space = c => c === 32 || (c >= 9 && c <= 13) || c === 160 || c === 0x1680 || (c >= 0x2000 && c <= 0x200a)
    || c === 0x2028 || c === 0x2029 || c === 0x202f || c === 0x205f || c === 0x3000 || c === 0xfeff;
  const documentId = () => { const m = document.querySelector('head meta[name="rill-document"]'); return m ? m.content : ''; };
  // The normalized text, and for each text node the text offset of each of its characters.
  function read() {
    const root = document.body;
    const nodes = [], parts = [];
    let length = 0, pending = false;
    const boundary = () => { if (length > 0) pending = true; };
    (function walk(parent) {
      for (let n = parent.firstChild; n; n = n.nextSibling) {
        if (n.nodeType === Node.TEXT_NODE) {
          const d = n.data, map = new Int32Array(d.length + 1);
          let run = '';
          for (let i = 0; i < d.length; ++i) {
            const c = d.charCodeAt(i);
            if (space(c)) { if (length > 0) pending = true; map[i] = length; continue; }
            if (pending) { run += ' '; ++length; pending = false; }
            map[i] = length; run += d[i]; ++length;
          }
          map[d.length] = length;
          if (run) parts.push(run);
          nodes.push({node: n, map: map});
        } else if (n.nodeType === Node.ELEMENT_NODE) {
          const name = n.localName;
          if (skip.has(name)) { boundary(); continue; }
          const isBlock = block.has(name);
          if (isBlock) boundary();
          walk(n);
          if (isBlock) boundary();
        }
      }
    })(root || document.createElement('div'));
    return {root: root, nodes: nodes, text: parts.join('')};
  }
  // The text offset of a DOM boundary point: the first indexed character at or after it.
  function offset(state, container, at) {
    for (let i = 0; i < state.nodes.length; ++i) if (state.nodes[i].node === container) return state.nodes[i].map[at];
    const point = document.createRange();
    point.setStart(container, at);
    let lo = 0, hi = state.nodes.length;
    while (lo < hi) {
      const mid = (lo + hi) >> 1;
      if (point.comparePoint(state.nodes[mid].node, 0) >= 0) hi = mid; else lo = mid + 1;
    }
    return lo < state.nodes.length ? state.nodes[lo].map[0] : state.text.length;
  }
  function marks() { return Array.from(document.querySelectorAll('mark[data-rill-hl]')); }
  // Only marks created here belong to Rill. Feed HTML can contain the same attributes.
  const placed = new WeakMap();
  // The first index whose offset is at least `target`.
  function local(map, target) {
    let lo = 0, hi = map.length - 1;
    while (lo < hi) { const mid = (lo + hi) >> 1; if (map[mid] >= target) hi = mid; else lo = mid + 1; }
    return lo;
  }
  return {
    // Not while the document is still being parsed: its text would end early.
    text: function() {
      if (document.readyState === 'loading') return {document: documentId(), loading: true};
      return {document: documentId(), text: read().text};
    },
    selection: function() {
      const doc = documentId(), s = getSelection();
      if (!s || s.rangeCount === 0) return {document: doc, none: true};
      const r = s.getRangeAt(0), state = read();
      if (!state.root || !r.intersectsNode(state.root)) return {document: doc, none: true};
      let start = offset(state, r.startContainer, r.startOffset), end = offset(state, r.endContainer, r.endOffset);
      while (start < end && state.text.charCodeAt(start) === 32) ++start;
      while (end > start && state.text.charCodeAt(end - 1) === 32) --end;
      const ids = [];
      for (const m of marks()) if (r.intersectsNode(m) && ids.indexOf(m.dataset.rillHl) < 0) ids.push(m.dataset.rillHl);
      return {document: doc, text: state.text, start: start, end: end, marks: ids};
    },
    clearSelection: function() { const s = getSelection(); if (s) s.removeAllRanges(); },
    // Keep unchanged marks in the DOM. Unwrapping even briefly moves the reader's
    // selection out of the mark, so H can miss a caret placed during a note update.
    apply: function(doc, ranges) {
      if (documentId() !== String(doc)) return -1;
      const byId = new Map(ranges.map(r => [r.id, r])), kept = new Set();
      let count = 0;
      const all = marks();
      for (const m of all) {
        const old = placed.get(m), next = old && byId.get(old.id);
        if (next && old.start === next.start && old.end === next.end) {
          m.classList.toggle('rill-note', next.note);
          kept.add(next);
          ++count;
        } else m.replaceWith(...m.childNodes);
      }
      if (count < all.length && document.body) document.body.normalize();
      ranges = ranges.filter(r => !kept.has(r));
      if (!ranges.length) return count;
      const state = read();
      for (const entry of state.nodes) {
        const map = entry.map, first = map[0], last = map[map.length - 1];
        const here = [];
        for (const range of ranges) {
          if (range.start >= last || range.end <= first) continue;
          const a = local(map, range.start), b = local(map, range.end);
          if (a < b) here.push({range: range, a: a, b: b});
        }
        if (!here.length) continue;
        const cuts = Array.from(new Set(here.flatMap(h => [h.a, h.b]).concat([0, map.length - 1]))).sort((x, y) => x - y);
        let node = entry.node;
        for (let i = 0; i + 1 < cuts.length; ++i) {
          const from = cuts[i], to = cuts[i + 1];
          const piece = node;
          if (i + 2 < cuts.length) node = node.splitText(to - from);
          if (from === to) continue;
          const parent = piece.parentNode;
          if (!parent || (/^\s*$/.test(piece.data) && structural.has(parent.localName))) continue;
          for (const h of here) {
            if (h.a > from || h.b < to) continue;
            const mark = document.createElement('mark');
            mark.className = h.range.note ? 'rill-hl rill-note' : 'rill-hl';
            mark.dataset.rillHl = String(h.range.id);
            placed.set(mark, h.range);
            piece.replaceWith(mark);
            mark.appendChild(piece);
            ++count;
          }
        }
      }
      return count;
    },
    // Scrolls the highlight into the middle of the view and flashes it. False if it is not shown.
    jump: function(id, smooth) {
      const found = marks().filter(m => m.dataset.rillHl === String(id));
      if (!found.length) return false;
      found[0].scrollIntoView({block: 'center', behavior: smooth ? 'smooth' : 'auto'});
      for (const m of marks()) m.classList.toggle('rill-hl-focus', found.indexOf(m) >= 0);
      setTimeout(() => { for (const m of found) m.classList.remove('rill-hl-focus'); }, 1200);
      return true;
    }
  };
})());
)JS");
}

}
