import QtQuick
import QtTest
import Rill

Item {
    id: root
    width: 200; height: 100

    property bool value: false

    Toggle { id: toggle; checked: root.value; onToggled: function(c) { root.value = c } }

    TestCase {
        name: "Toggle"
        when: windowShown

        function test_tapEmitsToggledWithoutBreakingBinding() {
            root.value = false
            mouseClick(toggle)
            compare(root.value, true)
            compare(toggle.checked, true)
            // The binding must have survived the tap: an external change still drives the toggle.
            root.value = false
            compare(toggle.checked, false)
        }
    }
}
