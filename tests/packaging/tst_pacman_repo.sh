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
# The README has people trust the key that signs releases.
grep -qxF "sudo pacman-key --lsign-key $(fingerprint "$source/data/package-key.asc")" "$source/README.md"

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

publish() {             # publish KEY PACKAGE: as downloads.zainou.com serves a release
    rm -rf site && mkdir -p site/rill/v0.0.1
    cp "$2" site/rill/v0.0.1/
    RILL_PACKAGE_SIGNING_KEY=$work/$1.key RILL_PACKAGE_KEY_FILE=$work/$1.asc \
        "$source/scripts/pacman-repo.sh" "$2" site/rill/v0.0.1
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
printf '[rill]\nServer = http://127.0.0.1:%s/rill/latest\n' "$(<port)" > /etc/pacman.d/rill.conf
echo 'Include = /etc/pacman.d/rill.conf' >> /etc/pacman.conf
# Nothing installs before its key is trusted.
refused "is unknown" "${install[@]}"
[[ -z $(installed) ]]
pacman-key --add site/rill/v0.0.1/rill-package-key.asc 2>/dev/null
pacman-key --lsign-key "$(fingerprint release.asc)" >/dev/null 2>&1
"${install[@]}" >/dev/null
[[ $(installed) == 0.0.1.r1.gabc1234-1 ]]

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
echo "tst_pacman_repo: passed"
