#!/usr/bin/env bash
# Checks that an incomplete, mixed or broken set of downloads is refused. Stands in for the container engine, so
# it needs no builds: the real checks run in scripts/verify-downloads.sh.
set -euo pipefail
source=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir -p "$work/scripts" "$work/tests"
cp "$source"/scripts/{collect-downloads.sh,verify-downloads.sh,linux-downloads.bash} "$work/scripts/"
cp -r "$source/tests/packaging" "$source/tests/fixtures" "$work/tests/"
cd "$work"

# The engine takes the files, fails the container named in $broken and returns no screenshots.
cat > engine <<'E'
#!/usr/bin/env bash
[[ $(tar -tf -) == *downloads/Rill-*.AppImage* ]] || exit 9
[[ $* == *archlinux* ]] && name=arch || name=appimage
echo "ran $name" >&2
[[ $name != "${broken:-}" ]]
E
chmod +x engine
export CONTAINER_ENGINE=$work/engine

package=rill-reader-0.1.0.r7.gabc1234-1-x86_64.pkg.tar.zst
sums() { (cd "$1" && rm -f SHA256SUMS && sha256sum -- * > ../sums && mv ../sums SHA256SUMS); }
builds() {
    rm -rf build
    mkdir -p build/{appimage,arch}/dist
    for file in Rill-0.1.0-x86_64.AppImage LICENSE-{Monocypher,Rill,Readability,Qt-LGPL-3,Qt-GPL-3,xcb-util-cursor,zstd}.txt; do
        echo "$file" > "build/appimage/dist/$file"
    done
    echo package > "build/arch/dist/$package"
    echo abc1234 | tee build/appimage/commit > build/arch/commit
    sums build/appimage/dist
    sums build/arch/dist
}
expect() {     # expect STATUS MESSAGE COMMAND...
    local expected=$1 message=$2 status=0 output
    shift 2
    output=$("$@" 2>&1) || status=$?
    if [[ $status != "$expected" || $output != *"$message"* ]]; then
        printf 'tst_downloads: expected %s and "%s", got %s:\n%s\n' "$expected" "$message" "$status" "$output" >&2
        exit 1
    fi
}

builds
expect 0 "Downloads of abc1234" scripts/collect-downloads.sh
[[ $(find build/downloads -type f | wc -l) == 10 && $(wc -l < build/downloads/SHA256SUMS) == 9 ]]
expect 0 "work in clean containers" scripts/verify-downloads.sh
(cd build && expect 0 "work in clean containers" ../scripts/verify-downloads.sh downloads)
# Either container failing fails the set, and the other's result is still shown.
expect 1 "ran appimage" env broken=arch scripts/verify-downloads.sh
expect 1 "failed their checks: arch" env broken=arch scripts/verify-downloads.sh
expect 1 "failed their checks: appimage" env broken=appimage scripts/verify-downloads.sh

# A patch belongs to the set, unless it is for another version.
echo patch > build/downloads/Rill-0.1.0-x86_64-from-0.0.9.patch
sums build/downloads
expect 0 "work in clean containers" scripts/verify-downloads.sh
mv build/downloads/Rill-0.1.{0-x86_64-from-0.0.9,1-x86_64-from-0.0.9}.patch
sums build/downloads
expect 1 "expected these files" scripts/verify-downloads.sh
scripts/collect-downloads.sh >/dev/null

echo changed >> build/downloads/Rill-0.1.0-x86_64.AppImage
expect 1 "the checksums do not match" scripts/verify-downloads.sh
scripts/collect-downloads.sh >/dev/null
touch build/downloads/extra
expect 1 "does not list exactly the files" scripts/verify-downloads.sh
rm build/downloads/extra build/downloads/LICENSE-Rill.txt
sums build/downloads
expect 1 "expected these files" scripts/verify-downloads.sh

echo def5678 > build/arch/commit
expect 1 "the Arch package from def5678" scripts/collect-downloads.sh
builds
rm build/appimage/commit
expect 1 "matches no commit" scripts/collect-downloads.sh
[[ ! -e build/downloads ]]     # the older set is gone
builds
echo changed >> "build/arch/dist/$package"
expect 1 "build/arch/dist does not match its SHA256SUMS" scripts/collect-downloads.sh
builds
rm -r build/appimage/dist
expect 1 "build/appimage/dist has no finished build" scripts/collect-downloads.sh
builds
mv "build/arch/dist/$package" "build/arch/dist/${package/0.1.0/0.2.0}"
sums build/arch/dist
scripts/collect-downloads.sh >/dev/null
expect 1 "are different versions" scripts/verify-downloads.sh
echo "tst_downloads: all checks passed"
