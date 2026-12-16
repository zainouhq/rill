#!/usr/bin/env bash
# Exercise the packaged entry point without a display or an existing Rill session.
set -euo pipefail
app=$1
opml=$2
home=$(mktemp -d)
trap 'rm -rf -- "$home"' EXIT
export HOME="$home" XDG_RUNTIME_DIR="$home" XDG_CONFIG_HOME="$home/config"
export XDG_DATA_HOME="$home/data" XDG_CACHE_HOME="$home/cache"
unset DISPLAY WAYLAND_DISPLAY QT_QPA_PLATFORM OMARCHY_LOOK_SCREENSHOT

expect_result() {
    local expected=$1 message=$2 status=0 output
    shift 2
    output=$("$app" --db "$home/feeds.db" "$@" 2>&1) || status=$?
    if [[ $status != "$expected" || $output != *"$message"* ]]; then
        printf 'Unexpected result (%s) %s\n' "$status" "$output" >&2
        exit 1
    fi
}

expect_result 1 "only one URL or OPML file" --import "$opml" --add https://example.org
expect_result 0 "Imported 3 feeds" --import "$opml"
test -s "$home/feeds.db"
expect_result 0 "3 skipped" "$opml"
expect_result 1 "a display or running Rill instance is required"
