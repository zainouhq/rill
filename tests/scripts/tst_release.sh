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
sets() {       # sets LINUX_VERSION MACOS_VERSION
    rm -rf linux macos release
    mkdir linux macos
    echo image > "linux/Rill-$1-x86_64.AppImage"
    echo patch > "linux/Rill-$1-x86_64-from-0.0.9.patch"
    echo license > linux/LICENSE-Rill.txt
    echo dmg > "macos/Rill-$2-macos-universal.dmg"
    (cd linux && sha256sum -- * > ../sums && mv ../sums SHA256SUMS)
    (cd macos && sha256sum -- * > ../sums && mv ../sums SHA256SUMS-macos)
}
assemble=("$source/scripts/assemble-release.sh" linux macos release)
sets 0.1.0 0.1.0
expect 0 "Release 0.1.0" "${assemble[@]}"
[[ $(find release -type f | wc -l) == 6 && -s release/Rill-0.1.0-x86_64-from-0.0.9.patch ]]
(cd release && sha256sum --quiet --strict -c SHA256SUMS)
[[ $(wc -l < release/SHA256SUMS) == 4 && $(wc -c < release/SHA256SUMS.sig) == 64 ]]
expect 1 "release exists" "${assemble[@]}"
rm -r release
expect 1 "not the key that Rill knows" env RILL_UPDATE_SIGNING_KEY="$work/other.pem" "${assemble[@]}"
sets 0.1.0 0.1.1
expect 1 "not version 0.1.0" "${assemble[@]}"
sets 0.1.0 0.1.0
echo changed >> macos/Rill-0.1.0-macos-universal.dmg
expect 1 "does not match its checksum" "${assemble[@]}"
sets 0.1.0 0.1.0
touch linux/extra
expect 1 "other files than their checksums name" "${assemble[@]}"
[[ ! -e release ]]

[[ -n $tool ]] || exit 0
mkdir -p site/loemi site/rill/v0.1.0 new out
head -c 300000 /dev/urandom > site/rill/v0.1.0/Rill-0.1.0-x86_64.AppImage
(cd site/rill/v0.1.0 && sha256sum -- * > ../sums && mv ../sums SHA256SUMS)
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
head -c 300000 /dev/urandom > new/Rill-0.1.2-x86_64.AppImage
expect 0 "too much changed" patch new/Rill-0.1.2-x86_64.AppImage
echo damaged >> site/rill/v0.1.0/Rill-0.1.0-x86_64.AppImage
expect 1 "does not match its checksum" patch new/Rill-0.1.1-x86_64.AppImage
kill "$server"
server=
expect 1 "cannot reach" patch new/Rill-0.1.1-x86_64.AppImage
[[ -z $(ls out) ]]
echo "tst_release: passed"
