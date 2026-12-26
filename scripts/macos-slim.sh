#!/usr/bin/env bash
# Leaves out of a deployed, not yet signed Rill.app what it never uses:
#   scripts/macos-slim.sh Rill.app arm64|x86_64|universal
# Qt WebEngine is most of the app, once for each processor. Written for macOS's stock bash 3.2.
set -euo pipefail
app=$1
processor=$2
contents=$app/Contents
engine=$contents/Frameworks/QtWebEngineCore.framework/Versions/A/Resources

rm "$engine/qtwebengine_devtools_resources.pak"
# Rill is in English, and so are the engine's own few messages, such as those about a wrong form entry. Sites still
# see the language of the Mac.
[ -s "$engine/qtwebengine_locales/en-US.pak" ]
find "$engine/qtwebengine_locales" -type f ! -name en-US.pak -delete
# macdeployqt takes every style of Qt Quick Controls. Rill uses Basic, and Qt's own dialogs and menus use macOS,
# which needs Fusion.
for style in FluentWinUI3 Imagine Material Universal iOS; do
    lower=$(tr '[:upper:]' '[:lower:]' <<< "$style")
    name=QtQuickControls2${style/iOS/IOS}
    rm -r "$contents/Frameworks/$name.framework" "$contents/Frameworks/${name}StyleImpl.framework" \
        "$contents/PlugIns/quick/libqtquickcontrols2${lower}styleplugin.dylib" \
        "$contents/PlugIns/quick/libqtquickcontrols2${lower}styleimplplugin.dylib" \
        "$contents/Resources/qml/QtQuick/Controls/$style"
done
# A style for Qt Widgets, which Rill has none of.
rm -r "$contents/PlugIns/styles" "$contents/Frameworks/QtWidgets.framework"

[ "$processor" != universal ] || exit 0
while IFS= read -r -d '' file; do
    processors=$(lipo -archs "$file" 2>/dev/null) || continue      # not a program
    [ "$processors" = "$processor" ] || lipo "$file" -thin "$processor" -output "$file"
done < <(find "$app" -type f -print0)
