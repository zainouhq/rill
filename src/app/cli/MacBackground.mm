#import <AppKit/AppKit.h>

// A command-line run of the bundled app has no window. Keep it out of the Dock and the app switcher, and
// never let it take focus from the user's frontmost app. Call after QGuiApplication exists.
void keepOutOfDock() {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
}
