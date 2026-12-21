import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

// An item of Rill's context menus. A hidden item takes no room; a disabled one is dimmed.
Controls.MenuItem {
    id: mi
    height: visible ? implicitHeight : 0
    property color textColor: !enabled ? Theme.darkForeground : highlighted ? Theme.brightForeground : Theme.foreground
    contentItem: Text {
        text: mi.text; textFormat: Text.PlainText
        color: mi.textColor; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12)
        verticalAlignment: Text.AlignVCenter; leftPadding: 28; elide: Text.ElideRight
        Accessible.ignored: true
        Icon {
            x: 4; anchors.verticalCenter: parent.verticalCenter
            source: mi.icon.source; visible: ready
            color: mi.textColor
        }
    }
    background: Rectangle { implicitHeight: 28; color: Theme.foreground; opacity: mi.highlighted ? Style.fillHover : 0 }
}
