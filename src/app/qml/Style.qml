pragma Singleton
import QtQuick

QtObject {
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
    readonly property int dot: 200
    readonly property int badgeRoll: 200
    readonly property int reflow: 250
    readonly property int toast: 220
    readonly property int clearRow: 200
    readonly property int clearStagger: 15

    // Spring for snap-backs.
    readonly property real spring: 3.5
    readonly property real damping: 0.35
    readonly property real epsilon: 0.25

    // Sizes.
    readonly property int rowHeight: 84
    readonly property int sidebarRowHeight: 28
    readonly property int accountHeaderHeight: 32
    readonly property int accountsMin: 140
    readonly property int accountsMax: 260
    readonly property int sidebarMin: 180
    readonly property int sidebarMax: 360
    readonly property int listMin: 260
    readonly property int listMax: 480
    readonly property int articleMin: 400
    readonly property int footerHeight: 24
    readonly property int toolbarHeight: 36

    // Surface alphas.
    readonly property real fillNormal: 0.04
    readonly property real fillHover: 0.08
    readonly property real fillSelected: 0.18
    readonly property real fillPressed: 0.22
    readonly property real borderAlpha: 0.25

    function modeFor(width) { return width >= 1100 ? 3 : (width >= 700 ? 2 : 1) }
    function swipeThreshold() { return 64 }
    // Bumped once a minute; relativeTime() reads it so every binding that shows a relative
    // timestamp re-evaluates as time passes instead of freezing at its first value.
    property int minuteTick: 0
    readonly property Timer ticker: Timer { interval: 60000; running: true; repeat: true; onTriggered: style.minuteTick++ }
    function relativeTime(secs) {
        if (!secs || minuteTick < 0) return ""
        const diff = Math.max(0, Date.now() / 1000 - secs)
        if (diff < 60) return "now"
        if (diff < 3600) return Math.floor(diff / 60) + "m"
        if (diff < 86400) return Math.floor(diff / 3600) + "h"
        if (diff < 86400 * 30) return Math.floor(diff / 86400) + "d"
        const d = new Date(secs * 1000)
        return d.toLocaleDateString(Qt.locale(), "MMM d")
    }
}
