import QtQuick
import QtTest
import Rill

TestCase {
    id: tc
    name: "LibraryError"
    when: windowShown
    Component { id: comp; LibraryErrorWindow {} }
    SignalSpy { id: closed; signalName: "closing" }

    function open(props) {
        const win = createTemporaryObject(comp, tc, props)
        verify(win)
        win.requestActivate()
        tryVerify(() => win.active)
        closed.target = win
        closed.clear()
        return win
    }
    function part(win, name) { return findChild(win.contentItem, name) }

    function test_message_data() {
        return [
            { tag: "newer", kind: "newer", says: "newer version of Rill", details: false },
            { tag: "incompatible", kind: "incompatible", says: "start with old library.db.", details: false },
            { tag: "unreadable", kind: "unreadable", says: "may be damaged", details: true }
        ]
    }
    function test_message(data) {
        const win = open({ path: "/home/someone/old library.db", reason: "file is not a database", kind: data.kind })
        verify(part(win, "libraryErrorText").text.includes(data.says))
        compare(part(win, "libraryErrorReason").visible, data.details)
        compare(part(win, "libraryErrorPath").text, "/home/someone/old library.db")
        // The whole message fits above the button at the size the window opens with.
        const safe = part(win, "libraryErrorSafe"), button = part(win, "libraryErrorClose")
        compare(safe.visible, data.kind !== "unreadable")
        const last = safe.visible ? safe : part(win, "libraryErrorPath")
        tryVerify(() => last.mapToItem(win.contentItem, 0, last.height).y <= button.y)
    }
    function test_keyboardCloses_data() {
        return [{ tag: "Escape", key: Qt.Key_Escape }, { tag: "Return", key: Qt.Key_Return }, { tag: "Space", key: Qt.Key_Space }]
    }
    function test_keyboardCloses(data) {
        const win = open({ path: "/x/rill.db", kind: "incompatible" })
        tryVerify(() => part(win, "libraryErrorClose").activeFocus)
        keyClick(data.key)
        compare(closed.count, 1)
        verify(!win.visible)
    }
    function test_smallWindowKeepsButtonReachable() {
        const win = open({ path: "/x/" + "long name ".repeat(20) + ".db", kind: "incompatible" })
        win.width = 320
        win.height = 240
        const button = part(win, "libraryErrorClose")
        tryVerify(() => button.mapToItem(win.contentItem, 0, button.height).y <= 240)
        mouseClick(button)
        compare(closed.count, 1)
    }
}
