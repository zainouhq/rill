#!/usr/bin/env bash
# Loads the whole window once without a display, before any test tool is installed: first-start.sh RILL
# Rill's own preview mode uses a library in memory and exits after saving a picture of the window.
set -euo pipefail
picture=$(mktemp -u /tmp/first-start-XXXXXX.png)
runuser -u reader -- env QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software QTWEBENGINE_CHROMIUM_FLAGS=--no-sandbox \
    OMARCHY_LOOK_SCREENSHOT="$picture" timeout 180 "$1"
test -s "$picture"
echo "first-start: $1 loaded its window"
