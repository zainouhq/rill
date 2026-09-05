#include "LaunchArgument.h"

#include <QUrl>

LaunchArgument classifyLaunchArgument(const QString& arg) {
    if (arg.isEmpty()) return {LaunchArgument::None, QString()};
    if (arg.contains('\n') || arg.contains('\r')) return {LaunchArgument::None, QString()};   // line-based instance protocol

    QString value = arg;
    const QUrl url(arg);
    if (url.isLocalFile()) value = url.toLocalFile();

    if (value.endsWith(".opml", Qt::CaseInsensitive)) return {LaunchArgument::ImportOpml, value};

    if (value.startsWith("feed://", Qt::CaseInsensitive)) value = "https://" + value.mid(7);
    else if (value.startsWith("feed:", Qt::CaseInsensitive)) value = value.mid(5);
    return {LaunchArgument::AddUrl, value};
}
