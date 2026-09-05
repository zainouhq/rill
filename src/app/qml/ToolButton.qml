import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Item {
    id: button
    property string glyph: ""
    property string label: ""
    property bool active: false
    property bool enabled: true
    signal clicked()
    width: 28; height: 28
    opacity: enabled ? 1 : 0.4
    Controls.ToolTip.visible: hover.hovered && label !== ""
    Controls.ToolTip.text: label
    Controls.ToolTip.delay: 600

    Rectangle {
        anchors.fill: parent
        color: Theme.foreground
        opacity: tap.pressed ? Style.fillPressed : button.active ? Style.fillSelected : hover.hovered ? Style.fillHover : 0
        Behavior on opacity { NumberAnimation { duration: Style.d(Style.hover) } }
    }
    Text {
        anchors.centerIn: parent
        text: button.glyph
        color: button.active ? Theme.accent : Theme.foreground
        font.family: Theme.fontFamily; font.pixelSize: 13
        Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } }
    }
    HoverHandler { id: hover }
    TapHandler { id: tap; enabled: button.enabled; onTapped: button.clicked() }
}
