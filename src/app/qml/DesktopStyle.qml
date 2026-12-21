import QtQuick
import Rill

// One instance for the window. A separate instance can preview a platform without
// changing Qt's platform plugin or the application's live theme.
QtObject {
    property string platform: Theme.omarchy ? "omarchy" : Qt.platform.os === "osx" ? "macos" : Qt.platform.os
    readonly property bool nativeUi: platform === "macos" || platform === "windows"
    readonly property string uiFamily: nativeUi ? Theme.systemFontFamily : Theme.fontFamily
    readonly property string readingFamily: Theme.readingFontFamily

    readonly property real fillSelected: 0.18
    readonly property color selectionFill: platform === "macos" ? Theme.selection
                                           : Theme.withAlpha(platform === "windows" ? Theme.accent : Theme.foreground, fillSelected)
    readonly property int selectionRadius: platform === "macos" ? 9 : platform === "windows" ? 5 : 0
    readonly property int focusWidth: nativeUi ? 2 : 1

    // Shrinking text keeps the original hit areas. Larger type grows the rows.
    function px(size) { return Math.round(size * Theme.textSize / 12) }
    function fit(size) { return Math.max(size, px(size)) }
    readonly property int standardRowHeight: fit(84)
}
