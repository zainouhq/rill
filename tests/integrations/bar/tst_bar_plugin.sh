#!/usr/bin/env bash
# Run the Omarchy bar plugin's client against fixture commands in a headless Quickshell, the runtime the
# Omarchy shell uses. Skips (77) where Quickshell is not installed.
set -euo pipefail
plugin=$1
here=$(cd "$(dirname "$0")/quickshell" && pwd)
command -v quickshell >/dev/null || { echo "quickshell not installed: skipping"; exit 77; }

# A short runtime directory under /tmp, so Quickshell's own socket path stays short.
work=$(mktemp -d /tmp/rill-bar-XXXXXX)
cleanup() {
    pkill -f "$work/bin/" 2>/dev/null || true   # a hung fixture the watchdog stopped leaves its sleep behind
    rm -rf -- "$work"
}
trap cleanup EXIT
mkdir -p "$work/home" "$work/run" "$work/shell"
# Quickshell imports only from inside its config folder: run the harness beside a copy of the plugin.
cp "$here/harness.qml" "$work/shell/"
cp -R "$plugin" "$work/shell/plugin"
for scenario in normal empty malformed unsupported old nolibrary slowquery slow hung offline environment noopen accountgone legacyhypr slowopen; do
    mkdir -p "$work/bin/$scenario"
    ln -s "$here/fake-rill" "$work/bin/$scenario/rill"
done

# Hyprland's command, so that the plugin's focus step focuses nothing here.
mkdir -p "$work/path"
ln -s "$here/fake-hyprctl" "$work/path/hyprctl"

# The plugin must reach Rill through its command line only: no database file, no SQL.
if grep -rIl -i -E 'sqlite|\.db\b|LocalStorage|rill\.db' "$plugin" --exclude=README.md; then
    echo "the plugin reaches past the command line" >&2
    exit 1
fi

status=0
output=$(env -u WAYLAND_DISPLAY -u DISPLAY HOME="$work/home" XDG_RUNTIME_DIR="$work/run" \
    XDG_CONFIG_HOME="$work/home/config" XDG_STATE_HOME="$work/home/state" XDG_CACHE_HOME="$work/home/cache" \
    PATH="$work/path:$PATH" QT_QPA_PLATFORM=offscreen FAKE_RILL_DIR="$work" FAKE_RILL_BIN="$work/bin" \
    MALLOC_CONF=background_thread:true QT_NO_XDG_DESKTOP_PORTAL=1 QT_QPA_PLATFORMTHEME= \
    OMARCHY_CHILD_QT_QPA_PLATFORMTHEME=qtengine \
    timeout 150 quickshell --no-color -p "$work/shell/harness.qml" 2>&1) || status=$?
grep -E '(PASS|FAIL|DONE|ERROR|WARN.*(harness|RillClient|Model))' <<<"$output" | sed 's/^ *//' || true
if [[ $status != 0 ]] || ! grep -q 'DONE 0 failed' <<<"$output" || grep -q 'FAIL ' <<<"$output"; then
    echo "--- quickshell output (exit $status) ---" >&2
    echo "$output" >&2
    exit 1
fi
