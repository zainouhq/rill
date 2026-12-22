#!/usr/bin/env bash
# Takes the README's pictures and recording of the packaged Rill: scripts/readme-media.sh [OUT_DIR] [NAME...]
# Build the package first with scripts/arch-package.sh. Needs rootless Podman and a graphics card's render node.
# The pictures are taken in a container without a network, on a desktop that exists only in memory. Only building its
# image downloads packages. See docs/media/README.md.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
out=$(realpath -m "${1:-$root/docs/media}")
shift || true
cd "$root"
packages=(build/arch/dist/*.pkg.tar.zst)
[[ ${#packages[@]} == 1 && -f ${packages[0]} ]] || { echo "Run scripts/arch-package.sh first" >&2; exit 1; }
image=localhost/rill-readme-media
podman build -q -t "$image" -f scripts/readme-media/Containerfile scripts/readme-media >/dev/null
echo "Taking the pictures of ${packages[0]##*/}"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/in"
cp scripts/readme-media/*.py "$work/in/"
cp "${packages[0]}" "$work/in/"
status=0
# Files go in and pictures come out as tar streams, so the container sees nothing of this machine's folders.
# shellcheck disable=SC2016 # expands in the container
tar -C "$work/in" --owner=0 --group=0 --mode=a+rX -cf - . |
    podman run --rm -i --label rill-readme-media --network none --device "${RENDER_NODE:-/dev/dri/renderD128}" \
        --sysctl net.ipv4.ip_unprivileged_port_start=0 "$image" timeout 900 bash -euc '
        exec 3>&1 >&2
        mkdir /sample && tar -C /sample -xf -
        # The program alone, beside its sample content: the image has the libraries the package asks for.
        bsdtar -C /sample --strip-components 1 -xf /sample/*.pkg.tar.zst usr/bin
        cd /sample
        python3 -B -c "import site_content as s; [print(\"127.0.0.1\", h) for h in [*s.SITES, *s.FRESHRSS]]" >> /etc/hosts
        install -d -o reader /pictures
        status=0
        runuser -u reader -- python3 -B capture.py /sample/bin/rill /pictures "$@" </dev/null || status=$?
        tar -C /pictures -cf - . >&3
        exit "$status"' - "$@" > "$work/out.tar" || status=$?
mkdir -p "$out"
[[ ! -s $work/out.tar ]] || tar -C "$out" --no-same-owner -xf "$work/out.tar"
exit "$status"
