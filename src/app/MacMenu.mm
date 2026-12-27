#import <AppKit/AppKit.h>
#include <QPointer>
#include <QQuickWindow>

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
    if (window->windowStates().testFlag(Qt::WindowMinimized))
        window->setWindowStates(window->windowStates() & ~Qt::WindowMinimized);
    window->raise();
    window->requestActivate();
    QMetaObject::invokeMethod(window.data(), method);
}
@end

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
}
