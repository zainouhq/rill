import QtQuick
import Rill

Picker {
    id: picker
    required property var options
    required property int value
    required property var format
    signal chosen(int value)

    // Keep an interval entered in rill.conf visible without changing it to a preset.
    readonly property var values: options.includes(value) ? options : options.concat([value])
    texts: values.map(n => format(n))
    currentIndex: values.indexOf(value)
    displayText: format(value)
    onActivated: index => chosen(values[index])
    width: Math.ceil(Math.max(...texts.map(t => metrics.advanceWidth(t)))) + 46
    FontMetrics { id: metrics; font: picker.font }
}
