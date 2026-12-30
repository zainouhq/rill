#!/usr/bin/env bash
# Puts the checked downloads of all systems together as the files of one release, and signs their checksums, which
# copies of Rill verify before they update themselves. Adds CHANGELOG.md, which they show before an update, and the
# pacman repository that Arch and Omarchy update from:
#   RILL_UPDATE_SIGNING_KEY=FILE RILL_PACKAGE_SIGNING_KEY=FILE scripts/assemble-release.sh LINUX_DIR MACOS_DIR [WINDOWS_DIR] OUT
# The folders are the unpacked artifacts Rill-linux-x86_64, Rill-macos and Rill-windows-x64 of one tag. A release may
# come without the Windows one. The files are the private keys to data/update-key.pem and data/package-key.asc. Run it
# on Arch or Omarchy. Nothing is published.
set -euo pipefail
fail() { echo "assemble-release: $1" >&2; exit 1; }
[[ $# == [34] ]] || fail "usage: scripts/assemble-release.sh LINUX_DIR MACOS_DIR [WINDOWS_DIR] OUT"
key=$(realpath -e "${RILL_UPDATE_SIGNING_KEY:?name the file with the private update key}")
: "${RILL_PACKAGE_SIGNING_KEY:?name the file with the private package key}"
RILL_PACKAGE_SIGNING_KEY=$(realpath -e "$RILL_PACKAGE_SIGNING_KEY")
public=${RILL_UPDATE_KEY_FILE:-$(cd "$(dirname "$0")/.." && pwd)/data/update-key.pem}
scripts=$(cd "$(dirname "$0")" && pwd)
linux=$(realpath -e "$1")
macos=$(realpath -e "$2")
windows=()
[[ $# == 3 ]] || windows=("$(realpath -e "$3")")
[[ ! -e ${!#} ]] || fail "${!#} exists"
openssl pkey -in "$key" -pubout | cmp -s - "$public" || fail "this is not the key that Rill knows"

# shellcheck source=scripts/linux-downloads.bash
. "$(dirname "$0")/linux-downloads.bash"
linux_downloads "$linux"
(cd "$macos" && sha256sum --quiet --strict -c SHA256SUMS-macos) || fail "the macOS downloads do not match their checksums"
mac=$(cut -c67- "$macos/SHA256SUMS-macos" | LC_ALL=C sort)
for processor in arm64 universal x86_64; do
    dmg=Rill-$version-macos-$processor
    grep -qxF "$dmg.dmg" <<< "$mac" || fail "the macOS downloads lack $dmg.dmg"
    mac=$(grep -vxF "$dmg.dmg" <<< "$mac" || true)
    patches=$(grep -xE "${dmg//./\\.}-from-[0-9]+\.[0-9]+\.[0-9]+\.patch" <<< "$mac" || true)
    [[ $(grep -c . <<< "$patches") -le 1 ]] || fail "expected one patch, not: $patches"
    [[ -z $patches ]] || mac=$(grep -vxF "$patches" <<< "$mac" || true)
done
[[ -z $mac ]] || fail "expected only the DMGs of version $version and their patches, not: $mac"
for dir in "${windows[@]}"; do
    (cd "$dir" && sha256sum --quiet --strict -c SHA256SUMS-windows) || fail "the Windows download does not match its checksum"
    setup=$(cut -c67- "$dir/SHA256SUMS-windows")
    [[ $setup == "Rill-$version-windows-x64.exe" ]] || fail "expected only Rill-$version-windows-x64.exe, not: $setup"
done

changelog=$scripts/../CHANGELOG.md
newest=$(sed -n '/^## /{p;q}' "$changelog")
[[ $newest == "## $version" ]] || fail "CHANGELOG.md begins with '$newest', not '## $version'"

out=$(realpath -m "${!#}")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/release"
find "$linux" "$macos" "${windows[@]}" -maxdepth 1 -type f ! -name 'SHA256SUMS*' -exec cp -t "$work/release" {} +
cd "$work/release"
sha256sum -- * > ../SHA256SUMS
mv ../SHA256SUMS .
# Every file of the sets is there and unchanged.
cat "$linux/SHA256SUMS" "$macos/SHA256SUMS-macos" "${windows[@]/%//SHA256SUMS-windows}" | LC_ALL=C sort | cmp -s - <(LC_ALL=C sort SHA256SUMS) ||
    fail "the folders hold other files than their checksums name"
# shellcheck disable=SC2154 # linux_downloads sets package
"$scripts/pacman-repo.sh" "$package" .
cp "$changelog" CHANGELOG.md
rm SHA256SUMS
sha256sum -- * > ../SHA256SUMS
mv ../SHA256SUMS .
openssl pkeyutl -sign -rawin -inkey "$key" -in SHA256SUMS -out SHA256SUMS.sig
openssl pkeyutl -verify -rawin -pubin -inkey "$public" -in SHA256SUMS -sigfile SHA256SUMS.sig >/dev/null
mkdir -p "$(dirname "$out")"
mv "$work/release" "$out"
echo "Release $version in $out:"
cat "$out/SHA256SUMS"
