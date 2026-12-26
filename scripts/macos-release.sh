#!/usr/bin/env bash
# Builds the macOS downloads that a release offers, in build/macos/dist: signed and notarized DMGs for Apple silicon,
# for Intel and, for copies of 0.1.0 to update to, for both, with their checksums. SIGN_IDENTITY names the Developer ID
# certificate and NOTARY_PROFILE the notarytool credentials, both in this user's keychain. Written for macOS's stock
# bash 3.2.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${SIGN_IDENTITY:?a release needs a Developer ID Application identity}"
: "${NOTARY_PROFILE:?a release needs a notarytool profile}"
fail() { echo "macos-release: $1" >&2; exit 1; }
arch -x86_64 /usr/bin/true 2>/dev/null ||
    fail "install Rosetta to check the Intel half (softwareupdate --install-rosetta)"
build=$PWD/build/macos
qt=${RILL_MACOS_QT:-$HOME/Library/Caches/rill-macos-qt}
minimum=14.4

rm -rf "$build"
scripts/macos-qt.sh "$qt"
flags="-DRILL_UPDATES=ON -DCMAKE_OSX_DEPLOYMENT_TARGET=$minimum '-DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local'"
# This Qt lacks parts that Homebrew's has, so test with it. The QML tests open windows and take the keyboard, which
# someone may be using on this Mac.
make test TEST_DIR="$build/tests" QT_PREFIX="$qt" CMAKE_FLAGS="$flags" CTEST_FLAGS="--label-exclude qml"
make deploy BUILD_DIR="$build" QT_PREFIX="$qt" MACDEPLOYQT="$qt/bin/macdeployqt" \
    CMAKE_FLAGS="$flags '-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64'" \
    EXTRA_LIBRARIES="'$qt/lib/libcrypto.3.dylib' '$qt/lib/libssl.3.dylib'"
version=$(plutil -extract CFBundleShortVersionString raw "$build/dmg/Rill.app/Contents/Info.plist")
mkdir "$build/dist"

notarized() {     # notarized WHAT SPCTL_ARGUMENTS...
    local what=$1 answer
    shift
    answer=$(spctl --assess --verbose=2 "$@" 2>&1) || fail "Gatekeeper refuses $what: $answer"
    grep -Fxq 'source=Notarized Developer ID' <<< "$answer" || fail "$what is not notarized: $answer"
}
# Not a temporary folder: apps that start from one print a sandbox message, which the command-line test would find.
work=$build/check
mounted=false
cleanup() {
    if $mounted; then hdiutil detach -quiet "$work/image" || return 1; fi
    rm -rf "$work"
}
trap cleanup EXIT

