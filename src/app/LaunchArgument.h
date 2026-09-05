#pragma once

#include <QString>

// Classifies a single CLI positional argument (or Exec=rill %u launch argument)
// into an OPML import or a Read-Later URL, normalising file:// URIs and the
// feed:/feed:// pseudo-scheme along the way.
struct LaunchArgument {
    enum Kind { None, ImportOpml, AddUrl };
    Kind kind = None;
    QString value;
};

LaunchArgument classifyLaunchArgument(const QString& arg);
