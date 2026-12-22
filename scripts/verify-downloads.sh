#!/usr/bin/env bash
# Checks a finished set of downloads by using it: scripts/verify-downloads.sh [DIR] [SCREENSHOT_DIR]
# DIR (default build/downloads) can be what scripts/collect-downloads.sh wrote or an unpacked Forgejo artifact.
# The package is installed in a clean Arch container and the AppImage runs in an Ubuntu one without Qt. Runs
# outside those containers with rootless Podman or Docker, and copies files instead of mounting them, because
# the Forgejo runner cannot mount its checkout.
set -euo pipefail
cd "$(dirname "$0")/.."
downloads=$(realpath "${1:-build/downloads}")
screenshots=${2:-}
engine=${CONTAINER_ENGINE:-$(command -v podman || command -v docker)}
arch_image=docker.io/library/archlinux:base-20261220.0.641360
ubuntu_image=docker.io/library/ubuntu:24.04
fail() { echo "verify-downloads: $1" >&2; exit 1; }

# Exactly the files a release offers, each with a checksum that matches.
(cd "$downloads" && sha256sum --strict -c SHA256SUMS) || fail "the checksums do not match"
listed=$(cut -c67- "$downloads/SHA256SUMS" | LC_ALL=C sort)
present=$(find "$downloads" -mindepth 1 -printf '%P\n' | grep -vx SHA256SUMS | LC_ALL=C sort)
[[ $listed == "$present" ]] || fail "SHA256SUMS does not list exactly the files beside it"
appimage=$(grep -xE 'Rill-[0-9.]+-x86_64\.AppImage' <<< "$listed") || fail "there is no AppImage"
package=$(grep -xE 'rill-reader-[0-9.]+\.r[0-9]+\.g[0-9a-f]+-[0-9]+-x86_64\.pkg\.tar\.zst' <<< "$listed") || fail "there is no Arch package"
version=${appimage#Rill-}
[[ $package == "rill-reader-${version%-x86_64.AppImage}.r"* ]] || fail "$appimage and $package are different versions"
expected=$(printf '%s\n' "$appimage" "$package" LICENSE-{Qt-GPL-3,Qt-LGPL-3,Readability,Rill}.txt | LC_ALL=C sort)
[[ $listed == "$expected" ]] || fail "expected these files: $expected"

work=$(mktemp -d)
declare -A containers=() pids=()
cleanup() {
    [[ ${#containers[@]} == 0 ]] || "$engine" rm -f "${containers[@]}" >/dev/null 2>&1 || true
    rm -rf "$work"
}
trap cleanup EXIT

mkdir -p "$work/check/downloads" "$work/check/screenshots"
cp -r tests/packaging tests/fixtures/opml/nested.opml tests/fixtures/library/v7.db "$work/check/"
cp "$downloads/$appimage" "$downloads/$package" "$work/check/downloads/"
chmod -R a+rX "$work/check"
chmod 777 "$work/check/screenshots"

for name in arch appimage; do
    [[ $name == arch ]] && image=$arch_image || image=$ubuntu_image
    # The timeout ends the container even if this script is killed.
    # shellcheck disable=SC2086 # extra options, several words on purpose
    id=$("$engine" create ${VERIFY_CREATE_OPTIONS:-} "$image" timeout 1800 bash /check/packaging/clean-$name.sh)
    containers[$name]=$id
    "$engine" cp "$work/check" "$id:/check"
done
for name in arch appimage; do
    "$engine" start -a "${containers[$name]}" > "$work/$name.log" 2>&1 &
    pids[$name]=$!
done
failed=()
for name in arch appimage; do
    wait "${pids[$name]}" || failed+=("$name")
    if [[ -n $screenshots ]]; then
        mkdir -p "$screenshots/$name"
        "$engine" cp "${containers[$name]}:/check/screenshots/." "$screenshots/$name/" || true
    fi
    sed "s/^/[$name] /" "$work/$name.log"
done
[[ ${#failed[@]} == 0 ]] || fail "these downloads failed their checks: ${failed[*]}"
echo "verify-downloads: $appimage and $package work in clean containers"
