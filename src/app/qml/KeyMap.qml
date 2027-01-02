pragma Singleton
import QtQuick
import Rill

// Every key binding, grouped, for the footer, shortcuts popup (?) and Settings → Shortcuts. Main.qml's
// Shortcut items are the bindings themselves; keep this list in step with them.
QtObject {
    // The footer shows only the primary binding where an action has alternatives.
    readonly property var primary: ({
        navigate: "J / K", read: "Enter", star: "S", toggleRead: "M", save: "L",
        search: "/", markAll: "A", help: "?", exact: "Ctrl+E", escape: "Escape"
    })
    // ⌘M minimizes a window on macOS.
    readonly property string reorder: mac ? "Ctrl+Shift+M" : "Ctrl+M"
    readonly property bool mac: Qt.platform.os === "osx" || Style.desktop.macOS
    // In a wide window two groups in a row share a column (see ShortcutsDialog), so a long one sits with a
    // short one: everything has to fit at 1280 × 800.
    readonly property var groups: [
        { title: "Navigation", keys: [
            ["Left / Right", "Previous / next pane or button. Left from the subscriptions shows Accounts"],
            ["Tab / Shift+Tab", "Next / previous pane or row of buttons"],
            [primary.navigate + " or Down / Up", "Next / previous item. Down / Up scroll an article"],
            ["N / P", "Next / previous subscription"],
            [primary.read, "Read the selected article, or open the subscription in a narrow window"],
            ["X", "Expand / collapse folder"],
            ["U", "Show / hide Accounts"],
            ["Ctrl+\\", "Collapse / expand the sidebar"] ] },
        { title: "Articles", keys: [
            ["Ctrl+1 / Ctrl+2 / Ctrl+3", "Show Starred / Unread / All"],
            [primary.toggleRead, "Toggle read"],
            [primary.star, "Toggle starred"],
            [primary.markAll, "Mark all read, after asking"],
            ["Ctrl+Z", "Undo last mark all read"],
            ["C", "Clear read items"],
            ["R", "Refresh all"],
            [primary.search + " or Ctrl+F", "Search"],
            [primary.exact, "Toggle exact words while searching"] ] },
        { title: "Reading", keys: [
            ["Space / Shift+Space", "Page down, then next unread / page up"],
            ["T", "Reader View"],
            ["Shift+B", "Bionic Reading"],
            ["V", "Open in browser"],
            ["B", "Open in browser in the background"],
            ["Shift+C", "Copy link"],
            [primary.save, "Save to Read Later"],
            ["G", "Edit a saved article's tags"],
            ["H", "Highlight the selected text of a saved article, or edit a highlight's note"],
            ["Shift+H", "List a saved article's highlights. Enter shows one, E edits its note, Delete removes it"],
            ["Delete", "Delete the open saved article"] ] },
        { title: "Settings and dialogs", keys: [
            ["Tab / Shift+Tab", "Next / previous control"],
            ["Ctrl+PgUp / Ctrl+PgDown", "Previous / next Settings section"],
            ["PgUp / PgDown", "Scroll a page up / down"],
            ["Home / End", "Scroll to the top / bottom"],
            ["Escape", "Dismiss the current dialog"] ] },
        { title: "Web page", keys: [
            ["Right", "Open the selected article's web page from the list"],
            ["Down / Up", "Scroll the web page"],
            ["Space / Shift+Space", "Page down / up, staying on the article"],
            ["J / K", "Next / previous article's web page"],
            ["T", "Close the web page and show Reader View"],
            ["Left or Escape", "Close the web page and return to the list"] ] },
        { title: "General", keys: [
            ["Ctrl+N", "Add subscription"],
            ["Ctrl+Shift+N", "Create local folder"],
            [reorder, "Reorder the selected local feed or folder"],
            ["F2", "Edit the selected feed or folder, or rename or merge a tag"],
            ["Delete", "Remove the selected feed, folder or tag"],
            ["Shift+F10 or Menu", "Context menu of the selected article or sidebar row"],
            ["Ctrl+L", "Save a URL to Read Later"],
            ["Ctrl+,", "Settings"],
            [primary.help, "Keyboard shortcuts"],
            [primary.escape, "Close / back, or from a button to its pane"] ] }
    ]
    // Qt maps Ctrl to Command on macOS, so show the key the user actually presses there.
    function label(keys) {
        if (!mac) return keys
        return keys.replace(/Ctrl\+Shift\+/g, "⇧⌘").replace(/Ctrl\+/g, "⌘").replace(/Shift\+/g, "⇧")
    }
}
