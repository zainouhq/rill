import QtQuick
import Rill

// The commands in the menu bar. Only macOS has one; MacMenu.mm shows it from here.
//
// An item with `key`, a Shortcut of the window, is that key: it is enabled when the key is, and does the same. The
// others say `run`. `when` is a further condition, `on` makes it checkable, and `keys` is a key that the window or a
// text field handles itself. `text` can be a function. An empty item is a line.
// `system` names the AppKit action for another window, such as a file picker; without `run` it is for this one too.
// `menuOnly`: the key comes from the menu, as the window has no Shortcut for it.
QtObject {
    property var menus: []
    property var blocked: () => false            // whether something else has every key

    function structure() {
        return menus.map(menu => ({ title: menu.title, items: menu.items.map(item => item.text === undefined ? {} : {
            text: title(item), keys: keysOf(item), system: item.system || "", own: !!(item.run || item.key), menuOnly: item.menuOnly === true
        }) }))
    }
    function title(item) { return typeof item.text === "function" ? item.text() : item.text }
    function keysOf(item) {
        if (!item.key) return item.keys || ""
        return String(item.key.sequences.length ? item.key.sequences[0] : item.key.sequence)
    }
    function enabled(item) { return !blocked() && (!item.key || item.key.enabled) && (!item.when || !!item.when()) }
    function state(menu, index) {
        const item = menus[menu].items[index]
        return { text: title(item), enabled: enabled(item), on: !!item.on && !!item.on() }
    }
    function run(menu, index) {
        const item = menus[menu].items[index]
        if (!enabled(item)) return
        if (item.run) item.run(); else item.key.activated()
    }
}
