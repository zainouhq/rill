#import <AppKit/AppKit.h>
#include <QJSValue>
#include <QKeySequence>
#include <QPointer>
#include <QQuickWindow>
#include "qml/WindowReturn.h"

// The application menu can outlive the QML window.
@interface RillSettingsItem : NSMenuItem <NSMenuItemValidation> {
@public
    QPointer<QQuickWindow> window;
    const char* method;
}
@end

@implementation RillSettingsItem
- (BOOL)validateMenuItem:(NSMenuItem*)item {
    return window && window->property("settingsMenuEnabled").toBool();
}

- (void)openSettings:(id)sender {
    if (![self validateMenuItem:self]) return;
    WindowReturn::bringForward(window);
    QMetaObject::invokeMethod(window.data(), method);
}
@end

namespace {
QVariant plain(const QVariant& value) {
    return value.metaType() == QMetaType::fromType<QJSValue>() ? value.value<QJSValue>().toVariant() : value;
}

NSWindow* nativeWindow(const QWindow* window) {
    return window && window->handle() ? reinterpret_cast<NSView*>(window->winId()).window : nil;
}

void setKey(NSMenuItem* item, const QString& keys) {
    const QKeySequence sequence(keys, QKeySequence::PortableText);
    if (sequence.isEmpty()) return;
    const auto key = sequence[0];
    NSEventModifierFlags flags = 0;
    if (key.keyboardModifiers() & Qt::ControlModifier) flags |= NSEventModifierFlagCommand;
    if (key.keyboardModifiers() & Qt::MetaModifier) flags |= NSEventModifierFlagControl;
    if (key.keyboardModifiers() & Qt::ShiftModifier) flags |= NSEventModifierFlagShift;
    item.keyEquivalent = QString(QChar(char16_t(key.key()))).toLower().toNSString();
    item.keyEquivalentModifierMask = flags;
}

bool matches(NSMenuItem* item, NSEvent* event) {
    if (!item.keyEquivalent.length) return false;
    constexpr auto kKeys = NSEventModifierFlagShift | NSEventModifierFlagControl | NSEventModifierFlagCommand | NSEventModifierFlagOption;
    const auto flags = event.modifierFlags & kKeys;
    if ([event.charactersIgnoringModifiers.lowercaseString isEqualToString:item.keyEquivalent] && flags == item.keyEquivalentModifierMask) return true;
    // A sign such as ? may need Shift on this keyboard.
    return !(item.keyEquivalentModifierMask & NSEventModifierFlagShift) && [event.characters isEqualToString:item.keyEquivalent]
        && (flags & ~NSEventModifierFlagShift) == item.keyEquivalentModifierMask;
}
}

// An item of AppMenu.qml.
@interface RillMenuItem : NSMenuItem <NSMenuItemValidation> {
@public
    QPointer<QQuickWindow> window;
    QPointer<QObject> commands;
    int menuIndex, itemIndex;
    SEL system;
    BOOL menuOnly;
}
@end

@implementation RillMenuItem
// A file picker or the About panel has the keys.
- (BOOL)isForAnotherWindow {
    return NSApp.keyWindow && NSApp.keyWindow != nativeWindow(window);
}

// Chosen with its key and not with the pointer.
- (NSEvent*)keyPress {
    NSEvent* const event = NSApp.currentEvent;
    return event.type == NSEventTypeKeyDown && matches(self, event) ? event : nil;
}

- (BOOL)validateMenuItem:(NSMenuItem*)item {
    if ([self isForAnotherWindow] && system) return [NSApp targetForAction:system to:nil from:self] != nil;
    // While the window is in the Dock or another one is in front, its keys do nothing.
    if (!commands || ([self keyPress] && NSApp.keyWindow != nativeWindow(window))) return NO;
    QVariant answer;
    QMetaObject::invokeMethod(commands.data(), "state", Q_RETURN_ARG(QVariant, answer), Q_ARG(QVariant, menuIndex), Q_ARG(QVariant, itemIndex));
    const auto state = plain(answer).toMap();
    self.title = state["text"].toString().toNSString();
    self.state = state["on"].toBool() ? NSControlStateValueOn : NSControlStateValueOff;
    return state["enabled"].toBool();
}

- (void)choose:(id)sender {
    if ([self isForAnotherWindow] && system) {
        [NSApp sendAction:system to:nil from:self];
        return;
    }
    // Holding ⌘W closes Settings and not the window after it.
    if (![self validateMenuItem:self] || [self keyPress].isARepeat) return;
    if (!menuOnly && window) WindowReturn::bringForward(window);
    QMetaObject::invokeMethod(commands.data(), "run", Q_ARG(QVariant, menuIndex), Q_ARG(QVariant, itemIndex));
}
@end

// AppKit offers a key to the menus first. Rill's window decides itself what a key does: a text field and a web page
// take theirs, and J steps through whichever pane has the focus. So the menus show the keys and hand them on. Another
// window gets its keys too, as AppKit would drop one of a gray item; only what `system` names is left to AppKit there.
@interface RillMenuKeys : NSObject <NSMenuDelegate>
@end

