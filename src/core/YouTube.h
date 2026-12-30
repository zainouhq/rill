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
// Rill's player of the video. The view has no full screen, so neither has the player.
QUrl youtubePlayer(const QString& id);
// The video's own page, whichever way it was linked.
QUrl youtubePage(const YouTubeVideo& video);

}
