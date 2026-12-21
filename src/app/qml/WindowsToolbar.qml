import QtQuick
import Rill

Rectangle {
    id: bar
    required property bool searching
    required property bool readerVisible
    readonly property int clearance: Math.max(176, caption.buttonWidth + 32)
    // ApplicationWindow updates the header's width during layout, after it
    // has read the header height. Use the actual window width for both modes.
    readonly property bool fits: Window.window !== null && Window.window.width >= Math.max(700, 2 * clearance + Style.fit(260))
    readonly property bool requested: readerVisible && Style.desktop.windows && fits
    readonly property bool dark: Theme.dark
    readonly property real scaleFactor: Screen.devicePixelRatio
    property bool extended: false
    readonly property Item searchHost: visible ? box : null
    visible: requested && extended
    height: visible ? box.height + 16 : 0
    color: Qt.tint(Theme.darkBackground, Theme.withAlpha(Theme.accent, 0.06))

    WindowsCaption { id: caption }
    // Let Qt finish changing the native geometry before asking for a frame
    // recalculation. The same field can stay focused throughout the change.
    function updateFrame() {
        if (Window.window && Window.window.visible && (Style.desktop.windows || extended))
            extended = caption.configure(box, requested, dark)
    }
    onRequestedChanged: Qt.callLater(updateFrame)
    onScaleFactorChanged: Qt.callLater(updateFrame)
    onDarkChanged: Qt.callLater(updateFrame)
    Component.onCompleted: Qt.callLater(updateFrame)
    Connections {
        target: bar.Window.window
        function onVisibilityChanged() { Qt.callLater(bar.updateFrame) }
        function onActiveChanged() { if (bar.Window.window.active) Qt.callLater(bar.updateFrame) }
    }

    Text {
        anchors { left: parent.left; leftMargin: 18; verticalCenter: parent.verticalCenter }
        text: bar.Window.window ? bar.Window.window.title : ""
        font: Style.desktop.label.font
        color: Theme.foreground
    }
    Rectangle {
        id: box
        objectName: "titleSearch"
        anchors.centerIn: parent
        width: Math.max(0, Math.min(Style.fit(362), bar.width - 2 * bar.clearance))
        height: Math.max(32, Math.ceil(Style.desktop.title.height) + 10)
        color: Style.desktop.titleSearchSurface
        radius: 5
        border.color: Style.divider
        Rectangle {
            anchors { bottom: parent.bottom; left: parent.left; right: parent.right; leftMargin: 2; rightMargin: 2 }
            height: bar.searching ? 2 : 1
            color: bar.searching ? Style.readable(Theme.accent, box.color, 3) : Theme.darkForeground
        }
        Item {
            anchors.fill: parent
            visible: !bar.searching
            Icon { id: lens; x: 12; anchors.verticalCenter: parent.verticalCenter; source: Icons.search; color: Theme.lightForeground }
            Text {
                anchors { left: lens.right; leftMargin: 8; right: hint.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
                text: "Search articles"
                font.family: Style.desktop.uiFamily
                font.pixelSize: Style.px(13)
                color: Theme.lightForeground
                elide: Text.ElideRight
                Accessible.ignored: true
            }
            Text {
                id: hint
                anchors { right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
                text: KeyMap.label("Ctrl+F")
                font: Style.desktop.label.font
                color: Theme.lightForeground
                Accessible.ignored: true
            }
        }
    }
}
