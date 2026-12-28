#!/usr/bin/env bash
# Builds the Arch package from the checked-out commit in a clean Arch container and tests the installed result,
# locally with rootless Podman or on Forgejo with Docker. Writes build/arch/dist. The container starts without
# Qt or CMake, so a dependency that PKGBUILD does not declare fails the build.
set -euo pipefail
cd "$(dirname "$0")/.."
image=docker.io/library/archlinux:base-devel-20261220.0.641360

if [[ ${1:-} != --in-container ]]; then
    engine=${CONTAINER_ENGINE:-$(command -v podman || command -v docker)} || { echo "Install Podman or Docker" >&2; exit 1; }
    rm -rf build/arch
    # Without the whole history the package version would miscount the commits.
    if [[ $(git rev-parse --is-shallow-repository) != false ]]; then
        echo "The package version needs a full clone of Rill, not a shallow one" >&2
        exit 1
    fi
    [[ -z $(git status --porcelain) ]] || echo "Building $(git rev-parse --short HEAD) without your uncommitted changes" >&2
    work=$(mktemp -d)
    trap 'rm -rf "$work"' EXIT
    # A fresh clone goes in, so neither uncommitted changes nor the leftovers of an earlier makepkg reach the
    # package. It goes in and the package comes out as tar streams, because the Forgejo runner cannot mount its
    # checkout. If a cancelled run kills this script, the container stops at the timeout, or when the next run
    # removes it by its label.
    git clone --quiet . "$work/rill"
    tar -C "$work/rill" --owner=0 --group=0 -cf - . |
        "$engine" run --rm -i --label rill-downloads -e CMAKE_BUILD_PARALLEL_LEVEL="${CMAKE_BUILD_PARALLEL_LEVEL:-2}" "$image" \
            timeout 3000 bash -euc '
                exec 3>&1 >&2
                mkdir /rill && tar -C /rill -xf -
                bash /rill/scripts/arch-package.sh --in-container </dev/null
                tar -C /out -cf - . >&3' > "$work/result.tar"
    mkdir -p build/arch
    tar -C build/arch -xf "$work/result.tar"
    exit
fi

# A program does not start with an older Qt than it was built with. Omarchy's stable channel gets Qt after Arch, so
# build against that one. The image is a dated snapshot and may be newer, hence the second u, which also downgrades.
# shellcheck disable=SC2016 # pacman expands these
echo 'Server = https://stable-mirror.omarchy.org/$repo/os/$arch' > /etc/pacman.d/mirrorlist
pacman -Syy --noconfirm --noprogressbar --needed archlinux-keyring
pacman -Suu --noconfirm --noprogressbar >/dev/null
pacman -S --noconfirm --noprogressbar --needed git >/dev/null
if pacman -Qq | grep -E '^(qt[56]?-|cmake)'; then echo "This container already has build dependencies" >&2; exit 1; fi

# makepkg refuses to run as root.
useradd --create-home builder
echo 'builder ALL=(ALL) NOPASSWD: /usr/bin/pacman' > /etc/sudoers.d/builder
chown -R builder: /rill
as_builder() { runuser -u builder -- "$@"; }
short=$(as_builder git rev-parse --short HEAD)
as_builder makepkg --syncdeps --noconfirm --noprogressbar

packages=(*.pkg.tar.zst)
if [[ ${#packages[@]} != 1 || ${packages[0]} != rill-reader-*.g"$short"-*-x86_64.pkg.tar.zst ]]; then
    echo "Expected one x86_64 package of $short, got ${packages[*]}" >&2
    exit 1
fi

# The same checks the AppImage gets, against the package installed from a repository as releases have it.
bash tests/packaging/tst_pacman_repo.sh "$PWD/${packages[0]}"
pacman -S --noconfirm --noprogressbar --needed python >/dev/null
timeout 600 bash tests/app/tst_cli.sh /usr/bin/rill tests/fixtures/opml/nested.opml

mkdir -p /out/dist
mv "${packages[0]}" /out/dist/
(cd /out/dist && sha256sum -- * > ../SHA256SUMS && mv ../SHA256SUMS . && sha256sum -c SHA256SUMS)
# For scripts/collect-downloads.sh, which puts only builds of one commit together.
as_builder git rev-parse HEAD > /out/commit
