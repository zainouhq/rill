import QtQuick
import QtTest
import Rill

Item {
    id: root
    width: 200; height: 100

    property bool value: false

    Toggle { id: toggle; label: "Reduce motion"; checked: root.value; onToggled: function(c) { root.value = c } }

    TestCase {
        name: "Toggle"
        when: windowShown

        function test_accessibleToggleRespectsModalDisablement() {
            root.value = false
            compare(toggle.Accessible.name, "Reduce motion")
            compare(toggle.Accessible.role, Accessible.CheckBox)
            toggle.Accessible.toggleAction()
            verify(root.value && toggle.Accessible.checked)
            try {
                toggle.enabled = false
                toggle.Accessible.pressAction()
                verify(root.value && toggle.Accessible.checked)
            } finally {
                toggle.enabled = true
                root.value = false
            }
        }

        function test_tapEmitsToggledWithoutBreakingBinding() {
            root.value = false
            mouseClick(toggle)
            compare(root.value, true)
            compare(toggle.checked, true)
            // The binding must have survived the tap: an external change still drives the toggle.
            root.value = false
            compare(toggle.checked, false)
        }
        function test_keyboard() {
            verify(toggle.activeFocusOnTab)
            const ring = () => { for (let i = 0; i < toggle.children.length; ++i) { const c = toggle.children[i]; if (c.border.width === Style.desktop.focusWidth && Qt.colorEqual(c.border.color, Theme.accent)) return c } return null }
            verify(ring()); verify(!ring().visible)
            root.value = false
            toggle.forceActiveFocus(); verify(ring().visible)
            keyClick(Qt.Key_Space); compare(root.value, true)
            keyClick(Qt.Key_Return); compare(root.value, false)
            keyClick(Qt.Key_Enter); compare(root.value, true)
            root.value = false
        }
    }
}
