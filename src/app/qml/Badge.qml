import QtQuick
import Rill

Text {
    property int value: 0

    text: value > 0 ? String(value) : ""
    color: Theme.accent
    font.family: Style.desktop.uiFamily
    font.pixelSize: Style.px(11)
    leftPadding: 4
    rightPadding: 4
    height: Style.fit(16)
    verticalAlignment: Text.AlignVCenter
}
