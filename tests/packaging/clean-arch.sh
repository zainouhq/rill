#!/usr/bin/env bash
# Installs the downloaded package in a clean Arch container and uses it. Run by scripts/verify-downloads.sh.
set -Eeuo pipefail
trap 'echo "clean-arch: line $LINENO failed" >&2' ERR
cd /check
# The image is a dated snapshot. Install on today's Arch, as a user would.
pacman -Sy --noconfirm --noprogressbar --needed archlinux-keyring
pacman -Su --noconfirm --noprogressbar >/dev/null
if pacman -Qq | grep -E '^qt[56]?-'; then echo "This container already has Qt" >&2; exit 1; fi
pacman -U --noconfirm --noprogressbar downloads/*.pkg.tar.zst >/dev/null
useradd --create-home reader

# With nothing but the package's own dependencies, no library is missing and the window loads.
for binary in /usr/bin/rill /usr/lib/rill/rill-browser-host; do
    test -x "$binary"
    libraries=$(ldd "$binary")
    if grep 'not found' <<< "$libraries"; then echo "$binary misses a library" >&2; exit 1; fi
done
bash packaging/first-start.sh /usr/bin/rill
# This image's pacman leaves license files out, so look for them in the package.
for license in LICENSE Readability-LICENSE.md; do
    [[ -n $(bsdtar -xOf downloads/*.pkg.tar.zst "usr/share/licenses/rill-reader/$license") ]]
done

# Start what the desktop entry starts.
launcher=$(sed -n 's/^Exec=\([^ ]*\).*/\1/p' /usr/share/applications/rill.desktop | head -1)
app=$(command -v "$launcher")
[[ $app -ef /usr/bin/rill ]]
pacman -S --noconfirm --noprogressbar --needed xorg-server-xvfb xdotool python >/dev/null
runuser -u reader -- python3 -B packaging/tst_desktop.py "$app" /check/nested.opml /check/v7.db /check/screenshots
