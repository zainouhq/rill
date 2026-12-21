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
        // Request activation only once the native window has rendered its first frame.
        testCase.verify(testCase.waitForRendering(win.contentItem))
        win.requestActivate()
        testCase.tryCompare(win, "active", true)
    }

    function waitForDocument(view) {
        const web = view.scrollTarget()
        // Clearing the selection queues loadHtml("", ""). The old article
        // can still report loading == false until that navigation starts.
        testCase.tryVerify(() => !view.transitioning && !view.settling && !web.loading
                           && (view.displayedContent ? view.renderedKey === view.renderKey && view.shownDocument !== ""
                                                     : String(web.url) === "about:blank"), 10000)
    }

    function closeAll() {
        const failures = []
        for (const win of windows) {
            try {
                const view = win.parts.view
                if (view.browserOpen) view.closeBrowser()
                if (!view.renderGeneration) continue
                waitForDocument(view)
                // This reply follows the reader's last script in the same world.
                // Use the test document's title so even a timeout leaves no
                // JavaScript callback pointing at the retiring QML engine.
                const web = view.scrollTarget()
                web.runJavaScript("document.title = 'rill-test:' + (window.rillSettled || '')",
                                  WebEngineScript.ApplicationWorld)
                testCase.tryVerify(() => web.title.startsWith("rill-test:"))
                if (view.displayedContent && web.title !== "rill-test:" + view.shownDocument)
                    throw new Error("Expected document " + view.shownDocument + ", received " + web.title)
            } catch (error) {
                failures.push(error.message)
            } finally {
                win.close()
            }
        }
        windows = []
        if (failures.length) throw new Error(failures.join("\n"))
    }
}
