import QtQuick
import Rill

// One instance for the window. A separate instance can preview a platform without
// changing Qt's platform plugin or the application's live theme.
QtObject {
    id: desktop
    property string platform: Theme.omarchy ? "omarchy" : Qt.platform.os === "osx" ? "macos" : Qt.platform.os
    readonly property bool windows: platform === "windows"
    readonly property bool macOS: platform === "macos"
    readonly property bool nativeUi: macOS || windows
    readonly property string uiFamily: nativeUi ? Theme.systemFontFamily : Theme.fontFamily
    readonly property string readingFamily: Theme.readingFontFamily

    readonly property color titleSearchSurface: Theme.dark ? Theme.lighterBackground : Theme.background
    readonly property color sidebarSurface: macOS
        ? Qt.tint(Theme.background, Theme.withAlpha(Theme.accent, Theme.dark ? 0.12 : 0.09))
        : Theme.darkBackground
    readonly property real fillSelected: 0.18
    readonly property color selectionFill: macOS || platform === "omarchy" ? Theme.selection
                                           : Theme.withAlpha(windows ? Theme.accent : Theme.foreground, fillSelected)
    readonly property color storySelection: macOS ? (Theme.dark ? "#414d60" : "#49617c") : selectionFill
    readonly property color inactiveFill: Theme.withAlpha(Theme.foreground, 0.10)
    readonly property int selectionRadius: macOS ? 9 : windows ? 5 : 0
    readonly property int focusWidth: nativeUi ? 2 : 1
    readonly property int rowEdge: macOS ? 0 : 3
    // Reserve all nine actions, including Tags and Highlights on a saved story.
    readonly property int actionMin: 28
    readonly property int groupInset: 10
    readonly property int groupGap: 20
    readonly property int groupedToolbarMin: 9 * actionMin + 2 * (groupInset + groupGap)

    // Shrinking text keeps the original hit areas. Larger type grows the rows.
    function px(size) { return Math.round(size * Theme.textSize / 12) }
    function fit(size) { return Math.max(size, px(size)) }
    // Measure the actual resolved family once. Every delegate and the paging math must
    // agree on the same height, whether a story has a summary or a second title line.
    readonly property FontMetrics title: FontMetrics {
        font.family: desktop.uiFamily
        font.pixelSize: desktop.px(desktop.macOS && !App.settings.compactList ? 15 : desktop.nativeUi ? 14 : 13)
        font.weight: Font.DemiBold
    }
    readonly property FontMetrics metadata: FontMetrics {
        font.family: desktop.uiFamily
        font.pixelSize: desktop.px(desktop.nativeUi ? 12 : 11)
    }
    readonly property FontMetrics label: FontMetrics {
        font.family: desktop.uiFamily
        font.pixelSize: desktop.px(desktop.nativeUi ? 13 : 12)
    }
    // One box for a feed in the sidebar and beside its articles. Large type leaves the
    // narrowest list little room for a title, so the box stops growing before the text does.
    readonly property int feedIconSize: Math.min(24, fit(macOS ? 22 : 18))
    readonly property int metadataHeight: Math.max(fit(14), Math.ceil(metadata.height))
    readonly property int rowTextHeight: metadataHeight + Math.ceil(title.height) +
                                         Math.ceil(Math.max(title.height, label.height)) + 8
    readonly property int standardRowHeight: Math.max(fit(macOS ? 98 : windows ? 81 : 79), rowTextHeight + 12)
}
