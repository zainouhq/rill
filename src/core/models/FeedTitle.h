#pragma once
#include <QString>
#include <QUrl>
#include "Types.h"

namespace rill {

// A feed with no title yet (just added by URL, not refreshed) shows its URL's host instead of
// an empty row. Shared by SidebarModel and ArticleListModel so both agree on the fallback.
inline QString displayTitle(const FeedRecord& feed) {
    if (!feed.title.isEmpty()) return feed.title;
    const QString host = QUrl(feed.url).host();
    return host.isEmpty() ? feed.url : host;
}

}
