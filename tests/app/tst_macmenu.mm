#include <QtTest>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickWindow>
#import <AppKit/AppKit.h>

void installMacMenu(QQuickWindow* window, bool hasUpdater);

// A view of another window that wants the keys.
@interface KeyTaker : NSView {
@public
    QString taken;
}
@end
@implementation KeyTaker
- (BOOL)acceptsFirstResponder { return YES; }
- (void)keyDown:(NSEvent*)event { taken += QString::fromNSString(event.characters); }
@end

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

    // A key that AppKit has just taken from the queue, offered to the menus as AppKit does.
    bool press(NSEvent* event) {
        [NSApp postEvent:event atStart:YES];
        NSEvent* const taken = [NSApp nextEventMatchingMask:NSEventMaskKeyDown untilDate:[NSDate dateWithTimeIntervalSinceNow:2]
                                                     inMode:NSDefaultRunLoopMode dequeue:YES];
        return [NSApp.mainMenu performKeyEquivalent:taken];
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
            QCoreApplication::processEvents();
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

    // With the window in the Dock or behind the About panel, AppKit would match the items itself.
    void keysDoNothingWithoutTheWindow() {
        NSWindow* const native = reinterpret_cast<NSView*>(m_window->winId()).window;
        NSPanel* const panel = [[[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 100, 100) styleMask:NSWindowStyleMaskTitled
                                                              backing:NSBackingStoreBuffered defer:NO] autorelease];
        panel.releasedWhenClosed = NO;
        KeyTaker* const view = [[[KeyTaker alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)] autorelease];
        panel.contentView = view;
        [panel makeKeyAndOrderFront:nil];
        [panel makeFirstResponder:view];
        QVERIFY(NSApp.keyWindow != native);
        const auto elsewhere = [&](NSString* plain, NSEventModifierFlags flags) {
            return [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:flags timestamp:NSProcessInfo.processInfo.systemUptime
                                windowNumber:panel.windowNumber context:nil characters:plain charactersIgnoringModifiers:plain isARepeat:NO keyCode:1];
        };
        press(elsewhere(@"s", 0));
        QCOMPARE(view->taken, "s");
        press(elsewhere(@"w", NSEventModifierFlagCommand));
        QVERIFY2(ran().isEmpty(), qPrintable(ran().join(' ')));
        QVERIFY(m_keys.seen.isEmpty());
        [panel orderOut:nil];
        // No window has the keys, as with the only one in the Dock.
        [native orderOut:nil];
        QVERIFY(!NSApp.keyWindow);
        for (NSString* each in @[@"s", @"w"])
            press([NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:[each isEqualToString:@"w"] ? NSEventModifierFlagCommand : 0
                                  timestamp:NSProcessInfo.processInfo.systemUptime windowNumber:0 context:nil characters:each
                charactersIgnoringModifiers:each isARepeat:NO keyCode:1]);
        QVERIFY2(ran().isEmpty(), qPrintable(ran().join(' ')));
        [native orderFront:nil];
        // The pointer still chooses a command.
        [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0
                                        windowNumber:0 context:nil subtype:0 data1:0 data2:0] atStart:YES];
        [NSApp nextEventMatchingMask:NSEventMaskApplicationDefined untilDate:[NSDate dateWithTimeIntervalSinceNow:2] inMode:NSDefaultRunLoopMode dequeue:YES];
        [menu(@"File") performActionForItemAtIndex:0];
        QCOMPARE(ran(), QStringList("0:0"));
    }
    // ⌘W in the About panel closes the panel.
    void anotherWindowGetsTheSystemCommands() {
        m_window->requestActivate();
        if (!QTest::qWaitForWindowActive(m_window)) QSKIP("macOS does not let this test have the keys");
        NSPanel* const panel = [[[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 100, 100) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                                              backing:NSBackingStoreBuffered defer:NO] autorelease];
        panel.releasedWhenClosed = NO;
        [panel makeKeyAndOrderFront:nil];
        QCOMPARE(NSApp.keyWindow, panel);
        press([NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:NSEventModifierFlagCommand timestamp:NSProcessInfo.processInfo.systemUptime
                           windowNumber:panel.windowNumber context:nil characters:@"w" charactersIgnoringModifiers:@"w" isARepeat:NO keyCode:13]);
        QVERIFY(!panel.visible);
        QVERIFY(ran().isEmpty());
    }
    void holdingCloseClosesOnce() {
        m_window->requestActivate();
        if (!QTest::qWaitForWindowActive(m_window)) QSKIP("macOS does not let this test have the keys");
        const auto close = [&](BOOL held) {
            return [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:NSEventModifierFlagCommand timestamp:NSProcessInfo.processInfo.systemUptime
                                windowNumber:reinterpret_cast<NSView*>(m_window->winId()).window.windowNumber context:nil
                                  characters:@"w" charactersIgnoringModifiers:@"w" isARepeat:held keyCode:13];
        };
        press(close(NO));
        press(close(YES));
        press(close(YES));
        QCOMPARE(ran(), QStringList("0:4"));
    }

    // The S key of a Russian keyboard types a letter of its own. The menus leave it alone, or the window would miss it.
    void anotherAlphabetReachesTheWindow() {
        const bool taken = press([NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime
                                              windowNumber:reinterpret_cast<NSView*>(m_window->winId()).window.windowNumber context:nil
                                                characters:@"ы" charactersIgnoringModifiers:@"ы" isARepeat:NO keyCode:1]);
        QVERIFY(!taken);
        QVERIFY(ran().isEmpty());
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
