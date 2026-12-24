#include "MacRunning.h"
#import <AppKit/AppKit.h>

bool isOpenElsewhere(const QString& app) {
    @autoreleasepool {
        NSString* path = app.toNSString().stringByResolvingSymlinksInPath;
        for (NSRunningApplication* other in [NSRunningApplication runningApplicationsWithBundleIdentifier:@"org.rill.Rill"])
            if (other.processIdentifier != getpid() && [other.bundleURL.path.stringByResolvingSymlinksInPath isEqualToString:path])
                return true;
        return false;
    }
}
