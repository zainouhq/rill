#!/usr/bin/env bash
# Has Apple notarize a signed app or DMG and staples the ticket: scripts/macos-notarize.sh Rill.app|Rill.dmg PROFILE
# PROFILE names credentials saved with `xcrun notarytool store-credentials`.
# Written for macOS's stock bash 3.2.
set -euo pipefail
target=$1
profile=$2
fail() { echo "macos-notarize: $1" >&2; exit 1; }

upload=$target
if [ -d "$target" ]; then      # Apple takes an app only in an archive
    temp=$(mktemp -d)
    trap 'rm -rf "$temp"' EXIT
    upload=$temp/upload.zip
    ditto -c -k --keepParent "$target" "$upload"
fi
result=$(xcrun notarytool submit "$upload" --keychain-profile "$profile" --wait --timeout 60m --output-format json) ||
    fail "the submission failed: $result"
# notarytool can succeed even when Apple rejects the upload.
status=$(plutil -extract status raw -o - - <<< "$result")
if [ "$status" != Accepted ]; then
    id=$(plutil -extract id raw -o - - <<< "$result")
    xcrun notarytool log "$id" --keychain-profile "$profile" >&2 || true
    fail "Apple did not notarize $target ($status)"
fi
# The ticket can take a moment to appear after Apple accepts an upload.
for pause in 10 30 60 0; do
    if xcrun stapler staple "$target"; then exit 0; fi
    sleep "$pause"
done
fail "could not staple the ticket to $target"
