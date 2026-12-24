#!/usr/bin/env bash
# Updates a real AppImage from one version to the next through a local server, as docs/building.md describes. Run it
# in the AppImage builder after scripts/appimage.sh, as root in a container with /dev/fuse. It installs a virtual
# display there. The two versions trust a key that is made here, and never contact downloads.zainou.com.
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
base=$PWD/build/appimage/Rill.AppDir
build=$PWD/build/update-test
tools=/opt/appimage
old=90.0.0 new=90.0.1 port=8197
fail() { echo "test-update: $1" >&2; exit 1; }
[[ -x $tools/squashfs-root/AppRun && -x $base/usr/bin/rill ]] || fail "run scripts/appimage.sh in the AppImage builder first"
[[ -c /dev/fuse ]] || fail "this container has no /dev/fuse"
apt-get update -qq
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends xvfb xdotool fuse3 dbus openssl procps imagemagick >/dev/null
work=$(mktemp -d /tmp/update.XXXXXX)
chmod 755 "$work"
server=
finish() {
    if (($1)) && [[ -f $work/requests ]]; then tail -n 40 /home/reader/errors "$work/requests" >&2 || true; fi
    [[ -z $server ]] || kill "$server"
    rm -rf "$work"
}
trap 'finish $?' EXIT

mkdir -p "$build"
openssl genpkey -algorithm ed25519 -out "$work/key.pem" 2>/dev/null
openssl genpkey -algorithm ed25519 -out "$work/other.pem" 2>/dev/null
openssl pkey -in "$work/key.pem" -pubout -out "$build/key.pem"
site=$work/site/rill
release=$site/v$new
file=Rill-$new-x86_64.AppImage
patch=Rill-$new-x86_64-from-$old.patch
mkdir -p "$release"
packing=()
for version in $old $new; do
    # Runs right after project(), so everything below it sees the other version.
    echo "set(PROJECT_VERSION $version)" > "$build/version.cmake"
    cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DRILL_BUILD_TESTS=OFF -DRILL_BUNDLE_QT=ON -DRILL_UPDATES=ON \
        -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_PROJECT_rill_INCLUDE="$build/version.cmake" -DRILL_UPDATE_KEY_FILE="$build/key.pem" \
        -DRILL_UPDATE_URL="http://127.0.0.1:$port/rill" >/dev/null
    cmake --build "$build" > "$work/build.log" || { cat "$work/build.log" >&2; exit 1; }
    cp -a "$base" "$work/AppDir-$version"
    cmake --install "$build" --prefix "$work/install" >/dev/null
    cp "$work/install/bin/rill" "$work/AppDir-$version/usr/bin/rill"
    ARCH=x86_64 VERSION=$version "$tools/squashfs-root/AppRun" --no-appstream --runtime-file "$tools/runtime" \
        "$work/AppDir-$version" "$work/Rill-$version-x86_64.AppImage" >/dev/null 2>&1 &
    packing+=($!)
done
for job in "${packing[@]}"; do wait "$job"; done
mv "$work/$file" "$release/"
"$build/src/app/update/rill-patch" make "$work/Rill-$old-x86_64.AppImage" "$release/$file" "$release/$patch"
ls -l "$release"
good=$work/good
cp -a "$release" "$good"
publish() {    # publish KEY FILE...: a release of these files
    (cd "$good" && sha256sum -- "${@:2}") > "$release/SHA256SUMS"
    openssl pkeyutl -sign -rawin -inkey "$1" -in "$release/SHA256SUMS" -out "$release/SHA256SUMS.sig"
}
python3 -I scripts/update-server.py "$work/site" "$new" "$port" > "$work/port" 2> "$work/requests" &
server=$!

