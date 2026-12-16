#!/usr/bin/env bash
# Validates packaging metadata and runs the test suite. Usage: scripts/check.sh [build-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
build=${1:-build}
if [ "$(uname -s)" != Darwin ]; then   # freedesktop metadata; macOS builds Rill.app instead
    desktop-file-validate data/rill.desktop
    appstreamcli validate --no-net data/org.rill.Rill.metainfo.xml
fi
xmllint --noout data/rill.svg
cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Debug -DRILL_BUILD_TESTS=ON
cmake --build "$build"
QT_FORCE_STDERR_LOGGING=1 ctest --test-dir "$build" --output-on-failure --no-tests=error
echo "check: ok"
