#!/usr/bin/env bash
# install.sh and the AppImage's entry point, in a throwaway HOME: which browsers it registers, what the
# manifests and the launcher say, that a browser reaches Rill through them, and that --uninstall removes
# everything. Also checks that every place naming the extension agrees on its identity.
# Usage: tst_browser_install.sh SOURCE_DIR BUILD_DIR HOST
set -euo pipefail
src=$1 build=$2 host=$3
install=$src/integrations/browser/host/install.sh
fake=$src/tests/integrations/browser/fake-rill
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
export HOME=$work/home XDG_CONFIG_HOME=$work/home/.config XDG_DATA_HOME=$work/home/.local/share
mkdir -p "$HOME"
unset APPIMAGE
fail() { echo "FAIL: $*" >&2; exit 1; }

# One identity everywhere: the key in the extension's manifest gives Chromium's ID.
python3 - "$src" "$build" <<'PY'
import base64, hashlib, json, re, sys
src, build = sys.argv[1:]
manifest = json.load(open(f'{src}/integrations/browser/extension/manifest.json'))
digest = hashlib.sha256(base64.b64decode(manifest['key'])).hexdigest()[:32]
chromium = ''.join(chr(ord('a') + int(c, 16)) for c in digest)
firefox = manifest['browser_specific_settings']['gecko']['id']
script = open(f'{src}/integrations/browser/host/install.sh').read()
cmake = open(f'{src}/integrations/browser/CMakeLists.txt').read()
assert f'chromium_id={chromium}\n' in script and f'firefox_id={firefox}\n' in script, 'install.sh'
assert f'RILL_CHROMIUM_EXTENSION_ID {chromium})' in cmake and f'RILL_FIREFOX_EXTENSION_ID {firefox})' in cmake, 'CMake'
host = json.load(open(f'{build}/integrations/browser/chromium/org.rill.browser_host.json'))
assert host['allowed_origins'] == [f'chrome-extension://{chromium}/'], host
assert json.load(open(f'{build}/integrations/browser/firefox/org.rill.browser_host.json'))['allowed_extensions'] == [firefox]
# Only what saving a tab needs: no background page, content script, host access or tab listing.
assert manifest['permissions'] == ['activeTab', 'nativeMessaging'], manifest['permissions']
for key in ('background', 'content_scripts', 'host_permissions', 'optional_permissions', 'optional_host_permissions',
            'web_accessible_resources', 'externally_connectable'):
    assert key not in manifest, key
assert manifest['commands']['_execute_action']['suggested_key']['default'] == 'Alt+Shift+R'
print('identity and permissions agree')
PY

expect_failure() {
    local message=$1 status=0 output
    shift
    output=$(bash "$install" "$@" 2>&1) || status=$?
    [[ $status != 0 && $output == *"$message"* ]] || fail "expected '$message' from install.sh $*, got ($status) $output"
}

# Nothing to register for without a browser profile, or a host.
expect_failure "no Chromium, Chrome, Brave or Firefox profile found" --host "$host" --rill "$fake"
expect_failure "rill-browser-host not found" --rill "$fake"
expect_failure "not an executable Rill" --host "$host" --rill "$work/missing" --browser chromium
expect_failure "unknown browser: safari" --host "$host" --browser safari
expect_failure "leave out --host and --rill" --appimage "$fake" --host "$host"
[[ ! -e $XDG_DATA_HOME/rill-browser-host ]] || fail "a failed install left files behind"

# Registers each browser that has a profile: Chromium and a Firefox with an XDG profile here.
mkdir -p "$XDG_CONFIG_HOME/chromium" "$XDG_CONFIG_HOME/mozilla/firefox"
db="$work/a library's \"copy\".db"
bash "$install" --host "$host" --rill "$fake" --db "$db" >"$work/out"
launcher=$XDG_DATA_HOME/rill-browser-host/rill-browser-host
chromium=$XDG_CONFIG_HOME/chromium/NativeMessagingHosts/org.rill.browser_host.json
firefox=$HOME/.mozilla/native-messaging-hosts/org.rill.browser_host.json
[[ -f $chromium && -f $firefox && -x $launcher ]] || fail "missing files: $(cat "$work/out")"
[[ ! -e $XDG_CONFIG_HOME/google-chrome && ! -e $XDG_CONFIG_HOME/BraveSoftware ]] || fail "registered a browser without a profile"
[[ -f $XDG_DATA_HOME/rill-browser-host/extension/manifest.json ]] || fail "extension not copied"
grep -q "Load the extension from $XDG_DATA_HOME/rill-browser-host/extension" "$work/out" || fail "no next step"
python3 - "$chromium" "$firefox" "$launcher" <<'PY'
import json, sys
chromium, firefox, launcher = sys.argv[1:]
for path, key, value in ((chromium, 'allowed_origins', ['chrome-extension://defnchfghchileojeakfgljbkcclmgco/']),
                         (firefox, 'allowed_extensions', ['save-tab@rill.zainouhq'])):
    m = json.load(open(path))
    assert m['name'] == 'org.rill.browser_host' and m['type'] == 'stdio' and m['path'] == launcher, m
    assert m[key] == value, m
