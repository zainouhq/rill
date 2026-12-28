#!/usr/bin/env bash
# Publishes integrations/omarchy-bar with its history as a repository of its own, which `omarchy plugin add` needs:
#   scripts/mirror-bar.sh TARGET
# Run it in a full Forgejo master checkout. Local paths are for the rehearsal.
set -euo pipefail
fail() { echo "mirror-bar: $*" >&2; exit 1; }
[[ $# == 1 ]] || fail 'expected the destination'
case "$1" in
    ssh://git@git.zainou.com:2222/peter/rill-bar.git|/*) ;;
    *) fail 'unexpected destination' ;;
esac
[[ $(git rev-parse --is-shallow-repository) == false ]] || fail 'full history required'
[[ $(git rev-parse HEAD) == "$(git rev-parse --verify refs/heads/master)" ]] || fail 'checkout differs from master'
# The same history gives the same commits each time, so this push only ever adds to the last one. It never forces.
tip=$(git subtree split --quiet --prefix=integrations/omarchy-bar HEAD)
git -c push.followTags=false push --no-follow-tags "$1" "$tip:refs/heads/master"
# Omarchy installs and updates from the default branch, so that is the one to check.
[[ $(git ls-remote "$1" HEAD | cut -f1) == "$tip" ]] || fail 'master is not the default branch of the destination'
echo "Verified the bar plugin at $tip"
