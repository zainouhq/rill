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

const QStringList& libraryCommands();
// Only inspect the command position, after any query options. Option values and URLs can contain command names.
bool isLibraryQuery(const QStringList& arguments);
// A dotless name such as "help" or "my_feed", which normalizeWebUrl would turn into https://<word>.
bool isBareWord(const QString& arg);
// A bare word such as "help" in the command position, or a command mixed with launch options,
// which would otherwise be saved as https://<word>. Empty for URLs, paths, dotted hosts and after "--".
QString unknownCommand(const QStringList& arguments);
