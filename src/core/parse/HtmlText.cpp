#include "HtmlText.h"
#include "Url.h"
#include <QRegularExpression>
#include <QHash>
#include <QSet>
#include <QStringDecoder>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#elif defined(Q_OS_MACOS)
#include <QScopeGuard>
#include <cerrno>
#include <iconv.h>
#endif

namespace rill::HtmlText {

namespace {

// HTML 4.01's full entity set plus the common HTML5 additions. Each run names consecutive code
// points starting at `first`; "-" skips one.
const struct { char16_t first; const char* names; } kEntityRuns[] = {
    {0x0009, "Tab NewLine"},
    {0x0021, "excl quot num dollar percnt amp apos lpar rpar ast plus comma - period sol"},
    {0x003A, "colon semi lt equals gt quest commat"},
    {0x005B, "lsqb bsol rsqb Hat lowbar grave"},
    {0x007B, "lcub verbar rcub"}, {0x007C, "vert"},
    {0x00A0, "nbsp iexcl cent pound curren yen brvbar sect uml copy ordf laquo not shy reg macr "
             "deg plusmn sup2 sup3 acute micro para middot cedil sup1 ordm raquo frac14 frac12 frac34 iquest "
             "Agrave Aacute Acirc Atilde Auml Aring AElig Ccedil Egrave Eacute Ecirc Euml Igrave Iacute Icirc Iuml "
             "ETH Ntilde Ograve Oacute Ocirc Otilde Ouml times Oslash Ugrave Uacute Ucirc Uuml Yacute THORN szlig "
             "agrave aacute acirc atilde auml aring aelig ccedil egrave eacute ecirc euml igrave iacute icirc iuml "
             "eth ntilde ograve oacute ocirc otilde ouml divide oslash ugrave uacute ucirc uuml yacute thorn yuml"},
    {0x0152, "OElig oelig"}, {0x0160, "Scaron scaron"}, {0x0178, "Yuml"}, {0x0192, "fnof"},
    {0x02C6, "circ"}, {0x02DC, "tilde"},
    {0x0391, "Alpha Beta Gamma Delta Epsilon Zeta Eta Theta Iota Kappa Lambda Mu Nu Xi Omicron Pi Rho - "
             "Sigma Tau Upsilon Phi Chi Psi Omega"},
    {0x03B1, "alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu nu xi omicron pi rho sigmaf "
             "sigma tau upsilon phi chi psi omega"},
    {0x03D1, "thetasym upsih"}, {0x03D6, "piv"},
    {0x2002, "ensp emsp"}, {0x2009, "thinsp hairsp ZeroWidthSpace zwnj zwj lrm rlm hyphen"}, {0x2010, "dash"},
    {0x2013, "ndash mdash horbar"},
    {0x2018, "lsquo rsquo sbquo - ldquo rdquo bdquo - dagger Dagger bull - - nldr hellip"},
    {0x2022, "bullet"}, {0x2026, "mldr"},
    {0x2030, "permil - prime Prime"}, {0x2039, "lsaquo rsaquo"}, {0x203E, "oline"}, {0x2044, "frasl"},
    {0x20AC, "euro"}, {0x2111, "image"}, {0x2118, "weierp"}, {0x211C, "real"}, {0x2122, "trade"},
    {0x2135, "alefsym"},
    {0x2190, "larr uarr rarr darr harr"}, {0x21B5, "crarr"}, {0x21D0, "lArr uArr rArr dArr hArr"},
    {0x2200, "forall - part exist - empty - nabla isin notin - ni"}, {0x220F, "prod - sum minus"},
    {0x2217, "lowast"}, {0x221A, "radic - - prop infin - ang"}, {0x2227, "and or cap cup int"},
    {0x2234, "there4"}, {0x223C, "sim"}, {0x2245, "cong"}, {0x2248, "asymp"},
    {0x2260, "ne equiv - - le ge"}, {0x2282, "sub sup nsub - sube supe"}, {0x2295, "oplus - otimes"},
    {0x22A5, "perp"}, {0x22C5, "sdot"}, {0x2308, "lceil rceil lfloor rfloor"}, {0x25CA, "loz"},
    {0x2605, "starf star"}, {0x2660, "spades - - clubs - hearts diams"}, {0x2713, "check"}, {0x2717, "cross"},
    {0x27E8, "lang rang"},
    {0x0026, "AMP"}, {0x003C, "LT"}, {0x003E, "GT"}, {0x0022, "QUOT"}, {0x00A9, "COPY"}, {0x00AE, "REG"},
    {0x2122, "TRADE"}, {0x00BD, "half"},
};

const QHash<QString, QChar>& entityTable() {
    static const QHash<QString, QChar> table = [] {
        QHash<QString, QChar> t;
        for (const auto& run : kEntityRuns) {
            char16_t cp = run.first;
            for (const QByteArray& name : QByteArray(run.names).split(' ')) {
                if (name != "-") t.insert(QString::fromLatin1(name), QChar(cp));
                ++cp;
            }
        }
        return t;
    }();
    return table;
}

// Numeric references as HTML5 decodes them: C1 controls are windows-1252 bytes in disguise, and
// NUL, surrogates and out-of-range values become U+FFFD.
QString codePoint(char32_t cp) {
    static constexpr char16_t kWindows1252[32] = {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
        0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
    };
    if (cp >= 0x80 && cp <= 0x9F) cp = kWindows1252[cp - 0x80];
    else if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) cp = 0xFFFD;
    return QString::fromUcs4(&cp, 1);
}

QString decodeEntities(const QString& s) {
    static const QRegularExpression re("&(#[xX][0-9a-fA-F]+|#[0-9]+|[a-zA-Z][a-zA-Z0-9]*);");
    QString out;
    out.reserve(s.size());
    qsizetype last = 0;
    auto it = re.globalMatch(s);
    while (it.hasNext()) {
        const auto m = it.next();
        out += QStringView(s).mid(last, m.capturedStart() - last);
        const QString body = m.captured(1);
        if (body.startsWith('#')) {
            const bool hex = body.size() > 1 && (body[1] == 'x' || body[1] == 'X');
            bool ok = false;
            const uint cp = body.mid(hex ? 2 : 1).toUInt(&ok, hex ? 16 : 10);
            out += codePoint(ok ? cp : 0x110000);          // overflow is out of range too
        } else {
            const QString named = entity(body);
            out += named.isNull() ? m.captured(0) : named;
        }
        last = m.capturedEnd();
    }
    out += QStringView(s).mid(last);
    return out;
}

const QSet<QString> kBlockTags = {
    "p", "div", "br", "li", "ul", "ol", "dl", "dt", "dd", "h1", "h2", "h3", "h4", "h5", "h6", "hr",
    "table", "caption", "thead", "tbody", "tfoot", "tr", "td", "th", "blockquote", "pre", "address",
    "section", "article", "header", "footer", "nav", "aside", "main", "figure", "figcaption",
    "details", "summary", "fieldset", "legend", "form",
};
// The markup that turns up in titles; anything else in angle brackets ("List<Header>") is text.
const QSet<QString> kTitleTags = {
    "a", "abbr", "acronym", "b", "big", "br", "cite", "code", "del", "dfn", "div", "em", "font", "h1", "h2", "h3",
    "h4", "h5", "h6", "hr", "i", "img", "ins", "kbd", "mark", "nobr", "p", "q", "s", "samp", "script", "small",
    "span", "strike", "strong", "style", "sub", "sup", "tt", "u", "var", "wbr",
};

bool isAsciiAlpha(QChar c) { return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z'); }
bool isAsciiAlnum(QChar c) { return isAsciiAlpha(c) || (c >= u'0' && c <= u'9'); }

// Index just past the '>' ending the tag whose attributes start at `from`, or -1 if it never ends.
// Quotes only delimit attribute values (right after '='), so alt="a > b" doesn't end the tag early
// and a stray apostrophe doesn't swallow the document.
qsizetype tagEnd(QStringView s, qsizetype from) {
    QChar quote;
    bool afterEquals = false;
    for (qsizetype i = from; i < s.size(); ++i) {
        const QChar c = s[i];
        if (!quote.isNull()) { if (c == quote) quote = QChar(); }
        else if (c == u'>') return i + 1;
        else if (afterEquals && (c == u'"' || c == u'\'')) { quote = c; afterEquals = false; }
        else if (c == u'=') afterEquals = true;
        else if (!c.isSpace()) afterEquals = false;
    }
    return -1;
}

Link linkAttributes(QStringView attributes) {
    // Match a whole value, even for attributes we ignore, so text inside a
    // quoted attribute cannot become a separate href or type.
    static const QRegularExpression attr(
        R"re(([^\s=/>]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+)))?)re");
    Link link;
    auto matches = attr.globalMatchView(attributes);
    while (matches.hasNext()) {
        const auto m = matches.next();
        const auto key = m.captured(1).toLower();
        if (m.lastCapturedIndex() < 2) continue;
        const auto value = decodeEntities(m.captured(m.lastCapturedIndex())).trimmed();
        if (key == u"rel") link.rel = value;
        else if (key == u"type") link.type = value;
        else if (key == u"href") link.href = value;
        else if (key == u"title") link.title = value;
        else if (key == u"sizes") link.sizes = value;
    }
    return link;
}

// Each scan is linear: regexes here went quadratic on unclosed <script> or '<' without '>'.
void scanMarkup(const QString& html, bool titleTagsOnly, QString* out, QString* base = nullptr, const LinkVisitor* visit = nullptr) {
    const bool document = base || visit;
    const QStringView s(html);
    qsizetype templateDepth = 0;
    qsizetype i = 0;
    while (i < s.size()) {
        const qsizetype lt = s.indexOf(u'<', i);
        if (lt < 0) { if (out) *out += s.mid(i); break; }
        if (out) *out += s.mid(i, lt - i);
        if (s.mid(lt, 4) == u"<!--") {
            const qsizetype end = s.indexOf(u"-->", lt + 4);
            if (end < 0) break;                            // unterminated comments run to the end
            i = end + 3;
            continue;
        }
        const bool closing = lt + 1 < s.size() && s[lt + 1] == u'/';
        const qsizetype nameStart = lt + 1 + closing;
        qsizetype nameEnd = nameStart;
        while (nameEnd < s.size() && isAsciiAlnum(s[nameEnd])) ++nameEnd;
        const QString name = s.mid(nameStart, nameEnd - nameStart).toString().toLower();
        const bool declaration = !closing && nameEnd == nameStart && nameEnd < s.size() && (s[nameEnd] == u'!' || s[nameEnd] == u'?');
        const bool tag = titleTagsOnly ? kTitleTags.contains(name) : (!name.isEmpty() && isAsciiAlpha(name[0])) || declaration;
        if (!tag) { if (out) *out += u'<'; i = lt + 1; continue; }   // a literal '<', as in "a < b"
        const qsizetype end = tagEnd(s, nameEnd);
        if (end < 0) break;                                // e.g. a description truncated mid-tag
        const bool tagBoundary = s[nameEnd].isSpace() || s[nameEnd] == u'/' || s[nameEnd] == u'>';
        if (document && tagBoundary && name == u"template") {
            if (!closing) ++templateDepth;
            else if (templateDepth) --templateDepth;
        }
        if (document && !templateDepth && tagBoundary && !closing) {
            const auto attributes = s.mid(nameEnd, end - nameEnd - 1);
            if (base && name == u"base") {
                *base = linkAttributes(attributes).href;
                if (!base->isNull()) return;
            } else if (visit && name == u"link") {
                const auto link = linkAttributes(attributes);
                if (!link.href.isEmpty() && !(*visit)(link)) return;
            }
        }
        const bool rawText = name == u"script" || name == u"style" || (document && (name == u"title" || name == u"textarea"));
        if (!closing && rawText && s[end - 2] != u'/') {
            const qsizetype close = s.indexOf(QStringLiteral("</") + name, end, Qt::CaseInsensitive);
            const qsizetype closeEnd = close < 0 ? -1 : s.indexOf(u'>', close);
            if (closeEnd < 0) break;                       // unclosed: the rest is script, not text
            i = closeEnd + 1;
            continue;
        }
        if (out && kBlockTags.contains(name)) *out += u' ';
        i = end;
    }
}

QString stripMarkup(const QString& html, bool titleTagsOnly) {
    QString out;
    out.reserve(html.size());
    scanMarkup(html, titleTagsOnly, &out);
    return out;
}

#ifdef Q_OS_MACOS
// Qt's own macOS builds, unlike Homebrew's, come without ICU and know few encodings. macOS knows the rest.
std::optional<QString> decodeWithSystem(const QByteArray& bytes, const QByteArray& charset) {
    if (charset.isEmpty()) return std::nullopt;            // iconv would take the locale's
    // Pages mean the larger Windows sets by these names, as browsers know. Apple's iconv takes them literally or not
    // at all: its Shift_JIS turns "~" in a link into an overline.
    static const QHash<QByteArray, const char*> names{
        {"shift_jis", "CP932"}, {"shift-jis", "CP932"}, {"sjis", "CP932"}, {"x-sjis", "CP932"}, {"ms_kanji", "CP932"},
        {"euc-jp", "eucJP-ms"}, {"x-euc-jp", "eucJP-ms"},
        {"gb2312", "GB18030"}, {"gbk", "GB18030"}, {"x-gbk", "GB18030"},
        {"euc-kr", "CP949"}, {"ks_c_5601-1987", "CP949"}, {"windows-949", "CP949"},
        {"iso-8859-8-i", "ISO-8859-8"},
    };
    const iconv_t converter = iconv_open("UTF-16LE", names.value(charset.toLower(), charset.constData()));
    if (converter == iconv_t(-1)) return std::nullopt;
    const auto close = qScopeGuard([&] { iconv_close(converter); });
    QString text;
    char16_t buffer[4096];
    char* in = const_cast<char*>(bytes.constData());
    size_t left = size_t(bytes.size());
    while (left > 0) {
        char* out = reinterpret_cast<char*>(buffer);
        size_t room = sizeof buffer;
        const bool stopped = iconv(converter, &in, &left, &out, &room) == size_t(-1);
        const int error = errno;
        text += QStringView(buffer, qsizetype((sizeof buffer - room) / sizeof *buffer));
        if (!stopped || error == E2BIG) continue;
        text += QChar(QChar::ReplacementCharacter);        // one bad byte must not cost the whole text
        if (error != EILSEQ) break;                        // the text ends inside a character
        ++in;
        --left;
    }
    return text;
}
#endif

} // namespace

std::optional<QString> decodeCharset(const QByteArray& bytes, const QByteArray& charset) {
#ifdef Q_OS_WIN
    // Qt's MSVC builds without ICU lack these single-byte codecs. Use the named
    // code page regardless of the machine's language or default ANSI code page.
    const auto name = charset.toLower();
    if ((name.startsWith("windows-125") && name.size() == 12) || (name.startsWith("cp125") && name.size() == 6)) {
        const int digit = name.back() - '0';
        if (digit >= 0 && digit <= 8 && !bytes.isEmpty() && bytes.size() <= INT_MAX) {
            QString text(bytes.size(), Qt::Uninitialized);
            const int count = MultiByteToWideChar(1250 + digit, 0, bytes.constData(), int(bytes.size()),
                                                   reinterpret_cast<wchar_t*>(text.data()), int(text.size()));
            if (count > 0) {
                text.truncate(count);
                return text;
            }
        }
    }
#endif
    if (QStringDecoder decoder(charset); decoder.isValid()) return QString(decoder(bytes));
#ifdef Q_OS_MACOS
    return decodeWithSystem(bytes, charset);
#else
    return std::nullopt;
#endif
}

// Browsers' order: a byte order mark, then the Content-Type charset, then a <meta> declaration.
QString decode(const QByteArray& bytes, const QByteArray& charset) {
    if (!charset.isEmpty() && !QStringConverter::encodingForData(bytes))
        if (auto text = decodeCharset(bytes, charset)) return *text;
    QStringDecoder decoder = QStringDecoder::decoderForHtml(bytes);
    if (decoder.isValid()) return decoder.decode(bytes);
    // The page names an encoding that Qt doesn't know.
    static const QRegularExpression declared(R"(<meta\s[^>]*?charset\s*=\s*["']?\s*([^\s"'/>;]+))",
                                             QRegularExpression::CaseInsensitiveOption);
    const auto name = declared.match(QString::fromLatin1(bytes.left(1024))).captured(1).toLatin1();
    return decodeCharset(bytes, name).value_or(QString::fromUtf8(bytes));
}

