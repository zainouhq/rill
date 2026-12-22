#!/usr/bin/env bash
# Builds the Arch package from this checkout in a clean Arch container and tests the installed result, locally
# with rootless Podman or on Forgejo with Docker. Writes build/arch/dist. The container starts without Qt or
# CMake, so a dependency that PKGBUILD does not declare fails the build.
set -euo pipefail
cd "$(dirname "$0")/.."
image=docker.io/library/archlinux:base-devel-20261220.0.641360

if [[ ${1:-} != --in-container ]]; then
    engine=${CONTAINER_ENGINE:-$(command -v podman || command -v docker)}
    work=$(mktemp -d)
    container=
    trap '[[ -z $container ]] || "$engine" rm -f "$container" >/dev/null; rm -rf "$work"' EXIT
    # Copied, not mounted: the Forgejo runner cannot mount its checkout, and the build rewrites PKGBUILD.
    mkdir "$work/rill"
    tar --exclude=./build --exclude='./build-*' -cf - . | tar -C "$work/rill" -xf -
    # The timeout ends the container even if this script is killed.
    container=$("$engine" create -e CMAKE_BUILD_PARALLEL_LEVEL="${CMAKE_BUILD_PARALLEL_LEVEL:-2}" "$image" \
        timeout 3000 bash /rill/scripts/arch-package.sh --in-container)
    "$engine" cp "$work/rill" "$container:/rill"
    "$engine" start -a "$container"
    rm -rf build/arch
    mkdir -p build/arch
    "$engine" cp "$container:/out/." build/arch/
    exit
fi

# The image is a dated snapshot. Build against today's Arch, which is what the package will be installed on.
pacman -Sy --noconfirm --noprogressbar --needed archlinux-keyring
pacman -Su --noconfirm --noprogressbar >/dev/null
pacman -S --noconfirm --noprogressbar --needed git >/dev/null
if pacman -Qq | grep -E '^(qt[56]?-|cmake)'; then echo "This container already has build dependencies" >&2; exit 1; fi

# makepkg refuses to run as root.
useradd --create-home builder
echo 'builder ALL=(ALL) NOPASSWD: /usr/bin/pacman' > /etc/sudoers.d/builder
chown -R builder: /rill
as_builder() { runuser -u builder -- "$@"; }
# Without the whole history the package version would lack the commit or miscount it.
if [[ $(as_builder git rev-parse --is-shallow-repository) != false ]]; then
    echo "The package version needs a full clone of Rill, not a shallow one or a linked worktree" >&2
    exit 1
fi
short=$(as_builder git rev-parse --short HEAD)
as_builder makepkg --syncdeps --noconfirm --noprogressbar

packages=(*.pkg.tar.zst)
if [[ ${#packages[@]} != 1 || ${packages[0]} != rill-reader-*.g"$short"-*-x86_64.pkg.tar.zst ]]; then
    echo "Expected one x86_64 package of $short, got ${packages[*]}" >&2
    exit 1
fi

# The same checks the AppImage gets, against the installed package.
pacman -U --noconfirm --noprogressbar "${packages[0]}"
pacman -S --noconfirm --noprogressbar --needed python >/dev/null
timeout 600 bash tests/app/tst_cli.sh /usr/bin/rill tests/fixtures/opml/nested.opml

mkdir -p /out/dist
mv "${packages[0]}" /out/dist/
(cd /out/dist && sha256sum -- * > ../SHA256SUMS && mv ../SHA256SUMS . && sha256sum -c SHA256SUMS)
# For scripts/collect-downloads.sh, which puts only builds of one commit together.
as_builder git rev-parse HEAD > /out/commit
