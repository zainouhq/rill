#include "Opml.h"
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

namespace rill {

using namespace Qt::StringLiterals;

namespace {

// Exporters disagree on attribute case (xmlUrl, xmlurl, XMLURL).
QString attr(const QXmlStreamAttributes& attrs, QLatin1StringView name) {
    for (const auto& a : attrs)
        if (a.name().compare(name, Qt::CaseInsensitive) == 0) return a.value().toString().trimmed();
    return {};
}

QString feedUrlOf(const QXmlStreamAttributes& a) {
    const QString xmlUrl = attr(a, "xmlUrl"_L1);
    if (!xmlUrl.isEmpty()) return xmlUrl;
    const QString type = attr(a, "type"_L1).toLower();
    return type == u"rss" || type == u"atom" ? attr(a, "url"_L1) : QString();
}

// Reads the children of the current <outline>/<body>. Feeds go to `feeds`; Rill has one level of
// folders, so nested folders become path-titled ones ("Tech / Deep"), and an outline that only
// holds other folders is just a path prefix rather than an (empty) folder of its own.
void readOutlines(QXmlStreamReader& r, OpmlDocument& doc, QList<OpmlFeed>& feeds, const QString& path, int depth = 0) {
    if (depth > 64) {
        r.raiseError(QStringLiteral("OPML folders are nested too deeply"));
        return;
    }
    while (r.readNextStartElement()) {
        if (r.name() != QLatin1String("outline")) { r.skipCurrentElement(); continue; }
        const auto a = r.attributes();
        QString title = attr(a, "title"_L1);
        if (title.isEmpty()) title = attr(a, "text"_L1);
        if (const QString url = feedUrlOf(a); !url.isEmpty()) {
            feeds.append({title, url, attr(a, "htmlUrl"_L1)});
            r.skipCurrentElement();
            continue;
        }
        const QString fullTitle = path.isEmpty() ? title : path + " / " + title;
        const qsizetype index = doc.folders.size();
        doc.folders.append(OpmlFolder{fullTitle, {}});
        QList<OpmlFeed> childFeeds;
        readOutlines(r, doc, childFeeds, fullTitle, depth + 1);
        if (r.hasError()) return;
        if (childFeeds.isEmpty() && doc.folders.size() > index + 1) doc.folders.removeAt(index);
        else doc.folders[index].feeds = childFeeds;
    }
}

}

bool Opml::parse(const QByteArray& data, OpmlDocument& out, QString* error) {
    QXmlStreamReader r(data);
    if (!r.readNextStartElement() || r.name() != QLatin1String("opml")) {
        if (error) *error = "Not an OPML document";
        return false;
    }
    OpmlDocument doc;
    while (r.readNextStartElement()) {
        if (r.name() == QLatin1String("head")) {
            while (r.readNextStartElement()) {
                if (r.name() == QLatin1String("title")) doc.title = r.readElementText().trimmed();
                else r.skipCurrentElement();
            }
        } else if (r.name() == QLatin1String("body")) {
            readOutlines(r, doc, doc.rootFeeds, QString());
        } else {
            r.skipCurrentElement();
        }
    }
    while (!r.atEnd()) r.readNext();   // validate everything after </opml> too
    if (r.hasError()) {
        if (error) *error = r.errorString();
        return false;
    }
    out = doc;
    return true;
}

static void writeFeed(QXmlStreamWriter& w, const OpmlFeed& f) {
    w.writeStartElement("outline");
    w.writeAttribute("text", f.title);
    w.writeAttribute("title", f.title);
    w.writeAttribute("type", "rss");
    w.writeAttribute("xmlUrl", f.xmlUrl);
    if (!f.htmlUrl.isEmpty()) w.writeAttribute("htmlUrl", f.htmlUrl);
    w.writeEndElement();
}

QByteArray Opml::write(const OpmlDocument& doc) {
    QByteArray out;
    QXmlStreamWriter w(&out);
    w.setAutoFormatting(true);
    w.writeStartDocument();
    w.writeStartElement("opml");
    w.writeAttribute("version", "2.0");
    w.writeStartElement("head");
    w.writeTextElement("title", doc.title.isEmpty() ? QStringLiteral("Rill subscriptions") : doc.title);
    w.writeEndElement();
    w.writeStartElement("body");
    for (const auto& f : doc.rootFeeds) writeFeed(w, f);
    for (const auto& folder : doc.folders) {
        w.writeStartElement("outline");
        w.writeAttribute("text", folder.title);
        w.writeAttribute("title", folder.title);
        for (const auto& f : folder.feeds) writeFeed(w, f);
        w.writeEndElement();
    }
    w.writeEndElement();
    w.writeEndElement();
    w.writeEndDocument();
    return out;
}

}
