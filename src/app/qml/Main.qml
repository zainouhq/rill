import QtQuick
import QtQuick.Controls.Basic
import Rill

ApplicationWindow {
    id: win
    width: 1280; height: 800; visible: true
    title: "Rill"
    color: Theme.background

    Row {
        anchors.fill: parent

        Rectangle {
            id: sidebar
            width: 240; height: parent.height
            color: Theme.darkBackground
            ListView {
                id: sidebarList
                anchors.fill: parent
                model: App.sidebar
                clip: true
                delegate: Rectangle {
                    required property int index
                    required property var model
                    width: ListView.view.width
                    height: model.kind === "account" ? 32 : 28
                    color: ListView.isCurrentItem ? Theme.selection : "transparent"
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        x: 12 + model.depth * 14
                        text: model.title
                        color: model.kind === "account" ? Theme.darkForeground
                             : model.hasError ? Theme.red
                             : model.unreadCount > 0 ? Theme.brightForeground : Theme.foreground
                        font.family: Theme.fontFamily; font.pixelSize: 13
                        font.bold: model.kind === "account"
                    }
                    Text {
                        anchors.right: parent.right; anchors.rightMargin: 12
                        anchors.verticalCenter: parent.verticalCenter
                        visible: model.unreadCount > 0
                        text: model.unreadCount
                        color: Theme.accent
                        font.family: Theme.fontFamily; font.pixelSize: 12
                    }
                    MouseArea {
                        anchors.fill: parent
                        enabled: model.viewKind >= 0
                        onClicked: { sidebarList.currentIndex = index; App.selectView(model.viewKind, model.itemId) }
                    }
                }
            }
        }

        Rectangle { width: 1; height: parent.height; color: Theme.withAlpha(Theme.foreground, 0.25) }

        Rectangle {
            id: listPane
            width: 320; height: parent.height
            color: Theme.background
            ListView {
                id: articleList
                anchors.fill: parent
                model: App.articles
                clip: true
                focus: true
                onCurrentIndexChanged: {
                    const id = App.articles.articleIdAt(currentIndex)
                    if (id > 0) { detail.articleId = id; App.setRead(id, true) }
                }
                delegate: Rectangle {
                    required property int index
                    required property var model
                    width: ListView.view.width
                    height: 84
                    color: ListView.isCurrentItem ? Theme.selection : "transparent"
                    Rectangle { width: 8; height: 8; radius: 4; x: 10; y: 14; color: Theme.accent; visible: !model.isRead }
                    Column {
                        x: 26; y: 8; width: parent.width - 40; spacing: 2
                        Text { width: parent.width; text: model.feedTitle; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11; elide: Text.ElideRight }
                        Text { width: parent.width; text: model.title; color: model.isRead ? Theme.foreground : Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: 13; wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight }
                        Text { width: parent.width; text: model.summary; color: Theme.lightForeground; font.family: Theme.fontFamily; font.pixelSize: 11; elide: Text.ElideRight }
                    }
                    Text { anchors.right: parent.right; anchors.rightMargin: 10; y: 10; visible: model.isStarred; text: "★"; color: Theme.yellow; font.pixelSize: 12 }
                    MouseArea { anchors.fill: parent; onClicked: articleList.currentIndex = index }
                }
                Keys.onPressed: (event) => {
                    if (event.key === Qt.Key_J) { incrementCurrentIndex(); event.accepted = true }
                    else if (event.key === Qt.Key_K) { decrementCurrentIndex(); event.accepted = true }
                    else if (event.key === Qt.Key_S && detail.articleId > 0) { App.setStarred(detail.articleId, !detail.starred); event.accepted = true }
                    else if (event.key === Qt.Key_M && detail.articleId > 0) { App.setRead(detail.articleId, !detail.read); event.accepted = true }
                    else if (event.key === Qt.Key_V && detail.info.url) { Qt.openUrlExternally(detail.info.url); event.accepted = true }
                    else if (event.key === Qt.Key_R && (event.modifiers & Qt.ControlModifier)) { App.refresh(); event.accepted = true }
                }
            }
        }

        Rectangle { width: 1; height: parent.height; color: Theme.withAlpha(Theme.foreground, 0.25) }

        Rectangle {
            id: detail
            width: parent.width - 240 - 320 - 2; height: parent.height
            color: Theme.background
            property int articleId: 0
            property int version: 0
            property var info: (version, articleId > 0 ? App.articleDetails(articleId) : ({}))
            property bool starred: info.isStarred === true
            property bool read: info.isRead === true
            Connections { target: App.articles; function onDataChanged() { detail.version++ } }
            Flickable {
                anchors.fill: parent; anchors.margins: 24
                contentHeight: body.height; clip: true
                Column {
                    id: body
                    width: parent.width; spacing: 12
                    Text { width: parent.width; text: detail.info.title || ""; color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: 20; wrapMode: Text.WordWrap }
                    Text { text: (detail.info.feedTitle || "") + (detail.info.author ? " · " + detail.info.author : ""); color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 12 }
                    Text {
                        width: parent.width
                        text: detail.info.contentHtml || ""
                        textFormat: Text.RichText
                        color: Theme.foreground
                        font.family: Theme.readingFontFamily; font.pixelSize: 15
                        wrapMode: Text.WordWrap
                        onLinkActivated: (link) => Qt.openUrlExternally(link)
                    }
                }
            }
        }
    }

    footer: Rectangle {
        height: 24
        color: Theme.darkBackground
        Text {
            anchors.verticalCenter: parent.verticalCenter; x: 12
            text: App.syncing ? "Refreshing…" : (App.pendingCount > 0 ? App.statusMessage + "  ·  " + App.pendingCount + " pending" : App.statusMessage)
            color: Theme.darkForeground
            font.family: Theme.fontFamily; font.pixelSize: 11
        }
    }

    Component.onCompleted: { sidebarList.currentIndex = 0; App.selectView(0, 0) }
}
