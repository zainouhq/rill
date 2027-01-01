pragma Singleton
import QtQuick
import Rill

QtObject {
    // Shift+F10 or the Menu key: open the focused row's context menu.
    function isMenuKey(event) {
        return (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier)) || event.key === Qt.Key_Menu
    }
    id: style
    // Motion. Durations in ms; d() applies the reduce-motion setting.
    property bool reduceMotion: false
    function d(ms) { return reduceMotion ? 0 : ms }

    // Curves as BezierSpline control points (x1, y1, x2, y2, 1, 1), from Omarchy's Hyprland defaults.
    readonly property var easeOutQuint: [0.23, 1, 0.32, 1, 1, 1]
    readonly property var easeInOutCubic: [0.65, 0.05, 0.36, 1, 1, 1]
    readonly property var almostLinear: [0.5, 0.5, 0.75, 1, 1, 1]

    readonly property int paneSlide: 300
    readonly property int overlaySlide: 280
    readonly property int stackPush: 320
    readonly property int fade: 150
    readonly property int articleIn: 220
    readonly property int articleFade: 180
    readonly property int selectionMove: 180
    readonly property int hover: 120
    readonly property int folder: 220
    readonly property int markRead: 200
    readonly property int reflow: 250
    readonly property int toast: 220
    readonly property int clearRow: 200
    readonly property int clearStagger: 15

    // Spring for snap-backs.
    readonly property real spring: 3.5
    readonly property real damping: 0.35
    readonly property real epsilon: 0.25

    readonly property DesktopStyle desktop: DesktopStyle {}
    function px(size) { return desktop.px(size) }
    function fit(size) { return desktop.fit(size) }

    readonly property bool compactList: App.settings.compactList
    readonly property int rowHeight: compactList
        ? Math.max(fit(47), desktop.metadataHeight + Math.ceil(desktop.title.height) + 10)
        : desktop.standardRowHeight
    readonly property int sidebarRowHeight: fit(28)
    readonly property int accountHeaderHeight: fit(32)
    readonly property int accountsMin: 140
    readonly property int accountsMax: 260
    readonly property int sidebarMin: 180
    readonly property int sidebarMax: 360
    readonly property int listMin: 260
    readonly property int listMax: 480
    readonly property int articleMin: 400
    readonly property int splitterMargin: 4
    readonly property int footerHeight: Math.max(fit(24), desktop.metadataHeight + 6)
    readonly property int toolbarHeight: Math.max(49, Math.ceil(desktop.title.height) + 22)
    readonly property int navigationFooterHeight: Math.max(40, Math.ceil(desktop.label.height) + 16)

    // Surface alphas.
    readonly property real fillNormal: 0.04
    readonly property real fillHover: 0.08
    readonly property real fillSelected: desktop.fillSelected
    readonly property real fillPressed: 0.22
    readonly property real borderAlpha: 0.25
    readonly property color divider: Theme.withAlpha(Theme.foreground, 0.16)

    // Omarchy palettes supply their own accents. A yellow star on light paper, for
    // example, can disappear. Test against the composited row, including selection.
    function luminance(color) {
        function linear(c) { return c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4) }
        return 0.2126 * linear(color.r) + 0.7152 * linear(color.g) + 0.0722 * linear(color.b)
    }
    function contrast(ink, surface) {
        const fg = luminance(ink), bg = luminance(surface)
        return (Math.max(fg, bg) + 0.05) / (Math.min(fg, bg) + 0.05)
    }
    function readable(color, surface, minimum = 4.5) {
        if (contrast(color, surface) >= minimum) return color
        const normal = contrast(Theme.foreground, surface)
        return normal >= minimum || normal >= contrast(Theme.brightForeground, surface) ? Theme.foreground : Theme.brightForeground
    }
    function mix(from: color, to: color, t: real): color {
        // Text keeps 8 bits per channel. Round here so a contrast check sees the color drawn.
        const channel = (a, b) => Math.round((a + (b - a) * t) * 255) / 255
        return Qt.rgba(channel(from.r, to.r), channel(from.g, to.g), channel(from.b, to.b), 1)
    }
    // The quietest shade of a text color that is still readable on this surface. A fixed
    // shade would be too faint on some palettes and barely differ from normal text on others.
    function faded(color: color, surface: color): color {
        const ink = readable(color, surface)
        let quiet = 0, faint = 1
        for (let i = 0; i < 8; ++i) {
            const t = (quiet + faint) / 2
            if (contrast(mix(ink, surface, t), surface) >= 4.5) quiet = t
            else faint = t
        }
        return quiet > 0 ? mix(ink, surface, quiet) : ink
    }
    function activeButtonText(background) {
        return readable(Theme.accent, Qt.tint(background, Theme.withAlpha(Theme.foreground, fillSelected)))
    }
    function subscriptionRowHeight(kind) {
        if (kind === "account") return fit(desktop.macOS ? 79 : 50)
        if (desktop.macOS) return fit(kind === "folder" ? 39 : 33)
        return fit(kind === "smart" || kind === "folder" ? 34 : 30)
    }
    function rowFill(selected, focused, hovered) {
        if (selected) return focused ? desktop.selectionFill : desktop.inactiveFill
        return Theme.withAlpha(Theme.foreground, hovered ? 0.055 : 0)
    }
    // A ListView keeps its current item alive even when its edge is clipped away.
    function focusedRowVisible(view, row = view.currentItem) {
        return row && row.focused && row.y < view.contentY + view.height && row.y + row.height > view.contentY
    }

    // Dialogs and Settings keep Tab focus inside the nearest open surface.
    function tabStep(item, step) {
        for (let p = item.parent; p; p = p.parent)
            if (typeof p.focusStep === "function") return p.focusStep(step)
        return false
    }
    // Keep an explicit boundary even when Qt would otherwise move Tab into the
    // window behind a modal. Look up the stops afresh when rows change or hide.
    function tabTarget(container, step) {
        const stops = tabStops(container)
        if (!stops.length) return null
        const i = stops.findIndex(item => item.activeFocus)
        if (i < 0) return step > 0 ? stops[0] : stops[stops.length - 1]
        return stops[(i + step + stops.length) % stops.length]
    }
    function tabStops(container) {
        const stops = []
        function visit(item) {
            for (const child of item.children) {
                if (!child.visible || !child.enabled) continue
                if (child.activeFocusOnTab) stops.push(child)
                else visit(child)
            }
        }
        visit(container)
        return stops
    }
    function scrollToY(area, y) {
        area.cancelFlick()
        area.contentY = Math.max(0, Math.min(y, area.contentHeight - area.height))
    }
    function reveal(area, item) {
        // Fixed controls and the active item in a different modal stay put.
        let p = item
        while (p && p !== area.contentItem) p = p.parent
        if (!p) return
        const y = item.mapToItem(area.contentItem, 0, 0).y
        if (y < area.contentY) scrollToY(area, y - 6)
        else if (y + item.height > area.contentY + area.height)
            scrollToY(area, y + item.height - area.height + 6)
    }
    function pageKey(area, event) {
        if (event.modifiers & ~Qt.KeypadModifier) return false
        switch (event.key) {
        case Qt.Key_PageDown: scrollToY(area, area.contentY + area.height * 0.9); break
        case Qt.Key_PageUp: scrollToY(area, area.contentY - area.height * 0.9); break
        case Qt.Key_Home: scrollToY(area, 0); break
        case Qt.Key_End: scrollToY(area, area.contentHeight); break
        default: return false
        }
        return true
    }
    function modeFor(width) { return width >= 1100 ? 3 : (width >= 700 ? 2 : 1) }
    function swipeThreshold() { return 64 }
    // Bumped once a minute; relativeTime() reads it so every binding that shows a relative
    // timestamp re-evaluates as time passes instead of freezing at its first value.
    property int minuteTick: 0
    readonly property Timer ticker: Timer { interval: 60000; running: true; repeat: true; onTriggered: style.minuteTick++ }
    function relativeTime(secs) {
        if (!secs || minuteTick < 0) return ""
        const diff = Math.max(0, App.currentTimeMs() / 1000 - secs)
        if (diff < 60) return "now"
        if (diff < 3600) return Math.floor(diff / 60) + "m"
        if (diff < 86400) return Math.floor(diff / 3600) + "h"
        if (diff < 86400 * 30) return Math.floor(diff / 86400) + "d"
        const d = new Date(secs * 1000)
        return d.toLocaleDateString(Qt.locale(), "MMM d")
    }
}
