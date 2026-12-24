#!/usr/bin/env bash
# Signs a deployed Rill.app. macdeployqt rewrites every binary's load paths, which voids the original
# signatures, and Apple silicon refuses to run unsigned code.
# Usage: scripts/macos-sign.sh <Rill.app> [identity]
# The default identity "-" signs ad hoc: enough for this Mac (and others after "Open Anyway"); a
# "Developer ID Application: …" identity adds the hardened runtime that notarisation requires.
# Written for macOS's stock bash 3.2.
set -euo pipefail
app=$1
identity=${2:--}
data=$(cd "$(dirname "$0")/.." && pwd)/data/macos
opts=()
[ "$identity" = - ] || opts=(--options runtime --timestamp)

# Everything first, inside out...
codesign --force --deep --sign "$identity" ${opts[@]+"${opts[@]}"} "$app"
# ...then the WebEngine helper again, with the entitlements Chromium's JIT needs (Qt WebEngine's
# deployment notes), and the outer bundle last so its seal covers the re-signed helper.
helper=$(find "$app/Contents/Frameworks" -name QtWebEngineProcess.app -type d -prune | sed -n 1p)
if [ -n "$helper" ]; then
    entitlements="$helper/Contents/Resources/QtWebEngineProcess.entitlements"
    [ -f "$entitlements" ] || entitlements=$data/QtWebEngineProcess.entitlements
    codesign --force --sign "$identity" ${opts[@]+"${opts[@]}"} --entitlements "$entitlements" "$helper"
else
    echo "warning: no QtWebEngineProcess.app in $app; Reader View and articles will not render" >&2
fi
codesign --force --sign "$identity" ${opts[@]+"${opts[@]}"} --entitlements "$data/Rill.entitlements" "$app"
codesign --verify --deep --strict "$app"
echo "signed $app ($identity)"
