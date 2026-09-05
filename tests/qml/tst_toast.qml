import QtQuick
import QtTest
import Rill

TestCase {
    name: "Toast"
    when: windowShown
    width: 200; height: 100

    Toast { id: toast; autoHideMs: 50 }

    function test_reshowDuringHideRaceIsNotClobbered() {
        toast.show("a")
        compare(toast.shown, true)
        compare(toast.text, "a")
        // Wait for "a" to auto-hide; this arms hideDelay (Style.toast, 220ms by default).
        tryCompare(toast, "shown", false, 2000)
        // Show "b" right in the gap before the stale hideDelay fires. Give "b" a long
        // auto-hide so its own timer can't also flip `shown` back to false during the
        // observation window below -- we want to isolate the stale-hideDelay race only.
        toast.autoHideMs = 10000
        toast.show("b")
        compare(toast.shown, true)
        compare(toast.text, "b")
        // The old hideDelay (armed ~220ms ago from "a") must not fire and hide "b".
        wait(300)
        compare(toast.shown, true)
        compare(toast.text, "b")
    }
}
