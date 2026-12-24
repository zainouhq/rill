#!/usr/bin/env bash
# Puts Qt's own macOS kit for the release build, and OpenSSL for it, in DIR: scripts/macos-qt.sh DIR
# It runs on Apple silicon and Intel from macOS 14.4 on. Homebrew's Qt runs only on the processor and about
# the macOS version of the Mac it was installed on. Keep the version in step with
# scripts/appimage-builder.Containerfile. Written for macOS's stock bash 3.2.
set -euo pipefail
script=$(cd "$(dirname "$0")" && pwd)/$(basename "$0")
dir=${1:?usage: scripts/macos-qt.sh DIR}
stamp=$(shasum -a 256 < "$script" | cut -c1-64)
if [ "$(cat "$dir/.rill-kit" 2>/dev/null)" = "$stamp" ]; then exit 0; fi
if [ -e "$dir" ] && [ ! -e "$dir/.rill-kit" ]; then
    echo "macos-qt: $dir exists and is not a kit from this script" >&2
    exit 1
fi

mkdir -p "$(dirname "$dir")"
work=$(mktemp -d "$dir.XXXXXX")
trap 'rm -rf "$work"' EXIT
fetch() {
    curl -fsSL --retry 3 -o "$work/module.7z" "https://download.qt.io/online/qtsdkrepository/mac_x64/$1"
    echo "$2  $work/module.7z" | shasum -a 256 -c -
    tar -xf "$work/module.7z" -C "$work/kit"
    rm "$work/module.7z"
}
mkdir "$work/kit"
base=desktop/qt6_6121/qt6_6121/qt.qt6.6121
kit=clang_64/6.12.1-0-202611180803
suffix=-MacOS-MacOS_26-Clang-MacOS-MacOS_26-X86_64-ARM64.7z
fetch "$base.${kit}qtbase$suffix" e62976c77ce878b1aa04eac204a5e77eafe08cba7aae7fbf545f00b7df12978c
fetch "$base.${kit}qtdeclarative$suffix" 08f53c1a370e2f86f9bc5f7c6b4987b385069f1573fc20555208b54040415106
fetch "$base.${kit}qtsvg$suffix" ea786535052c13deea2a54124572df363a5c29d4de0908995f13ce2130df3860
fetch "$base.${kit}qttranslations$suffix" 9a7ad0eafc1d81580d1bf13cbc722560a850f3fb266bee04dcafb4dea9219bd9
fetch "$base.addons.qtimageformats.${kit}qtimageformats$suffix" 3fb74cea5f8105f023082ddc0e4b62e6be5225cc431eab5a0c224f5a061cabd4
fetch "$base.addons.qtpositioning.${kit}qtpositioning$suffix" 9ffe81bf5a0d31a3f39f87a2421a3fa32c33a2b5f464b6f4c6769094412f96c2
fetch "$base.addons.qtwebchannel.${kit}qtwebchannel$suffix" 3aeb0d60f800081a493fdeaaa5bc556a13ad305c744d6815e2e1089b643e0485
fetch "$base.addons.qtshadertools.${kit}qtshadertools$suffix" d60e2e4791fdbaba2a0484c946e4ac8645caec71182252739f93b064ad1ede54
fetch "extensions/qtwebengine/6121/61401/clang_64/extensions.qtwebengine.6121.61401.clang_64/6.12.1-0-202612090532qtwebengine$suffix" 87f4f6d6b2bd9bba7e991ab6bd28bc7c44c7fd81168fbb684098f91739dff407
# macdeployqt bundles every SQL driver and position source it finds. Rill uses none of these, and they need libraries
# that are not in the kit.
find "$work/kit/plugins/sqldrivers" -type f ! -name libqsqlite.dylib -delete
find "$work/kit/lib/cmake/Qt6Sql" -name 'Qt6Q*DriverPlugin*' ! -name 'Qt6QSQLiteDriverPlugin*' -delete
rm "$work/kit/plugins/position/libqtposition_nmea.dylib" "$work/kit/lib/cmake/Qt6Positioning/"*NmeaPlugin*

# Without OpenSSL this Qt falls back on Apple's Secure Transport, which knows no TLS 1.3. Qt looks for these two names
# in the app and beside its own libraries. 3.5 gets security fixes until April 2030.
version=3.5.10
curl -fsSL --retry 3 -o "$work/openssl.tar.gz" \
    "https://github.com/openssl/openssl/releases/download/openssl-$version/openssl-$version.tar.gz"
echo "809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03  $work/openssl.tar.gz" | shasum -a 256 -c -
for processor in arm64 x86_64; do
    mkdir "$work/$processor"
    tar -xf "$work/openssl.tar.gz" -C "$work/$processor" --strip-components 1
    # It reads its configuration from the prefix, where nothing exists.
    (cd "$work/$processor" && ./Configure "darwin64-$processor-cc" shared no-module no-apps no-docs no-tests \
        --prefix=/var/empty --openssldir=/var/empty -mmacosx-version-min=14.4 &&
        make -j "$(sysctl -n hw.ncpu)" build_libs) > "$work/openssl.log" 2>&1 ||
        { tail -30 "$work/openssl.log" >&2; exit 1; }
done
for name in libcrypto.3.dylib libssl.3.dylib; do
    library=$work/kit/lib/$name
    lipo -create "$work/arm64/$name" "$work/x86_64/$name" -output "$library"
    install_name_tool -id "@rpath/$name" -change /var/empty/lib/libcrypto.3.dylib @rpath/libcrypto.3.dylib "$library"
    codesign --force --sign - "$library"
done
echo "$stamp" > "$work/kit/.rill-kit"
rm -rf "$dir"
mv "$work/kit" "$dir"
