#!/usr/bin/env bash
# Has Apple notarize a signed DMG and staples the ticket: scripts/macos-notarize.sh Rill.dmg PROFILE
# PROFILE names credentials saved with `xcrun notarytool store-credentials`.
# Written for macOS's stock bash 3.2.
set -euo pipefail
dmg=$1
profile=$2
fail() { echo "macos-notarize: $1" >&2; exit 1; }

result=$(xcrun notarytool submit "$dmg" --keychain-profile "$profile" --wait --timeout 60m --output-format json) ||
    fail "the submission failed: $result"
# notarytool can succeed even when Apple rejects the upload.
status=$(plutil -extract status raw -o - - <<< "$result")
if [ "$status" != Accepted ]; then
    id=$(plutil -extract id raw -o - - <<< "$result")
    xcrun notarytool log "$id" --keychain-profile "$profile" >&2 || true
    fail "Apple did not notarize $dmg ($status)"
fi
# The ticket can take a moment to appear after Apple accepts an upload.
for pause in 10 30 60 0; do
    if xcrun stapler staple "$dmg"; then exit 0; fi
    sleep "$pause"
done
fail "could not staple the ticket to $dmg"
