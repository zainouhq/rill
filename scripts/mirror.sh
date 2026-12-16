#!/usr/bin/env bash
# Publish from a full Forgejo master checkout. Local paths are for the rehearsal.
set -euo pipefail

fail() { echo "mirror: $*" >&2; exit 1; }
[[ $# == 1 || $# == 2 ]] || fail 'expected destination and optional release tag'
target=$1
tag=${2:-}
case "$target" in
    git@github.com:zainouhq/rill.git|/*) ;;
    *) fail 'unexpected destination' ;;
esac
[[ $(git rev-parse --is-shallow-repository) == false ]] || fail 'full history required'
master=refs/heads/master
tip=$(git rev-parse --verify "$master")
[[ $(git rev-parse HEAD) == "$tip" ]] || fail 'checkout differs from master'
specs=("$master:$master")

if [[ -n $tag ]]; then
    ref="refs/tags/$tag"
    [[ $tag == v* && $tag != */* ]] && git check-ref-format "$ref" || fail 'invalid release tag'
    [[ $(git cat-file -t "$ref") == tag ]] || fail 'expected an annotated tag'
    object=$(git rev-parse "$ref")
    commit=$(git rev-parse "$ref^{commit}")
    git merge-base --is-ancestor "$commit" "$tip" || fail 'tag is outside master history'
    specs+=("$ref:$ref")
fi

snapshot() { git ls-remote --symref "$target"; }
lookup() { awk -v ref="$1" 'NF == 2 && $2 == ref { print $1 }' <<<"$refs"; }
default_master() { grep -Fxq $'ref: refs/heads/master\tHEAD' <<<"$refs"; }
refs=$(snapshot)
old=$(lookup "$master")
if [[ -n $refs ]]; then
    [[ -n $old ]] && default_master || fail 'nonempty destination must default to master'
    git cat-file -e "$old^{commit}" 2>/dev/null && git merge-base --is-ancestor "$old" "$tip" ||
        fail 'destination master diverged or is ahead'
fi
if [[ -n $tag ]]; then
    previous=$(lookup "$ref")
    [[ -z $previous || $previous == "$object" ]] || fail 'published tag differs'
fi

# A concurrent change must never cause a partial release or a forced update.
git -c push.followTags=false push --atomic --no-follow-tags "$target" "${specs[@]}"
refs=$(snapshot)
default_master && [[ $(lookup HEAD) == "$tip" && $(lookup "$master") == "$tip" ]] ||
    fail 'destination HEAD or master mismatch'
echo "Verified master and HEAD at $tip"
if [[ -n $tag ]]; then
    [[ $(lookup "$ref") == "$object" && $(lookup "$ref^{}") == "$commit" ]] ||
        fail 'destination tag or peeled commit mismatch'
    echo "Verified $tag at $object -> $commit"
fi
