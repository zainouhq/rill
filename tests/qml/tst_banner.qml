import QtQuick
import QtTest
import Rill

// M2: clicks on the auth banner fell through to whatever was underneath (the article list).
Rectangle {
    id: root
    width: 600; height: 200
    color: "grey"
    property int underneath: 0
    TapHandler { onTapped: root.underneath++ }
    Banner { id: banner }

    TestCase {
        name: "Banner"
        when: windowShown
        SignalSpy { id: actionSpy; target: banner; signalName: "actionTriggered" }

        function init() { root.underneath = 0; actionSpy.clear(); banner.show("Sign-in expired for <b>X</b>", "Sign in again"); tryCompare(banner, "y", 0) }
        function cleanup() { banner.hide() }

        function test_bodyClickStaysOnTheBanner() {
            mouseClick(banner, 200, 18)
            mouseClick(banner, 2, 2)
            compare(root.underneath, 0)
            compare(actionSpy.count, 0)
            verify(banner.shown)
            mouseClick(root, 200, 150)                         // the harness itself: below the banner, taps do land
            compare(root.underneath, 1)
        }
        function test_actionAndDismissDoNotFallThrough() {
            const action = banner.childAt(banner.width - 44 - 4, 18)
            verify(action)
            mouseClick(action)
            compare(actionSpy.count, 1)
            mouseClick(banner, banner.width - 8 - 14, 18)      // the dismiss button
            verify(!banner.shown)
            compare(root.underneath, 0)
        }
        function test_messageIsPlainText() {
            const warning = banner.children.find(child => child instanceof Icon)
            verify(warning.visible && warning.ready)
            compare(warning.source, Icons.warning)
            const label = banner.children.find(child => child.text === banner.text)
            verify(label && label.x >= warning.x + warning.width)
            compare(label.text, "Sign-in expired for <b>X</b>")
            compare(label.textFormat, Text.PlainText)
        }
    }
}