QByteArray xmlEncoding(const QByteArray& xml) {
    static const QRegularExpression declaration(R"(^<\?xml[^>]*\sencoding\s*=\s*["']([^"']+)["'])",
                                                QRegularExpression::CaseInsensitiveOption);
    return declaration.match(QString::fromLatin1(xml.left(256))).captured(1).toLatin1();
}

std::optional<QString> decodeXml(const QByteArray& xml, const QByteArray& encoding) {
    if (QStringDecoder(encoding).isValid()) return std::nullopt;
    return decodeCharset(xml, encoding);
}

QString baseHref(const QString& html) {
    // A base can appear after the links it affects. Skip the extra scan on pages without one.
    QString base;
    if (html.contains(u"<base", Qt::CaseInsensitive)) scanMarkup(html, false, nullptr, &base);
    return base;
}

void visitLinks(const QString& html, const LinkVisitor& visit) {
    scanMarkup(html, false, nullptr, nullptr, &visit);
}

QString entity(const QString& name) {
    const auto& table = entityTable();
    const auto it = table.constFind(name);
    return it == table.cend() ? QString() : QString(*it);
}

// Soft hyphens are invisible in running text but would split words for search.
QString toPlainText(const QString& html) {
    return decodeEntities(stripMarkup(html, false)).remove(QChar(0x00AD)).simplified();
}

