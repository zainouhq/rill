import QtQuick
import Rill

Rectangle {
    id: sample
    height: sampleContents.height + 32
    color: Theme.darkBackground
    radius: Style.desktop.selectionRadius
    border.color: Style.divider
    Column {
        id: sampleContents
        x: 16
        y: 16
        width: parent.width - 32
        spacing: 10
        Text {
            width: parent.width
            text: "Field Notes  ·  Reading preview"
            wrapMode: Text.Wrap
            color: Style.readable(Theme.accent, sample.color)
            font: Style.desktop.metadata.font
        }
        Text {
            width: preview.width
            anchors.horizontalCenter: parent.horizontalCenter
            text: "Following the tide"
            wrapMode: Text.Wrap
            color: Theme.brightForeground
            font.family: preview.font.family
            font.pixelSize: Math.round(preview.font.pixelSize * 1.45)
            font.bold: true
        }
        Text {
            id: preview
            objectName: "typographyPreview"
            anchors.horizontalCenter: parent.horizontalCenter
            readonly property int measure: App.settings.readingMeasure
            width: Math.min(parent.width, measure === 0 ? 680 : measure < 0 ? parent.width : Math.ceil(measure * zero.advanceWidth))
            readonly property string passage: "The timetable changes every day. At low tide the harbour empties, leaving a row of wooden boats resting on the sand. The first boat leaves a little later each morning."
            text: !App.settings.bionic ? passage : passage.replace(/[a-z]{3,}/gi, word => {
                const n = Math.ceil(word.length * 0.4)
                return "<b>" + word.slice(0, n) + "</b>" + word.slice(n)
            })
            textFormat: Text.StyledText
            wrapMode: Text.Wrap
            color: Style.readable(Theme.foreground, sample.color)
            font.family: Style.desktop.readingFamily
            font.pixelSize: App.settings.readingFontSize
            lineHeightMode: Text.FixedHeight
            lineHeight: App.settings.readingFontSize * App.settings.readingLineHeight / 100
            TextMetrics { id: zero; font: preview.font; text: "0" }
        }
        // Wider columns do not fit this page, so their width is spelled out.
        Text {
            id: columnCaption
            objectName: "typographyColumn"
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            text: preview.measure === 0 ? "Column: 680 px"
                : preview.measure < 0 ? "Column: as wide as the article pane"
                : "Column: " + preview.measure + " characters, about " + Math.round(preview.measure * zero.advanceWidth) + " px"
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: Style.readable(Theme.darkForeground, sample.color)
            font: Style.desktop.metadata.font
        }
    }
}
