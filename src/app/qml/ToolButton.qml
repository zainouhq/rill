import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Item {
    id: button
    property url iconSource
    property string glyph: ""
    property bool textBesideIcon: false
    property bool leftAligned: false
    property alias font: glyphText.font
    property alias textColor: glyphText.color
    property string label: ""
    property bool active: false
    property bool accentText: active
    property bool wrapText: false
    property real cornerRadius: 0
    property color activeFill: Theme.withAlpha(Theme.foreground, Style.fillSelected)
    // Text metrics change with the resolved desktop font, even for an unchanged label.
    implicitWidth: glyphText.implicitWidth
    implicitHeight: glyphText.implicitHeight
    // A reused button can change targets while the pointer or Space is held.
    property int targetGeneration: 0
    property bool unmodifiedKeysOnly: false
    // Cancel activation if focus leaves the button before the release.
    property int spaceGeneration: -1
    onActiveFocusChanged: if (!activeFocus) spaceGeneration = -1
    signal clicked()
    width: 28; height: 28
    opacity: enabled ? 1 : 0.4
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.hover) } }
    activeFocusOnTab: true
    Accessible.role: Accessible.Button
    Accessible.name: label || glyph
    Accessible.onPressAction: if (enabled && visible) clicked()
    Controls.ToolTip.visible: hover.hovered && label !== ""
    Controls.ToolTip.text: label
    Controls.ToolTip.delay: 600

    // Tab inside a dialog or Settings stays there: the nearest ancestor with focusStep() owns the order.
    Keys.onTabPressed: e => e.accepted = Style.tabStep(button, e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = Style.tabStep(button, -1)
    // A focused button owns plain Enter and Space ahead of Main's reading shortcuts.
    Keys.onShortcutOverride: event => {
        if (!(event.modifiers & ~Qt.KeypadModifier)
                && [Qt.Key_Return, Qt.Key_Enter, Qt.Key_Space].includes(event.key))
            event.accepted = true
    }
    function activate(event) {
        if (unmodifiedKeysOnly && (event.modifiers & ~Qt.KeypadModifier)) { event.accepted = false; return }
        if (event.isAutoRepeat) return
        if (event.key === Qt.Key_Space) {
            ButtonKeys.holdSpace(button.Window.window)
            spaceGeneration = targetGeneration
        } else clicked()
    }
    Keys.onReleased: event => {
        if (event.key !== Qt.Key_Space || event.isAutoRepeat || spaceGeneration < 0) return
        const same = spaceGeneration === targetGeneration
        spaceGeneration = -1
        event.accepted = true
        if (same) button.clicked()
    }
    Keys.onSpacePressed: e => button.activate(e)
    Keys.onReturnPressed: e => button.activate(e)
    Keys.onEnterPressed: e => button.activate(e)

    Rectangle {
        anchors.fill: parent
        radius: button.cornerRadius
        color: tap.pressed ? Theme.withAlpha(Theme.foreground, Style.fillPressed) : button.active ? button.activeFill
             : Theme.withAlpha(Theme.foreground, hover.hovered ? Style.fillHover : 0)
        Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } }
    }
    Rectangle { anchors.fill: parent; radius: button.cornerRadius; color: "transparent"; border.width: 1; border.color: Theme.accent; visible: button.activeFocus }
    Icon {
        id: icon
        anchors.centerIn: parent
        anchors.horizontalCenterOffset: button.leftAligned ? (width - button.width) / 2 + 10 : button.textBesideIcon ? -(glyphText.implicitWidth + 6) / 2 : 0
        size: Math.min(Style.fit(18), 22, button.width, button.height)
        source: button.iconSource
        color: glyphText.color
        visible: ready
    }
    Text {
        id: glyphText
        visible: !icon.ready || button.textBesideIcon
        Accessible.ignored: true
        anchors.centerIn: parent
        readonly property real inset: button.leftAligned && button.textBesideIcon ? icon.size + 10 : 0
        anchors.horizontalCenterOffset: button.leftAligned ? inset / 2 : button.textBesideIcon && icon.ready ? (icon.size + 6) / 2 : 0
        width: button.wrapText ? Math.max(0, button.width - 16 - inset) : implicitWidth
        wrapMode: button.wrapText ? Text.Wrap : Text.NoWrap
        horizontalAlignment: button.leftAligned ? Text.AlignLeft : Text.AlignHCenter
        text: button.glyph
        textFormat: Text.PlainText
        color: button.accentText ? Theme.accent : Theme.foreground
        font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
        Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } }
    }
    HoverHandler { id: hover }
    // Exclusive grab: the default DragThreshold policy only grabs passively, which lets the tap reach handlers under a dialog or Settings too.
    TapHandler {
        id: tap
        enabled: button.enabled
        gesturePolicy: TapHandler.ReleaseWithinBounds
        property int pressedGeneration: 0
        onPressedChanged: if (pressed) pressedGeneration = button.targetGeneration
        onTapped: if (pressedGeneration === button.targetGeneration) button.clicked()
    }
}
