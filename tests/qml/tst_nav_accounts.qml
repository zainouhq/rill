import QtQuick
import QtTest
import Rill

// The Accounts pane highlight follows App.accountFilter even after taps and J/K broke its binding.
Item {
    id: root
    width: 300; height: 300

    AccountsPane { id: pane; anchors.fill: parent }

    function accountAt(row) { return App.accounts.data(App.accounts.index(row, 0), Qt.UserRole + 1) }

    TestCase {
        name: "NavAccounts"
        when: windowShown

        function init() { App.accountFilter = 0; tryCompare(pane, "currentRow", 0) }
        function cleanup() { App.accountFilter = 0 }

        function test_highlightFollowsFilterAfterKeys() {
            pane.next()
            compare(pane.currentRow, 1); compare(App.accountFilter, accountAt(1))
            App.accountFilter = 0                                    // changed elsewhere (e.g. its account was removed)
            tryCompare(pane, "currentRow", 0)
            App.accountFilter = accountAt(2)
            tryCompare(pane, "currentRow", 2)
        }
        function test_highlightFollowsFilterAfterTap() {
            mouseClick(pane, 40, 32 + Style.sidebarRowHeight * 2 + 10)
            compare(pane.currentRow, 2); compare(App.accountFilter, accountAt(2))
            App.accountFilter = accountAt(1)
            tryCompare(pane, "currentRow", 1)
        }
    }
}
