#include "Opml.h"
#include "HtmlText.h"
#include "Types.h"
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

void readOutlines(QXmlStreamReader& r, QList<OpmlFeed>& feeds, QList<OpmlFolder>& folders, int depth = 0) {
    if (depth > kMaxFolderDepth) {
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
        OpmlFolder folder;
        folder.title = title;
        readOutlines(r, folder.feeds, folder.children, depth + 1);
        if (r.hasError()) return;
        folders.append(std::move(folder));
    }
}

}

bool Opml::parse(const QByteArray& data, OpmlDocument& out, QString* error) {
    QXmlStreamReader r;
    if (const auto decoded = HtmlText::decodeXml(data, HtmlText::xmlEncoding(data))) r.addData(*decoded);
    else r.addData(data);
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
            readOutlines(r, doc.rootFeeds, doc.folders);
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

QList<OpmlEntry> Opml::entries(const OpmlDocument& doc) {
    QList<OpmlEntry> out;
    for (const auto& feed : doc.rootFeeds) out.append({{}, feed});
    const auto walk = [&](auto& self, const QList<OpmlFolder>& folders, const QStringList& parent) -> void {
        for (const auto& folder : folders) {
            const auto path = parent + QStringList{folder.title};
            for (const auto& feed : folder.feeds) out.append({path, feed});
            self(self, folder.children, path);
        }
    };
    walk(walk, doc.folders, {});
    return out;
}

QString Opml::categoryName(const QStringList& path) {
    QStringList levels;
    for (const auto& title : path)
        if (const auto trimmed = title.simplified(); !trimmed.isEmpty()) levels << trimmed;
    return levels.join(u" › "_s);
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

static void writeFolders(QXmlStreamWriter& w, const QList<OpmlFolder>& folders) {
    for (const auto& folder : folders) {
        w.writeStartElement("outline");
        w.writeAttribute("text", folder.title);
        w.writeAttribute("title", folder.title);
        for (const auto& f : folder.feeds) writeFeed(w, f);
        writeFolders(w, folder.children);
        w.writeEndElement();
    }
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
    writeFolders(w, doc.folders);
    w.writeEndElement();
    w.writeEndElement();
    w.writeEndDocument();
    return out;
}

}
