#!/usr/bin/env bash
# Makes the pacman repository [rill] with one package, for scripts/assemble-release.sh:
#   RILL_PACKAGE_SIGNING_KEY=FILE scripts/pacman-repo.sh PACKAGE OUT
# FILE is the private OpenPGP key to data/package-key.asc. Adds the package's signature, the databases rill.db and
# rill.files with theirs, and the public key to the folder OUT, which must get the package too. Needs pacman and
# GnuPG, so run it on Arch or Omarchy.
set -euo pipefail
fail() { echo "pacman-repo: $1" >&2; exit 1; }
[[ $# == 2 && -f $1 && -d $2 ]] || fail "usage: scripts/pacman-repo.sh PACKAGE OUT"
key=$(realpath -e "${RILL_PACKAGE_SIGNING_KEY:?name the file with the private package key}")
public=$(realpath -m "${RILL_PACKAGE_KEY_FILE:-$(dirname "$0")/../data/package-key.asc}")
package=$(realpath -e "$1")
out=$(realpath -e "$2")
[[ -f $public ]] || fail "there is no public key in $public"
for tool in repo-add gpg; do command -v "$tool" >/dev/null || fail "$tool is missing"; done

work=$(mktemp -d)
export GNUPGHOME=$work/gnupg
trap 'gpgconf --kill all; rm -rf "$work"' EXIT
mkdir -m 700 "$GNUPGHOME"
fingerprint() { gpg --batch --quiet --with-colons --show-keys "$1" 2>/dev/null | awk -F: '$1 == "fpr" { print $10; exit }'; }
id=$(fingerprint "$public")
[[ -n $id && $id == "$(fingerprint "$key")" ]] || fail "this is not the key that people trust"
gpg --batch --quiet --import "$key"
sign() { gpg --batch --quiet --local-user "$id" --output "$1.sig" --detach-sign "$1"; }

mkdir "$work/repo"
cd "$work/repo"
cp "$package" .
sign "${package##*/}"
cp "${package##*/}.sig" "$out/"
repo-add --quiet rill.db.tar.gz "${package##*/}"
for database in rill.db rill.files; do
    cp -L "$database" "$work/$database"       # repo-add makes a link
    sign "$work/$database"
    cp "$work/$database" "$work/$database.sig" "$out/"
done
gpg --batch --armor --export "$id" > "$out/rill-package-key.asc"
