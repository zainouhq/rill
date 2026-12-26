#!/usr/bin/env bash
# Makes the small download with which the published version turns into this one, in DIR:
#   scripts/update-patch.sh RILL_PATCH NEW DIR
# RILL_PATCH is the built tool (src/app/update/rill-patch). NEW is the finished Rill-<version>-x86_64.AppImage or,
# on macOS, the finished Rill-<version>-macos-arm64.dmg, -x86_64.dmg or -universal.dmg. Without a published version
# there is nothing to do.
# RILL_RELEASES names another place than downloads.zainou.com. Only the build of a tag fails if that cannot be
# reached. Written for macOS's stock bash 3.2.
set -euo pipefail
tool=$1
new=$2
dir=$3
releases=${RILL_RELEASES:-https://downloads.zainou.com/rill}
public=${RILL_UPDATE_KEY_FILE:-$(cd "$(dirname "$0")/.." && pwd)/data/update-key.pem}
fail() { echo "update-patch: $1" >&2; exit 1; }
unreachable() {
    case ${GITHUB_REF:-} in refs/tags/*) fail "$1" ;; esac
    echo "update-patch: $1, so there is no patch"
    exit 0
}
newer() {      # newer A B
    local a b i
    IFS=. read -r -a a <<< "$1"
    IFS=. read -r -a b <<< "$2"
    for i in 0 1 2; do
        if ((10#${a[i]} != 10#${b[i]})); then ((10#${a[i]} > 10#${b[i]})); return; fi
    done
    return 1
}

name=$(basename "$new")
version=${name#Rill-}
version=${version%%-*}
system=${name#"Rill-$version-"}
system=${system%.*}
case $name in
Rill-*-x86_64.AppImage | Rill-*-macos-arm64.dmg | Rill-*-macos-x86_64.dmg | Rill-*-macos-universal.dmg) ;;
*) fail "$name is not a download of Rill" ;;
esac

work=$(mktemp -d "${TMPDIR:-/tmp}/rill-patch.XXXXXX")
mounts=()
cleanup() {
    for mount in ${mounts[@]+"${mounts[@]}"}; do hdiutil detach -quiet "$mount" || true; done
    rm -rf "$work"
}
trap cleanup EXIT
answer=$(curl -sSL --retry 3 -o "$work/SHA256SUMS" -w '%{http_code} %{url_effective}' "$releases/latest/SHA256SUMS") || true
# 000: no answer. With --retry, macOS's curl reports that as a success.
case $answer in 000*) unreachable "cannot reach $releases" ;; esac
if [ "${answer%% *}" = 404 ]; then
    echo "update-patch: no version is published, so there is no patch to make"
    exit 0
fi
[ "${answer%% *}" = 200 ] || unreachable "$releases answered ${answer%% *}"
[[ $answer =~ /v([0-9]+\.[0-9]+\.[0-9]+)/SHA256SUMS$ ]] || fail "$releases does not say which version is the latest"
old=${BASH_REMATCH[1]}
curl -fsSL --retry 3 -o "$work/SHA256SUMS.sig" "$releases/v$old/SHA256SUMS.sig" || fail "version $old has no signature"
"$tool" verify "$public" "$work/SHA256SUMS" "$work/SHA256SUMS.sig" || fail "the signature of version $old is not valid"
if ! newer "$version" "$old"; then
    echo "update-patch: $old is published already, so there is no patch to make"
    exit 0
fi

before=Rill-$old-$system.${name##*.}
awk -v name="$before" '$2 == name' "$work/SHA256SUMS" > "$work/sum"
if [ ! -s "$work/sum" ]; then
    # 0.1.0 came only as the universal DMG.
    case $system in macos-arm64 | macos-x86_64) echo "update-patch: version $old has no $before, so there is no patch"; exit 0 ;; esac
    fail "version $old has no $before"
fi
curl -fsSL --retry 3 -o "$work/$before" "$releases/v$old/$before"
if command -v sha256sum >/dev/null; then check=(sha256sum -c); else check=(shasum -a 256 -c); fi
(cd "$work" && "${check[@]}" sum >/dev/null) || fail "$before does not match its checksum"

patch=$dir/Rill-$version-$system-from-$old.patch
if [ "${name##*.}" = dmg ]; then
    for image in old new; do
        mkdir "$work/$image"
        if [ $image = old ]; then file=$work/$before; else file=$new; fi
        hdiutil attach -quiet -readonly -nobrowse -mountpoint "$work/$image" "$file"
        mounts+=("$work/$image")
    done
    "$tool" make "$work/old/Rill.app" "$work/new/Rill.app" "$patch"
    "$tool" apply "$work/old/Rill.app" "$patch" "$work/Rill.app"
    diff -r "$work/new/Rill.app" "$work/Rill.app" || fail "the patch does not make the same app"
    codesign --verify --deep --strict "$work/Rill.app"
else
    "$tool" make "$work/$before" "$new" "$patch"
    "$tool" apply "$work/$before" "$patch" "$work/new"
    cmp "$new" "$work/new" || fail "the patch does not make the same AppImage"
fi
size=$(wc -c < "$patch")
if [ "$size" -gt $(($(wc -c < "$new") / 2)) ]; then
    rm "$patch"
    echo "update-patch: too much changed since $old for a patch"
    exit 0
fi
echo "update-patch: $(basename "$patch"), $((size / 1024)) KB"
