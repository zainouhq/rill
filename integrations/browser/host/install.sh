#!/usr/bin/env bash
# Register Rill's browser host for the current user, or remove it (docs/browser.md). Linux only.
#
#   install.sh [--browser NAME]... [--host PATH] [--rill PATH] [--db PATH]
#   install.sh --appimage PATH [--browser NAME]... [--db PATH]
#   install.sh --uninstall
#
# NAME is chromium, chrome, brave, firefox or all. Without --browser, it registers every one of them
# that has a profile folder. It writes a small launcher and copies of the extension and of this script to
# ${XDG_DATA_HOME:-~/.local/share}/rill-browser-host, and one manifest per browser. That copy's --uninstall
# removes them all, even once Rill is gone. A distribution package of Rill registers the host for all users
# already: this is for the AppImage, a build from a checkout, Brave, or another library (--db).
set -euo pipefail

name=org.rill.browser_host
chromium_id=defnchfghchileojeakfgljbkcclmgco
firefox_id=save-tab@rill.zainouhq

usage() {
    sed -n '2,12s/^# \{0,1\}//p' "$0" >&2
    exit 2
}
die() {
    echo "install.sh: $*" >&2
    exit 1
}

[[ $(uname -s) == Linux ]] || die "only Linux is supported for now"
[[ -n ${HOME:-} ]] || die "HOME is not set"
config=${XDG_CONFIG_HOME:-$HOME/.config}
data=${XDG_DATA_HOME:-$HOME/.local/share}/rill-browser-host
here=$(cd "$(dirname "$0")" && pwd)

# Where each browser looks for a user's hosts, and the folder that shows it is in use.
manifest_dir() {
    case $1 in
        chromium) echo "$config/chromium/NativeMessagingHosts" ;;
        chrome) echo "$config/google-chrome/NativeMessagingHosts" ;;
        brave) echo "$config/BraveSoftware/Brave-Browser/NativeMessagingHosts" ;;
        firefox) echo "$HOME/.mozilla/native-messaging-hosts" ;;   # still not under XDG_CONFIG_HOME
    esac
}
profile_dir() {
    case $1 in
        chromium) echo "$config/chromium" ;;
        chrome) echo "$config/google-chrome" ;;
        brave) echo "$config/BraveSoftware/Brave-Browser" ;;
        firefox) [[ -d $config/mozilla/firefox ]] && echo "$config/mozilla/firefox" || echo "$HOME/.mozilla/firefox" ;;
    esac
}
all_browsers=(chromium chrome brave firefox)

browsers=() host="" rill="" db="" appimage="" uninstall=0
while (($#)); do
    case $1 in
        --browser)
            (($# > 1)) || usage
            case $2 in
                all) browsers+=("${all_browsers[@]}") ;;
                chromium | chrome | brave | firefox) browsers+=("$2") ;;
                *) die "unknown browser: $2 (chromium, chrome, brave, firefox or all)" ;;
            esac
            shift 2 ;;
        --host | --rill | --db | --appimage)
            (($# > 1)) && [[ -n $2 ]] || usage
            printf -v "${1#--}" '%s' "$2"
            shift 2 ;;
        --uninstall) uninstall=1; shift ;;
        -h | --help) usage ;;
        *) usage ;;
    esac
done

if ((uninstall)); then
    removed=0
    for browser in "${all_browsers[@]}"; do
        file=$(manifest_dir "$browser")/$name.json
        if [[ -e $file || -L $file ]]; then rm -f -- "$file"; echo "Removed $file"; removed=1; fi
    done
    if [[ -d $data ]]; then rm -rf -- "$data"; echo "Removed $data"; removed=1; fi
    ((removed)) || echo "Rill's browser host was not registered for this user."
    for file in /etc/chromium/native-messaging-hosts/$name.json /etc/opt/chrome/native-messaging-hosts/$name.json \
                /usr/lib/mozilla/native-messaging-hosts/$name.json; do
        [[ -e $file ]] && echo "Still registered for all users by $file, which Rill's package installs."
    done
    exit 0
fi

