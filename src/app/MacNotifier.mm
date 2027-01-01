#include "MacNotifier.h"
#import <AppKit/AppKit.h>
#include <QGuiApplication>
#include <QPointer>
#include "Log.h"

namespace {
NSString* const kLibrary = @"library";
NSString* const kTarget = @"target";

// Runs `work` on the main thread, unless the notifier is gone by then.
void onMain(QPointer<MacNotifier> notifier, std::function<void()> work) {
    dispatch_async(dispatch_get_main_queue(), ^{ if (notifier) work(); });
}
}

@interface RillNotificationDelegate : NSObject <UNUserNotificationCenterDelegate> {
@public
    QPointer<MacNotifier> notifier;
}
@end

@implementation RillNotificationDelegate
// Rill decides itself when to show one. Without this, macOS would drop it while Rill is the active app.
- (void)userNotificationCenter:(UNUserNotificationCenter*)center willPresentNotification:(UNNotification*)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))done {
    done(UNNotificationPresentationOptionBanner | UNNotificationPresentationOptionList);
}

- (void)userNotificationCenter:(UNUserNotificationCenter*)center didReceiveNotificationResponse:(UNNotificationResponse*)response
         withCompletionHandler:(void (^)(void))done {
    if ([response.actionIdentifier isEqualToString:UNNotificationDefaultActionIdentifier]) {
        NSDictionary* info = response.notification.request.content.userInfo;
        const QString library = QString::fromNSString(info[kLibrary]);
        const qint64 target = [info[kTarget] longLongValue];
        const QPointer<MacNotifier> to = notifier;
        onMain(to, [to, library, target] { to->choose(library, target); });
    }
    done();
}
@end

std::unique_ptr<Notifier> Notifier::create(const QString& library) {
    // The notification center knows apps by their bundle, and throws for a bare executable.
    if (QGuiApplication::platformName() != u"cocoa" || !NSBundle.mainBundle.bundleIdentifier) return nullptr;
    return std::make_unique<MacNotifier>(UNUserNotificationCenter.currentNotificationCenter, library);
}

MacNotifier::MacNotifier(UNUserNotificationCenter* center, const QString& library, QObject* parent)
    : Notifier(parent), m_center([center retain]), m_delegate([[RillNotificationDelegate alloc] init]), m_library(library) {
    m_delegate->notifier = this;
    m_center.delegate = m_delegate;
    // The person changes it in System Settings, which means leaving Rill.
    if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
        connect(app, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) { if (state == Qt::ApplicationActive) look(); });
    look();
}

MacNotifier::~MacNotifier() {
    m_center.delegate = nil;
    [m_delegate release];
    [m_center release];
}

void MacNotifier::look() {
    const QPointer<MacNotifier> self = this;
    const int asked = ++m_look;
    [m_center getNotificationSettingsWithCompletionHandler:^(UNNotificationSettings* settings) {
        const auto status = settings.authorizationStatus;
        onMain(self, [self, asked, status] {
            if (asked != self->m_look) return;
            const auto state = status == UNAuthorizationStatusDenied ? State::Refused
                             : status != UNAuthorizationStatusNotDetermined ? State::Available
                             : self->m_failed ? State::Unavailable : State::NotAsked;
            if (state == self->m_state) return;
            self->m_state = state;
            emit self->stateChanged();
        });
    }];
}

void MacNotifier::askPermission() {
    const QPointer<MacNotifier> self = this;
    // macOS asks only once. Later calls just answer.
    [m_center requestAuthorizationWithOptions:UNAuthorizationOptionAlert completionHandler:^(BOOL granted, NSError* error) {
        const QString why = !granted && error ? QString::fromNSString(error.localizedDescription) : QString();
        onMain(self, [self, why] {
            // Also when the person refused, which look() tells apart.
            self->m_failed = !why.isEmpty();
            if (self->m_failed) qCWarning(rillReader) << "no permission to notify:" << why;
            self->look();
        });
    }];
}

void MacNotifier::show(const QString& title, const QString& text, qint64 target) {
    UNMutableNotificationContent* content = [[[UNMutableNotificationContent alloc] init] autorelease];
    content.title = title.toNSString();
    content.body = QString(text).replace(u'%', QStringLiteral("%%")).toNSString();      // a single one starts a format
    content.userInfo = @{kLibrary: m_library.toNSString(), kTarget: @(target)};
    const QPointer<MacNotifier> self = this;
    // Not only while the state says so: the person may have allowed it since Rill was last active.
    [m_center addNotificationRequest:[UNNotificationRequest requestWithIdentifier:NSUUID.UUID.UUIDString content:content trigger:nil]
               withCompletionHandler:^(NSError* error) {
        const QString why = error ? QString::fromNSString(error.localizedDescription) : QString();
        onMain(self, [self, why] {
            if (!why.isEmpty() && self->available()) qCWarning(rillReader) << "no notification:" << why;
            if (why.isEmpty() != self->available()) self->look();
        });
    }];
}

void MacNotifier::openSettings() {
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.Notifications-Settings.extension?id=org.rill.Rill"]];
}

void MacNotifier::choose(const QString& library, qint64 target) {
    emit chosen(library == m_library ? target : 0);
}
