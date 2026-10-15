import QtQuick
import QtQuick.Dialogs
import Rill

FocusScope {
    id: page
    property bool open: false
    signal addFreshRss()
    signal relogin(int accountId)
    signal removeAccount(int accountId)
    signal closed()
    anchors.fill: parent
    visible: open || opacity > 0
    opacity: open ? 1 : 0
    z: 55
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
    // forceActiveFocus() on the page later (e.g. after a dialog opened from here closes) returns to the last focused control.
    function show() { fontField.text = App.settings.readingFont; open = true; content.forceActiveFocus() }
    function close() { if (!open) return; open = false; closed() }

    // Tab order: every visible, enabled tab stop on the page, wrapping, so focus never reaches the panes behind.
    function focusStep(step) {
        const stops = []
        ;(function walk(it) { for (let i = 0; i < it.children.length; ++i) { const c = it.children[i]; if (!c.visible || !c.enabled) continue; if (c.activeFocusOnTab) stops.push(c); walk(c) } })(page)
        if (stops.length === 0) return true
        const i = stops.findIndex(s => s.activeFocus)
        const next = stops[i < 0 ? (step > 0 ? 0 : stops.length - 1) : (i + step + stops.length) % stops.length]
        next.forceActiveFocus(Qt.TabFocusReason)
        if (next === closeButton) return true
        const y = next.mapToItem(content.contentItem, 0, 0).y   // scroll the stop into view
        let cy = content.contentY
        if (y < cy) cy = y - 8; else if (y + next.height > cy + content.height) cy = y + next.height - content.height + 8
        content.contentY = Math.max(0, Math.min(cy, content.contentHeight - content.height))
        return true
    }
    Keys.onTabPressed: e => e.accepted = focusStep(e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = focusStep(-1)
    Keys.onEscapePressed: page.close()

    // Opaque to input: nothing in the header or margins may reach the panes behind.
    MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; hoverEnabled: true; onWheel: w => w.accepted = true }
    Rectangle { anchors.fill: parent; color: Theme.background }
    Rectangle {
        anchors.fill: parent
        anchors.margins: 0
        color: "transparent"
        Text { x: 32; y: 24; text: "Settings"; color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: 18; font.bold: true }
        Flickable {
            id: content
            anchors { fill: parent; topMargin: 64; leftMargin: 32; rightMargin: 32; bottomMargin: 24 }
            contentHeight: column.height
            clip: true
            focus: true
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
                        TextField { id: fontField; width: 220; text: App.settings.readingFont; placeholder: "Font family"; onAccepted: App.settings.readingFont = text } }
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
                            // Assign first: the App call can rebuild App.accounts and destroy this delegate.
                            Toggle { checked: accountRow.on; onToggled: function(c) { accountRow.on = c; App.setMarkReadOnScroll(accountRow.model.accountId, c) } }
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
                        // Qt maps Ctrl to Command on macOS, so show the key the user actually presses there.
                        SettingRow { required property var modelData; label: Qt.platform.os === "osx" ? modelData[0].replace(/Ctrl\+/g, "⌘") : modelData[0]; hint: modelData[1]; height: 34 }
                    }
                }
            }
        }
        ToolButton { id: closeButton; anchors { right: parent.right; top: parent.top; margins: 20 } glyph: Icons.close; label: "Close (Esc)"; onClicked: page.close() }   // last in the Tab order
    }
    FileDialog { id: importDialog; title: "Import OPML"; nameFilters: ["OPML files (*.opml *.xml)", "All files (*)"]
                 onAccepted: App.toast(App.importOpml(decodeURIComponent(selectedFile.toString().replace("file://", "")))) }
    FileDialog { id: exportDialog; title: "Export OPML"; fileMode: FileDialog.SaveFile; defaultSuffix: "opml"; nameFilters: ["OPML files (*.opml)"]
                 onAccepted: App.toast(App.exportOpml(decodeURIComponent(selectedFile.toString().replace("file://", "")))) }
}
