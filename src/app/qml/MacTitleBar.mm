#import <AppKit/AppKit.h>
#include "MacTitleBar.h"
#include <QGuiApplication>

QString MacTitleBar::doubleClickAction() const {
    NSString* action = [NSUserDefaults.standardUserDefaults stringForKey:@"AppleActionOnDoubleClick"];
    return action ? QString::fromNSString(action) : QStringLiteral("Maximize");
}

bool MacTitleBar::fill(QWindow* window) const {
    if (!window || QGuiApplication::platformName() != u"cocoa") return false;
    NSView* view = reinterpret_cast<NSView*>(window->winId());
    // Fill uses a separate, undocumented AppKit action. Fall back to Zoom if unavailable.
    SEL fill = NSSelectorFromString(@"_zoomFill:");
    return [view.window respondsToSelector:fill] && [NSApp sendAction:fill to:view.window from:nil];
}
