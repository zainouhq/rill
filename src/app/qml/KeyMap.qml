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
    readonly property var groups: [
        { title: "Navigation", keys: [
            ["Left / Right", "focus previous / next pane (Left from the subscriptions shows Accounts)"],
            [primary.navigate + " or Down / Up", "next / previous item in the focused pane; in the article pane, Down / Up scroll the article"],
            ["N / P", "next / previous subscription"],
            [primary.read, "open the selected subscription (narrow windows); in the list, read the article in the article pane"],
            ["X", "expand / collapse folder"],
            ["U", "show / hide Accounts"],
            ["Ctrl+\\", "collapse / expand the sidebar"] ] },
        { title: "Articles", keys: [
            ["Ctrl+1 / Ctrl+2 / Ctrl+3", "show Starred / Unread / All"],
            [primary.toggleRead, "toggle read"],
            [primary.star, "toggle starred"],
            [primary.markAll, "mark all read"],
            ["Ctrl+Z", "undo last mark all read"],
            ["C", "clear read items"],
            ["R", "refresh all"],
            [primary.search + " or Ctrl+F", "search"],
            [primary.exact, "toggle exact words while typing a search"] ] },
        { title: "Reading", keys: [
            ["Space / Shift+Space", "page down (then next unread) / page up"],
            ["T", "Reader View"],
            ["Shift+B", "Bionic Reading"],
            ["V", "open in browser"],
            ["B", "open in browser (background)"],
            ["Shift+C", "copy link"],
            [primary.save, "save to Read Later"],
            ["G", "edit a saved article's tags"],
            ["H", "highlight the selected text of a saved article; on a highlight, edit its note"],
            ["Shift+H", "a saved article's highlights: Enter shows one, E edits its note, Delete removes it"],
            ["Delete", "delete the open saved article, after asking"] ] },
        { title: "Web page", keys: [
            ["Right", "in the list: open the article's web page in the article pane"],
            ["Down / Up", "scroll the web page"],
            ["Space / Shift+Space", "page down / up on the web page (no next article)"],
            ["J / K", "the next / previous article's web page"],
            ["T", "close the web page and show Reader View"],
            ["Left or Escape", "close the web page, back to the list"] ] },
        { title: "General", keys: [
            ["Ctrl+N", "add subscription"],
            ["Ctrl+Shift+N", "create local folder"],
            ["Ctrl+M", "reorder local feed or folder in sidebar"],
            ["F2", "edit selected feed or folder in sidebar; move local ones; rename or merge a tag"],
            ["Delete", "remove selected feed, folder or tag in sidebar"],
            ["Shift+F10 or Menu", "context menu of the selected article or sidebar row"],
            ["Ctrl+L", "save a URL to Read Later"],
            ["Ctrl+,", "settings"],
            [primary.help, "keyboard shortcuts"],
            [primary.escape, "close / back"] ] },
        { title: "Settings and dialogs", keys: [
            ["Tab / Shift+Tab", "next / previous control"],
            ["Ctrl+PgUp / Ctrl+PgDown", "previous / next Settings section"],
            ["PgUp / PgDown", "scroll a page up / down"],
            ["Home / End", "scroll to the top / bottom"],
            ["Escape", "dismiss the current dialog"] ] }
    ]
    // Qt maps Ctrl to Command on macOS, so show the key the user actually presses there.
    function label(keys) {
        if (Qt.platform.os !== "osx" && !Style.desktop.macOS) return keys
        return keys.replace(/Ctrl\+Shift\+/g, "⇧⌘").replace(/Ctrl\+/g, "⌘").replace(/Shift\+/g, "⇧")
    }
}
