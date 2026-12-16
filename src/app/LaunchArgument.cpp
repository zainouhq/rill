#include "LaunchArgument.h"

#include <QFileInfo>
#include <QUrl>
#include "Url.h"

LaunchArgument classifyLaunchArgument(const QString& arg) {
    if (arg.isEmpty()) return {LaunchArgument::None, QString()};
    if (arg.contains('\n') || arg.contains('\r')) return {LaunchArgument::None, QString()};   // line-based instance protocol

    // feed: links come from "subscribe" buttons on websites (rill.desktop handles x-scheme-handler/feed).
    const bool feedLink = arg.startsWith("feed:", Qt::CaseInsensitive);
    const QUrl url(arg);
    if (!feedLink && (url.isLocalFile() || !arg.contains("://"))) {
        const QString path = url.isLocalFile() ? url.toLocalFile() : arg;
        if (path.contains('\n') || path.contains('\r')) return {LaunchArgument::None, {}};
        // Absolute, because a running instance would resolve a relative path against its own cwd.
        if (path.endsWith(".opml", Qt::CaseInsensitive)) return {LaunchArgument::ImportOpml, QFileInfo(path).absoluteFilePath()};
    }
    const QUrl web = rill::normalizeWebUrl(arg);
    if (web.isEmpty()) return {LaunchArgument::None, QString()};
    return {feedLink ? LaunchArgument::Subscribe : LaunchArgument::AddUrl, web.toString()};
}