@implementation RillMenuKeys
- (BOOL)menuHasKeyEquivalent:(NSMenu*)menu forEvent:(NSEvent*)event target:(id*)target action:(SEL*)action {
    static NSEvent* passing = nil;
    for (NSMenuItem* each in menu.itemArray) {
        if (![each isKindOfClass:RillMenuItem.class]) continue;
        auto* item = static_cast<RillMenuItem*>(each);
        if (!event.window || !matches(item, event)) continue;
        if (event.window == nativeWindow(item->window) ? item->menuOnly : item->system != nil) continue;
        // A key that the window leaves can come back here.
        if (passing != event) {
            NSEvent* const before = passing;
            passing = event;
            [event.window sendEvent:event];
            passing = before;
        }
        *target = nil;
        *action = nil;
        return YES;
    }
    return NO;
}
@end

static void addMenus(QQuickWindow* window, QObject* commands) {
    static RillMenuKeys* const keys = [[RillMenuKeys alloc] init];
    QVariant answer;
    QMetaObject::invokeMethod(commands, "structure", Q_RETURN_ARG(QVariant, answer));
    const auto menus = plain(answer).toList();
    for (int m = 0; m < menus.size(); ++m) {
        const auto description = menus[m].toMap();
        NSString* const title = description["title"].toString().toNSString();
        NSMenu* menu = [[[NSMenu alloc] initWithTitle:title] autorelease];
        menu.delegate = keys;
        const auto items = description["items"].toList();
        for (int i = 0; i < items.size(); ++i) {
            const auto entry = items[i].toMap();
            if (entry.isEmpty()) {
                [menu addItem:[NSMenuItem separatorItem]];
                continue;
            }
            NSString* const text = entry["text"].toString().toNSString();
            const auto system = entry["system"].toString();
            const SEL selector = system.isEmpty() ? nil : NSSelectorFromString(system.toNSString());
            NSMenuItem* item;
            if (entry["own"].toBool()) {
                auto* own = [[[RillMenuItem alloc] initWithTitle:text action:@selector(choose:) keyEquivalent:@""] autorelease];
                own->window = window;
                own->commands = commands;
                own->menuIndex = m;
                own->itemIndex = i;
                own->system = selector;
                own->menuOnly = entry["menuOnly"].toBool();
                own.target = own;
                item = own;
            } else item = [[[NSMenuItem alloc] initWithTitle:text action:selector keyEquivalent:@""] autorelease];
            setKey(item, entry["keys"].toString());
            [menu addItem:item];
        }
        NSMenuItem* holder = [[[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""] autorelease];
        holder.submenu = menu;
        [NSApp.mainMenu addItem:holder];
        // macOS adds its own commands to these two.
        if ([title isEqualToString:@"Window"]) {
            // AppKit keeps to the first such menu in the bar, and Qt has put a hidden one there.
            const NSInteger hidden = [NSApp.mainMenu indexOfItemWithSubmenu:NSApp.windowsMenu];
            if (hidden >= 0) [NSApp.mainMenu removeItemAtIndex:hidden];
            NSApp.windowsMenu = menu;
            // AppKit leaves out a window without a title, which Rill's is while its toolbar is in the title bar.
            const auto list = [window] {
                if (NSWindow* const native = nativeWindow(window)) [NSApp changeWindowsItem:native title:@"Rill" filename:NO];
            };
            list();
            // Qt also gives AppKit the empty title when the window's flags change: with the title, so this waits for
            // both, and for full screen.
            QObject::connect(window, &QWindow::windowTitleChanged, window, list, Qt::QueuedConnection);
            QObject::connect(window, &QWindow::windowStateChanged, window, list, Qt::QueuedConnection);
        }
        if ([title isEqualToString:@"Help"]) NSApp.helpMenu = menu;
    }
}

void installMacMenu(QQuickWindow* window, bool hasUpdater) {
    // Extend Qt's application menu, keeping its Services, Hide and Quit commands.
    NSMenu* menu = NSApp.mainMenu.itemArray.firstObject.submenu;
    if (!menu) return;
    NSMenuItem* about = [menu insertItemWithTitle:@"About Rill" action:@selector(orderFrontStandardAboutPanel:)
                                   keyEquivalent:@"" atIndex:0];
    about.target = NSApp;

    NSInteger index = 1;
    const auto add = [&](NSString* title, NSString* key, const char* method) {
        auto* item = [[RillSettingsItem alloc] initWithTitle:title action:@selector(openSettings:) keyEquivalent:key];
        item->window = window;
        item->method = method;
        item.target = item;
        [menu insertItem:item atIndex:index++];
        [item release];
    };
    if (hasUpdater) add(@"Check for Updates…", @"", "checkForUpdates");
    [menu insertItem:[NSMenuItem separatorItem] atIndex:index++];
    add(@"Settings…", @",", "toggleSettings");

    if (auto* commands = window->property("appMenu").value<QObject*>()) addMenus(window, commands);
}
