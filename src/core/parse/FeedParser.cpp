#include "FeedParser.h"
#include "HtmlText.h"
#include "Log.h"
#include "Url.h"
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QTimeZone>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

namespace rill {

namespace {

const QString kAtomNs = QStringLiteral("http://www.w3.org/2005/Atom");
const QString kAtom03Ns = QStringLiteral("http://purl.org/atom/ns#");
const QString kContentNs = QStringLiteral("http://purl.org/rss/1.0/modules/content/");
const QString kDcNs = QStringLiteral("http://purl.org/dc/elements/1.1/");
const QString kMediaNs = QStringLiteral("http://search.yahoo.com/mrss/");
const QString kRss1Ns = QStringLiteral("http://purl.org/rss/1.0/");
const QString kXmlNs = QStringLiteral("http://www.w3.org/XML/1998/namespace");

bool isName(const QXmlStreamReader& r, const char* name) { return r.name() == QLatin1String(name); }
bool isNs(const QXmlStreamReader& r, const QString& ns, const char* name) {
    return r.namespaceUri() == ns && r.name() == QLatin1String(name);
}
// RSS 2.0 usually has no default namespace, so its bare elements (title, link, guid, ...) come
// through with an empty namespaceUri(); matching by local name only lets an unrelated element
// sharing that name in another namespace (e.g. atom:link, itunes:title) silently win. Some feeds
// do declare a default xmlns on <rss> (e.g. "http://backend.userland.com/rss2"), in which case
// every descendant - including <channel> itself - inherits that namespace instead of being
// empty; `rootNs` is that document's root namespace (empty when none was declared) and is
// accepted alongside the empty namespace so such feeds still parse.
bool isRss2(const QXmlStreamReader& r, const char* name, const QString& rootNs) {
    return (r.namespaceUri().isEmpty() || r.namespaceUri() == rootNs) && r.name() == QLatin1String(name);
}
// RSS 1.0/RDF elements live in the RSS 1.0 namespace when a default xmlns is declared (the
// common case), or with no namespace when it isn't.
bool isRdf(const QXmlStreamReader& r, const char* name) {
    return (r.namespaceUri().isEmpty() || r.namespaceUri() == kRss1Ns) && r.name() == QLatin1String(name);
}

// Some feeds leave out the namespace's closing slash.
bool isMedia(const QXmlStreamReader& r, const char* name) {
    const auto ns = r.namespaceUri();
    return (ns == kMediaNs || ns == QStringView(kMediaNs).chopped(1)) && r.name() == QLatin1String(name);
}

// Every relative link gets a copy of its base, so a small feed with a huge one could fill the memory.
// The query and fragment go first: links with a path of their own don't use them.
QUrl limitBase(const QUrl& url, const QUrl& fallback) {
    constexpr qsizetype limit = 2048;
    if (url.toString(QUrl::FullyEncoded).size() <= limit) return url;
    const QUrl folder = url.adjusted(QUrl::RemoveQuery | QUrl::RemoveFragment);
    return folder.toString(QUrl::FullyEncoded).size() <= limit ? folder : fallback;
}
// The base URL in effect for the current element: its xml:base resolved against the inherited one.
QUrl baseOf(const QXmlStreamReader& r, const QUrl& inherited) {
    const QString base = r.attributes().value(kXmlNs, QLatin1String("base")).toString();
    return base.isEmpty() ? inherited : limitBase(inherited.resolved(QUrl(base)), inherited);
}
QString resolveLink(const QUrl& base, const QString& link) {
    return link.isEmpty() ? QString() : base.resolved(QUrl(link)).toString();
}

// Serialises the children of the current element back to XML text.
QString readInnerXml(QXmlStreamReader& r) {
    QString out;
    QXmlStreamWriter w(&out);
    int depth = 1;
    while (!r.atEnd() && depth > 0) {
        r.readNext();
        switch (r.tokenType()) {
        case QXmlStreamReader::StartElement:
            ++depth;
            w.writeStartElement(r.name().toString());
            for (const auto& a : r.attributes()) w.writeAttribute(a.name().toString(), a.value().toString());
            break;
        case QXmlStreamReader::EndElement:
            --depth;
            if (depth > 0) w.writeEndElement();
            break;
        case QXmlStreamReader::Characters:
            w.writeCharacters(r.text().toString());
            break;
        default: break;
        }
    }
    return out;
}

QString textOf(QXmlStreamReader& r) {
    return r.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
}

QString textToHtml(const QString& text) {
    return text.toHtmlEscaped().replace(QLatin1String("\r\n"), QLatin1String("\n")).replace('\n', QLatin1String("<br>"));
}

// Escapes plain text and turns the web addresses in it into links. A comma ends an address only
// before the next one.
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

// Media RSS: what a video or picture feed says about an entry instead of giving it content.
struct Media {
    QString thumbnail, image, description;     // the first of each; description is HTML

