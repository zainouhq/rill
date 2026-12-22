#!/usr/bin/env bash
# Puts the results of scripts/appimage.sh and scripts/arch-package.sh together in build/downloads as one set
# of files, with one SHA256SUMS for all of them. Refuses builds of different commits.
set -euo pipefail
cd "$(dirname "$0")/.."
fail() { echo "collect-downloads: $1" >&2; exit 1; }
out=build/downloads
# An older set must not pass for this one if it is refused.
rm -rf "$out"

for part in appimage arch; do
    [[ -s build/$part/dist/SHA256SUMS ]] || fail "build/$part/dist has no finished build"
    (cd "build/$part/dist" && sha256sum --quiet --strict -c SHA256SUMS) || fail "build/$part/dist does not match its SHA256SUMS"
    [[ -s build/$part/commit ]] || fail "build/$part was built from uncommitted changes or a linked worktree, so it matches no commit"
done
commit=$(<build/appimage/commit)
[[ $commit == "$(<build/arch/commit)" ]] || fail "the AppImage is from $commit and the Arch package from $(<build/arch/commit)"

mkdir -p "$out"
for part in appimage arch; do
    find "build/$part/dist" -type f ! -name SHA256SUMS -exec cp -t "$out" {} +
done
# Written outside the folder first, so the glob does not list it.
(cd "$out" && sha256sum -- * > ../SHA256SUMS)
mv build/SHA256SUMS "$out/"
echo "Downloads of $commit in $out:"
cat "$out/SHA256SUMS"
