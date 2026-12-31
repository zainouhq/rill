import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

// A drop-down list in the look of Settings.
Controls.ComboBox {
    id: picker
    // A plain list of texts, so that typing a letter finds one that starts with it.
    required property var texts
    required property string label
    property var indent: index => 0         // how deep a text is in a tree

    model: texts
    Accessible.name: label
    font: Style.desktop.label.font
    height: Math.max(32, Math.ceil(Style.desktop.label.height) + 12)
    background: Rectangle {
        radius: Style.desktop.selectionRadius * 0.7
        color: Theme.withAlpha(Theme.foreground, picker.hovered ? 0.15 : 0.09)
        border.width: picker.visualFocus ? Style.desktop.focusWidth : 1
        border.color: picker.visualFocus ? Theme.accent : Style.divider
    }
    indicator: Icon {
        x: picker.width - width - 8
        anchors.verticalCenter: parent.verticalCenter
        source: Icons.chevronDown
    }
    contentItem: Text {
        leftPadding: 6
        rightPadding: 18
        text: picker.displayText
        textFormat: Text.PlainText
        font: picker.font
        color: Theme.brightForeground
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
    palette.window: Theme.darkBackground
    palette.mid: Style.divider
    delegate: Controls.ItemDelegate {
        id: option
        required property int index
        required property string modelData
        width: picker.popup.width
        // A name too long for the closed control wraps here, so that similar ones can be told apart.
        height: Math.max(picker.height, implicitContentHeight + topPadding + bottomPadding)
        topPadding: 6
        bottomPadding: 6
        highlighted: picker.highlightedIndex === index
        text: modelData
        // A place far down a tree still needs room for its name.
        leftPadding: 10 + Math.min(14 * picker.indent(index), picker.width * 0.3)
        font: picker.font
        background: Rectangle { color: option.highlighted ? Theme.selection : Theme.darkBackground }
        contentItem: Text {
            text: option.text
            textFormat: Text.PlainText
            font: picker.font
            color: Style.readable(Theme.foreground, option.background.color)
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.Wrap
        }
    }
    Keys.onTabPressed: e => e.accepted = Style.tabStep(picker, e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = Style.tabStep(picker, -1)
}
