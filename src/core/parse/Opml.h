#pragma once
#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

namespace rill {

struct OpmlFeed { QString title, xmlUrl, htmlUrl; };
struct OpmlFolder {
    QString title;
    QList<OpmlFeed> feeds;
    QList<OpmlFolder> children;
};
struct OpmlDocument {
    QString title;
    QList<OpmlFeed> rootFeeds;
    QList<OpmlFolder> folders;
};

// A feed with the titles of the folders above it, outermost first.
struct OpmlEntry { QStringList path; OpmlFeed feed; };

class Opml {
public:
    static bool parse(const QByteArray& data, OpmlDocument& out, QString* error = nullptr);
    static QByteArray write(const OpmlDocument& doc);
    // Every feed in document order: root feeds, then each folder's feeds before its subfolders.
    static QList<OpmlEntry> entries(const OpmlDocument& doc);
    // The one-level category a server with flat categories gets for a nested folder path.
    // Levels are joined with " › " so a literal "/" in a folder name stays distinct.
    // Untitled levels are left out; an empty result means the server's default category.
    static QString categoryName(const QStringList& path);
};

}
