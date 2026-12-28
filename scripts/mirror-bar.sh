#!/usr/bin/env bash
# Publishes integrations/omarchy-bar with its history as a repository of its own, which `omarchy plugin add` needs:
#   scripts/mirror-bar.sh TARGET COPY
# TARGET is on Forgejo, which copies it to COPY on GitHub, where people install from. This waits for the copy, about
# RILL_BAR_MIRROR_WAIT seconds at most. Run it in a full Forgejo master checkout. Local paths are for the rehearsal.
set -euo pipefail
fail() { echo "mirror-bar: $*" >&2; exit 1; }
[[ $# == 2 ]] || fail 'expected the destination and its copy'
case "$1 $2" in
    'ssh://git@git.zainou.com:2222/peter/rill-bar.git https://github.com/zainouhq/rill-bar.git'|/*\ /*) ;;
    *) fail 'unexpected destination' ;;
esac
[[ $(git rev-parse --is-shallow-repository) == false ]] || fail 'full history required'
[[ $(git rev-parse HEAD) == "$(git rev-parse --verify refs/heads/master)" ]] || fail 'checkout differs from master'
# The same history gives the same commits each time, so this push only ever adds to the last one. It never forces.
tip=$(git subtree split --quiet --prefix=integrations/omarchy-bar HEAD)
git -c push.followTags=false push --no-follow-tags "$1" "$tip:refs/heads/master"
# Omarchy installs and updates from the default branch, so that one must be the published master.
published() { [[ $(timeout 30 git ls-remote --symref "$1" HEAD) == $'ref: refs/heads/master\tHEAD\n'"$tip"$'\tHEAD' ]]; }
published "$1" || fail 'master is not the default branch of the destination'
deadline=$((SECONDS + ${RILL_BAR_MIRROR_WAIT:-180}))
until published "$2"; do
    (( SECONDS < deadline )) || fail "$2 is not up to date, or its default branch is not master: see the push mirror's settings"
    sleep 2
done
echo "Verified the bar plugin at $tip"
