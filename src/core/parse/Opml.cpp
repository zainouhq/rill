#include "Opml.h"
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

namespace rill {

namespace {

OpmlFeed feedFromAttrs(const QXmlStreamAttributes& a) {
    OpmlFeed f;
    f.title = a.value("title").toString();
    if (f.title.isEmpty()) f.title = a.value("text").toString();
    f.xmlUrl = a.value("xmlUrl").toString();
    f.htmlUrl = a.value("htmlUrl").toString();
    return f;
}

// Reads the children of the current <outline>/<body>. Feeds go to `feeds`;
// child folders are appended to doc.folders with a path-joined title.
void readOutlines(QXmlStreamReader& r, OpmlDocument& doc, QList<OpmlFeed>& feeds, const QString& path) {
    while (r.readNextStartElement()) {
        if (r.name() != QLatin1String("outline")) { r.skipCurrentElement(); continue; }
        const auto a = r.attributes();
        if (!a.value("xmlUrl").isEmpty()) {
            feeds.append(feedFromAttrs(a));
            r.skipCurrentElement();
            continue;
        }
        QString title = a.value("title").toString();
        if (title.isEmpty()) title = a.value("text").toString();
        const QString fullTitle = path.isEmpty() ? title : path + " / " + title;
        OpmlFolder folder;
        folder.title = fullTitle;
        const int index = doc.folders.size();
        doc.folders.append(folder);
        QList<OpmlFeed> childFeeds;
        readOutlines(r, doc, childFeeds, fullTitle);
        doc.folders[index].feeds = childFeeds;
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
