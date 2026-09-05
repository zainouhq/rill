import QtQuick
import QtTest
import Rill

TestCase {
    name: "PaneSplitter"

    PaneSplitter { id: splitter; value: 240; minimum: 180; maximum: 360 }
    SignalSpy { id: committedSpy; target: splitter; signalName: "committed" }

    function test_dragDoesNotBreakValueBinding() {
        compare(splitter.value, 240)
        committedSpy.clear()
        splitter.simulateDrag(200)
        // The drag must never touch `value` itself -- only `dragValue` -- so an external
        // binding on `value` (e.g. `value: App.settings.xWidth` in Main.qml) survives a drag.
        compare(splitter.value, 240)
        compare(splitter.dragValue, 360)
        compare(committedSpy.count, 1)
        compare(committedSpy.signalArguments[0][0], 360)
        splitter.value = 300
        compare(splitter.value, 300)
    }
}
