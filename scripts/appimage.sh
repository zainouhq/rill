#!/usr/bin/env bash
# Run inside scripts/appimage-builder.Containerfile, locally or on Forgejo.
set -euo pipefail
cd "$(dirname "$0")/.."
build=$PWD/build/appimage
appdir=$build/Rill.AppDir
dist=$build/dist
tools=/opt/appimage
if [[ ! -x "$tools/squashfs-root/AppRun" || ! -s "$tools/runtime" ]]; then
    echo "Run this script in the AppImage builder as described in docs/building.md" >&2
    exit 1
fi
# Nothing of an earlier build may pass for this one if it fails.
rm -rf "$dist" "$build/commit"
# For scripts/collect-downloads.sh, which puts only builds of one commit together. Uncommitted changes match none.
commit=
if changes=$(git status --porcelain 2>/dev/null) && [[ -z $changes ]]; then commit=$(git rev-parse HEAD); fi
: "${CMAKE_BUILD_PARALLEL_LEVEL:=2}"
export CMAKE_BUILD_PARALLEL_LEVEL

cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DRILL_BUILD_TESTS=ON -DRILL_BUNDLE_QT=ON -DRILL_UPDATES=ON -DCMAKE_INSTALL_LIBDIR=lib
cmake --build "$build"
ctest --test-dir "$build" --output-on-failure --no-tests=error

rm -rf "$appdir"
mkdir -p "$dist"
cmake --install "$build" --prefix "$appdir/usr"

# Qt writes an absolute staging path for the WebEngine child. Its prefix
# relative to libexec is the same as the application's relative to bin.
cp "$appdir/usr/bin/qt.conf" "$appdir/usr/libexec/qt.conf"
# Leave out what Rill never uses, as scripts/macos-slim.sh does. A name that a new Qt changes fails the build.
rm "$appdir/usr/resources/qtwebengine_devtools_resources.pak"
# Rill is in English, and so are the engine's own few messages. Sites still see the language of the desktop.
locales=$appdir/usr/translations/qtwebengine_locales
test -s "$locales/en-US.pak"
find "$locales" -type f ! -name en-US.pak -delete
# Qt deploys every style of Qt Quick Controls. Rill uses Basic, and so do Qt's own dialogs in it, whatever style the
# desktop asks for. Fusion stays, as it is what Qt falls back on under Linux.
for style in FluentWinUI3 Imagine Material Universal; do
    rm "$appdir/usr/lib/libQt6QuickControls2$style.so".* "$appdir/usr/lib/libQt6QuickControls2${style}StyleImpl.so".*
    rm -r "$appdir/usr/qml/QtQuick/Controls/$style"
done
install -Dm644 -t "$appdir/usr/share/licenses/Qt" /usr/share/common-licenses/{LGPL-3,GPL-3} third_party/qt/NOTICE.txt
# Qt's Linux kit brings this library.
test -s "$appdir/usr/lib/libicudata.so.73"
install -Dm644 -t "$appdir/usr/share/licenses/icu" third_party/icu/LICENSE
test -x "$appdir/usr/libexec/QtWebEngineProcess"
test -s "$appdir/usr/resources/qtwebengine_resources.pak"
test -s "$appdir/usr/lib/libQt6Svg.so.6"
test -s "$appdir/usr/share/licenses/rill/LICENSE"
test -s "$appdir/usr/share/licenses/zstd/LICENSE"
test -s "$appdir/usr/share/licenses/monocypher/LICENSE"
for platform in wayland xcb offscreen; do
    test -s "$appdir/usr/plugins/platforms/libq$platform.so"
done
# Qt's X11 plugin needs this library, which the Ubuntu 24.04 desktop image lacks. Its own dependencies are there.
install -m644 /usr/lib/x86_64-linux-gnu/libxcb-cursor.so.0 "$appdir/usr/lib/"
install -Dm644 /usr/share/doc/libxcb-cursor0/copyright "$appdir/usr/share/licenses/xcb-util-cursor/LICENSE"
# Starts Rill, or its browser host for install.sh --appimage.
install -m755 data/appimage/AppRun "$appdir/AppRun"
test -x "$appdir/usr/libexec/rill/rill-browser-host"
ln -s usr/share/icons/hicolor/256x256/apps/rill.png "$appdir/rill.png"
# A portable copy doesn't require a separate rill executable on PATH.
sed -i '/^TryExec=/d' "$appdir/usr/share/applications/rill.desktop"
cp "$appdir/usr/share/applications/rill.desktop" "$appdir/rill.desktop"
desktop-file-validate "$appdir/rill.desktop"

