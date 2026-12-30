#include "YouTube.h"
#include "Url.h"
#include <QRegularExpression>
#include <QSet>
#include <QUrlQuery>

namespace rill {

static bool hasPages(const QString& host) {
    static const QSet<QString> hosts{"youtube.com", "www.youtube.com", "m.youtube.com", "music.youtube.com"};
    return hosts.contains(host);
}

YouTubeVideo youtubeVideo(const QUrl& url) {
    static const QSet<QString> players{"youtube-nocookie.com", "www.youtube-nocookie.com"};
    static const QRegularExpression valid(QRegularExpression::anchoredPattern("[A-Za-z0-9_-]{11}"));
    if (!isWebUrl(url)) return {};
    const QString host = url.host();
    const auto parts = url.path().split('/', Qt::SkipEmptyParts);
    const QString kind = parts.value(0);
    QString id;
    if (host == u"youtu.be") id = kind;
    else if ((hasPages(host) || players.contains(host)) && kind == u"embed") id = parts.value(1);
    else if (!hasPages(host)) return {};
    else if (kind == u"watch") id = QUrlQuery(url).queryItemValue("v");
    else if (kind == u"shorts" || kind == u"live") id = parts.value(1);
    if (!valid.match(id).hasMatch() || id == u"videoseries") return {};      // /embed/videoseries is a playlist
    return {id, kind == u"shorts"};
}

QUrl youtubePage(const YouTubeVideo& video) { return QUrl("https://www.youtube.com/watch?v=" + video.id); }

bool isYouTube(const QUrl& url) {
    const QString host = url.host();
    return host == u"youtube.com" || host.endsWith(u".youtube.com") || host == u"youtu.be";
}

QUrl youtubeFeed(const QUrl& url) {
    static const QRegularExpression channel(QRegularExpression::anchoredPattern("UC[A-Za-z0-9_-]{22}"));
    static const QRegularExpression playlist(QRegularExpression::anchoredPattern("[A-Za-z0-9_-]+"));
    if (!isWebUrl(url) || !hasPages(url.host())) return {};
    const QString feeds = "https://www.youtube.com/feeds/videos.xml?";
    const auto parts = url.path().split('/', Qt::SkipEmptyParts);
    if (parts.value(0) == u"channel" && channel.match(parts.value(1)).hasMatch()) return QUrl(feeds + "channel_id=" + parts[1]);
    const QString list = QUrlQuery(url).queryItemValue("list");
    if (parts == QStringList{"playlist"} && playlist.match(list).hasMatch()) return QUrl(feeds + "playlist_id=" + list);
    return {};
}

}
