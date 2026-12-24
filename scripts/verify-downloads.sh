#!/usr/bin/env bash
# Checks a finished set of downloads by using it: scripts/verify-downloads.sh [DIR] [SCREENSHOT_DIR]
# DIR (default build/downloads) can be what scripts/collect-downloads.sh wrote or an unpacked Forgejo artifact.
# The package is installed in a clean Arch container and the AppImage runs in an Ubuntu one without Qt. Runs
# outside those containers with rootless Podman or Docker. Files go in and screenshots come out as tar streams,
# because the Forgejo runner cannot mount its checkout.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
downloads=$(realpath "${1:-$root/build/downloads}")
screenshots=${2:+$(realpath -m "$2")}
cd "$root"
engine=${CONTAINER_ENGINE:-$(command -v podman || command -v docker)} || { echo "Install Podman or Docker" >&2; exit 1; }
arch_image=docker.io/library/archlinux:base-20261220.0.641360
ubuntu_image=docker.io/library/ubuntu:24.04
fail() { echo "verify-downloads: $1" >&2; exit 1; }

# shellcheck source=scripts/linux-downloads.bash
. scripts/linux-downloads.bash
linux_downloads "$downloads"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/downloads"
cp -r tests/packaging tests/fixtures/opml/nested.opml tests/fixtures/library/v7.db "$work/"
cp "$downloads/$appimage" "$downloads/$package" "$work/downloads/"

# If a cancelled run kills this script, the containers stop at the timeout, or when the next run removes them by
# their label.
check() {     # check NAME IMAGE
    # shellcheck disable=SC2016 # expands in the container
    tar -C "$work" --owner=0 --group=0 --mode=a+rX -cf - packaging nested.opml v7.db downloads |
        "$engine" run --rm -i --label rill-downloads "$2" timeout 1800 bash -euc '
            exec 3>&1 >&2
            mkdir -p /check/screenshots && chmod 777 /check/screenshots && tar -C /check -xf -
            status=0
            bash "/check/packaging/clean-$1.sh" </dev/null || status=$?
            tar -C /check/screenshots -cf - . >&3
            exit "$status"' - "$1" > "$work/$1.tar" 2> "$work/$1.log"
}
check arch "$arch_image" & arch=$!
check appimage "$ubuntu_image" & ubuntu=$!
failed=
wait "$arch" || failed+=" arch"
wait "$ubuntu" || failed+=" appimage"
for name in arch appimage; do
    sed "s/^/[$name] /" "$work/$name.log"
    if [[ -n $screenshots && -s $work/$name.tar ]]; then
        mkdir -p "$screenshots/$name"
        tar -C "$screenshots/$name" -xf "$work/$name.tar"
    fi
done
[[ -z $failed ]] || fail "these downloads failed their checks:$failed"
echo "verify-downloads: $appimage and $package work in clean containers"