version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt")
test -n "$version"
name=Rill-$version-x86_64.AppImage
ARCH=x86_64 VERSION=$version "$tools/squashfs-root/AppRun" --no-appstream \
    --runtime-file "$tools/runtime" "$appdir" "$dist/$name"
chmod +x "$dist/$name"
# The licenses inside the image, as files to offer beside it.
install -m644 "$appdir/usr/share/licenses/rill/LICENSE" "$dist/LICENSE-Rill.txt"
install -m644 "$appdir/usr/share/licenses/rill/Readability-LICENSE.md" "$dist/LICENSE-Readability.txt"
install -m644 "$appdir/usr/share/licenses/xcb-util-cursor/LICENSE" "$dist/LICENSE-xcb-util-cursor.txt"
install -m644 "$appdir/usr/share/licenses/zstd/LICENSE" "$dist/LICENSE-zstd.txt"
install -m644 "$appdir/usr/share/licenses/monocypher/LICENSE" "$dist/LICENSE-Monocypher.txt"
for license in LGPL-3 GPL-3; do
    install -m644 "$appdir/usr/share/licenses/Qt/$license" "$dist/LICENSE-Qt-$license.txt"
done

# Exercise the final image without FUSE or a display. Only the container's
# offscreen smoke test needs Chromium's root-user flags. The CLI script runs
# its first checks through the image, then all its fixture queries from one
# extraction of it.
export APPIMAGE_EXTRACT_AND_RUN=1
timeout 360 bash tests/app/tst_cli.sh "$dist/$name" tests/fixtures/opml/nested.opml
# The browser host inside the image starts with the image's Qt and saves through the image: here it reaches
# Rill, which answers that there is no library.
python3 - "$dist/$name" <<'PY'
import json, os, struct, subprocess, sys, tempfile
body = json.dumps({'version': 1, 'url': 'http://127.0.0.1:9/'}).encode()
db = os.path.join(tempfile.mkdtemp(), 'missing.db')
out = subprocess.run([sys.argv[1], '--browser-host', '--db', db, 'chrome-extension://defnchfghchileojeakfgljbkcclmgco/'],
                     input=struct.pack('=I', len(body)) + body, capture_output=True, timeout=180).stdout
reply = json.loads(out[4:4 + struct.unpack('=I', out[:4])[0]])
assert reply['ok'] is False and reply['error'] == 'failed' and 'No library' in reply['detail'], reply
PY
# Registering from the image names the image itself (AppRun trusts the runtime's APPIMAGE only for its own
# folder), and the registration's uninstall removes it.
registration=$(mktemp -d)
mkdir -p "$registration/.config/chromium"
for args in "--browser chromium" "--uninstall"; do
    # shellcheck disable=SC2086 # two words, on purpose
    HOME=$registration XDG_CONFIG_HOME=$registration/.config XDG_DATA_HOME=$registration/.local/share \
        "$dist/$name" --browser-host-install $args >/dev/null
    if [[ $args != --uninstall ]]; then
        grep -qF "'$dist/$name' '--browser-host'" "$registration/.local/share/rill-browser-host/rill-browser-host" ||
            { echo "The registered launcher does not run this AppImage" >&2; exit 1; }
    fi
done
test ! -e "$registration/.local/share/rill-browser-host"
rm -rf "$registration"
rm -f "$build/preview.png"
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
    QTWEBENGINE_CHROMIUM_FLAGS="--no-sandbox --disable-gpu" \
    OMARCHY_LOOK_SCREENSHOT="$build/preview.png" timeout 30 "$dist/$name"
test -s "$build/preview.png"
# How installed copies of the published version get this one.
scripts/update-patch.sh "$build/src/app/update/rill-patch" "$dist/$name" "$dist"
(cd "$dist" && sha256sum -- * > ../SHA256SUMS && mv ../SHA256SUMS . && sha256sum -c SHA256SUMS)
[[ -z $commit ]] || echo "$commit" > "$build/commit"
