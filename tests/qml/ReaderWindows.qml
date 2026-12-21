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

    function waitForDocument(view) {
        const web = view.scrollTarget()
        testCase.tryVerify(() => !view.transitioning && !view.settling && !web.loading
                           && (!view.displayedContent || (view.renderedKey === view.renderKey
                                                          && view.shownDocument !== "")), 10000)
    }

    function closeAll() {
        try {
            for (const win of windows) {
                const view = win.parts.view
                if (view.browserOpen) view.closeBrowser()
                if (!view.renderGeneration) continue
                waitForDocument(view)
                // loading can clear before the settle poll returns. Request a
                // reply in the same world after the reader has stopped polling.
                let document
                view.scrollTarget().runJavaScript("String(window.rillSettled || '')",
                    WebEngineScript.ApplicationWorld, value => { document = value })
                testCase.tryVerify(() => document !== undefined)
                if (view.displayedContent) testCase.compare(document, view.shownDocument)
            }
        } finally {
            for (const win of windows) win.close()
            windows = []
        }
    }
}
