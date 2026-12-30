#!/usr/bin/env bash
# Checks scripts/assemble-release.sh and scripts/update-patch.sh with small stand-ins for the downloads:
#   tst_release.sh [RILL_PATCH]
# The patches need the built tool, which only builds with RILL_UPDATES have.
set -euo pipefail
source=$(cd "$(dirname "$0")/../.." && pwd)
tool=${1:+$(realpath "$1")}
work=$(mktemp -d)
server=
trap '[[ -z $server ]] || kill "$server"; rm -rf -- "$work"' EXIT
cd "$work"
expect() {     # expect STATUS MESSAGE COMMAND...
    local expected=$1 message=$2 status=0 output
    shift 2
    output=$("$@" 2>&1) || status=$?
    if [[ $status != "$expected" || $output != *"$message"* ]]; then
        printf 'tst_release: expected %s and "%s", got %s:\n%s\n' "$expected" "$message" "$status" "$output" >&2
        exit 1
    fi
}

openssl genpkey -algorithm ed25519 -out key.pem 2>/dev/null
openssl genpkey -algorithm ed25519 -out other.pem 2>/dev/null
openssl pkey -in key.pem -pubout -out public.pem
export RILL_UPDATE_KEY_FILE=$work/public.pem RILL_UPDATE_SIGNING_KEY=$work/key.pem
# tests/packaging/tst_pacman_repo.sh checks the real pacman repository, which only Arch can make.
cp -r "$source/scripts" scripts
cat > scripts/pacman-repo.sh <<'END'
#!/usr/bin/env bash
[[ $RILL_PACKAGE_SIGNING_KEY == /* && -f $RILL_PACKAGE_SIGNING_KEY && -f $1 && $# == 2 ]] || exit 1
touch "$2/${1##*/}.sig" "$2"/{rill.db,rill.db.sig,rill.files,rill.files.sig,rill-package-key.asc}
END
touch package.key
export RILL_PACKAGE_SIGNING_KEY=package.key
changelog() { printf '# Changes in Rill\n\n## %s\n\n- One.\n\n## 0.0.9\n\n- Two.\n' "$1" > CHANGELOG.md; }
changelog 0.1.0
sets() {       # sets LINUX_VERSION MACOS_VERSION [WINDOWS_VERSION]
    rm -rf linux macos windows release
    mkdir linux macos windows
    echo image > "linux/Rill-$1-x86_64.AppImage"
    echo patch > "linux/Rill-$1-x86_64-from-0.0.9.patch"
    echo package > "linux/rill-reader-$1.r7.gabc1234-1-x86_64.pkg.tar.zst"
    for name in Monocypher Qt-GPL-3 Qt-LGPL-3 Readability Rill xcb-util-cursor zstd; do echo license > "linux/LICENSE-$name.txt"; done
    for processor in arm64 universal x86_64; do echo "$processor" > "macos/Rill-$2-macos-$processor.dmg"; done
    echo patch > "macos/Rill-$2-macos-arm64-from-0.0.9.patch"
    echo setup > "windows/Rill-${3:-$1}-windows-x64.exe"
    sums
}
sums() {
    rm -f linux/SHA256SUMS macos/SHA256SUMS-macos windows/SHA256SUMS-windows
    (cd linux && sha256sum -- * > ../sums && mv ../sums SHA256SUMS)
    (cd macos && sha256sum -- * > ../sums && mv ../sums SHA256SUMS-macos)
    (cd windows && sha256sum -- * > ../sums && mv ../sums SHA256SUMS-windows)
}
assemble=("$work/scripts/assemble-release.sh" linux macos windows release)
sets 0.1.0 0.1.0
expect 0 "Release 0.1.0" "${assemble[@]}"
[[ $(find release -type f | wc -l) == 24 && -s release/Rill-0.1.0-x86_64-from-0.0.9.patch ]]
(cd release && sha256sum --quiet --strict -c SHA256SUMS)
cmp CHANGELOG.md release/CHANGELOG.md
[[ $(wc -l < release/SHA256SUMS) == 22 && $(wc -c < release/SHA256SUMS.sig) == 64 ]]
expect 1 "release exists" "${assemble[@]}"
rm -r release
# A release may come without Windows.
expect 0 "Release 0.1.0" "$work/scripts/assemble-release.sh" linux macos release
[[ $(find release -type f | wc -l) == 23 && $(wc -l < release/SHA256SUMS) == 21 && ! -e release/Rill-0.1.0-windows-x64.exe ]]
expect 1 "release exists" "$work/scripts/assemble-release.sh" linux macos release
rm -r release
expect 1 "name the file with the private package key" env -u RILL_PACKAGE_SIGNING_KEY "${assemble[@]}"
expect 1 "not the key that Rill knows" env RILL_UPDATE_SIGNING_KEY="$work/other.pem" "${assemble[@]}"
changelog 0.0.10
expect 1 "begins with '## 0.0.10'" "${assemble[@]}"
[[ ! -e release ]]
changelog 0.1.0
sets 0.1.0 0.1.1
expect 1 "lack Rill-0.1.0-macos-arm64.dmg" "${assemble[@]}"
sets 0.1.0 0.1.0 0.1.1
expect 1 "expected only Rill-0.1.0-windows-x64.exe" "${assemble[@]}"
sets 0.1.0 0.1.0
echo changed >> macos/Rill-0.1.0-macos-universal.dmg
expect 1 "do not match their checksums" "${assemble[@]}"
sets 0.1.0 0.1.0
echo changed >> windows/Rill-0.1.0-windows-x64.exe
expect 1 "Windows download does not match its checksum" "${assemble[@]}"
sets 0.1.0 0.1.0
touch linux/extra
expect 1 "not list exactly the files" "${assemble[@]}"
sets 0.1.0 0.1.0
touch macos/extra
expect 1 "other files than their checksums name" "${assemble[@]}"
sets 0.1.0 0.1.0
touch windows/extra
expect 1 "other files than their checksums name" "${assemble[@]}"
for wrong in linux/Rill-0.0.8-x86_64-from-0.0.7.patch macos/Rill-0.0.8-macos-universal-from-0.0.7.patch \
    macos/Rill-0.1.0-macos-arm64-from-0.0.8.patch macos/Rill-0.1.0-macos-x86_64-from-.patch; do
    sets 0.1.0 0.1.0
    echo patch > "$wrong"
    sums
    expect 1 "expected" "${assemble[@]}"
done
# Copies of 0.1.0 update themselves only to the universal one.
for processor in arm64 universal x86_64; do
    sets 0.1.0 0.1.0
    rm "macos/Rill-0.1.0-macos-$processor.dmg"
    sums
    expect 1 "lack Rill-0.1.0-macos-$processor.dmg" "${assemble[@]}"
done
sets 0.1.0 0.1.0
rm linux/LICENSE-Rill.txt
sums
expect 1 "expected these files" "${assemble[@]}"
[[ ! -e release ]]

[[ -n $tool ]] || exit 0
mkdir -p site/loemi site/rill/v0.1.0 new out
head -c 300000 /dev/urandom > site/rill/v0.1.0/Rill-0.1.0-x86_64.AppImage
publish() {    # publish KEY
    (cd site/rill/v0.1.0 && rm -f SHA256SUMS* && sha256sum -- * > ../sums && mv ../sums SHA256SUMS)
    openssl pkeyutl -sign -rawin -inkey "$1" -in site/rill/v0.1.0/SHA256SUMS -out site/rill/v0.1.0/SHA256SUMS.sig
}
publish key.pem
python3 -I "$source/scripts/update-server.py" site 0.1.0 > port &
server=$!
for _ in {1..100}; do if [[ -s port ]]; then break; fi; sleep 0.1; done
address=http://127.0.0.1:$(<port)
patch() { RILL_RELEASES=$address/${2:-rill} "$source/scripts/update-patch.sh" "$tool" "$1" out; }
cp site/rill/v0.1.0/Rill-0.1.0-x86_64.AppImage new/Rill-0.1.1-x86_64.AppImage
echo more >> new/Rill-0.1.1-x86_64.AppImage
expect 0 "Rill-0.1.1-x86_64-from-0.1.0.patch, 0 KB" patch new/Rill-0.1.1-x86_64.AppImage
"$tool" apply site/rill/v0.1.0/Rill-0.1.0-x86_64.AppImage out/Rill-0.1.1-x86_64-from-0.1.0.patch made
cmp made new/Rill-0.1.1-x86_64.AppImage
rm -r out && mkdir out
expect 0 "no version is published" patch new/Rill-0.1.1-x86_64.AppImage nothing
cp new/Rill-0.1.1-x86_64.AppImage new/Rill-0.1.0-x86_64.AppImage
expect 0 "0.1.0 is published already" patch new/Rill-0.1.0-x86_64.AppImage
cp new/Rill-0.1.1-x86_64.AppImage new/Rill-0.0.10-x86_64.AppImage
expect 0 "0.1.0 is published already" patch new/Rill-0.0.10-x86_64.AppImage
head -c 300000 /dev/urandom > new/Rill-0.1.2-x86_64.AppImage
expect 0 "too much changed" patch new/Rill-0.1.2-x86_64.AppImage
touch new/Rill-0.1.1-macos-{arm64,x86_64,universal,ppc}.dmg
for processor in arm64 x86_64; do expect 0 "0.1.0 has no Rill-0.1.0-macos-$processor.dmg, so there is no patch" patch "new/Rill-0.1.1-macos-$processor.dmg"; done
expect 1 "0.1.0 has no Rill-0.1.0-macos-universal.dmg" patch new/Rill-0.1.1-macos-universal.dmg
expect 1 "not a download of Rill" patch new/Rill-0.1.1-macos-ppc.dmg
echo damaged >> site/rill/v0.1.0/Rill-0.1.0-x86_64.AppImage
expect 1 "does not match its checksum" patch new/Rill-0.1.1-x86_64.AppImage
publish other.pem
expect 1 "signature of version 0.1.0 is not valid" patch new/Rill-0.1.1-x86_64.AppImage
kill "$server"
server=
expect 0 "cannot reach" env -u GITHUB_REF RILL_RELEASES="$address/rill" "$source/scripts/update-patch.sh" "$tool" new/Rill-0.1.1-x86_64.AppImage out
expect 1 "cannot reach" env GITHUB_REF=refs/tags/v0.1.1 RILL_RELEASES="$address/rill" "$source/scripts/update-patch.sh" "$tool" new/Rill-0.1.1-x86_64.AppImage out
[[ -z $(ls out) ]]
echo "tst_release: passed"
