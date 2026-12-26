#!/usr/bin/env bash
# Signs the Rill.app in STAGE and wraps it with an Applications shortcut: scripts/macos-dmg.sh STAGE DMG VERSION
# SIGN_IDENTITY names a Developer ID certificate (default "-", ad hoc) and NOTARY_PROFILE notarytool credentials.
# Written for macOS's stock bash 3.2.
set -euo pipefail
stage=$1
dmg=$2
version=$3
identity=${SIGN_IDENTITY:--}
profile=${NOTARY_PROFILE:-}
scripts=$(dirname "$0")

"$scripts/macos-sign.sh" "$stage/Rill.app" "$identity"
# The app needs its own ticket to start on a Mac that is offline, because it leaves the DMG behind.
[ -z "$profile" ] || "$scripts/macos-notarize.sh" "$stage/Rill.app" "$profile"
ln -s /Applications "$stage/Applications"
hdiutil create -volname "Rill $version" -srcfolder "$stage" -ov -format ULMO "$dmg"
[ "$identity" = - ] || codesign --sign "$identity" --timestamp "$dmg"
[ -z "$profile" ] || "$scripts/macos-notarize.sh" "$dmg" "$profile"
hdiutil verify "$dmg"
echo "Built $dmg"
