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
# Rill's package puts a host where install.sh looks when given none.
system_host=""
for candidate in /usr/lib/rill/rill-browser-host /usr/libexec/rill/rill-browser-host; do
    [[ -x $candidate ]] && system_host=$candidate
done
if [[ -z $system_host ]]; then
    expect_failure "rill-browser-host not found" --rill "$fake"
else
    echo "SKIP the missing-host check: Rill's package installed $system_host"
fi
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
assert len(out) == 4 + length, (length, out)   # exactly one message, its length in bytes
print(out[4:].decode())
PY
}
export FAKE_RILL_DIR=$work/fake
mkdir -p "$FAKE_RILL_DIR"
reply=$(browse "$launcher" extracted "https://example.org/čaj")
[[ $reply == '{"extracted":true,"id":"7","ok":true,"version":1}' ]] || fail "reply $reply"
printf -v expected 'save\n--json\n--stdin\n--db\n%s\n' "$db"
[[ $(cat "$FAKE_RILL_DIR/args")$'\n' == "$expected" ]] || fail "args $(cat "$FAKE_RILL_DIR/args")"
[[ $(cat "$FAKE_RILL_DIR/stdin") == https://example.org/čaj ]] || fail "input $(cat "$FAKE_RILL_DIR/stdin")"

# Naming a browser registers it even without a profile, and installing again replaces the launcher.
bash "$install" --host "$host" --rill "$fake" --browser brave >/dev/null
brave=$XDG_CONFIG_HOME/BraveSoftware/Brave-Browser/NativeMessagingHosts/org.rill.browser_host.json
[[ -f $brave ]] || fail "brave not registered"
grep -q -- "--db" "$launcher" && fail "the launcher kept the old library"

# --uninstall removes every manifest and the launcher, and says so.
bash "$install" --uninstall >"$work/out"
for file in "$chromium" "$firefox" "$brave" "$launcher"; do [[ ! -e $file ]] || fail "left $file"; done
grep -q "Removed $chromium" "$work/out" || fail "uninstall output: $(cat "$work/out")"
[[ $(bash "$install" --uninstall | head -1) == "Rill's browser host was not registered for this user." ]] || fail "second uninstall"

# The AppImage: the launcher runs the image with --browser-host, AppRun starts the host inside it, and the
# host saves through the image again. A stand-in AppDir holds the built host and the fake Rill, and a stand-in
# image enters it the way the AppImage runtime does, counting each entry.
appdir=$work/Rill.AppDir
mkdir -p "$appdir/usr/bin" "$appdir/usr/libexec/rill" "$appdir/usr/share/rill/browser"
cp "$src/data/appimage/AppRun" "$appdir/AppRun"
cp "$host" "$appdir/usr/libexec/rill/rill-browser-host"
cp "$fake" "$appdir/usr/bin/rill"
cp "$install" "$appdir/usr/share/rill/browser/install.sh"
cp -R "$src/integrations/browser/extension" "$appdir/usr/share/rill/browser/extension"
image=$work/Rill-0.1.0-x86_64.AppImage
printf '#!/bin/sh\necho entered >> "%s/entries"\nAPPIMAGE="$0" APPDIR="%s" exec "%s/AppRun" "$@"\n' "$work" "$appdir" "$appdir" >"$image"
chmod +x "$image"
[[ $("$appdir/AppRun" --browser-host-install 2>&1) == *"from the AppImage"* ]] || fail "AppRun registered without an AppImage"
"$image" --browser-host-install --browser chromium >/dev/null
grep -q -- "'$image' '--browser-host'" "$launcher" || fail "AppImage launcher: $(cat "$launcher")"
[[ -f $XDG_DATA_HOME/rill-browser-host/extension/manifest.json ]] || fail "AppImage extension not copied"
rm -f "$work/entries"
reply=$(browse "$launcher" link "https://example.org/")
[[ $reply == *'"id":"8"'* ]] || fail "AppImage reply $reply"
[[ $(cat "$FAKE_RILL_DIR/args") == $'save\n--json\n--stdin' ]] || fail "AppImage args $(cat "$FAKE_RILL_DIR/args")"
[[ $(cat "$FAKE_RILL_DIR/stdin") == https://example.org/ ]] || fail "AppImage input $(cat "$FAKE_RILL_DIR/stdin")"
[[ $(wc -l <"$work/entries") == 2 ]] || fail "the save did not run the image again: $(cat "$work/entries")"
# Without the runtime, as from an extracted AppDir, AppRun runs its own Rill. So does an image variable that
# another AppImage left in the environment.
printf '#!/bin/sh\ntouch "%s/foreign"\nexit 1\n' "$work" >"$work/foreign.AppImage"
chmod +x "$work/foreign.AppImage"
for environment in "APPIMAGE=" "APPIMAGE=$work/foreign.AppImage APPDIR=$work"; do
    reply=$(env $environment FAKE_RILL_DIR="$FAKE_RILL_DIR" python3 - "$appdir/AppRun" <<'PY'
import json, struct, subprocess, sys
body = json.dumps({'version': 1, 'url': 'https://example.org/'}).encode()
out = subprocess.run([sys.argv[1], '--browser-host', 'chrome-extension://defnchfghchileojeakfgljbkcclmgco/'],
                     input=struct.pack('=I', len(body)) + body, capture_output=True, timeout=60,
                     env={**__import__('os').environ, 'FAKE_RILL_MODE': 'extracted'}).stdout
print(out[4:].decode())
PY
)
    [[ $reply == *'"ok":true'* ]] || fail "AppRun with $environment: $reply"
done
[[ ! -e $work/foreign ]] || fail "AppRun ran another AppImage"
# Anything else starts Rill with the arguments unchanged.
FAKE_RILL_MODE=none "$appdir/AppRun" --version "two words" </dev/null
[[ $(cat "$FAKE_RILL_DIR/args") == $'--version\ntwo words' ]] || fail "AppRun passthrough $(cat "$FAKE_RILL_DIR/args")"

# An updated, moved or deleted AppImage (or a removed host): the launcher answers for it, naming the path,
# so that the popup says what to do instead of "the host stopped".
mv "$image" "$work/Rill-0.2.0-x86_64.AppImage"
reply=$(browse "$launcher" extracted "https://example.org/")
expected=$(python3 -c 'import json,sys; print(json.dumps({"version":1,"ok":False,"error":"no-rill","detail":sys.argv[1]}, separators=(",",":"), ensure_ascii=False))' "$image")
[[ $reply == "$expected" ]] || fail "moved AppImage: $reply"
"$work/Rill-0.2.0-x86_64.AppImage" --browser-host-install --uninstall >/dev/null
[[ ! -e $launcher && ! -e $chromium ]] || fail "AppImage uninstall left files"

# The same for a host given with --host, with characters JSON and the shell must escape in its path.
odd="$work/it's \"odd\" \\ čaj 日本"
mkdir -p "$odd"
cp "$host" "$odd/rill-browser-host"
bash "$install" --host "$odd/rill-browser-host" --rill "$fake" --browser chromium >/dev/null
reply=$(browse "$launcher" extracted "https://example.org/")
[[ $reply == *'"ok":true'* ]] || fail "odd host path: $reply"
rm "$odd/rill-browser-host"
reply=$(browse "$launcher" extracted "https://example.org/")
expected=$(python3 -c 'import json,sys; print(json.dumps({"version":1,"ok":False,"error":"no-rill","detail":sys.argv[1]}, separators=(",",":"), ensure_ascii=False))' "$odd/rill-browser-host")
[[ $reply == "$expected" ]] || fail "removed host: $reply (expected $expected)"
# A folder where the host was: still the launcher's own answer, not a failed exec.
mkdir "$odd/rill-browser-host"
reply=$(browse "$launcher" extracted "https://example.org/")
[[ $reply == "$expected" ]] || fail "folder in the host's place: $reply"

# As a browser does, keep the request pipe open after a request larger than the pipe's buffer: the
# launcher reads exactly that request and answers, without waiting for the pipe to close.
python3 - "$launcher" "$expected" <<'PY' || fail "the launcher did not answer an open pipe"
import json, select, struct, subprocess, sys
launcher, expected = sys.argv[1:]
body = json.dumps({'version': 1, 'url': 'https://example.org/' + 'a' * 100000}).encode()
p = subprocess.Popen([launcher, 'chrome-extension://defnchfghchileojeakfgljbkcclmgco/'], stdin=subprocess.PIPE,
                     stdout=subprocess.PIPE)
p.stdin.write(struct.pack('=I', len(body)) + body)
p.stdin.flush()
out = b''
while len(out) < 4 or len(out) < 4 + struct.unpack('=I', out[:4])[0]:
    ready, _, _ = select.select([p.stdout], [], [], 10)
    assert ready, ('no answer while the pipe is open', out)
    chunk = p.stdout.read1(65536)
    assert chunk, out
    out += chunk
assert out[4:].decode() == expected, out
assert p.wait(10) == 0
p.stdin.close()
PY

# The copy of install.sh beside the launcher can register again, keeping its extension copy, and removes
# everything on its own, as after Rill is removed.
copy=$XDG_DATA_HOME/rill-browser-host/install.sh
[[ -x $copy ]] || fail "install.sh not copied"
grep -q -- "$copy" "$launcher" || fail "the launcher does not say how to remove it: $(cat "$launcher")"
"$copy" --host "$host" --rill "$fake" --browser chromium >/dev/null || fail "registering again from the copy"
[[ -f $XDG_DATA_HOME/rill-browser-host/extension/manifest.json && -x $copy ]] || fail "the copy removed its own files"
reply=$(browse "$launcher" extracted "https://example.org/")
[[ $reply == *'"ok":true'* ]] || fail "after registering from the copy: $reply"
"$copy" --uninstall >"$work/out"
[[ ! -e $launcher && ! -e $chromium && ! -e $XDG_DATA_HOME/rill-browser-host ]] || fail "uninstall from the copy left files: $(cat "$work/out")"
echo "install: ok"
