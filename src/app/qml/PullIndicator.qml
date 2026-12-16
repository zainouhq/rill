import QtQuick
import Rill

Item {
    property real progress: 0          // 0..1 while pulling
    property bool spinning: false
    height: 32
    Text {
        anchors.centerIn: parent
        text: Icons.refresh
        color: Theme.accent
        font.family: Theme.fontFamily; font.pixelSize: Style.px(14)
        opacity: spinning ? 1 : Math.min(1, progress)
        rotation: spinning ? 0 : progress * 180
        RotationAnimation on rotation { running: spinning && !Style.reduceMotion; from: 0; to: 360; duration: 900; loops: Animation.Infinite }
    }
}
