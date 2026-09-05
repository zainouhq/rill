import QtQuick
import QtQuick.Dialogs
import Rill

Item {
    id: page
    property bool open: false
    signal addFreshRss()
    signal relogin(int accountId)
    signal removeAccount(int accountId)
    anchors.fill: parent
    visible: opacity > 0
    opacity: open ? 1 : 0
    z: 55
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
    function show() { open = true; content.forceActiveFocus() }
    function close() { open = false }

    Rectangle { anchors.fill: parent; color: Theme.background }
    Rectangle {
        anchors.fill: parent
        anchors.margins: 0
        color: "transparent"
        Text { x: 32; y: 24; text: "Settings"; color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: 18; font.bold: true }
        ToolButton { anchors { right: parent.right; top: parent.top; margins: 20 } glyph: Icons.close; label: "Close (Esc)"; onClicked: page.close() }
        Flickable {
            id: content
            anchors { fill: parent; topMargin: 64; leftMargin: 32; rightMargin: 32; bottomMargin: 24 }
            contentHeight: column.height
            clip: true
            focus: true
            Keys.onEscapePressed: page.close()
            Column {
                id: column
                width: Math.min(640, content.width)
                spacing: 24

                Column { width: parent.width; spacing: 0
                    Text { text: "GENERAL"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11; font.bold: true; bottomPadding: 8 }
                    SettingRow { label: "Refresh every"; hint: "0 = manual only (R)"
                        Row { spacing: 4
                            Repeater { model: [0, 5, 15, 30, 60]
                                ToolButton { required property int modelData; width: 36; glyph: modelData === 0 ? "off" : modelData + "m"; active: App.settings.refreshIntervalMinutes === modelData; onClicked: App.settings.refreshIntervalMinutes = modelData } } } }
                    SettingRow { label: "Keep read articles for"; hint: "days; starred articles are always kept"
                        Row { spacing: 4
                            Repeater { model: [7, 30, 90, 365]
                                ToolButton { required property int modelData; width: 40; glyph: modelData + "d"; active: App.settings.retentionDays === modelData; onClicked: App.settings.retentionDays = modelData } } } }
                    SettingRow { label: "Open on"; hint: "view shown at start"
                        Row { spacing: 4
                            Repeater { model: ["Unread", "Starred", "Read Later", "All"]
                                ToolButton { required property int index; required property string modelData; width: 80; glyph: modelData; active: App.settings.startView === index; onClicked: App.settings.startView = index } } } }
                    SettingRow { label: "Reduce motion"; hint: "sets every animation to 0 ms"
                        Toggle { checked: App.settings.reduceMotion; onToggled: function(c) { App.settings.reduceMotion = c } } }
                }

                Column { width: parent.width; spacing: 0
                    Text { text: "READING"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11; font.bold: true; bottomPadding: 8 }
                    SettingRow { label: "Article font"; hint: "empty = system sans-serif (" + Theme.readingFontFamily + ")"
                        TextField { width: 220; text: App.settings.readingFont; placeholder: "Font family"; onAccepted: App.settings.readingFont = text } }
                    SettingRow { label: "Article size"
                        Row { spacing: 4
                            Repeater { model: [15, 17, 19, 21]
                                ToolButton { required property int modelData; width: 36; glyph: modelData + ""; active: App.settings.readingFontSize === modelData; onClicked: App.settings.readingFontSize = modelData } } } }
                    SettingRow { label: "Bionic Reading"; hint: "Shift+B toggles it per session too"
                        Toggle { checked: App.settings.bionic; onToggled: function(c) { App.settings.bionic = c } } }
                }

                Column { width: parent.width; spacing: 0
                    Text { text: "ACCOUNTS"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11; font.bold: true; bottomPadding: 8 }
                    Repeater {
                        model: App.accounts
                        SettingRow {
                            id: accountRow
                            required property var model
                            property bool on: App.markReadOnScroll(model.accountId)
                            property var details: App.accountDetails(model.accountId)
                            visible: model.accountId > 0
                            height: visible ? 40 : 0
                            label: model.name
                            hint: model.kind === "freshrss" ? "FreshRSS" : model.kind === "readlater" ? "Saved links" : "Local feeds"
                            Connections {
                                target: App.accounts
                                function onDataChanged() { accountRow.details = App.accountDetails(accountRow.model.accountId) }
                                function onModelReset() { accountRow.details = App.accountDetails(accountRow.model.accountId) }
                            }
                            Text { text: "mark read on scroll"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11; anchors.verticalCenter: parent.verticalCenter }
                            Toggle { checked: on; onToggled: function(c) { App.setMarkReadOnScroll(model.accountId, c); on = c } }
                            ToolButton { visible: accountRow.model.kind === "freshrss"; glyph: Icons.trash; label: "Remove account"; onClicked: page.removeAccount(accountRow.model.accountId) }
                            ToolButton { visible: accountRow.details.needsLogin === true; glyph: Icons.user; label: "Sign in again"; onClicked: page.relogin(accountRow.model.accountId) }
                        }
                    }
                    SettingRow { label: "FreshRSS"; hint: "Sync with a FreshRSS server (Google Reader API)"
                        ToolButton { glyph: Icons.plus; label: "Add account…"; onClicked: page.addFreshRss() } }
                }

                Column { width: parent.width; spacing: 0
                    Text { text: "IMPORT / EXPORT"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11; font.bold: true; bottomPadding: 8 }
                    SettingRow { label: "Import OPML"; hint: "adds subscriptions to the Local account"
                        ToolButton { glyph: Icons.plus; label: "Choose file"; onClicked: importDialog.open() } }
                    SettingRow { label: "Export OPML"; hint: "Local account subscriptions"
                        ToolButton { glyph: Icons.external; label: "Choose file"; onClicked: exportDialog.open() } }
                }

                Column { width: parent.width; spacing: 0
                    Text { text: "SHORTCUTS"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11; font.bold: true; bottomPadding: 8 }
                    Repeater {
                        model: [["Left / Right", "focus previous / next pane"], ["U", "show / hide Accounts"], ["J / K", "next / previous item"], ["N / P", "next / previous subscription"],
                                ["X", "expand / collapse folder"], ["M", "toggle read"], ["S", "toggle starred"], ["C", "clear read items"], ["R", "refresh all"],
                                ["B", "open in browser (background)"], ["V", "open in browser"], ["Ctrl+N", "add subscription"], ["Space / Shift+Space", "page down (then next unread) / page up"],
                                ["A", "mark all read"], ["T", "Reader View"], ["Shift+B", "Bionic Reading"], ["L", "save to Read Later"], ["Shift+C", "copy link"],
                                ["/ or Ctrl+F", "search"], ["Ctrl+L", "save a URL to Read Later"], ["Ctrl+,", "settings"], ["Ctrl+\\", "collapse / expand the sidebar"], ["Escape", "close / back"]]
                        SettingRow { required property var modelData; label: modelData[0]; hint: modelData[1]; height: 34 }
                    }
                }
            }
        }
    }
    FileDialog { id: importDialog; title: "Import OPML"; nameFilters: ["OPML files (*.opml *.xml)", "All files (*)"]
                 onAccepted: App.toast(App.importOpml(decodeURIComponent(selectedFile.toString().replace("file://", "")))) }
    FileDialog { id: exportDialog; title: "Export OPML"; fileMode: FileDialog.SaveFile; defaultSuffix: "opml"; nameFilters: ["OPML files (*.opml)"]
                 onAccepted: App.toast(App.exportOpml(decodeURIComponent(selectedFile.toString().replace("file://", "")))) }
}
