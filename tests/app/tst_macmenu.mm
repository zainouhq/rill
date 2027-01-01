#include <QtTest>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickWindow>
#import <AppKit/AppKit.h>

void installMacMenu(QQuickWindow* window, bool hasUpdater);

// The menu bar that AppKit gets. Which commands it has and when they work is in tst_qml.
class tst_macmenu : public QObject {
    Q_OBJECT
    QQmlEngine m_engine;
    std::unique_ptr<QObject> m_root;
    QQuickWindow* m_window = nullptr;

    // The keys that reach the window.
    struct Keys : QObject {
        QStringList seen;
        bool eventFilter(QObject*, QEvent* event) override {
            if (event->type() == QEvent::KeyPress) seen << QKeySequence(static_cast<QKeyEvent*>(event)->keyCombination()).toString();
            return false;
        }
    } m_keys;

    static NSMenu* menu(NSString* title) { return [NSApp.mainMenu itemWithTitle:title].submenu; }
    QStringList ran() const { return m_root->property("ran").toStringList(); }
    NSEvent* key(NSString* characters, NSString* plain, NSEventModifierFlags flags) const {
        return [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:flags timestamp:NSProcessInfo.processInfo.systemUptime
                            windowNumber:reinterpret_cast<NSView*>(m_window->winId()).window.windowNumber context:nil
                              characters:characters charactersIgnoringModifiers:plain isARepeat:NO keyCode:1];
    }

private slots:
    void initTestCase() {
        QQmlComponent component(&m_engine);
        component.setData(R"(
            import QtQuick
            Window {
                id: win
                width: 300; height: 200; visible: true
                property bool settingsMenuEnabled: true
                property bool starred: false
                property var ran: []
                property QtObject appMenu: QtObject {
                    function structure() {
                        const own = (text, keys, menuOnly, system) => ({text, keys, own: true, menuOnly: !!menuOnly, system: system || ""})
                        return [{ title: "File", items: [own("Star", "S"), {}, own("Bionic", "Shift+B"), own("Help", "?"), own("Close", "Ctrl+W", true, "performClose:")] },
                                { title: "Window", items: [{text: "Minimize", keys: "Ctrl+M", system: "performMiniaturize:", own: false, menuOnly: false}] },
                                { title: "Help", items: [own("Find", "Ctrl+Shift+F")] }]
                    }
                    function state(menu, item) { return {text: menu ? "Find" : ["Star", "", "Bionic", "Help", "Close"][item] + (win.starred ? "!" : ""), enabled: item !== 2, on: win.starred} }
                    function run(menu, item) { win.ran = win.ran.concat(menu + ":" + item) }
                }
            })", QUrl());
        m_root.reset(component.create());
        QVERIFY2(m_root, qPrintable(component.errorString()));
        m_window = qobject_cast<QQuickWindow*>(m_root.get());
        QVERIFY(QTest::qWaitForWindowExposed(m_window));
        m_window->installEventFilter(&m_keys);
        installMacMenu(m_window, false);
    }
    void init() {
        m_keys.seen.clear();
        m_root->setProperty("ran", QStringList());
        m_root->setProperty("starred", false);
    }

    void itShowsTheMenus() {
        QStringList shown;
        for (NSMenuItem* each in NSApp.mainMenu.itemArray) if (!each.hidden) shown << QString::fromNSString(each.title);
        QCOMPARE(shown.mid(1), QStringList({"File", "Window", "Help"}));
        NSMenu* file = menu(@"File");
        QCOMPARE(QString::fromNSString(file.itemArray[0].keyEquivalent), "s");
        QCOMPARE(file.itemArray[0].keyEquivalentModifierMask, NSEventModifierFlags(0));
        QVERIFY(file.itemArray[1].separatorItem);
        QCOMPARE(QString::fromNSString(file.itemArray[2].keyEquivalent), "b");
        QCOMPARE(file.itemArray[2].keyEquivalentModifierMask, NSEventModifierFlagShift);
        QCOMPARE(QString::fromNSString(file.itemArray[3].keyEquivalent), "?");
        QCOMPARE(file.itemArray[4].keyEquivalentModifierMask, NSEventModifierFlagCommand);
        QCOMPARE(menu(@"Help").itemArray[0].keyEquivalentModifierMask, NSEventModifierFlagCommand | NSEventModifierFlagShift);
        QCOMPARE(NSApp.windowsMenu, menu(@"Window"));
        QCOMPARE(NSApp.helpMenu, menu(@"Help"));
        NSMenuItem* minimize = [menu(@"Window") itemWithTitle:@"Minimize"];
        QVERIFY(minimize.action == @selector(performMiniaturize:) && !minimize.target);
        QCOMPARE(QString::fromNSString(minimize.keyEquivalent), "m");
        // The window has no title, except while the welcome page is open.
        for (const auto* name : {"", "Rill", ""}) {
            m_window->setTitle(name);
            int listed = 0;
            for (NSMenuItem* each in menu(@"Window").itemArray) listed += [each.title isEqualToString:@"Rill"];
            QCOMPARE(listed, 1);
        }
        // Settings and the rest of the first menu stay.
        QVERIFY([NSApp.mainMenu.itemArray[0].submenu itemWithTitle:@"Settings…"]);
    }

    void anItemFollowsItsState() {
        NSMenu* file = menu(@"File");
        m_root->setProperty("starred", true);
        [file update];
        QCOMPARE(QString::fromNSString(file.itemArray[0].title), "Star!");
        QCOMPARE(file.itemArray[0].state, NSControlStateValueOn);
        QVERIFY(file.itemArray[0].enabled && !file.itemArray[2].enabled);
        [file performActionForItemAtIndex:0];
        QCOMPARE(ran(), QStringList("0:0"));
    }

    // The window decides what a key does, and only the menu knows Close.
    void theWindowGetsItsKeys() {
        QVERIFY([NSApp.mainMenu performKeyEquivalent:key(@"s", @"s", 0)]);
        QCOMPARE(m_keys.seen, QStringList("S"));
        QVERIFY([NSApp.mainMenu performKeyEquivalent:key(@"B", @"B", NSEventModifierFlagShift)]);
        QVERIFY([NSApp.mainMenu performKeyEquivalent:key(@"?", @"?", NSEventModifierFlagShift)]);
        QVERIFY([NSApp.mainMenu performKeyEquivalent:key(@"f", @"f", NSEventModifierFlagCommand | NSEventModifierFlagShift)]);
        QCOMPARE(m_keys.seen.size(), 4);
        QVERIFY(ran().isEmpty());
        QVERIFY(![NSApp.mainMenu performKeyEquivalent:key(@"s", @"s", NSEventModifierFlagControl)]);
        QCOMPARE(m_keys.seen.size(), 4);
        QVERIFY([NSApp.mainMenu performKeyEquivalent:key(@"w", @"w", NSEventModifierFlagCommand)]);
        QCOMPARE(ran(), QStringList("0:4"));
        QCOMPARE(m_keys.seen.size(), 4);
    }

    // The menus can outlive the window.
    void theWindowIsGone() {
        m_root.reset();
        NSMenu* file = menu(@"File");
        [file update];
        QVERIFY(!file.itemArray[0].enabled);
        [file performActionForItemAtIndex:0];
    }
};

QTEST_MAIN(tst_macmenu)
#include "tst_macmenu.moc"
