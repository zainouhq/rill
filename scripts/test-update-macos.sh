#!/usr/bin/env bash
# Updates a signed Rill.app from one version to the next through a local server, as docs/building.md describes: the
# download for this Mac's processor, and the universal one, which turns into it. Needs
# SIGN_IDENTITY, the Developer ID certificate that installed copies trust, and a current OpenSSL first on PATH. It
# opens Rill windows for a few minutes. It has a home folder and an update key of its own, and never contacts
# downloads.zainou.com. Written for macOS's stock bash 3.2.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${SIGN_IDENTITY:?updates need a Developer ID Application identity}"
fail() { echo "test-update-macos: $1" >&2; exit 1; }
build=$PWD/build/update-test
qt=${RILL_MACOS_QT:-$HOME/Library/Caches/rill-macos-qt}
scripts/macos-qt.sh "$qt"
# On the volume of the caches folder, where the two apps change places.
work=$(mktemp -d "$HOME/Library/Caches/rill-update-test.XXXXXX")
home=$work/home
stage=$home/Library/Caches/org.rill.Rill/update
app=$work/apps/Rill.app
server= pid=
cleanup() {
    for process in $server $pid; do kill "$process" 2>/dev/null || true; done
    hdiutil detach -quiet -force "$stage/new/image" 2>/dev/null || true
    rm -rf "$work"
}
trap cleanup EXIT
old=90.0.0 new=90.0.1 port=8197
release=$work/site/rill/v$new
processor=x86_64
if [ "$(sysctl -n hw.optional.arm64 2>/dev/null)" = 1 ]; then processor=arm64; fi
file=Rill-$new-macos-$processor.dmg
patch=Rill-$new-macos-$processor-from-$old.patch

mkdir -p "$build" "$release" "$work/apps"
openssl genpkey -algorithm ed25519 -out "$work/key.pem" 2>/dev/null || fail "install a current OpenSSL and put it first on PATH"
openssl genpkey -algorithm ed25519 -out "$work/other.pem"
openssl pkey -in "$work/key.pem" -pubout -out "$build/key.pem"
for version in $old $new; do
    # Runs right after project(), so everything below it sees the other version.
    echo "set(PROJECT_VERSION $version)" > "$build/version.cmake"
    make deploy BUILD_DIR="$build" QT_PREFIX="$qt" MACDEPLOYQT="$qt/bin/macdeployqt" \
        EXTRA_LIBRARIES="'$qt/lib/libcrypto.3.dylib' '$qt/lib/libssl.3.dylib'" \
        CMAKE_FLAGS="-DRILL_UPDATES=ON -DCMAKE_OSX_DEPLOYMENT_TARGET=14.4 '-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64' '-DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local' \
            '-DCMAKE_PROJECT_rill_INCLUDE=$build/version.cmake' '-DRILL_UPDATE_KEY_FILE=$build/key.pem' \
            -DRILL_UPDATE_URL=http://127.0.0.1:$port/rill" > "$work/build.log" 2>&1 || { tail -30 "$work/build.log" >&2; exit 1; }
    for kind in $processor universal; do
        mkdir -p "$work/$version/$kind"
        ditto "$build/dmg/Rill.app" "$work/$version/$kind/Rill.app"
        scripts/macos-slim.sh "$work/$version/$kind/Rill.app" "$kind"
        scripts/macos-sign.sh "$work/$version/$kind/Rill.app" "$SIGN_IDENTITY"
    done
done
hdiutil create -quiet -volname Rill -srcfolder "$work/$new/$processor" -format ULMO "$work/good.dmg"
"$build/src/app/update/rill-patch" make "$work/$old/$processor/Rill.app" "$work/$new/$processor/Rill.app" "$work/good.patch"
ls -l "$work/good.dmg" "$work/good.patch"
python3 -I scripts/update-server.py "$work/site" "$new" "$port" > "$work/port" 2> "$work/requests" &
server=$!