# Use a finished image as someone who downloads it would.
check() {     # check DMG MOST_MB PROCESSOR...
    local dmg=$1 most=$2 processors app file
    shift 2
    processors=$*
    rm -rf "$work"
    mkdir "$work"
    codesign --verify --strict "$dmg"
    xcrun stapler validate "$dmg"
    notarized "the DMG" --type open --context context:primary-signature "$dmg"
    mkdir "$work/image"
    hdiutil attach -quiet -readonly -nobrowse -mountpoint "$work/image" "$dmg"
    mounted=true
    [ "$(readlink "$work/image/Applications")" = /Applications ] || fail "the DMG has no Applications shortcut"
    ditto "$work/image/Rill.app" "$work/Rill.app"
    hdiutil detach -quiet "$work/image"
    mounted=false
    app=$work/Rill.app
    codesign --verify --deep --strict --all-architectures "$app"
    notarized "Rill.app" --type execute "$app"
    xcrun stapler validate "$app"
    [ "$(plutil -extract LSMinimumSystemVersion raw "$app/Contents/Info.plist")" = "$minimum" ] ||
        fail "Rill.app does not say that it needs macOS $minimum"
    for license in LICENSE zstd/LICENSE Monocypher/LICENCE.md OpenSSL/LICENSE.txt Readability/LICENSE.md Qt/NOTICE.txt Qt/LICENSE-LGPL-3.txt Qt/LICENSE-GPL-3.txt; do
        [ -s "$app/Contents/Resources/licenses/$license" ] || fail "Rill.app lacks the license $license"
    done
    # Qt goes without these silently: no WebP images, and no TLS 1.3.
    for part in PlugIns/imageformats/libqwebp.dylib PlugIns/tls/libqopensslbackend.dylib \
        Frameworks/libssl.3.dylib Frameworks/libcrypto.3.dylib; do
        [ -e "$app/Contents/$part" ] || fail "Rill.app lacks $part"
    done

    # Every binary runs on exactly these processors and the oldest macOS, finds its libraries in the app, and loads
    # nothing from this Mac's own folders.
    binaries=0
    bundled=0
    while IFS= read -r -d '' file; do
        case $(file -b "$file") in *Mach-O*) ;; *) continue ;; esac
        binaries=$((binaries + 1))
        [ "$(lipo -archs "$file" | tr ' ' '\n' | sort | xargs)" = "$processors" ] || fail "$file is not for $processors"
        commands=$(otool -arch all -l "$file")
        newest=$(awk '$1 == "minos" { split($2, v, "."); n = v[1] * 100 + v[2]; if (n > max) { max = n; name = $2 } }
            END { print max + 0, name }' <<< "$commands")
        [ "${newest%% *}" -gt 0 ] && [ "${newest%% *}" -le $((${minimum%.*} * 100 + ${minimum#*.})) ] ||
            fail "$file needs macOS ${newest#* }"
        libraries=$(awk '$1 == "cmd" { load = $2 }
            load ~ /DYLIB$/ && load != "LC_ID_DYLIB" && $1 == "name" { print $2 }' <<< "$commands")
        folders=$(awk '$1 == "cmd" { load = $2 } load == "LC_RPATH" && $1 == "path" { print $2 }' <<< "$commands")
        outside=$(grep -vE '^(@|/usr/lib/|/System/Library/|$)' <<< "$libraries"$'\n'"$folders" || true)
        [ -z "$outside" ] || fail "$file looks for libraries in $outside"
        while IFS= read -r library; do
            case $library in
                @rpath/*) found=$app/Contents/Frameworks/${library#@rpath/} ;;
                @loader_path/*) found=$(dirname "$file")/${library#@loader_path/} ;;
                @executable_path/*) found=$app/Contents/MacOS/${library#@executable_path/} ;;
                *) continue ;;
            esac
            [ -e "$found" ] || fail "$file needs $library, which is not in Rill.app"
            bundled=$((bundled + 1))
        done <<< "$libraries"
    done < <(find "$app" -type f -print0)
    [ "$binaries" -gt 50 ] && [ "$bundled" -gt "$binaries" ] ||
        fail "found only $binaries binaries that load $bundled bundled libraries in Rill.app"
    # Most of it is the browser engine. A new Qt may bring back what scripts/macos-slim.sh leaves out.
    size=$(($(du -sk "$app" | cut -f1) / 1024))
    [ "$size" -le "$most" ] || fail "Rill.app takes $size MB"
    echo "macos-release: $binaries binaries support $processors and macOS $minimum in $size MB"

    # The packaged app answers queries, imports feeds and extracts an article with its own WebEngine.
    # Part of the test runs it without a window. The app has no plugin for that and loads only what the same team signed.
    mkdir "$work/platforms"
    cp "$qt/plugins/platforms/libqoffscreen.dylib" "$work/platforms/"
    codesign --force --sign "$SIGN_IDENTITY" "$work/platforms/libqoffscreen.dylib"
    export QT_QPA_PLATFORM_PLUGIN_PATH=$work/platforms
    for processor in $processors; do
        printf '#!/bin/sh\nexec arch -%s "%s" "$@"\n' "$processor" "$app/Contents/MacOS/Rill" > "$work/rill"
        chmod +x "$work/rill"
        bash tests/app/tst_cli.sh "$work/rill" tests/fixtures/opml/nested.opml
    done
}

for download in "arm64 340 arm64" "x86_64 410 x86_64" "universal 700 arm64 x86_64"; do
    read -r name most processors <<< "$download"
    stage=$build/$name
    dmg=$build/dist/Rill-$version-macos-$name.dmg
    mkdir "$stage"
    ditto "$build/dmg/Rill.app" "$stage/Rill.app"
    scripts/macos-slim.sh "$stage/Rill.app" "$name"
    scripts/macos-dmg.sh "$stage" "$dmg" "$version"
    # shellcheck disable=SC2086 # one or two words
    check "$dmg" "$most" $processors
    # How installed copies of the published version get this one.
    scripts/update-patch.sh "$build/src/app/update/rill-patch" "$dmg" "$build/dist"
    rm -rf "$stage"
done
(cd "$build/dist" && shasum -a 256 -- *.* > SHA256SUMS-macos && cat SHA256SUMS-macos)
