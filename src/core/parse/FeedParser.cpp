#include "FeedParser.h"
#include "HtmlText.h"
#include "Log.h"
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTimeZone>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

namespace rill {

namespace {

const QString kAtomNs = QStringLiteral("http://www.w3.org/2005/Atom");
const QString kContentNs = QStringLiteral("http://purl.org/rss/1.0/modules/content/");
const QString kDcNs = QStringLiteral("http://purl.org/dc/elements/1.1/");
const QString kRss1Ns = QStringLiteral("http://purl.org/rss/1.0/");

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

// `rdf` selects which bare-name matcher applies to this item: RSS 2.0 items accept the empty
// namespace or the document's root namespace (`rss2Ns`, unused when rdf is true), RDF/RSS 1.0
// items accept the RSS 1.0 namespace too (see isRss2/isRdf above).
void parseRssItem(QXmlStreamReader& r, ParsedItem& item, bool rdf, const QString& rss2Ns) {
    QString description, encoded, date;
    const auto bare = [rdf, &rss2Ns](const QXmlStreamReader& reader, const char* name) {
        return rdf ? isRdf(reader, name) : isRss2(reader, name, rss2Ns);
    };
    while (r.readNextStartElement()) {
        if (isNs(r, kContentNs, "encoded")) encoded = textOf(r);
        else if (isNs(r, kDcNs, "creator")) item.author = textOf(r);
        else if (isNs(r, kDcNs, "date")) date = textOf(r);
        else if (bare(r, "title")) item.title = HtmlText::toPlainText(textOf(r));
        else if (bare(r, "link")) item.url = textOf(r);
        else if (bare(r, "guid")) item.guid = textOf(r);
        else if (bare(r, "description")) description = textOf(r);
        else if (bare(r, "author")) { if (item.author.isEmpty()) item.author = textOf(r); }
        else if (bare(r, "pubDate")) date = textOf(r);
        else r.skipCurrentElement();
    }
    item.contentHtml = encoded.isEmpty() ? description : encoded;
    item.publishedAt = FeedParser::parseDate(date);
}

void parseRss(QXmlStreamReader& r, ParsedFeed& feed, const QString& rootNs) {
    while (r.readNextStartElement()) {
        if (!isRss2(r, "channel", rootNs)) { r.skipCurrentElement(); continue; }
        while (r.readNextStartElement()) {
            if (isRss2(r, "title", rootNs)) feed.title = HtmlText::toPlainText(textOf(r));
            else if (isRss2(r, "link", rootNs)) feed.siteUrl = textOf(r);
            else if (isRss2(r, "item", rootNs)) { ParsedItem it; parseRssItem(r, it, false, rootNs); feed.items.append(it); }
            else r.skipCurrentElement();
        }
    }
}

void parseRdf(QXmlStreamReader& r, ParsedFeed& feed) {
    while (r.readNextStartElement()) {
        if (isRdf(r, "channel")) {
            while (r.readNextStartElement()) {
                if (isRdf(r, "title")) feed.title = HtmlText::toPlainText(textOf(r));
                else if (isRdf(r, "link")) feed.siteUrl = textOf(r);
                else r.skipCurrentElement();
            }
        } else if (isRdf(r, "item")) {
            ParsedItem it;
            parseRssItem(r, it, true, QString());
            feed.items.append(it);
        } else {
            r.skipCurrentElement();
        }
    }
}

QString atomText(QXmlStreamReader& r) {
    const QString type = r.attributes().value("type").toString();
    if (type == "xhtml") return readInnerXml(r).trimmed();
    return textOf(r);
}

void parseAtomEntry(QXmlStreamReader& r, ParsedItem& item) {
    QString published, updated, summary, content;
    while (r.readNextStartElement()) {
        if (isName(r, "id")) item.guid = textOf(r);
        else if (isName(r, "title")) item.title = HtmlText::toPlainText(atomText(r));
        else if (isName(r, "link")) {
            const auto rel = r.attributes().value("rel").toString();
            if ((rel.isEmpty() || rel == "alternate") && item.url.isEmpty())
                item.url = r.attributes().value("href").toString();
            r.skipCurrentElement();
        }
        else if (isName(r, "published")) published = textOf(r);
        else if (isName(r, "updated")) updated = textOf(r);
        else if (isName(r, "author")) {
            while (r.readNextStartElement()) {
                if (isName(r, "name")) item.author = textOf(r);
                else r.skipCurrentElement();
            }
        }
        else if (isName(r, "summary")) summary = atomText(r);
        else if (isName(r, "content")) content = atomText(r);
        else r.skipCurrentElement();
    }
    item.contentHtml = content.isEmpty() ? summary : content;
    item.publishedAt = FeedParser::parseDate(published.isEmpty() ? updated : published);
}

void parseAtom(QXmlStreamReader& r, ParsedFeed& feed) {
    while (r.readNextStartElement()) {
        if (isName(r, "title")) feed.title = HtmlText::toPlainText(atomText(r));
        else if (isName(r, "link")) {
            const auto rel = r.attributes().value("rel").toString();
            if ((rel.isEmpty() || rel == "alternate") && feed.siteUrl.isEmpty())
                feed.siteUrl = r.attributes().value("href").toString();
            r.skipCurrentElement();
        }
        else if (isName(r, "entry")) { ParsedItem it; parseAtomEntry(r, it); feed.items.append(it); }
        else r.skipCurrentElement();
    }
}

ParseResult parseJsonFeed(const QJsonObject& root) {
    ParseResult res;
    res.feed.title = root.value("title").toString();
    res.feed.siteUrl = root.value("home_page_url").toString();
    for (const auto v : root.value("items").toArray()) {
        const QJsonObject o = v.toObject();
        ParsedItem it;
        it.guid = o.value("id").toVariant().toString();
        it.url = o.value("url").toString();
        it.title = o.value("title").toString();
        it.contentHtml = o.value("content_html").toString();
        if (it.contentHtml.isEmpty()) it.contentHtml = o.value("content_text").toString().toHtmlEscaped();
        if (it.contentHtml.isEmpty()) it.contentHtml = o.value("summary").toString();
        it.publishedAt = FeedParser::parseDate(o.value("date_published").toString());
        const auto authors = o.value("authors").toArray();
        if (!authors.isEmpty()) it.author = authors.first().toObject().value("name").toString();
        else it.author = o.value("author").toObject().value("name").toString();
        res.feed.items.append(it);
    }
    res.ok = true;
    return res;
}

void finalizeItems(ParsedFeed& feed, const QUrl& feedUrl) {
    for (auto& it : feed.items) {
        if (!it.url.isEmpty()) it.url = feedUrl.resolved(QUrl(it.url)).toString();
        it.summary = HtmlText::summary(it.contentHtml);
        if (it.title.isEmpty()) it.title = it.summary.isEmpty() ? QStringLiteral("(untitled)") : it.summary.left(80);
        it.guid = FeedParser::dedupeKey(it.guid, it.url, it.title, it.publishedAt);
    }
    if (!feed.siteUrl.isEmpty()) feed.siteUrl = feedUrl.resolved(QUrl(feed.siteUrl)).toString();
}

} // namespace

ParseResult FeedParser::parse(const QByteArray& data, const QUrl& feedUrl) {
    ParseResult res;
    const QByteArray trimmed = data.trimmed();
    if (trimmed.startsWith('{')) {
        QJsonParseError err;
        const auto doc = QJsonDocument::fromJson(trimmed, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            res.error = "Invalid JSON: " + err.errorString();
            return res;
        }
        const auto root = doc.object();
        if (!root.value("version").toString().startsWith("https://jsonfeed.org/")) {
            res.error = "Not a JSON Feed document";
            return res;
        }
        res = parseJsonFeed(root);
        finalizeItems(res.feed, feedUrl);
        return res;
    }

    QXmlStreamReader r(data);
    if (!r.readNextStartElement()) {
        res.error = r.hasError() ? r.errorString() : QStringLiteral("Empty document");
        return res;
    }
    if (isName(r, "rss")) parseRss(r, res.feed, r.namespaceUri().toString());
    else if (isName(r, "feed") && r.namespaceUri() == kAtomNs) parseAtom(r, res.feed);
    else if (isName(r, "RDF")) parseRdf(r, res.feed);
    else { res.error = "Unknown feed format: <" + r.name().toString() + ">"; return res; }

    if (r.hasError()) {
        res.error = QStringLiteral("XML error at line %1: %2").arg(r.lineNumber()).arg(r.errorString());
        qCWarning(rillParse) << feedUrl << res.error;
        return res;
    }
    finalizeItems(res.feed, feedUrl);
    res.ok = true;
    return res;
}

QDateTime FeedParser::parseDate(const QString& raw) {
    QString text = raw.trimmed();
    if (text.isEmpty()) return {};

    static const QList<QPair<QString, QString>> zones = {
        {" GMT", " +0000"}, {" UTC", " +0000"}, {" UT", " +0000"}, {" Z", " +0000"},
        {" EST", " -0500"}, {" EDT", " -0400"}, {" CST", " -0600"}, {" CDT", " -0500"},
        {" MST", " -0700"}, {" MDT", " -0600"}, {" PST", " -0800"}, {" PDT", " -0700"},
    };
    for (const auto& [name, offset] : zones)
        if (text.endsWith(name)) { text.chop(name.size()); text += offset; break; }

    static const QRegularExpression dateOnly("^\\d{4}-\\d{2}-\\d{2}$");
    if (dateOnly.match(text).hasMatch()) {
        const QDate d = QDate::fromString(text, Qt::ISODate);
        return d.isValid() ? QDateTime(d, QTime(0, 0), QTimeZone::UTC) : QDateTime();
    }

    QDateTime dt = QDateTime::fromString(text, Qt::RFC2822Date);
    if (dt.isValid()) return dt;
    dt = QDateTime::fromString(text, Qt::ISODateWithMs);
    if (dt.isValid()) return dt;
    dt = QDateTime::fromString(text, Qt::ISODate);
    if (dt.isValid()) return dt;
    for (const char* fmt : {"yyyy-MM-dd HH:mm:ss", "yyyy-MM-dd"}) {
        dt = QDateTime::fromString(text, QString::fromLatin1(fmt));
        if (dt.isValid()) { dt.setTimeZone(QTimeZone::UTC); return dt; }
    }
    return {};
}

QString FeedParser::dedupeKey(const QString& guid, const QString& link,
                              const QString& title, const QDateTime& published) {
    if (!guid.trimmed().isEmpty()) return guid.trimmed();
    if (!link.trimmed().isEmpty()) return link.trimmed();
    const QByteArray seed = (title + '|' + (published.isValid() ? published.toUTC().toString(Qt::ISODate) : QString())).toUtf8();
    return QString::fromLatin1(QCryptographicHash::hash(seed, QCryptographicHash::Sha1).toHex());
}

}
