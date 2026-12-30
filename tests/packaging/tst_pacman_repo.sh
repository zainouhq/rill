#!/usr/bin/env bash
# Installs and updates Rill from a pacman repository that scripts/pacman-repo.sh made with a key of its own:
#   tst_pacman_repo.sh PACKAGE
# Leaves PACKAGE installed and changes the system's repositories and keys, so run it as root in a container.
# scripts/arch-package.sh does.
set -Eeuo pipefail
trap 'echo "tst_pacman_repo: line $LINENO failed" >&2' ERR
[[ -e /run/.containerenv || -e /.dockerenv ]] || { echo "tst_pacman_repo: only in a container" >&2; exit 1; }
package=$(realpath -e "$1")
source=$(cd "$(dirname "$0")/../.." && pwd)
pacman -S --noconfirm --noprogressbar --needed python >/dev/null
work=$(mktemp -d)
chmod 755 "$work"       # pacman downloads as another user
server=
trap '[[ -z $server ]] || kill "$server"; rm -rf -- "$work"' EXIT
cd "$work"

make_key() {            # make_key NAME: NAME.key and NAME.asc
    local home=$work/home-$1
    mkdir -m 700 "$home"
    gpg --homedir "$home" --batch --quiet --passphrase '' --quick-gen-key "Rill test $1" ed25519 sign never
    gpg --homedir "$home" --batch --quiet --armor --export-secret-keys > "$1.key"
    gpg --homedir "$home" --batch --quiet --armor --export > "$1.asc"
    gpgconf --homedir "$home" --kill all
}
make_key release
make_key other
fingerprint() { gpg --batch --quiet --with-colons --show-keys "$1" 2>/dev/null | awk -F: '$1 == "fpr" { print $10; exit }'; }

# An older version, for the update.
mkdir older
cat > older/PKGBUILD <<'END'
pkgname=rill-reader
pkgver=0.0.1.r1.gabc1234
pkgrel=1
arch=('x86_64')
package() { install -d "$pkgdir/usr/share/rill-older"; }
END
useradd --create-home older-builder
chown -R older-builder: older
(cd older && runuser -u older-builder -- makepkg --noprogressbar >/dev/null 2>&1)

stamp=1700000000
publish() {             # publish KEY PACKAGE: as downloads.zainou.com serves a release
    rm -rf site && mkdir -p site/rill/v0.0.1
    cp "$2" site/rill/v0.0.1/
    RILL_PACKAGE_SIGNING_KEY=$work/$1.key RILL_PACKAGE_KEY_FILE=$work/$1.asc \
        "$source/scripts/pacman-repo.sh" "$2" site/rill/v0.0.1
    # pacman keeps a database that is not newer than its own, in whole seconds.
    touch -d "@$((stamp += 60))" site/rill/v0.0.1/*
}
installed() { pacman -Q rill-reader 2>/dev/null | cut -d' ' -f2 || true; }
refused() {             # refused MESSAGE COMMAND...
    local message=$1 output
    shift
    if output=$(LC_ALL=C "$@" 2>&1) || [[ $output != *"$message"* ]]; then
        printf 'tst_pacman_repo: expected "%s", got:\n%s\n' "$message" "$output" >&2
        return 1
    fi
}
install=(pacman -Sy --noconfirm --noprogressbar rill-reader)

publish release older/*.pkg.tar.zst
python3 -I "$source/scripts/update-server.py" site 0.0.1 > port 2>/dev/null &
server=$!
for _ in {1..100}; do if [[ -s port ]]; then break; fi; sleep 0.1; done

pacman-key --init 2>/dev/null
pacman-key --populate archlinux 2>/dev/null
# The README's own commands, with this server and the test's key in place of the real ones.
awk '/^### Omarchy and Arch Linux/ { here = 1 } here && /^```$/ { exit } block { print } here && /^```bash/ { block = 1 }' \
    "$source/README.md" > readme.sh
real=$(fingerprint "$source/data/package-key.asc")
grep -qF "https://downloads.zainou.com/rill/latest" readme.sh
grep -qF -- "--lsign-key $real " readme.sh
sed -i "s|https://downloads.zainou.com|http://127.0.0.1:$(<port)|; s/$real/$(fingerprint release.asc)/; s/sudo //g
    s/pacman -Sy /&--noconfirm --noprogressbar /" readme.sh
# A release without the repository leaves the system as it was, so its updates still work.
cp /etc/pacman.conf before.conf
mkdir aside
mv site/rill/v0.0.1/rill* aside/
refused "404" bash readme.sh
cmp /etc/pacman.conf before.conf
[[ ! -e /etc/pacman.d/rill.conf ]]
mv aside/rill* site/rill/v0.0.1/
# A list of packages without a signature is refused, and a second try installs without adding the repository again.
mv site/rill/v0.0.1/rill.db.sig aside/
refused "rill.db.sig" bash readme.sh
[[ -z $(installed) ]]
mv aside/rill.db.sig site/rill/v0.0.1/
bash readme.sh >/dev/null 2>&1
[[ $(installed) == 0.0.1.r1.gabc1234-1 && $(grep -c rill.conf /etc/pacman.conf) == 1 ]]

# A package that is not the signed one, and a repository signed with another key.
publish release "$package"
printf changed | dd of="site/rill/v0.0.1/${package##*/}" bs=1 seek=100000 conv=notrunc status=none
refused "invalid or corrupted package" "${install[@]}"
publish other "$package"
refused "is unknown" "${install[@]}"
[[ $(installed) == 0.0.1.r1.gabc1234-1 ]]

# The usual update brings the new version.
publish release "$package"
pacman -Syu --noconfirm --noprogressbar >/dev/null
[[ $(installed) == "$(LC_ALL=C pacman -Qp "$package" | cut -d' ' -f2)" ]]
pacman -Fy --noprogressbar >/dev/null
grep -q ' usr/bin/rill$' <<< "$(pacman -Fl rill-reader)"

# Only the public half of the key is published, even when the file with the public key has both.
mkdir both
RILL_PACKAGE_SIGNING_KEY=$work/release.key RILL_PACKAGE_KEY_FILE=$work/release.key \
    "$source/scripts/pacman-repo.sh" older/*.pkg.tar.zst both
[[ $(<both/rill-package-key.asc) != *PRIVATE* && $(fingerprint both/rill-package-key.asc) == "$(fingerprint release.asc)" ]]
echo "tst_pacman_repo: passed"
