#!/usr/bin/env bash
# Keep the host session bus, keyring and account data out of this test.
set -euo pipefail
for tool in dbus-run-session gnome-keyring-daemon secret-tool; do
    [[ -x /usr/bin/$tool ]] || exit 77
done
home=$(mktemp -d)
trap 'rm -rf -- "$home"' EXIT
env -i HOME="$home" XDG_RUNTIME_DIR="$home" XDG_DATA_HOME="$home/data" LANG=C.UTF-8 PATH=/usr/bin \
    dbus-run-session -- bash -ec '
        printf disposable | gnome-keyring-daemon --unlock --components=secrets > /dev/null
        RILL_DISPOSABLE_KEYRING=1 "$1"
    ' bash "$1"
