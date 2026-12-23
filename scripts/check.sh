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
# Keep the full suite independent of the desktop's installed fonts.
RILL_CAPTURE_DIR= QT_FORCE_STDERR_LOGGING=1 ctest --test-dir "$build" --output-on-failure --no-tests=error
# CTest shows no output of a test that passed. Say which command-line checks macOS skipped, and why.
if [ "$(uname -s)" = Darwin ]; then grep -a '^tst_cli: ' "$build/Testing/Temporary/LastTest.log"; fi
if [ -n "${RILL_CAPTURE_DIR:-}" ]; then
    if [ -z "${RILL_CAPTURE_REVISION:-}" ]; then
        RILL_CAPTURE_REVISION=$(git rev-parse --verify HEAD)
        if ! git diff --quiet HEAD --; then RILL_CAPTURE_REVISION+=-dirty; fi
        export RILL_CAPTURE_REVISION
    fi
    if [ "$(uname -s)" = Linux ]; then export QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-offscreen}; fi
    cmake --build "$build" --target check_desktop
fi
echo "check: ok"
