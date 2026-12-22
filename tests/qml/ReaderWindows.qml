import QtQuick
import QtTest
import QtWebEngine
import Rill

// Keep temporary reader windows alive until Chromium has replied to the final
// article scripts. Quick Test destroys them immediately after cleanup(), even
// when an assertion interrupted navigation.
QtObject {
    required property TestCase testCase
    readonly property Component reader: Component { Main { visible: false } }
    property list<Main> windows

    function create(width, height, shown) {
        const win = testCase.createTemporaryObject(reader, testCase, {width, height, visible: !!shown})
        testCase.verify(win)
        windows.push(win)
        win.parts.view.browserLoads = false // never load the seed's example.test links
        return win
    }

    function activate(win) {
        // Request activation only once the native window has rendered a frame. An idle window
        // that has already rendered its first one needs a request to render another.
        win.update()
        testCase.verify(testCase.waitForRendering(win.contentItem))
        win.requestActivate()
        if (Qt.platform.os === "osx") {
            // A locked desktop or another foreground app cannot deliver native
            // keys to Quick Test. Keep that failure distinct from pane focus.
            testCase.tryVerify(() => Application.state === Qt.ApplicationActive, 5000,
                               "Cocoa test application is inactive. Keyboard tests need an active, unlocked desktop.")
        }
        testCase.tryCompare(win, "active", true)
    }

    function waitForDocument(view) {
        const web = view.scrollTarget()
        testCase.tryVerify(() => !view.transitioning && !view.settling && !web.loading
                           && (!view.displayedContent || (view.renderedKey === view.renderKey
                                                          && view.shownDocument !== "")), 10000)
    }

    // A reply in the reader's world follows its last script. Use the document
    // title so a timeout leaves no callback pointing at the retiring QML engine.
    function drainScripts(view) {
        const web = view.scrollTarget()
        // A clear can be queued before loading turns true. Only the replacement
        // page lacks the reader's document marker.
        const probe = view.displayedContent
            ? "document.title = 'rill-test:' + (window.rillSettled || '')"
            : `if (!document.querySelector('meta[name="rill-document"]')) document.title = 'rill-test:'`
        testCase.tryVerify(() => {
            if (web.loading) return false
            if (web.title.startsWith("rill-test:")) return true
            web.runJavaScript(probe, WebEngineScript.ApplicationWorld)
            return false
        })
        if (web.title !== "rill-test:" + view.shownDocument)
            throw new Error("Expected document " + view.shownDocument + ", received " + web.title)
    }

    function closeAll() {
        const failures = []
        for (const win of windows) {
            try {
                const view = win.parts.view
                if (view.browserOpen) view.closeBrowser()
                if (!view.renderGeneration) continue
                waitForDocument(view)
                // Stop resize measurements before draining existing scripts.
                // A pane animation may still be running when the test ends.
                win.hide()
                drainScripts(view)
            } catch (error) {
                failures.push(error.message)
            } finally {
                win.close()
                // Quick Test can restore settings before destroying this object.
                // A closed article must not queue a fresh position callback.
                win.currentArticleId = 0
            }
        }
        windows = []
        if (failures.length) throw new Error(failures.join("\n"))
    }
}
