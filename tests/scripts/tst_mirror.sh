#!/usr/bin/env bash
# Standalone offline rehearsal, without access to developer remotes or credentials.
set -euo pipefail
script=$(cd "$(dirname "$0")/../.." && pwd)/scripts/mirror.sh
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null
export GIT_AUTHOR_NAME=Test GIT_AUTHOR_EMAIL=test@example.org
export GIT_COMMITTER_NAME=Test GIT_COMMITTER_EMAIL=test@example.org
remote=$tmp/github.git
git init -q --bare -b master "$remote"
git init -q -b master "$tmp/forgejo"
cd "$tmp/forgejo"
git config push.followTags true
snapshot() { git ls-remote --symref "$remote" | LC_ALL=C sort; }
expect_stop() {
    local before
    before=$(snapshot)
    if "$script" "$remote" "$@"; then echo "Unexpected publish: $*" >&2; exit 1; fi
    [[ $(snapshot) == "$before" ]]
}
git commit -qm base --allow-empty
base=$(git rev-parse HEAD)
git branch work
git update-ref refs/t3/checkpoint "$base"
git update-ref refs/pull/42/head "$base"
git update-ref refs/review/1 "$base"
git tag -am unapproved v9
git tag -am internal internal
git tag vlight
"$script" "$remote"
git ls-remote --refs "$remote" | diff -u <(printf '%s\trefs/heads/master\n' "$base") -
git --git-dir="$remote" update-ref refs/heads/unrelated "$base"
git commit -qm release --allow-empty
tip=$(git rev-parse HEAD)
git tag -am approved v1.0.0
tag=$(git rev-parse refs/tags/v1.0.0)
outside=$(git commit-tree -m outside 'HEAD^{tree}')
git tag -am outside voutside "$outside"
expect_stop internal
expect_stop vlight
expect_stop voutside
expect_stop 'v1.0.0:refs/heads/work'
expect_stop 'v*'
# A server-side tag rejection must leave master untouched too.
cat > "$remote/hooks/update" <<'HOOK'
#!/bin/sh
test "$1" != refs/tags/v1.0.0
HOOK
chmod +x "$remote/hooks/update"
expect_stop v1.0.0
rm "$remote/hooks/update"
"$script" "$remote" v1.0.0
expected() {
    printf 'ref: refs/heads/master\tHEAD\n'
    printf '%s\tHEAD\n%s\trefs/heads/master\n' "$tip" "$tip"
    printf '%s\trefs/heads/unrelated\n' "$base"
    printf '%s\trefs/tags/v1.0.0\n%s\trefs/tags/v1.0.0^{}\n' "$tag" "$tip"
}
diff -u <(expected | LC_ALL=C sort) <(snapshot)
snapshot
"$script" "$remote" v1.0.0
diff -u <(expected | LC_ALL=C sort) <(snapshot)
git commit -qm next --allow-empty
git tag -fam different v1.0.0 "$tip"
expect_stop v1.0.0
git --git-dir="$remote" symbolic-ref HEAD refs/heads/unrelated
expect_stop
git --git-dir="$remote" symbolic-ref HEAD refs/heads/master
diverged=$(git --git-dir="$remote" commit-tree -m diverged "$base^{tree}" -p "$base")
git --git-dir="$remote" update-ref refs/heads/master "$diverged"
git tag -am next v2.0.0
expect_stop v2.0.0
git --git-dir="$remote" update-ref -d refs/heads/master
expect_stop
echo 'PASS: master, explicit annotated tag, peeled target, retry, unrelated ref, exclusions and safe refusals'
