#!/usr/bin/env bash
# Runs the acceptance cases of Read Later sync against real WebDAV servers. Not part of the normal
# test run: it needs podman and, the first time, a few hundred megabytes of images.
#
#   scripts/webdav-servers.sh [build directory] [nextcloud|apache|rclone ...]
#
# Every server is a throwaway rootless container that listens on 127.0.0.1 only, with made-up
# credentials, and is removed at the end together with its data. Images stay. Nothing here reads or
# writes the library or the keyring of the person who runs it.
set -euo pipefail

if [ "${1:-}" = --set-password ]; then          # called by the test, as if someone did it on the website
    case $RILL_WEBDAV_KIND in
        nextcloud) podman exec -u www-data -e "OC_PASS=$2" "$RILL_WEBDAV_CONTAINER" php occ user:resetpassword --password-from-env reader ;;
        apache) podman exec "$RILL_WEBDAV_CONTAINER" htpasswd -bB /tmp/users reader "$2" ;;
        rclone) hash=$(podman run --rm --network none "$apache_image" htpasswd -nbB reader "$2")
                podman exec "$RILL_WEBDAV_CONTAINER" sh -c 'printf "%s\n" "$1" > /tmp/users' sh "$hash"
                sleep 1.2 ;;                    # it compares the file's time in whole seconds
    esac > /dev/null
    exit
fi

export nextcloud_image=docker.io/library/nextcloud:stable-apache
export apache_image=docker.io/library/httpd:2.4
export rclone_image=docker.io/rclone/rclone:latest

self=$(realpath "$0")
build=$(realpath "${1:-build/verify}"); shift || true
[ $# -gt 0 ] || set -- nextcloud apache rclone
sandbox=$(mktemp -d "$HOME/.rill-webdav.XXXXXXXX")
containers=()
cleanup() {
    [ ${#containers[@]} -eq 0 ] || podman rm --force --volumes "${containers[@]}" > /dev/null 2>&1 || true
    rm -rf -- "$sandbox"
}
trap cleanup EXIT

# The cases with a server behind them; the others use the fake one.
cases=(whatThisServerSupports differentExistingSavesComeTogether changesMadeOfflineOnBothSidesMerge
       disconnectingKeepsTheLibraryAndStopsRequests aCopiedLibraryAsksToSignInAndTakesItsOwnId aWipedLocationIsFilledAgain
       restartInTheMiddleOfATransfer:{unsent,half,unanswered} aLostPasswordStopsRequestsUntilTheNextSignIn)
[ -z "${RILL_WEBDAV_CASES:-}" ] || read -ra cases <<< "$RILL_WEBDAV_CASES"
password=made-up-First-5b20
failed=0
for kind in "$@"; do
    name=rill-webdav-$kind-$$
    containers+=("$name")
    case $kind in
        nextcloud)
            podman run -d --name "$name" -p 127.0.0.1::80 -e SQLITE_DATABASE=nextcloud -e NEXTCLOUD_ADMIN_USER=admin \
                -e "NEXTCLOUD_ADMIN_PASSWORD=$password-admin" -e NEXTCLOUD_TRUSTED_DOMAINS=127.0.0.1 "$nextcloud_image" > /dev/null
            root=remote.php/dav/files/reader ;;
        apache)
            podman run -d --name "$name" -p 127.0.0.1::80 "$apache_image" sh -c '
                mkdir -p /tmp/dav/files && htpasswd -cbB /tmp/users reader "$1" && chown -R www-data /tmp/dav && chmod 644 /tmp/users
                cat >> conf/httpd.conf <<CONF
ServerName 127.0.0.1
LoadModule dav_module modules/mod_dav.so
LoadModule dav_fs_module modules/mod_dav_fs.so
DavLockDB /tmp/dav/lock
Alias /dav /tmp/dav/files
<Directory /tmp/dav/files>
    Dav On
    AuthType Basic
    AuthName files
    AuthUserFile /tmp/users
    Require valid-user
</Directory>
CONF
                exec httpd-foreground' sh "$password" > /dev/null
            root=dav ;;
        rclone)
            hash=$(podman run --rm --network none "$apache_image" htpasswd -nbB reader "$password")
            podman run -d --name "$name" -p 127.0.0.1::8080 --entrypoint sh "$rclone_image" -c '
                mkdir -p /tmp/files && printf "%s\n" "$1" > /tmp/users
                exec rclone serve webdav /tmp/files --addr :8080 --htpasswd /tmp/users' sh "$hash" > /dev/null
            root= ;;
        *) echo "Unknown server: $kind" >&2; exit 2 ;;
    esac
    address=$(podman port "$name" | sed -n 's/.*-> //p' | head -1)
    url=http://$address/$root
    for _ in $(seq 120); do
        if [ "$kind" = nextcloud ]; then
            # The web server starts when the installation is over; occ says so earlier.
            [[ $(curl -s "http://$address/status.php" || true) == *'"installed":true'* ]] && break
        else
            [ "$(curl -s -o /dev/null -w '%{http_code}' "$url" || true)" = 401 ] && break
        fi
        sleep 1
    done
    case $kind in
        nextcloud)
            occ() { podman exec -u www-data -e "OC_PASS=$password" "$name" php occ "$@" > /dev/null; }
            occ config:system:set has_internet_connection --type boolean --value false
            occ user:add --password-from-env reader
            version="Nextcloud $(podman exec -u www-data "$name" php occ status --output=json | sed 's/.*"versionstring":"\([^"]*\)".*/\1/')" ;;
        apache) version=$(podman exec "$name" httpd -v | sed -n 's/^Server version: //p') ;;
        rclone) version=$(podman exec "$name" rclone version | head -1) ;;
    esac
    echo "== $version at $url"
    export RILL_WEBDAV_KIND=$kind RILL_WEBDAV_CONTAINER=$name
    # podman needs the real home and runtime directories, which the test does not get to see.
    printf '#!/bin/sh\nunset XDG_CONFIG_HOME XDG_DATA_HOME XDG_CACHE_HOME XDG_STATE_HOME\nexport HOME="%s" XDG_RUNTIME_DIR="%s"\nexec "%s" --set-password "$1"\n' \
        "$HOME" "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}" "$self" > "$sandbox/set-password"
    chmod 700 "$sandbox/set-password"
    mkdir -p -m 700 "$sandbox/$kind"/{runtime,home}
    for case in "${cases[@]}"; do
        env RILL_WEBDAV_ENDPOINT="$url" RILL_WEBDAV_USER=reader RILL_WEBDAV_PASSWORD="$password" \
            RILL_WEBDAV_SET_PASSWORD="$sandbox/set-password" QTEST_FUNCTION_TIMEOUT=1500000 \
            XDG_RUNTIME_DIR="$sandbox/$kind/runtime" HOME="$sandbox/$kind/home" XDG_CONFIG_HOME="$sandbox/$kind/home/config" \
            XDG_DATA_HOME="$sandbox/$kind/home/data" XDG_CACHE_HOME="$sandbox/$kind/home/cache" XDG_STATE_HOME="$sandbox/$kind/home/state" \
            "$build/tests/core/tst_readlatersync" "$case" > "$sandbox/log" 2>&1 || { failed=1; cat "$sandbox/log"; }
        grep -E '^(PASS|FAIL|QINFO.*(If-None-Match|killed at))' "$sandbox/log" | grep -v -E '(init|cleanup)TestCase' || true
    done
done
exit $failed