publish() {    # publish KEY DMG [PATCH]
    rm -f "$release"/*
    cp "$2" "$release/$file"
    [ -z "${3:-}" ] || cp "$3" "$release/$patch"
    (cd "$release" && shasum -a 256 -- *.* > "$work/sums" && mv "$work/sums" SHA256SUMS)
    openssl pkeyutl -sign -rawin -inkey "$1" -in "$release/SHA256SUMS" -out "$release/SHA256SUMS.sig"
}
version() { plutil -extract CFBundleShortVersionString raw "$1/Contents/Info.plist"; }
fresh() {     # fresh [KIND]
    rm -rf "$app" "$home"
    mkdir -p "$home/Library/Caches"
    ditto "$work/$old/${1:-$processor}/Rill.app" "$app"
    : > "$work/requests"
}
start() {
    HOME=$home CFFIXED_USER_HOME=$home "$app/Contents/MacOS/Rill" --db "$home/library.db" 2> "$work/errors" &
    pid=$!
}
# Ask this process alone to quit, as the Quit menu item does.
quit() {
    # Just after the start, macOS does not know it as an app yet and loses the request.
    asked() {
        [ "$(osascript -l JavaScript -e "ObjC.import('AppKit'); \$.NSRunningApplication.runningApplicationWithProcessIdentifier($pid).terminate" 2>&1)" = true ]
    }
    until_true asked
    local since=$SECONDS
    for _ in {1..300}; do
        if ! kill -0 "$pid" 2>/dev/null; then pid=; echo "  quit after $((SECONDS - since)) s"; return; fi
        sleep 0.1
    done
    fail "Rill did not quit"
}
until_true() { for _ in {1..900}; do if "$@"; then return; fi; sleep 0.1; done; cat "$work/errors" >&2; fail "waited in vain: $*"; }
updated() {
    [ "$(version "$app")" = "$new" ] || fail "the app is still $(version "$app")"
    codesign --verify --deep --strict "$app"
    # Not a pipe: grep -q leaves early, and with pipefail codesign's broken pipe would count.
    local signer
    signer=$(codesign --display --verbose=2 "$app" 2>&1)
    grep -Fxq 'TeamIdentifier=GVHT3UBJT7' <<< "$signer" || fail "another team signed the app"
    diff -r "$work/$new/$processor/Rill.app" "$app" || fail "the app is not the new one"
    [ "$("$app/Contents/MacOS/Rill" --version)" = "rill $new" ]
}

refused() {
    fresh
    start
    until_true grep -q "Cannot install Rill $new" "$work/errors"
    cat "$work/errors"
    quit
    [ "$(version "$app")" = "$old" ] && [ ! -e "$stage/Rill.app" ] && [ ! -e "$stage/download" ] || fail "not refused: $1"
    echo "Refused: $1"
}
publish "$work/other.pem" "$work/good.dmg" "$work/good.patch"
refused "wrong signature"
publish "$work/key.pem" "$work/good.dmg" "$work/good.patch"
printf x >> "$release/$file"
printf x >> "$release/$patch"
refused "damaged downloads"
# A correctly signed list cannot vouch for an app that Zainou did not sign.
mkdir "$work/adhoc"
ditto "$work/$new/$processor/Rill.app" "$work/adhoc/Rill.app"
codesign --force --sign - "$work/adhoc/Rill.app" 2>/dev/null
hdiutil create -quiet -volname Rill -srcfolder "$work/adhoc" -format UDRO "$work/adhoc.dmg"
"$build/src/app/update/rill-patch" make "$work/$old/$processor/Rill.app" "$work/adhoc/Rill.app" "$work/adhoc.patch"
publish "$work/key.pem" "$work/adhoc.dmg" "$work/adhoc.patch"
refused "app signed by someone else"

for case in patch "whole download" "universal copy"; do
    if [ "$case" = "universal copy" ]; then fresh universal; else fresh; fi
    if [ "$case" = "whole download" ]; then publish "$work/key.pem" "$work/good.dmg"; else publish "$work/key.pem" "$work/good.dmg" "$work/good.patch"; fi
    # As if Rill had been killed while it copied the new app.
    mkdir -p "$stage/new/image"
    hdiutil attach -quiet -nobrowse -readonly -mountpoint "$stage/new/image" "$work/good.dmg"
    start
    until_true test -d "$stage/Rill.app"
    sleep 1
    [ "$(version "$app")" = "$old" ] || fail "the app changed while it was running"
    if grep -qF "$stage" <<< "$(mount)"; then fail "the disk image is still mounted"; fi
    if [ "$case" = patch ] && grep -q "$file " "$work/requests"; then fail "the patch was not enough"; fi
    if [ "$case" = "universal copy" ] && grep -q "$patch " "$work/requests"; then fail "tried a patch for another app"; fi
    quit
    updated
    start
    gone() { [ ! -e "$stage/Rill.app" ]; }
    until_true gone
    quit
    updated
    echo "Updated on quitting: $case"
done

# A version that was ready when Rill crashed is installed later without another download.
fresh
publish "$work/key.pem" "$work/good.dmg" "$work/good.patch"
start
until_true test -d "$stage/Rill.app"
sleep 1
kill -KILL "$pid"
wait "$pid" 2>/dev/null || true
: > "$work/requests"
start
sleep 8
quit
updated
if grep -qE "$file |$patch " "$work/requests"; then fail "downloaded again after a crash"; fi
echo "test-update-macos: updated from $old to $new"
