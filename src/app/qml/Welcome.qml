pragma ComponentBehavior: Bound
import QtQuick
import Rill

Flickable {
    id: screen
    objectName: "firstLaunch"
    signal subscribeRequested()
    signal importRequested()
    signal connectRequested()
    signal settingsRequested()

    clip: true
    contentHeight: Math.max(height, actions.height + 24)
    boundsBehavior: Flickable.StopAtBounds
    function focusPrimary() { subscribe.forceActiveFocus(Qt.TabFocusReason) }
    function revealFocus() {
        if (visible && enabled) Style.reveal(screen, Window.activeFocusItem)
    }
    onHeightChanged: Qt.callLater(revealFocus)
    onContentHeightChanged: Qt.callLater(revealFocus)

    component Action: ToolButton {
        width: actions.width
        height: Math.max(38, implicitHeight + 16)
        wrapText: true
        cornerRadius: 6
        textColor: active ? Style.activeButtonText(Theme.background) : Style.readable(Theme.foreground, Theme.background)
        onActiveFocusChanged: if (activeFocus) Style.reveal(screen, this)
    }

    Column {
        id: actions
        anchors.horizontalCenter: parent.horizontalCenter
        y: (screen.contentHeight - height) / 2
        width: Math.min(Style.fit(320), screen.width - 40)
        spacing: 6
        Icon {
            anchors.horizontalCenter: parent.horizontalCenter
            size: screen.height < 460 ? 28 : 40
            source: Icons.rss
            color: Style.readable(Theme.accent, Theme.background, 3)
        }
        Text {
            width: parent.width
            text: "Welcome to Rill"
            font.family: Style.desktop.uiFamily
            font.pixelSize: Style.px(22)
            font.weight: Font.DemiBold
            color: Style.readable(Theme.brightForeground, Theme.background)
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
        }
        Text {
            width: parent.width
            text: "Add a feed URL, import a list or sync an account."
            font.family: Style.desktop.uiFamily
            font.pixelSize: Style.px(13)
            color: Style.readable(Theme.lightForeground, Theme.background)
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            bottomPadding: screen.height < 460 ? 4 : 12
        }
        Action {
            id: subscribe
            objectName: "welcomeSubscribe"
            glyph: "Add subscription"
            label: glyph + " (" + KeyMap.label("Ctrl+N") + ")"
            active: true
            onClicked: { forceActiveFocus(); screen.subscribeRequested() }
        }
        Action {
            objectName: "welcomeImport"
            glyph: "Import OPML"
            onClicked: { forceActiveFocus(); screen.importRequested() }
        }
        Action {
            objectName: "welcomeConnect"
            glyph: "Connect account"
            onClicked: { forceActiveFocus(); screen.connectRequested() }
        }
        Action {
            objectName: "welcomeSettings"
            glyph: "Settings"
            iconSource: Icons.settings
            textBesideIcon: true
            onClicked: { forceActiveFocus(); screen.settingsRequested() }
        }
    }
}