absolute() { [[ $1 == /* ]] && printf '%s\n' "$1" || printf '%s/%s\n' "$PWD" "$1"; }
# Single-quote a value for the POSIX shell launcher.
quote() { printf "'%s'" "${1//\'/\'\\\'\'}"; }
for value in "$host" "$rill" "$db" "$appimage"; do
    [[ $value != *[[:cntrl:]]* ]] || die "paths must not contain control characters"
done

launcher_args=()
if [[ -n $appimage ]]; then
    [[ -z $host && -z $rill ]] || die "--appimage runs the host inside the AppImage: leave out --host and --rill"
    appimage=$(absolute "$appimage")
    [[ -f $appimage && -x $appimage ]] || die "not an executable AppImage: $appimage"
    command=("$appimage" --browser-host)
else
    if [[ -z $host ]]; then
        # The host installed with this script (share/rill/browser -> lib/rill or libexec/rill), then the package's.
        for candidate in "$here/../../../lib/rill/rill-browser-host" "$here/../../../libexec/rill/rill-browser-host" \
                         /usr/lib/rill/rill-browser-host /usr/libexec/rill/rill-browser-host; do
            # Without the ../.. parts, but keeping a symlinked prefix (Nix, stow) as it is. The ../.. went
            # through a symlinked folder to another tree when that name is not the host: then the real path.
            if [[ -x $candidate ]]; then
                host=$(cd "$(dirname "$candidate")" && pwd)/rill-browser-host
                [[ -f $host && -x $host ]] || host=$(cd -P "$(dirname "$candidate")" && pwd)/rill-browser-host
                break
            fi
        done
        [[ -n $host ]] || die "rill-browser-host not found: give its path with --host, or --appimage for the AppImage"
    fi
    host=$(absolute "$host")
    [[ -f $host && -x $host ]] || die "not an executable host: $host"
    command=("$host")
    if [[ -n $rill ]]; then
        rill=$(absolute "$rill")
        [[ -f $rill && -x $rill ]] || die "not an executable Rill: $rill"
        launcher_args+=(--rill "$rill")
    fi
fi
[[ -z $db ]] || launcher_args+=(--db "$(absolute "$db")")

if ((${#browsers[@]} == 0)); then
    for browser in "${all_browsers[@]}"; do
        [[ -d $(profile_dir "$browser") ]] && browsers+=("$browser")
    done
    ((${#browsers[@]})) || die "no Chromium, Chrome, Brave or Firefox profile found: start the browser once, or name it with --browser"
fi

# The extension, to load unpacked: beside this script when installed, or in the checkout.
extension=""
for candidate in "$here/extension" "$here/../extension"; do
    [[ -f $candidate/manifest.json ]] && { extension=$candidate; break; }
done
[[ -n $extension ]] || die "the extension was not found beside install.sh"

mkdir -p -- "$data"
# A copy of the extension to load, and of this script, so that --uninstall still works once Rill is gone.
# Run from that copy, both are already in place.
if [[ $(readlink -f -- "$extension") != "$(readlink -f -- "$data/extension" 2>/dev/null)" ]]; then
    rm -rf -- "$data/extension"
    cp -R -- "$extension" "$data/extension"
fi
self=$(readlink -f -- "$0")
if [[ $self != "$(readlink -f -- "$data/install.sh" 2>/dev/null)" ]]; then
    cp -- "$self" "$data/.install.sh.tmp"
    chmod 755 "$data/.install.sh.tmp"
    mv -f -- "$data/.install.sh.tmp" "$data/install.sh"
fi
json_string() {
    local s=${1//\\/\\\\}
    printf '"%s"' "${s//\"/\\\"}"
}
# What the launcher answers itself when what it runs is gone (an AppImage moved or updated to a new file name,
# a package removed): a native message in protocol version 1 (ProtocolVersion in NativeHost.h), length first
# in native byte order (little-endian on Linux's usual architectures), saying where it looked, so that the
# extension can say what to do.
target=${command[0]}
missing="{\"version\":1,\"ok\":false,\"error\":\"no-rill\",\"detail\":$(json_string "$target")}"
size=$(LC_ALL=C; printf '%s' "$missing" | wc -c)
length=$(printf '\\%03o' $((size & 255)) $((size >> 8 & 255)) $((size >> 16 & 255)) $((size >> 24 & 255)))
launcher=$data/rill-browser-host
{
    echo '#!/bin/sh'
    echo '# Written by Rill'"'"'s install.sh: the browser starts this to save a tab.'
    printf '# Remove it with %s --uninstall\n' "$(quote "$data/install.sh")"
    printf 'if ! { [ -f %s ] && [ -x %s ]; }; then\n' "$(quote "$target")" "$(quote "$target")"
    echo '    # Read the request first, so that the browser never writes it to a closed pipe.'
    echo '    size=$(dd bs=1 count=4 2>/dev/null | od -An -tu4 | tr -d " ")'
    echo '    [ -n "$size" ] && head -c "$size" >/dev/null'
    printf '    printf %s; printf %%s %s\n    exit 0\nfi\n' "$(quote "$length")" "$(quote "$missing")"
    printf 'exec'
    for arg in "${command[@]}" "${launcher_args[@]}"; do printf ' %s' "$(quote "$arg")"; done
    printf ' "$@"\n'
} >"$data/.launcher.tmp"
chmod 755 "$data/.launcher.tmp"
mv -f -- "$data/.launcher.tmp" "$launcher"

for browser in $(printf '%s\n' "${browsers[@]}" | awk '!seen[$0]++'); do
    dir=$(manifest_dir "$browser")
    if [[ $browser == firefox ]]; then
        allowed="\"allowed_extensions\": [$(json_string "$firefox_id")]"
    else
        allowed="\"allowed_origins\": [\"chrome-extension://$chromium_id/\"]"
    fi
    mkdir -p -- "$dir"
    printf '{\n  "name": "%s",\n  "description": "Saves the current tab to Rill'"'"'s Read Later",\n  "path": %s,\n  "type": "stdio",\n  %s\n}\n' \
        "$name" "$(json_string "$launcher")" "$allowed" >"$dir/.$name.json.tmp"
    mv -f -- "$dir/.$name.json.tmp" "$dir/$name.json"
    echo "Registered for $browser: $dir/$name.json"
done
echo "Load the extension from $data/extension (see docs/browser.md), then save a tab with its toolbar button or Alt+Shift+R."
