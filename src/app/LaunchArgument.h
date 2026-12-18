#pragma once

#include <QString>
#include <QStringList>

// Classifies a single CLI positional argument (or Exec=rill %u launch argument): a local .opml path
// or file:// URI is an import (made absolute), a feed:/feed:// link a subscription, and any other web
// URL a Read Later save, normalised to http(s). Anything else is None.
struct LaunchArgument {
    enum Kind { None, ImportOpml, AddUrl, Subscribe };
    Kind kind = None;
    QString value;
};

LaunchArgument classifyLaunchArgument(const QString& arg);

// Only inspect the command position, after any query options. Option values and URLs can contain command names.
bool isLibraryQuery(const QStringList& arguments);
