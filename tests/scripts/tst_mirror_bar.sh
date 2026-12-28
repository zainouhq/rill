#!/usr/bin/env bash
# Standalone offline rehearsal of scripts/mirror-bar.sh, without access to developer remotes or credentials.
set -euo pipefail
script=$(cd "$(dirname "$0")/../.." && pwd)/scripts/mirror-bar.sh
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null
export GIT_AUTHOR_NAME=Test GIT_AUTHOR_EMAIL=test@example.org
export GIT_COMMITTER_NAME=Test GIT_COMMITTER_EMAIL=test@example.org
remote=$tmp/rill-bar.git
copy=$tmp/github.git
git init -q --bare -b master "$remote"
git init -q --bare -b master "$copy"
# Forgejo's push mirror, which works on its own after a push.
cat > "$remote/hooks/post-receive" <<END
#!/bin/sh
(sleep 1; git push -q --mirror "$copy") >/dev/null 2>&1 &
END
chmod +x "$remote/hooks/post-receive"
export RILL_BAR_MIRROR_WAIT=20
git init -q -b master "$tmp/forgejo"
cd "$tmp/forgejo"
tip() { git --git-dir="$remote" rev-parse master; }
save() { git add -A && git commit -qm "$1"; }
refused() {     # refused MESSAGE
    local before output
    before=$(tip)
    if output=$(RILL_BAR_MIRROR_WAIT=0 "$script" "$remote" "$copy" 2>&1) || [[ $output != *"$1"* || $(tip) != "$before" ]]; then
        printf 'tst_mirror_bar: expected "%s", got:\n%s\n' "$1" "$output" >&2
        exit 1
    fi
}
mkdir -p integrations/omarchy-bar src
echo one > src/file
echo one > integrations/omarchy-bar/manifest.json
save 'Add the plugin'
git tag -am release v1.0.0
"$script" "$remote" "$copy"
first=$(tip)
[[ $(git --git-dir="$remote" ls-tree -r --name-only master) == manifest.json ]]
# Only master arrives, and a change elsewhere publishes nothing new.
[[ $(git ls-remote --refs "$remote" | cut -f2) == refs/heads/master ]]
echo two >> src/file
save 'Change something else'
"$script" "$remote" "$copy"
[[ $(tip) == "$first" ]]
# An installed copy can fast-forward to a change that came with a merge.
git switch -qc work
echo two > integrations/omarchy-bar/manifest.json
save 'Change the plugin'
git switch -q master
echo three >> src/file
save 'Meanwhile'
git merge -q --no-ff -m 'Merge work' work
"$script" "$remote" "$copy"
git --git-dir="$remote" merge-base --is-ancestor "$first" master
[[ $(git --git-dir="$remote" show master:manifest.json) == two ]]
# Omarchy reads the default branch, so publishing to another one is a failure.
git --git-dir="$remote" symbolic-ref HEAD refs/heads/main
refused 'default branch'
git --git-dir="$remote" branch main master
refused 'default branch'
git --git-dir="$remote" symbolic-ref HEAD refs/heads/master
"$script" "$remote" "$copy"
# People install from the copy, so an old one or another default branch there is a failure too.
git --git-dir="$copy" update-ref refs/heads/master "$first"
refused 'not up to date'
git --git-dir="$copy" update-ref refs/heads/master "$(tip)"
git --git-dir="$copy" symbolic-ref HEAD refs/heads/main
refused 'not up to date'
git --git-dir="$copy" symbolic-ref HEAD refs/heads/master
"$script" "$remote" "$copy"
# Work outside master and a destination with commits of its own are refused.
git switch -q work
echo three > integrations/omarchy-bar/manifest.json
save 'Unmerged'
refused 'checkout differs from master'
git switch -q master
git merge -q --no-ff -m 'Merge more' work
git --git-dir="$remote" update-ref refs/heads/master "$(git --git-dir="$remote" commit-tree -p master -m own 'master^{tree}')"
refused 'rejected'
echo 'tst_mirror_bar: passed'