    QString html() const {
        const QString picture = thumbnail.isEmpty() ? image : thumbnail;
        return (picture.isEmpty() ? QString() : QStringLiteral("<p><img src=\"") + picture.toHtmlEscaped() + QStringLiteral("\"></p>"))
            + description;
    }
};
// Reads the current element if it is a Media RSS one, and skips it otherwise. Thumbnails and
// descriptions may be nested in groups and contents. A real feed nests two of these at most; the
// limit keeps a hostile one from piling up base URLs.
void readMedia(QXmlStreamReader& r, Media& media, const QUrl& parentBase) {
    QList<QUrl> bases{parentBase};     // one more for each open group or content
    const auto picture = [&r, &bases] {
        const QString link = r.attributes().value("url").toString().trimmed();
        const QUrl url = baseOf(r, bases.last()).resolved(QUrl(link));
        return !link.isEmpty() && isWebUrl(url) ? url.toString(QUrl::FullyEncoded) : QString();
    };
    do {
        if (r.isEndElement()) { bases.removeLast(); continue; }
        if (!r.isStartElement()) continue;
        if (bases.size() > 8) r.skipCurrentElement();
        else if (isMedia(r, "group")) bases.append(baseOf(r, bases.last()));
        else if (isMedia(r, "content")) {
            const auto attrs = r.attributes();
            if (media.image.isEmpty() && (attrs.value("medium") == u"image" || attrs.value("type").startsWith(u"image/"))) media.image = picture();
            bases.append(baseOf(r, bases.last()));
        } else if (isMedia(r, "thumbnail")) {
            if (media.thumbnail.isEmpty()) media.thumbnail = picture();
            r.skipCurrentElement();
        } else if (isMedia(r, "description")) {
            const bool html = r.attributes().value("type") == u"html";
            const QString text = textOf(r);
            if (media.description.isEmpty() && !text.isEmpty())
                media.description = html ? text : QStringLiteral("<p>") + linkedTextToHtml(text) + QStringLiteral("</p>");
        } else r.skipCurrentElement();
    } while (bases.size() > 1 && r.readNext() != QXmlStreamReader::Invalid);
}

// `rdf` selects which bare-name matcher applies to this item: RSS 2.0 items accept the empty
// namespace or the document's root namespace (`rss2Ns`, unused when rdf is true), RDF/RSS 1.0
// items accept the RSS 1.0 namespace too (see isRss2/isRdf above).
void parseRssItem(QXmlStreamReader& r, ParsedItem& item, bool rdf, const QString& rss2Ns, const QUrl& parentBase) {
    const QUrl base = baseOf(r, parentBase);
    QString description, encoded, date;
    Media media;
    bool guidIsPermaLink = true;
    const auto bare = [rdf, &rss2Ns](const QXmlStreamReader& reader, const char* name) {
        return rdf ? isRdf(reader, name) : isRss2(reader, name, rss2Ns);
    };
    while (r.readNextStartElement()) {
        if (isNs(r, kContentNs, "encoded")) encoded = textOf(r);
        else if (isNs(r, kDcNs, "creator")) item.author = textOf(r);
        else if (isNs(r, kDcNs, "date")) date = textOf(r);
        else if (bare(r, "title")) item.title = HtmlText::titleText(textOf(r));
        else if (bare(r, "link")) { const QUrl b = baseOf(r, base); item.url = resolveLink(b, textOf(r)); }
        else if (bare(r, "guid")) {
            guidIsPermaLink = r.attributes().value("isPermaLink").compare(QLatin1String("false"), Qt::CaseInsensitive) != 0;
            item.guid = textOf(r);
        }
        else if (bare(r, "description")) description = textOf(r);
        else if (bare(r, "author")) { const QString author = textOf(r); if (item.author.isEmpty()) item.author = author; }
        else if (bare(r, "pubDate")) date = textOf(r);
        else readMedia(r, media, base);
    }
    // A guid is a permalink unless it says otherwise; it is the only link some feeds give.
    if (item.url.isEmpty() && guidIsPermaLink && isWebUrl(QUrl(item.guid))) item.url = item.guid;
    item.contentHtml = encoded.isEmpty() ? description : encoded;
    if (item.contentHtml.isEmpty()) item.mediaHtml = media.html();
    item.publishedAt = FeedParser::parseDate(date);
}

void parseRss(QXmlStreamReader& r, ParsedFeed& feed, const QString& rootNs, const QUrl& parentBase) {
    bool hasChannel = false;
    const QUrl rssBase = baseOf(r, parentBase);
    while (r.readNextStartElement()) {
        if (!isRss2(r, "channel", rootNs)) { r.skipCurrentElement(); continue; }
        hasChannel = true;
        const QUrl base = baseOf(r, rssBase);
        while (r.readNextStartElement()) {
            if (isRss2(r, "title", rootNs)) feed.title = HtmlText::titleText(textOf(r));
            else if (isRss2(r, "link", rootNs)) { const QUrl b = baseOf(r, base); feed.siteUrl = resolveLink(b, textOf(r)); }
            else if (isRss2(r, "item", rootNs)) { ParsedItem it; parseRssItem(r, it, false, rootNs, base); feed.items.append(it); }
            else r.skipCurrentElement();
        }
    }
    if (!r.hasError() && !hasChannel) r.raiseError("Missing RSS channel");
}

void parseRdf(QXmlStreamReader& r, ParsedFeed& feed, const QUrl& parentBase) {
    bool hasChannel = false;
    const QUrl base = baseOf(r, parentBase);
    while (r.readNextStartElement()) {
        if (isRdf(r, "channel")) {
            hasChannel = true;
            const QUrl channelBase = baseOf(r, base);
            while (r.readNextStartElement()) {
                if (isRdf(r, "title")) feed.title = HtmlText::titleText(textOf(r));
                else if (isRdf(r, "link")) { const QUrl b = baseOf(r, channelBase); feed.siteUrl = resolveLink(b, textOf(r)); }
                else r.skipCurrentElement();
            }
        } else if (isRdf(r, "item")) {
            ParsedItem it;
            parseRssItem(r, it, true, QString(), base);
            feed.items.append(it);
        } else {
            r.skipCurrentElement();
        }
    }
    if (!r.hasError() && !hasChannel && feed.items.isEmpty()) r.raiseError("No RSS content in RDF document");
}

// Atom text constructs default to type="text": plain text, where "<" is a literal character.
// Atom 0.3 used MIME types instead (text/plain, text/html, application/xhtml+xml).
struct AtomText { QString text; bool html = false; };
AtomText atomText(QXmlStreamReader& r) {
    const QString type = r.attributes().value("type").toString().toLower();
    if (type == u"xhtml" || type.endsWith(u"xhtml+xml")) return {readInnerXml(r).trimmed(), true};
    return {textOf(r), type == u"html" || type == u"text/html"};
}
QString atomTitle(QXmlStreamReader& r) {
    const AtomText t = atomText(r);
    return t.html ? HtmlText::toPlainText(t.text) : t.text.simplified();
}
QString atomHtml(QXmlStreamReader& r) {
    const AtomText t = atomText(r);
    return t.html ? t.text : textToHtml(t.text);
}
QString atomAuthor(QXmlStreamReader& r, const QString& ns) {
    QString name;
    while (r.readNextStartElement()) {
        if (isNs(r, ns, "name")) name = textOf(r);
        else r.skipCurrentElement();
    }
    return name;
}
// The first rel="alternate" (or rel-less) link wins.
void atomLink(QXmlStreamReader& r, const QUrl& base, QString& url) {
    const QXmlStreamAttributes attrs = r.attributes();
    const QStringView rel = attrs.value("rel");
    if ((rel.isEmpty() || rel == u"alternate") && url.isEmpty()) url = resolveLink(baseOf(r, base), attrs.value("href").toString());
    r.skipCurrentElement();
}

// `ns` is the document's Atom namespace (1.0 or 0.3): elements from any other namespace that
// share a local name (media:title, media:content) must not count.
void parseAtomEntry(QXmlStreamReader& r, ParsedItem& item, const QString& ns, const QUrl& parentBase) {
    const QUrl base = baseOf(r, parentBase);
    QString published, updated, summary, content;
    Media media;
    while (r.readNextStartElement()) {
        if (isNs(r, ns, "id")) item.guid = textOf(r);
        else if (isNs(r, ns, "title")) item.title = atomTitle(r);
        else if (isNs(r, ns, "link")) atomLink(r, base, item.url);
        else if (isNs(r, ns, "published") || isNs(r, ns, "issued")) published = textOf(r);
        else if (isNs(r, ns, "updated") || isNs(r, ns, "modified")) updated = textOf(r);
        else if (isNs(r, ns, "author")) { const QString name = atomAuthor(r, ns); if (item.author.isEmpty()) item.author = name; }
        else if (isNs(r, ns, "summary")) summary = atomHtml(r);
        else if (isNs(r, ns, "content")) content = atomHtml(r);
        else readMedia(r, media, base);
    }
    item.contentHtml = content.isEmpty() ? summary : content;
    if (item.contentHtml.isEmpty()) item.mediaHtml = media.html();
    item.publishedAt = FeedParser::parseDate(published.isEmpty() ? updated : published);
}

void parseAtom(QXmlStreamReader& r, ParsedFeed& feed, const QString& ns, const QUrl& parentBase) {
    const QUrl base = baseOf(r, parentBase);
    QString feedAuthor;
    const qsizetype firstItem = feed.items.size();
    while (r.readNextStartElement()) {
        if (isNs(r, ns, "title")) feed.title = atomTitle(r);
        else if (isNs(r, ns, "link")) atomLink(r, base, feed.siteUrl);
        else if (isNs(r, ns, "author")) { const QString name = atomAuthor(r, ns); if (feedAuthor.isEmpty()) feedAuthor = name; }
        else if (isNs(r, ns, "entry")) { ParsedItem it; parseAtomEntry(r, it, ns, base); feed.items.append(it); }
        else r.skipCurrentElement();
    }
    // RFC 4287 4.2.1: entries without an author inherit the feed's.
    for (qsizetype i = firstItem; i < feed.items.size(); ++i)
        if (feed.items[i].author.isEmpty()) feed.items[i].author = feedAuthor;
}

std::optional<ParsedItem> jsonItem(const QJsonObject& o, const QUrl& base, const QString& guid) {
    if (guid.isEmpty()) return std::nullopt;
    ParsedItem it;
    it.guid = guid;
    bool hasText = false;
    for (const auto key : {"title", "content_html", "content_text", "summary"}) {
        const auto field = o.value(key);
        if (field.isUndefined() || field.isNull()) continue;
        if (!field.isString()) return std::nullopt;
        if (!field.toString().trimmed().isEmpty()) hasText = true;
    }
    it.url = o.value("url").toString();
    it.title = o.value("title").toString();
    if (!hasText) {
        // Link posts and media feeds sometimes omit the text entirely.
        const auto usable = [&base](const QString& link) {
            return !link.trimmed().isEmpty() && isWebUrl(base.resolved(QUrl(link)));
        };
        if (!usable(it.url)) it.url = o.value("image").toString();
        if (!usable(it.url)) {
            for (const auto attachment : o.value("attachments").toArray()) {
                it.url = attachment.toObject().value("url").toString();
                if (usable(it.url)) break;
            }
        }
        if (!usable(it.url)) return std::nullopt;
        it.title = base.resolved(QUrl(it.url)).fileName();
    }
    it.contentHtml = o.value("content_html").toString();
    if (it.contentHtml.isEmpty()) it.contentHtml = textToHtml(o.value("content_text").toString());
    if (it.contentHtml.isEmpty()) it.contentHtml = o.value("summary").toString();
    it.publishedAt = FeedParser::parseDate(o.value("date_published").toString());
    if (!it.publishedAt.isValid()) it.publishedAt = FeedParser::parseDate(o.value("date_modified").toString());
    const auto authors = o.value("authors").toArray();
    if (!authors.isEmpty()) it.author = authors.first().toObject().value("name").toString();
    else it.author = o.value("author").toObject().value("name").toString();
    return it;
}

ParseResult parseJsonFeed(const QJsonObject& root, const QUrl& base, FeedParser::Mode mode,
                          QHash<QString, int>& skippedKeys) {
    ParseResult res;
    res.feed.title = root.value("title").toString();
    res.feed.siteUrl = root.value("home_page_url").toString();
    const auto items = root.value("items").toArray();
    for (qsizetype i = 0; i < items.size(); ++i) {
        const auto object = items.at(i).toObject();
        const auto id = object.value("id");
        // Preserve integer precision and the key used by earlier Rill versions.
        const auto guid = (id.isDouble() ? id.toVariant().toString() : id.toString()).trimmed();
        if (const auto item = jsonItem(object, base, guid)) {
            res.feed.items.append(*item);
        } else {
            if (mode == FeedParser::Mode::Validate)
                return {false, {}, QStringLiteral("Invalid JSON Feed item %1").arg(i + 1)};
            // A surviving duplicate must not take over the skipped article's stored key.
            if (!guid.isEmpty()) ++skippedKeys[guid];
            res.feed.skippedItems = true;
        }
    }
    if (!items.isEmpty() && res.feed.items.isEmpty()) return {false, {}, "No usable JSON Feed items"};
    res.ok = true;
    return res;
}

QString leftNoSplit(const QString& s, qsizetype n) {
    QString out = s.left(n);
    if (!out.isEmpty() && out.back().isHighSurrogate()) out.chop(1);
    return out;
}

QString sha1Hex(const QString& seed) {
    return QString::fromLatin1(QCryptographicHash::hash(seed.toUtf8(), QCryptographicHash::Sha1).toHex());
}

void finalizeItems(ParsedFeed& feed, const QUrl& baseUrl, QHash<QString, int> keyUses = {}) {
    // Feed content is untrusted: only web links survive (no file:, javascript: or custom schemes).
    const auto webLink = [&baseUrl](const QString& link) {
        const QUrl url = baseUrl.resolved(QUrl(link));
        return !link.isEmpty() && isWebUrl(url) ? url.toString() : QString();
    };
    for (auto& it : feed.items) {
        it.url = webLink(it.url);
        it.summary = HtmlText::summary(it.contentHtml);
        if (it.title.isEmpty()) it.title = it.summary.isEmpty() ? QStringLiteral("(untitled)") : leftNoSplit(it.summary, 80);
        it.guid = FeedParser::dedupeKey(it.guid, it.url, it.title, it.publishedAt);
        ++keyUses[it.guid];
        // Only now: the key and title find the stored article, so media must not change them.
        if (!it.mediaHtml.isEmpty()) {
            it.contentHtml = it.mediaHtml;
            it.summary = HtmlText::summary(it.contentHtml);
        }
    }
    // Articles are keyed by (feed, key), so items sharing one (a repeated guid, or guid-less items
    // that all link to the same page) would collapse into a single row. Re-key just those.
    for (auto& it : feed.items) {
        if (keyUses.value(it.guid) < 2) continue;
        it.repeatedGuid = it.guid;
        it.guid = sha1Hex(it.guid + '|' + it.title + '|' + (it.publishedAt.isValid() ? it.publishedAt.toUTC().toString(Qt::ISODate) : QString()));
    }
    feed.siteUrl = webLink(feed.siteUrl);
}

// Feeds use HTML entities (&nbsp;, &eacute;) that XML doesn't predefine: without a DTD they are a
// fatal error, and with one they are silently dropped. Resolve them from the HTML table instead.
class HtmlEntityResolver : public QXmlStreamEntityResolver {
public:
    QString resolveUndeclaredEntity(const QString& name) override {
        const QString text = HtmlText::entity(name);
        // The replacement is parsed as markup, so '<' and '&' (from &LT; and &AMP;) stay escaped,
        // and an unknown name is kept as literal text rather than failing the whole feed.
        if (text.isNull()) return QStringLiteral("&amp;") + name + u';';
        if (text == u"<") return QStringLiteral("&lt;");
        if (text == u"&") return QStringLiteral("&amp;");
        return text;
    }
};

// The HTTP charset applies only when the document doesn't name its own encoding. With neither, XML
// means UTF-8, but bytes that aren't valid UTF-8 are almost always an undeclared windows-1252 feed,
// which the XML reader would otherwise reject outright.
std::optional<QString> decodeWithCharset(const QByteArray& xml, const QByteArray& charset) {
    if (xml.startsWith("\xFF\xFE") || xml.startsWith("\xFE\xFF")) return std::nullopt;
    if (const QByteArray declared = HtmlText::xmlEncoding(xml); !declared.isEmpty()) return HtmlText::decodeXml(xml, declared);
    if (!charset.isEmpty())
        if (auto decoded = HtmlText::decodeCharset(xml, charset)) return decoded;
    QStringDecoder utf8(QStringDecoder::Utf8);
    const QString asUtf8 = utf8(xml);           // the decoder is lazy: only the QString conversion runs it
    if (!utf8.hasError()) return std::nullopt;
    if (auto decoded = HtmlText::decodeCharset(xml, "windows-1252")) return decoded;
    return QString::fromLatin1(xml);
}

// RFC 822 dates as found in the wild: missing or wrong weekdays, 2-digit years, full or "Sept"
// month names, "Mon,01", lowercase or named zones, "+02:00" offsets and a trailing "(UTC)" all
// defeat Qt's strict RFC 2822 parser.
QDateTime parseRfc822(const QString& text) {
    static const QRegularExpression re(
        R"(^(?:[a-z]+\.?,?\s*)?(\d{1,2})[\s-]+([a-z]{3,})\.?[\s-]+(\d{2,4})\s+(\d{1,2}):(\d{2})(?::(\d{2}))?(?:\.\d+)?\s*(.*?)\s*(?:\([^()]*\))?$)",
        QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(text);
    if (!m.hasMatch()) return {};
    static const QString months = QStringLiteral("janfebmaraprmayjunjulaugsepoctnovdec");
    const qsizetype monthIndex = months.indexOf(m.captured(2).left(3).toLower());
    if (monthIndex < 0 || monthIndex % 3) return {};
    int year = m.captured(3).toInt();
    if (m.capturedLength(3) == 2) year += year < 50 ? 2000 : 1900;
    else if (m.capturedLength(3) == 3) year += 1900;
    const QDate date(year, int(monthIndex / 3) + 1, m.captured(1).toInt());
    const QTime time(m.captured(4).toInt(), m.captured(5).toInt(), m.captured(6).toInt());
    if (!date.isValid() || !time.isValid()) return {};

    const QString zone = m.captured(7).toUpper();
    static const QRegularExpression numeric(R"(^(?:GMT|UTC?)?([+-])(\d{1,2}):?(\d{2})?$)");
    static const QHash<QString, int> named = {   // minutes east of UTC
        {"GMT", 0}, {"UT", 0}, {"UTC", 0}, {"Z", 0}, {"WET", 0}, {"BST", 60}, {"WEST", 60},
        {"CET", 60}, {"MET", 60}, {"CEST", 120}, {"MEST", 120}, {"EET", 120}, {"EEST", 180}, {"MSK", 180},
        {"IST", 330}, {"SGT", 480}, {"HKT", 480}, {"AWST", 480}, {"JST", 540}, {"KST", 540},
        {"ACST", 570}, {"AEST", 600}, {"ACDT", 630}, {"AEDT", 660}, {"NZST", 720}, {"NZDT", 780},
        {"EST", -300}, {"EDT", -240}, {"CST", -360}, {"CDT", -300}, {"MST", -420}, {"MDT", -360},
        {"PST", -480}, {"PDT", -420}, {"AKST", -540}, {"AKDT", -480}, {"HST", -600},
    };
    int offset = named.value(zone) * 60;      // unknown zones count as UTC (RFC 2822 4.3)
    if (const auto n = numeric.match(zone); n.hasMatch()) {
        offset = n.captured(2).toInt() * 3600 + n.captured(3).toInt() * 60;
        if (n.captured(1) == u"-") offset = -offset;
    }
    return QDateTime(date, time, offset ? QTimeZone::fromSecondsAheadOfUtc(offset) : QTimeZone(QTimeZone::UTC));
}

} // namespace

ParseResult FeedParser::parse(const QByteArray& data, const QUrl& feedUrl, const QByteArray& charset, Mode mode) {
    ParseResult res;
    // A UTF-8 BOM or leading whitespace (common from misbehaving CMSs) defeats the JSON sniff, and
    // whitespace before "<?xml" is fatal to the XML parser. UTF-16 input starts with its BOM and is
    // left to QXmlStreamReader.
    const bool utf8Bom = data.startsWith("\xEF\xBB\xBF");
    qsizetype start = utf8Bom ? 3 : 0;
    while (start < data.size() && (data[start] == ' ' || data[start] == '\t' || data[start] == '\r' || data[start] == '\n')) ++start;
    const QByteArray body = data.mid(start);
    const QUrl base = limitBase(feedUrl, limitBase(feedUrl.resolved(QUrl(QStringLiteral("/"))), {}));

    if (body.startsWith('{')) {
        QJsonParseError err;
        const auto doc = QJsonDocument::fromJson(body, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            res.error = "Invalid JSON: " + err.errorString();
            return res;
        }
        const auto root = doc.object();
        const QString version = root.value("version").toString();
        static const QRegularExpression feedVersion(R"(^https?://jsonfeed[.]org/version/[0-9]+([.][0-9]+)*$)");
        if (!feedVersion.match(version).hasMatch() || !root.value("items").isArray()) {
            res.error = "Not a JSON Feed document";
            return res;
        }
        QHash<QString, int> skippedKeys;
        res = parseJsonFeed(root, base, mode, skippedKeys);
        if (res.ok) finalizeItems(res.feed, base, std::move(skippedKeys));
        return res;
    }

    HtmlEntityResolver entities;
    QXmlStreamReader r;
    r.setEntityResolver(&entities);
    if (utf8Bom) r.addData(QString::fromUtf8(body));      // a BOM outranks any declared encoding
    else if (const auto decoded = decodeWithCharset(body, charset)) r.addData(*decoded);
    else r.addData(body);
    if (!r.readNextStartElement()) {
        res.mayBeHtml = true;
        res.error = r.hasError() ? r.errorString() : QStringLiteral("Empty document");
        return res;
    }
    if (isName(r, "rss")) parseRss(r, res.feed, r.namespaceUri().toString(), base);
    else if (isName(r, "feed") && (r.namespaceUri() == kAtomNs || r.namespaceUri() == kAtom03Ns))
        parseAtom(r, res.feed, r.namespaceUri().toString(), base);
    else if (isName(r, "RDF")) parseRdf(r, res.feed, base);
    else {
        res.mayBeHtml = !isName(r, "feed");
        res.error = "Unknown feed format: <" + r.name().toString() + ">";
        return res;
    }

    while (!r.atEnd()) r.readNext();
    if (r.hasError()) {
        res.error = QStringLiteral("XML error at line %1: %2").arg(r.lineNumber()).arg(r.errorString());
        qCWarning(rillParse) << feedUrl.toDisplayString(QUrl::RemoveUserInfo | QUrl::RemovePath |
                                                       QUrl::RemoveQuery | QUrl::RemoveFragment) << res.error;
        return res;
    }
    // Check before finalization gives a blank entry an artificial title and GUID.
    // A feed with no entries is valid.
    const auto removed = res.feed.items.removeIf([](const ParsedItem& item) {
        return item.guid.isEmpty() && item.title.trimmed().isEmpty() && item.contentHtml.trimmed().isEmpty()
            && !isWebUrl(QUrl(item.url));
    });
    if (removed && (mode == Mode::Validate || res.feed.items.isEmpty()))
        return {false, {}, QStringLiteral("Empty XML feed entry")};
    res.feed.skippedItems = removed > 0;
    finalizeItems(res.feed, base);
    res.ok = true;
    return res;
}

QDateTime FeedParser::parseDate(const QString& raw) {
    const QString text = raw.trimmed();
    // Real dates are short; a feed-supplied megabyte "date" must not reach the backtracking parsers.
    if (text.isEmpty() || text.size() > 100) return {};

    static const QRegularExpression dateOnly("^\\d{4}-\\d{2}-\\d{2}$");
    if (dateOnly.match(text).hasMatch()) {
        const QDate d = QDate::fromString(text, Qt::ISODate);
        return d.isValid() ? QDateTime(d, QTime(0, 0), QTimeZone::UTC) : QDateTime();
    }
    QDateTime dt = QDateTime::fromString(text, Qt::ISODate);
    if (dt.isValid()) {
        // A feed timestamp without a zone is UTC, not the reader's local time.
        if (dt.timeSpec() == Qt::LocalTime) dt.setTimeZone(QTimeZone::UTC);
        return dt;
    }
    dt = parseRfc822(text);
    return dt.isValid() ? dt : QDateTime::fromString(text, Qt::RFC2822Date);
}

QString FeedParser::dedupeKey(const QString& guid, const QString& link,
                              const QString& title, const QDateTime& published) {
    if (!guid.trimmed().isEmpty()) return guid.trimmed();
    if (!link.trimmed().isEmpty()) return link.trimmed();
    return sha1Hex(title + '|' + (published.isValid() ? published.toUTC().toString(Qt::ISODate) : QString()));
}

}
