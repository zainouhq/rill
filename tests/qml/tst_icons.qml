import QtQuick
import QtQuick.Controls.Basic as Controls
import QtTest
import Rill

Item {
    id: root
    width: 480; height: 240

    // At the window origin so grabImage also covers the device pixels on a Retina display.
    Rectangle {
        id: swatch
        width: 80; height: 80
        color: "black"
        Icon { id: sample }
    }
    ArticleToolbar {
        id: bar
        y: 80
        width: parent.width
        info: ({saved: true, canStar: true, canMarkRead: true})
    }
    SignalSpy { id: clicks; target: bar; signalName: "tagsRequested" }
    // Main has reading shortcuts for these same keys.
    Shortcut { id: page; sequences: ["Space", "Return", "Enter"] }
    SignalSpy { id: pages; target: page; signalName: "activated" }
    ToolButton { id: choice; y: 120; width: 80; glyph: "17" }
    SignalSpy { id: choices; target: choice; signalName: "clicked" }
    Component { id: sidebarRow; SidebarRow { width: 220; y: 160; index: 0 } }
    Component { id: articleRow; ArticleRow { width: 260; index: 0 } }

    TestCase {
        id: tc
        name: "Icons"
        when: windowShown

        // Observe toolbar signals without launching a browser or touching the system clipboard.
        property string preview: ""
        Binding { target: Style.desktop; property: "platform"; value: tc.preview; when: tc.preview !== "" }
        SignalSpy { id: copies; target: bar; signalName: "copyRequested" }
        SignalSpy { id: opens; target: bar; signalName: "openRequested" }
        SignalSpy { id: reads; target: bar; signalName: "readToggled" }
        function test_windowsOverflow_data() {
            return [{tag: "light", dark: false, mirrored: false, size: 12},
                    {tag: "large dark mirrored", dark: true, mirrored: true, size: 20}]
        }
        function test_windowsOverflow(data) {
            const original = bar.info
            try {
                preview = "windows"
                verify(TestSeed.setTheme(data.dark, data.size))
                bar.LayoutMirroring.childrenInherit = true
                bar.LayoutMirroring.enabled = data.mirrored
                copies.clear(); opens.clear(); reads.clear()
                const more = findChild(bar, "moreCommands")
                const menu = findChild(bar, "commandMenu")
                function entry(label) {
                    verify(waitForPolish(root.Window.window))
                    mouseClick(more)
                    tryVerify(() => menu.opened && menu.height > 0)
                    for (let i = 0; i < menu.count; ++i) {
                        const item = menu.itemAt(i)
                        if (!item.text.startsWith(label)) continue
                        verify(!item.contentItem.truncated, item.text)
                        const x = item.mapToItem(root, 0, 0).x
                        verify(x >= 0 && x + item.width <= root.width)
                        return item
                    }
                    fail("Missing " + label)
                }
                mouseClick(entry("Copy link"))
                compare(copies.count, 1)
                mouseClick(entry("Open in background"))
                compare(opens.count, 1)
                compare(opens.signalArguments[0][0], true)
                mouseClick(entry("Mark read"))
                compare(reads.count, 1)
                bar.info = {id: 1, canStar: true, canMarkRead: false}
                const denied = entry("Read changes unavailable")
                verify(!denied.enabled)
                mouseClick(denied)
                compare(reads.count, 1)
                menu.close()
                const held = entry("Copy link")
                const point = held.mapToItem(root, held.width / 2, held.height / 2)
                mousePress(held)
                bar.info = {id: 2, canStar: true, canMarkRead: true}
                tryVerify(() => !menu.visible)
                mouseRelease(root, point.x, point.y)
                compare(copies.count, 1)
                // A platform menu can deliver its activation after close.
                // Returning to the original story does not renew the press.
                bar.info = {id: 1, canStar: true, canMarkRead: true}
                held.triggered()
                compare(copies.count, 1)
                mouseClick(entry("Copy link"))
                compare(copies.count, 2)
            } finally {
                bar.info = original
                bar.LayoutMirroring.enabled = false
                bar.LayoutMirroring.childrenInherit = false
                TestSeed.setTheme(true, 12)
                preview = ""
            }
        }

        function test_bundledArtwork_data() {
            const rows = []
            for (const name of Object.keys(Icons)) {
                if (name === "objectName" || typeof Icons[name] === "function") continue
                rows.push({tag: name, source: Icons[name]})
            }
            return rows
        }
        function test_bundledArtwork(data) {
            verify(String(data.source).startsWith("qrc:/"))
            sample.source = data.source
            verify(sample.ready)
            verify(sample.Accessible.ignored)
            for (const size of [16, 32]) {
                sample.size = size
                sample.color = size === 16 ? "red" : "blue"
                compare(sample.width, size)
                compare(sample.height, size)
                const image = grabImage(swatch)
                let ink = 0
                for (let y = 0; y < image.height; ++y) {
                    for (let x = 0; x < image.width; ++x) {
                        const red = image.red(x, y), blue = image.blue(x, y)
                        if (size === 16 ? red > 160 && blue < 60 : blue > 160 && red < 60) ++ink
                    }
                }
                verify(ink >= size / 2 && ink < image.width * image.height / 2,
                       "Expected a tinted silhouette for " + data.tag + " at " + size + " px, got " + ink + " pixels")
            }
        }
        function test_iconsWithoutNerdFont() {
            const button = findChild(bar, "tagsButton")
            verify(button.visible && button.enabled)
            verify(String(button.iconSource).startsWith("qrc:/"), "Tags must use a bundled icon")
            const icon = button.children.find(child => child instanceof Icon)
            verify(icon.ready)
            verify(icon.visible)
            compare(icon.source, Icons.tag)
            compare(button.Accessible.name, button.label)
            compare(button.Accessible.role, Accessible.Button)
            clicks.clear()
            pages.clear()
            button.forceActiveFocus()
            keyClick(Qt.Key_Tab)
            verify(findChild(bar, "highlightButton").activeFocus)
            keyClick(Qt.Key_Backtab)
            verify(button.activeFocus)
            keyClick(Qt.Key_Return)
            compare(clicks.count, 1)
            keyPress(Qt.Key_Space)
            TestSeed.repeatSpace()
            TestSeed.repeatSpace()
            keyRelease(Qt.Key_Space)
            compare(clicks.count, 2)
            compare(pages.count, 0)
        }
        function test_permissionLabelsWhenCovered() {
            const star = buttonWithIcon(Icons.starOutline)
            const read = findChild(bar, "markButton")
            compare(read.iconSource, Icons.check)
            const original = bar.info
            try {
                bar.enabled = false
                verify(!star.enabled && !read.enabled)
                compare(star.Accessible.name, "Star (S)")
                compare(read.Accessible.name, "Mark read (M)")
                bar.enabled = true
                bar.info = {canStar: false, canMarkRead: false}
                verify(!star.enabled && !read.enabled)
                compare(star.Accessible.name, "Starring unavailable for this account")
                compare(read.Accessible.name, "Read changes unavailable for this account")
            } finally {
                bar.enabled = true
                bar.info = original
            }
        }
        function buttonWithIcon(source) {
            for (const group of bar.children) {
                const button = group.children.find(c => c instanceof ToolButton && c.iconSource === source)
                if (button) return button
            }
            fail("Missing toolbar action for " + source)
        }
        function test_toggleStates() {
            const star = buttonWithIcon(Icons.starOutline)
            const reader = buttonWithIcon(Icons.reader)
            const bionic = buttonWithIcon(Icons.bionic)
            const original = bar.info
            try {
                for (const action of [star, reader, bionic]) {
                    compare(action.Accessible.role, Accessible.CheckBox)
                    verify(!action.Accessible.checked)
                }
                bar.info = Object.assign({}, original, {isStarred: true})
                bar.readerView = bar.bionic = true
                for (const action of [star, reader, bionic]) verify(action.Accessible.checked)
                compare(buttonWithIcon(Icons.bookmark).Accessible.role, Accessible.Button)
            } finally {
                bar.info = original
                bar.readerView = bar.bionic = false
            }
        }
        function test_tooltipAndDisabledAction() {
            const button = findChild(bar, "tagsButton")
            clicks.clear()
            try {
                mouseMove(button, 10, 10)
                tryVerify(() => button.Controls.ToolTip.toolTip.visible)
                compare(button.Controls.ToolTip.toolTip.text, button.label)
                button.enabled = false
                tryCompare(button, "opacity", 0.4)
                mouseClick(button)
                button.Accessible.pressAction()
                compare(clicks.count, 0)
                button.enabled = true
                mouseClick(button)
                compare(clicks.count, 1)
                button.Accessible.pressAction()
                compare(clicks.count, 2)
            } finally {
                mouseMove(root, root.width - 1, root.height - 1)
                button.enabled = true
            }
        }
        function test_textOnlyAndFallback() {
            const text = choice.children.find(child => child instanceof Text)
            try {
                verify(text.visible && text.Accessible.ignored)
                compare(text.text, "17")
                compare(choice.Accessible.name, "17")
                choice.label = "Reset article typography"
                choice.glyph = "Reset"
                choice.iconSource = Icons.refresh
                verify(!text.visible)
                choice.iconSource = "file:///not-bundled.svg"
                verify(text.visible)
                choice.iconSource = ""
                verify(text.visible)
                compare(text.text, "Reset")
                compare(choice.Accessible.name, choice.label)
                choices.clear()
                mouseClick(choice)
                compare(choices.count, 1)
            } finally {
                choice.iconSource = ""
                choice.label = ""
                choice.glyph = "17"
            }
        }
        function test_feedImageAndErrorRecovery() {
            const feed = {kind: "feed", depth: 0, title: "Test", unreadCount: 1, viewKind: 5,
                          hasError: false, errorText: "", expanded: false, iconPath: ""}
            const row = createTemporaryObject(sidebarRow, root, {model: feed})
            const symbol = findChild(row, "feedSymbol")
            const favicon = findChild(row, "feedImage")
            verify(symbol.visible && symbol.ready)
            compare(symbol.source, Icons.rss)
            const path = TestSeed.writeTempFile("feed #1%23.ppm", "P3\n1 1\n255\n220 60 90\n")
            verify(path !== "")
            row.model = Object.assign({}, feed, {iconPath: path})
            tryVerify(() => favicon.visible && !symbol.visible)
            verify(favicon.Accessible.ignored && symbol.Accessible.ignored)
            row.model = Object.assign({}, row.model, {hasError: true, errorText: "Timeout"})
            verify(!favicon.visible && symbol.visible && symbol.ready)
            compare(symbol.source, Icons.warning)
            compare(symbol.color, Theme.red)
            row.model = Object.assign({}, row.model, {hasError: false})
            verify(favicon.visible && !symbol.visible)
            row.model = feed
            verify(symbol.visible && !favicon.visible)
            compare(symbol.source, Icons.rss)
            // Folders and views keep their plain symbols.
            row.model = Object.assign({}, feed, {kind: "folder", title: "News"})
            verify(!findChild(row, "feedIcon").visible)
        }
        function test_articleShowsFeedIcon_data() {
            const rows = []
            for (const platform of ["omarchy", "macos", "windows"])
                for (const compact of [false, true])
                    for (const size of [12, 20])
                        rows.push({tag: platform + (compact ? " compact " : " standard ") + size, platform, compact, size})
            return rows
        }
        function test_articleShowsFeedIcon(data) {
            const model = {articleId: 1, title: "Long title ".repeat(12), highlightedTitle: "", feedTitle: "Feed",
                           publishedAt: 1700000000, summary: "", isRead: false, isStarred: true, feedId: 1, iconPath: ""}
            const path = TestSeed.writeTempFile("dark.ppm", "P3\n1 1\n255\n10 10 10\n")
            try {
                preview = data.platform
                App.settings.compactList = data.compact
                for (const dark of [true, false]) {
                    verify(TestSeed.setTheme(dark, data.size))
                    const row = createTemporaryObject(articleRow, root, {model})
                    const box = findChild(row, "storyFeedIcon")
                    const symbol = findChild(box, "feedSymbol")
                    verify(symbol.visible && symbol.ready)
                    compare(symbol.source, Icons.rss)
                    const x = findChild(row, "storyTitle").mapToItem(row, 0, 0).x
                    for (const focused of [false, true]) {
                        row.selected = row.paneFocused = focused
                        tryVerify(() => {
                            const ink = Style.luminance(symbol.color)
                            const paper = Style.luminance(Qt.tint(row.surface, box.color))
                            return (Math.max(ink, paper) + 0.05) / (Math.min(ink, paper) + 0.05) >= 3
                        })
                    }
                    row.model = Object.assign({}, model, {iconPath: path})
                    tryVerify(() => findChild(box, "feedImage").visible && !symbol.visible)
                    // The title keeps its place when an icon arrives, clear of the box and the unread dot.
                    compare(findChild(row, "storyTitle").mapToItem(row, 0, 0).x, x)
                    const dot = findChild(row, "unreadDot")
                    verify(dot.x + dot.width <= box.x && box.x + box.width < x)
                    verify(box.y >= 0 && box.y + box.height <= row.height)
                    verify(findChild(row, "storySource").width > 0)
                    // A dark icon stays distinct from a dark row because of its light frame.
                    verify(Style.luminance(box.color) > 0.7)
                    row.destroy()
                }
            } finally {
                App.settings.compactList = false
                TestSeed.setTheme(true, 12)
                preview = ""
            }
        }
    }
}
