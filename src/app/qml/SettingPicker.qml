import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Controls.ComboBox {
    id: picker
    required property var options
    required property int value
    required property var format
    required property string label
    signal chosen(int value)

    // Keep an interval entered in rill.conf visible without changing it to a preset.
    model: options.includes(value) ? options : options.concat([value])
    currentIndex: model.indexOf(value)
    displayText: format(value)
    onActivated: index => chosen(model[index])
    Accessible.name: label
    font: Style.desktop.label.font
    width: Math.ceil(Math.max(...model.map(n => metrics.advanceWidth(format(n))))) + 46
    height: Math.max(32, Math.ceil(Style.desktop.label.height) + 12)
    FontMetrics { id: metrics; font: picker.font }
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
        required property int modelData
        width: picker.popup.width
        height: picker.height
        highlighted: picker.highlightedIndex === index
        text: picker.format(modelData)
        font: picker.font
        background: Rectangle { color: option.highlighted ? Theme.selection : Theme.darkBackground }
        contentItem: Text {
            text: option.text
            font: picker.font
            color: Style.readable(Theme.foreground, option.background.color)
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
    }
    Keys.onTabPressed: e => e.accepted = Style.tabStep(picker, e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = Style.tabStep(picker, -1)
}
