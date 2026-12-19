#!/usr/bin/env bash
# The bar plugin's actions reach a running Rill window: its client, in a headless Quickshell, drives the real
# rill against a window (offscreen) on a fixture library. The window must stay the library's only writer.
# Skips (77) where Quickshell is not installed.
set -euo pipefail
app=$1
plugin=$2
here=$(cd "$(dirname "$0")/quickshell" && pwd)
command -v quickshell >/dev/null || { echo "quickshell not installed: skipping"; exit 77; }

work=$(mktemp -d /tmp/rill-barwin-XXXXXX)
gui=
server=
cleanup() {
    if [[ -n $gui ]]; then kill "$gui" 2>/dev/null; wait "$gui" 2>/dev/null || true; fi
    if [[ -n $server ]]; then kill "$server" 2>/dev/null || true; fi
    rm -rf -- "$work"
}
trap cleanup EXIT
export HOME="$work/home" XDG_RUNTIME_DIR="$work/run" XDG_CONFIG_HOME="$work/home/config"
export XDG_DATA_HOME="$work/home/data" XDG_CACHE_HOME="$work/home/cache" XDG_STATE_HOME="$work/home/state"
unset DISPLAY WAYLAND_DISPLAY QT_QPA_PLATFORM OMARCHY_LOOK_SCREENSHOT
export QT_QUICK_BACKEND=software
[[ $(id -u) == 0 ]] && export QTWEBENGINE_CHROMIUM_FLAGS="--no-sandbox --disable-gpu"
mkdir -p "$HOME" "$XDG_RUNTIME_DIR" "$work/www" "$work/shell"
chmod 700 "$XDG_RUNTIME_DIR"

now=$(date +%s)
{
    echo '<?xml version="1.0"?><rss version="2.0"><channel><title>Desk</title><link>http://127.0.0.1/</link>'
    for i in 1 2 3; do
        printf '<item><title>Story %s</title><link>http://127.0.0.1/%s</link><guid>s%s</guid><pubDate>%s</pubDate></item>' \
            "$i" "$i" "$i" "$(date -u -R -d "@$((now - i * 600))")"
    done
    echo '</channel></rss>'
} >"$work/www/feed.xml"
python3 -u -m http.server 0 --bind 127.0.0.1 --directory "$work/www" >"$work/http.log" 2>&1 &
server=$!
for _ in $(seq 50); do grep -q 'port' "$work/http.log" && break; sleep 0.1; done
port=$(grep -o 'port [0-9]*' "$work/http.log" | head -1 | cut -d' ' -f2)

db="$work/lib.db"
echo '<opml version="2.0"><body></body></opml>' >"$work/empty.opml"
"$app" --db "$db" --import "$work/empty.opml" >/dev/null
"$app" subscribe "http://127.0.0.1:$port/feed.xml" --db "$db" >/dev/null

# The window, as a user would have it open.
QT_QPA_PLATFORM=offscreen "$app" --db "$db" >"$work/gui.log" 2>&1 &
gui=$!
owner() { head -n1 "$1" 2>/dev/null | tr -d '[:space:]' || true; }
lock=$(realpath "$db").rill.lock
for _ in $(seq 200); do [[ $(owner "$lock") == "$gui" ]] && break; sleep 0.05; done
[[ $(owner "$lock") == "$gui" ]] || { echo "the window never took the library" >&2; exit 1; }

cp "$here/window.qml" "$work/shell/"
cp -R "$plugin" "$work/shell/plugin"
mkdir -p "$work/path"
ln -s "$here/fake-hyprctl" "$work/path/hyprctl"   # the focus step after open focuses nothing here
status=0
output=$(PATH="$work/path:$PATH" FAKE_RILL_DIR="$work" RILL_BIN="$app" RILL_DB="$db" QT_QPA_PLATFORM=offscreen \
    timeout 120 quickshell --no-color -p "$work/shell/window.qml" 2>&1) || status=$?
grep -E '(ACTED|FAIL|DONE)' <<<"$output" | sed 's/^ *//' || true
if [[ $status != 0 ]] || ! grep -q 'DONE 0 failed' <<<"$output"; then
    echo "--- quickshell output (exit $status) ---" >&2
    echo "$output" >&2
    exit 1
fi

# What the window now holds, read back through the documented queries.
acted=$(grep -o 'ACTED.*' <<<"$output")
star=$(sed -E 's/.*star=([0-9]+).*/\1/' <<<"$acted")
read=$(sed -E 's/.*read=([0-9]+).*/\1/' <<<"$acted")
open=$(sed -E 's/.*open=([0-9]+).*/\1/' <<<"$acted")
check() {
    python3 -c 'import json,sys; a=json.load(sys.stdin)["item"]; sys.exit(0 if (a["read"], a["starred"]) == (sys.argv[1] == "1", sys.argv[2] == "1") else 1)' "$2" "$3" \
        < <("$app" article "$1" --db "$db" --json) || { echo "article $1 is not read=$2 starred=$3" >&2; exit 1; }
}
check "$star" 0 1
check "$read" 1 0
check "$open" 1 0
kill -0 "$gui" && [[ $(owner "$lock") == "$gui" ]] || { echo "the window stopped being the library's writer" >&2; exit 1; }
# After open, Hyprland is asked once to focus the window that showed the story.
[[ $(cat "$work/hyprctl" 2>/dev/null) == "dispatch hl.dsp.focus({ window = \"pid:$gui\" })" ]] ||
    { echo "open did not ask Hyprland to focus window $gui: $(cat "$work/hyprctl" 2>/dev/null)" >&2; exit 1; }
echo "window $gui applied star $star, read $read and open $open"
