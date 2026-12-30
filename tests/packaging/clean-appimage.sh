#!/usr/bin/env bash
# Runs the downloaded AppImage in a clean Ubuntu container without Qt. Run by scripts/verify-downloads.sh.
set -Eeuo pipefail
trap 'echo "clean-appimage: line $LINENO failed" >&2' ERR
cd /check
no_qt() {      # apart from the AppImage's own, while it runs extracted
    if find / -xdev \( -path /proc -o -path /sys -o -path '/tmp/appimage_extracted_*' \) -prune -o -name 'libQt[56]*' -print | grep .; then
        echo "This container has a Qt of its own" >&2
        exit 1
    fi
}

# What a desktop provides and the AppImage therefore leaves out: the C++ runtime, the X11 and Wayland client
# libraries, the graphics and sound interfaces, fonts, NSS, D-Bus and Kerberos. Every package here is on the
# Ubuntu 24.04 desktop image. libxcb-cursor0 is not, so the AppImage has to bring that library.
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends \
    libstdc++6 libglib2.0-0t64 libdbus-1-3 libfontconfig1 libfreetype6 fonts-dejavu-core \
    libegl1 libgl1 libgl1-mesa-dri libgbm1 libdrm2 libasound2t64 libnss3 libnspr4 libgssapi-krb5-2 \
    libwayland-client0 libwayland-cursor0 libwayland-egl1 libxkbcommon0 libxkbcommon-x11-0 libxkbfile1 \
    libx11-xcb1 libxcb-icccm4 libxcb-image0 libxcb-keysyms1 libxcb-randr0 libxcb-render-util0 \
    libxcb-shape0 libxcb-xkb1 libxcomposite1 libxdamage1 libxfixes3 libxrandr2 libxtst6 >/dev/null
no_qt
useradd --create-home reader
app=$(echo /check/downloads/Rill-*.AppImage)
install -m755 "$app" /home/reader/
app=/home/reader/${app##*/}
# Test this file, not the published version that it would become.
runuser -u reader -- sh -c 'mkdir -p ~/.config/rill && printf "[updates]\nautomatic=false\n" > ~/.config/rill/rill.conf'
export APPIMAGE_EXTRACT_AND_RUN=1       # a container has no FUSE
export NO_CLEANUP=1                     # a command that ends must not delete the files of the open window

# No library is missing, checked before the test tools bring X11 libraries of their own.
unpacked=$(mktemp -d)
(cd "$unpacked" && "$app" --appimage-extract >/dev/null)
for binary in bin/rill libexec/QtWebEngineProcess libexec/rill/rill-browser-host plugins/platforms/libq{xcb,wayland,offscreen}.so; do
    test -e "$unpacked/squashfs-root/usr/$binary"
    libraries=$(ldd "$unpacked/squashfs-root/usr/$binary")
    if grep 'not found' <<< "$libraries"; then echo "$binary misses a library" >&2; exit 1; fi
done
rm -rf "$unpacked"
bash packaging/first-start.sh "$app"

apt-get install -y -qq --no-install-recommends xvfb xdotool python3 >/dev/null
no_qt
# In another language than the only one of Chromium's that the AppImage has. first-start.sh used the default.
runuser -u reader -- env LANG=de_DE.UTF-8 LC_ALL=de_DE.UTF-8 python3 -B packaging/tst_desktop.py "$app" /check/nested.opml /check/v7.db /check/screenshots