QString titleText(const QString& html) {
    return decodeEntities(stripMarkup(html, true)).remove(QChar(0x00AD)).simplified();
}

QString summary(const QString& html, int maxChars) {
    const QString text = toPlainText(html);
    if (text.size() <= maxChars) return text;
    QString cut = text.left(maxChars);
    const qsizetype lastSpace = cut.lastIndexOf(' ');
    if (lastSpace > maxChars / 2) cut.truncate(lastSpace);
    else if (!cut.isEmpty() && cut.back().isHighSurrogate()) cut.chop(1);    // don't split a surrogate pair
    return cut.trimmed() + QStringLiteral("…");
}

QString textToHtml(const QString& text) {
    return text.toHtmlEscaped().replace(QLatin1String("\r\n"), QLatin1String("\n")).replace('\n', QLatin1String("<br>"));
}

// A comma ends an address only before the next one.
QString linkedTextToHtml(const QString& text) {
    static const QRegularExpression address(R"((?<![a-z0-9])https?://(?:(?![,\x{3001}\x{ff0c}]https?://)[^\s<>"])++)",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    static const QString punctuation = QStringLiteral(".,;:!?'\u2026\u2019\u201d\u00bb\u3001\u3002\u300d\uff09\uff0c");
    static const QString opening = QStringLiteral("([{"), closing = QStringLiteral(")]}");
    QString out;
    qsizetype done = 0;
    for (auto matches = address.globalMatch(text); matches.hasNext();) {
        const auto m = matches.next();
        QStringView link = m.capturedView();
        qsizetype unmatched[3];       // closing brackets the address itself didn't open
        for (int i = 0; i < 3; ++i) unmatched[i] = link.count(closing[i]) - link.count(opening[i]);
        while (!link.isEmpty()) {
            const qsizetype bracket = closing.indexOf(link.back());
            if (bracket >= 0 ? unmatched[bracket]-- <= 0 : !punctuation.contains(link.back())) break;
            link.chop(1);
        }
        const QUrl url(link.toString());
        if (!isWebUrl(url)) continue;
        const QString shown = link.toString().toHtmlEscaped();
        out += textToHtml(text.mid(done, m.capturedStart() - done));
        out += QStringLiteral("<a href=\"") + shown + QStringLiteral("\">") + shown + QStringLiteral("</a>");
        done = m.capturedStart() + link.size();
    }
    return out + textToHtml(text.mid(done));
}

}
