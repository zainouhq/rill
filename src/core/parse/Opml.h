#pragma once
#include <QByteArray>
#include <QList>
#include <QString>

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

class Opml {
public:
    static bool parse(const QByteArray& data, OpmlDocument& out, QString* error = nullptr);
    static QByteArray write(const OpmlDocument& doc);
};

}
