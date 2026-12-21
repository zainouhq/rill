import QtQuick
import Rill

// A feed's own icon on a light frame, so dark and transparent artwork stays visible on any
// theme. Without a readable icon, a symbol on a quiet box keeps the column even.
Rectangle {
    id: box
    property string path
    property bool failing: false
    property color surface: Theme.background             // what the box is drawn on
    property color symbolColor: Theme.foreground
    readonly property bool framed: image.status === Image.Ready && !failing
    implicitWidth: Style.desktop.feedIconSize
    implicitHeight: implicitWidth
    radius: Math.min(5, Style.desktop.selectionRadius)
    color: framed ? (Theme.dark ? "#e4e4e4" : "white") : Theme.withAlpha(symbolColor, 0.14)
    border.width: framed && !Theme.dark ? 1 : 0
    border.color: "#c4c4c4"
    Accessible.ignored: true

    Image {
        id: image
        objectName: "feedImage"
        anchors.fill: parent
        anchors.margins: 2
        source: {
            if (!box.path) return ""
            // The cache path is a filename, including any literal %, # or ? in the profile directory.
            const path = encodeURI(box.path).replace(/#/g, "%23").replace(/\?/g, "%3F")
            return (path.startsWith("/") ? "file://" : "file:///") + path
        }
        visible: box.framed
        fillMode: Image.PreserveAspectFit
        sourceSize: Qt.size(width * 2, height * 2)
        Accessible.ignored: true
    }
    Icon {
        objectName: "feedSymbol"
        anchors.centerIn: parent
        visible: !box.framed
        size: Math.round(box.width * 0.64)
        source: box.failing ? Icons.warning : Icons.rss
        color: Style.readable(box.symbolColor, Qt.tint(box.surface, box.color), 3)
    }
}
