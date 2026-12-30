#pragma once
#include <QString>
#include <QUrl>

namespace rill {

struct YouTubeVideo {
    QString id;              // empty: not a video
    bool upright = false;    // a Short
    explicit operator bool() const { return !id.isEmpty(); }
};

// The video that a link or an embedded player's address leads to: /watch?v=, youtu.be/, /shorts/, /live/ and
// /embed/. A playlist, channel or search is none.
YouTubeVideo youtubeVideo(const QUrl& url);
// The video's own page, whichever way it was linked.
QUrl youtubePage(const YouTubeVideo& video);

// Any of YouTube's own sites. Asked to keep cookies, they lead to a consent page in some countries.
bool isYouTube(const QUrl& url);
// The feed of the channel or playlist whose ID is in the address. Empty: only the page can name it, if any.
QUrl youtubeFeed(const QUrl& url);

}
