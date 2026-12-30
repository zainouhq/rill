#include "YouTube.h"
#include "Url.h"
#include <QRegularExpression>
#include <QSet>
#include <QUrlQuery>

namespace rill {

YouTubeVideo youtubeVideo(const QUrl& url) {
    static const QSet<QString> hosts{"youtube.com", "www.youtube.com", "m.youtube.com", "music.youtube.com"};
    static const QSet<QString> players{"youtube-nocookie.com", "www.youtube-nocookie.com"};
    static const QRegularExpression valid(QRegularExpression::anchoredPattern("[A-Za-z0-9_-]{11}"));
    if (!isWebUrl(url)) return {};
    const QString host = url.host();
    const auto parts = url.path().split('/', Qt::SkipEmptyParts);
    const QString kind = parts.value(0);
    QString id;
    if (host == u"youtu.be") id = kind;
    else if ((hosts.contains(host) || players.contains(host)) && kind == u"embed") id = parts.value(1);
    else if (!hosts.contains(host)) return {};
    else if (kind == u"watch") id = QUrlQuery(url).queryItemValue("v");
    else if (kind == u"shorts" || kind == u"live") id = parts.value(1);
    if (!valid.match(id).hasMatch() || id == u"videoseries") return {};      // /embed/videoseries is a playlist
    return {id, kind == u"shorts"};
}

QUrl youtubePlayer(const QString& id) { return QUrl("https://www.youtube-nocookie.com/embed/" + id + "?fs=0"); }
QUrl youtubePage(const YouTubeVideo& video) { return QUrl("https://www.youtube.com/watch?v=" + video.id); }

}