useradd --create-home reader 2>/dev/null || true
export app="/home/reader/My apps/Rill's.AppImage" old new
start() {      # a fresh copy of the old version
    rm -rf "/home/reader/My apps" /home/reader/.config /home/reader/.cache
    mkdir "/home/reader/My apps"
    install -m 750 "$work/Rill-$old-x86_64.AppImage" "$app"
    chown -R reader: "/home/reader/My apps"
    : > "$work/requests"
}
session() {    # runs the script on standard input as the reader, on a display of its own
    runuser -u reader -- env HOME=/home/reader QT_QPA_PLATFORM=xcb QT_QUICK_BACKEND=software QTWEBENGINE_CHROMIUM_FLAGS=--no-sandbox \
        timeout 150 dbus-run-session -- xvfb-run -a -s '-screen 0 1200x800x24' bash -euo pipefail -s
}
unchanged() {
    cmp "$app" "$work/Rill-$old-x86_64.AppImage"
    [[ $(find "/home/reader/My apps" -mindepth 1 | wc -l) == 1 ]] || fail "files were left behind"
}

for case in "wrong signature" "damaged downloads"; do
    start
    if [[ $case == wrong* ]]; then publish "$work/other.pem" "$file" "$patch"; else
        publish "$work/key.pem" "$file" "$patch"
        printf x >> "$release/$file"
        printf x >> "$release/$patch"
    fi
    session <<'SESSION'
"$app" --db "$HOME/refused.db" 2> "$HOME/errors" & pid=$!
for _ in {1..300}; do if grep -q 'Cannot install' "$HOME/errors"; then break; fi; sleep 0.1; done
grep "Cannot install Rill $new" "$HOME/errors"
kill $pid
SESSION
    unchanged
    echo "Refused: $case"
done
cp "$good"/* "$release/"

start
publish "$work/key.pem" "$file" "$patch"
session <<'SESSION'
rm -f "$HOME/library.db"
version() { "/proc/$1/exe" --version; }
running() { pgrep -u reader -x rill | head -1 || true; }
"$app" --db "$HOME/library.db" 2> "$HOME/errors" &
for _ in {1..400}; do if [[ $("$app" --version) == "rill $new" ]]; then break; fi; sleep 0.2; done
cat "$HOME/errors"
[[ $("$app" --version) == "rill $new" ]]
pid=$(running)
# The window keeps the version it was started with, and still works.
[[ $(version "$pid") == "rill $old" ]]
sleep 2
window=$(xdotool search --onlyvisible --pid "$pid" | tail -1)
eval "$(xdotool getwindowgeometry --shell "$window")"
import -window root "$HOME/ready.png"
xdotool mousemove --window "$window" $((WIDTH - 44 - 20)) 18 sleep 0.3 click 1
for _ in {1..200}; do if [[ ! -e /proc/$pid ]]; then break; fi; sleep 0.1; done
[[ ! -e /proc/$pid ]] || { echo "Rill did not restart" >&2; exit 1; }
for _ in {1..200}; do next=$(running); if [[ -n $next ]]; then break; fi; sleep 0.1; done
for _ in {1..200}; do if xdotool search --onlyvisible --pid "$next" >/dev/null; then break; fi; sleep 0.1; done
[[ $(version "$next") == "rill $new" ]]
tr '\0' ' ' < "/proc/$next/cmdline" | grep -qF -- "--db $HOME/library.db"
sleep 1
import -window root "$HOME/restarted.png"
# The old image must not stay mounted.
[[ $(grep -c '/.mount_' /proc/mounts) == 1 ]]
kill "$next"
SESSION
cmp "$app" "$good/$file"
[[ $(stat -c %a "$app") == 750 && $(find "/home/reader/My apps" -mindepth 1 | wc -l) == 1 ]]
if grep -q "$file " "$work/requests"; then fail "the patch was not enough"; fi
cp /home/reader/{ready,restarted}.png "$build/"
echo "Updated with the patch and restarted"

for case in "a copy the patch does not fit" "no patch"; do
    start
    if [[ $case == no* ]]; then publish "$work/key.pem" "$file"; else
        publish "$work/key.pem" "$file" "$patch"
        printf x >> "$app"
    fi
    session <<'SESSION'
"$app" --db "$HOME/library.db" 2> "$HOME/errors" & pid=$!
for _ in {1..400}; do if [[ $("$app" --version) == "rill $new" ]]; then break; fi; sleep 0.2; done
cat "$HOME/errors"
[[ $("$app" --version) == "rill $new" ]]
kill $pid
SESSION
    cmp "$app" "$good/$file"
    echo "Updated with the whole download: $case"
done
echo "test-update: passed in ${root##*/}"