PY

# The launcher runs the host as a browser would, with the paths intact, and Rill gets only the address.
browse() {   # browse LAUNCHER MODE URL: one request as Chromium sends it; prints the reply
    python3 - "$@" <<'PY'
import json, os, struct, subprocess, sys
launcher, mode, url = sys.argv[1:]
body = json.dumps({'version': 1, 'url': url}).encode()
env = dict(os.environ, FAKE_RILL_MODE=mode, FAKE_RILL_DIR=os.environ['FAKE_RILL_DIR'])
out = subprocess.run([launcher, 'chrome-extension://defnchfghchileojeakfgljbkcclmgco/'], input=struct.pack('=I', len(body)) + body,
                     capture_output=True, env=env, timeout=60).stdout
length, = struct.unpack('=I', out[:4])
print(out[4:4 + length].decode())
PY
}
export FAKE_RILL_DIR=$work/fake
mkdir -p "$FAKE_RILL_DIR"
reply=$(browse "$launcher" extracted "https://example.org/čaj")
[[ $reply == '{"extracted":true,"id":"7","ok":true,"version":1}' ]] || fail "reply $reply"
printf -v expected 'save\n--json\n--db\n%s\n--\nhttps://example.org/čaj\n' "$db"
[[ $(cat "$FAKE_RILL_DIR/args")$'\n' == "$expected" ]] || fail "args $(cat "$FAKE_RILL_DIR/args")"

# Naming a browser registers it even without a profile, and installing again replaces the launcher.
bash "$install" --host "$host" --rill "$fake" --browser brave >/dev/null
brave=$XDG_CONFIG_HOME/BraveSoftware/Brave-Browser/NativeMessagingHosts/org.rill.browser_host.json
[[ -f $brave ]] || fail "brave not registered"
grep -q -- "--db" "$launcher" && fail "the launcher kept the old library"

# --uninstall removes every manifest and the launcher, and says so.
bash "$install" --uninstall >"$work/out"
for file in "$chromium" "$firefox" "$brave" "$launcher"; do [[ ! -e $file ]] || fail "left $file"; done
grep -q "Removed $chromium" "$work/out" || fail "uninstall output: $(cat "$work/out")"
[[ $(bash "$install" --uninstall) == "Rill's browser host was not registered for this user." ]] || fail "second uninstall"

# The AppImage: the launcher runs the image with --browser-host, AppRun starts the host inside it, and the
# host saves through the image again. A stand-in AppDir holds the built host and the fake Rill.
appdir=$work/Rill.AppDir
mkdir -p "$appdir/usr/bin" "$appdir/usr/libexec/rill"
cp "$src/data/appimage/AppRun" "$appdir/AppRun"
cp "$host" "$appdir/usr/libexec/rill/rill-browser-host"
cp "$fake" "$appdir/usr/bin/rill"
mkdir -p "$appdir/usr/share/rill/browser"
cp "$install" "$appdir/usr/share/rill/browser/install.sh"
cp -R "$src/integrations/browser/extension" "$appdir/usr/share/rill/browser/extension"
[[ $("$appdir/AppRun" --browser-host-install 2>&1) == *"from the AppImage"* ]] || fail "AppRun registered without an AppImage"
export APPIMAGE=$appdir/AppRun   # what the AppImage runtime sets
"$appdir/AppRun" --browser-host-install --browser chromium >/dev/null
grep -q -- "--browser-host" "$launcher" || fail "AppImage launcher: $(cat "$launcher")"
grep -q -- "$appdir/AppRun" "$launcher" || fail "AppImage launcher: $(cat "$launcher")"
[[ -f $XDG_DATA_HOME/rill-browser-host/extension/manifest.json ]] || fail "AppImage extension not copied"
reply=$(browse "$launcher" link "https://example.org/")
[[ $reply == *'"id":"8"'* ]] || fail "AppImage reply $reply"
[[ $(head -1 "$FAKE_RILL_DIR/args") == save ]] || fail "AppImage args $(cat "$FAKE_RILL_DIR/args")"
# Without the runtime, as from an extracted AppDir, AppRun runs its own Rill.
unset APPIMAGE
reply=$(browse "$launcher" extracted "https://example.org/")
[[ $reply == *'"ok":true'* ]] || fail "extracted AppDir reply $reply"
# Anything else starts Rill with the arguments unchanged.
FAKE_RILL_MODE=none "$appdir/AppRun" --version "two words" </dev/null
[[ $(cat "$FAKE_RILL_DIR/args") == $'--version\ntwo words' ]] || fail "AppRun passthrough $(cat "$FAKE_RILL_DIR/args")"
APPIMAGE=$appdir/AppRun "$appdir/AppRun" --browser-host-install --uninstall >/dev/null
[[ ! -e $launcher && ! -e $chromium ]] || fail "AppImage uninstall left files"
echo "install: ok"
