#pragma once
#include <QDateTime>
#include <QList>
#include <QSet>
#include <QString>
#include <QTimeZone>
#include <optional>

namespace rill {

struct ParsedItem {
    QString guid, url, title, author, summary, contentHtml;
    QDateTime publishedAt;
    QString repeatedGuid;  // Original key when the feed repeats an identifier.
    QString splitGuid;     // The key it had if the feed repeated its identifier before.
    QString mediaHtml;     // Media RSS picture and description, for an item without content.
};

struct ParsedFeed {
    QString title, siteUrl;
    QList<ParsedItem> items;
    bool skippedItems = false;  // A missing item may still be in the source feed.
};

struct AccountRecord {
    qint64 id = 0;
    QString kind;              // "local" | "miniflux" | "freshrss" | "readlater"
    QString name, endpoint, username, authToken, lastError;
    bool markReadOnScroll = false;
    qint64 lastSyncAt = 0;
};

inline constexpr int kMaxFolderDepth = 64;

struct FolderRecord {
    qint64 id = 0, accountId = 0;
    QString remoteId, title;
    int sortOrder = 0;
    std::optional<qint64> parentId;
};

// Persisted values. Feed and Reader retain the legacy boolean encoding.
enum class ReadingMode { Feed = 0, Reader = 1, Website = 2 };

struct FeedRecord {
    qint64 id = 0, accountId = 0;
    std::optional<qint64> folderId;
    QString remoteId, url, siteUrl, title, iconPath, etag, lastModified, lastError;
    ReadingMode readingMode = ReadingMode::Feed;
    int failCount = 0;
    qint64 nextRefreshAt = 0;
    int sortOrder = 0;
    qint64 addressRevision = 0;
    QByteArray resolvedUrlHash;
};

struct ArticleRecord {
    qint64 id = 0, feedId = 0;
    QString remoteId, guid, url, title, author, summary, contentHtml, bodyText, readerHtml;
    QString markedTitle;       // transient: FTS5 title with match delimiters for list rows
    QString feedRemoteId;      // transient: remote feed id for rows produced by a Source, never stored
    qint64 publishedAt = 0, fetchedAt = 0;
    bool isRead = false, isStarred = false;
    bool filtered = false;     // a rule matches; Read Later is never filtered
    // Starring protects an article from rules. Matches Store's visibility predicate.
    bool hiddenByRule() const { return filtered && !isStarred; }
};

// A Read Later tag. items: the saved articles it is on.
struct TagRecord {
    qint64 id = 0;
    QString label;
    int items = 0;
};

// A highlight on a saved article, anchored to the article's normalized text: the quote and up to
// kHighlightContext characters on either side of it in the text it was made in, and its offsets in
// UTF-16 code units with a hash of the whole text it was last placed in. uid identifies it beyond
// this library.
struct HighlightRecord {
    qint64 id = 0;
    QString uid;
    qint64 articleId = 0;
    QString quote, prefix, suffix;
    qint64 start = 0, end = 0;
    QString textHash;
    QString note;
    qint64 createdAt = 0, updatedAt = 0;
};

struct RemoteStateIds {
    QSet<QString> unreadRemoteIds, starredRemoteIds;
};

struct PendingAction {
    qint64 id = 0, accountId = 0;
    std::optional<qint64> articleId;
    QString action;            // "read" | "unread" | "star" | "unstar" | "mark_all_read"
    QString scope;             // mark_all_read: "feed:<id>" | "folder:<id>" | "all", plus "|<cutoff>"
    qint64 createdAt = 0;
    int attempts = 0;
    bool deliveryStarted = false; // Must survive cancellation, including after a lost reply.
};

// Which articles a view covers. The values are shared with QML and stored settings; 0 and 1 were
// the Unread and Starred views, which are now filters (ViewFilter) over every scope. Append new
// kinds: never renumber.
enum class ViewKind { ReadLater = 2, All = 3, Folder = 4, Feed = 5, Today = 6, Tag = 7 };

// Publication times from start, inclusive, to end, exclusive, in seconds since the epoch.
struct DayInterval {
    qint64 start = 0, end = 0;
    bool operator==(const DayInterval&) const = default;
};

// The calendar day containing now, in now's own time zone: 23 or 25 hours across a clock change.
// Where a change skips midnight, the day starts at its first moment. It ends where the next day
// that exists starts: a zone crossing the date line can skip a whole date.
inline DayInterval localDay(const QDateTime& now) {
    const auto zone = now.timeRepresentation();
    const auto date = now.date();
    auto end = date.addDays(1).startOfDay(zone);
    for (int skipped = 2; !end.isValid() && skipped <= 3; ++skipped) end = date.addDays(skipped).startOfDay(zone);
    const auto boundary = [&](const QDateTime& first) {
        const auto seconds = first.toSecsSinceEpoch();
        // At a skipped midnight Qt's Windows backend can already display the
        // preceding second as part of this date (Santiago, 2026-09-06). Keep
        // Today and the article's displayed date consistent at both boundaries.
        if (first.time() > QTime(0, 0) && QDateTime::fromSecsSinceEpoch(seconds - 1, zone).date() == first.date())
            return seconds - 1;
        return seconds;
    };
    return {boundary(date.startOfDay(zone)), boundary(end)};
}

// Which of a view's articles are listed: the Starred / Unread / All switch. Values match the
// ui/viewMode setting.
enum class ViewFilter { All = 0, Unread = 1, Starred = 2 };

struct ViewSelector {
    bool operator==(const ViewSelector&) const = default;
    ViewKind kind = ViewKind::All;
    qint64 id = 0;             // folder, feed or tag id for Folder/Feed/Tag
    qint64 accountId = 0;      // 0 = any account; otherwise restrict to that account's feeds
    ViewFilter filter = ViewFilter::All;
    bool includeHidden = false;  // also list articles a rule hides
    DayInterval day{};           // Today: the local day it lists; an empty interval lists nothing
};

}
