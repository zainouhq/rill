pragma Singleton
import QtQuick

// Every key binding, grouped, for the shortcuts popup (?) and Settings → Shortcuts. Main.qml's
// Shortcut items are the bindings themselves; keep this list in step with them.
QtObject {
    readonly property var groups: [
        { title: "Navigation", keys: [
            ["Left / Right", "focus previous / next pane (Left from the subscriptions shows Accounts)"],
            ["J / K or Down / Up", "next / previous item in the focused pane; in the article pane, Down / Up scroll the article"],
            ["N / P", "next / previous subscription"],
            ["Enter", "open the selected subscription (narrow windows)"],
            ["X", "expand / collapse folder"],
            ["U", "show / hide Accounts"],
            ["Ctrl+\\", "collapse / expand the sidebar"] ] },
        { title: "Articles", keys: [
            ["Ctrl+1 / Ctrl+2 / Ctrl+3", "show Starred / Unread / All"],
            ["M", "toggle read"],
            ["S", "toggle starred"],
            ["A", "mark all read"],
            ["C", "clear read items"],
            ["R", "refresh all"],
            ["/ or Ctrl+F", "search"] ] },
        { title: "Reading", keys: [
            ["Space / Shift+Space", "page down (then next unread) / page up"],
            ["T", "Reader View"],
            ["Shift+B", "Bionic Reading"],
            ["V", "open in browser"],
            ["B", "open in browser (background)"],
            ["Shift+C", "copy link"],
            ["L", "save to Read Later"] ] },
        { title: "General", keys: [
            ["Ctrl+N", "add subscription"],
            ["Ctrl+L", "save a URL to Read Later"],
            ["Ctrl+,", "settings"],
            ["?", "keyboard shortcuts"],
            ["Escape", "close / back"] ] }
    ]
    // Qt maps Ctrl to Command on macOS, so show the key the user actually presses there.
    function label(keys) { return Qt.platform.os === "osx" ? keys.replace(/Ctrl\+/g, "⌘") : keys }
}
