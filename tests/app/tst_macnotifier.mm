#include <QtTest>
#include <QGuiApplication>
#include <functional>
#include "MacNotifier.h"

// Stands in for the notification center, which needs an app bundle and a person. It answers from another
// thread, as the real one does.
@interface FakeSettings : NSObject
@property UNAuthorizationStatus authorizationStatus;
@end
@implementation FakeSettings
@end

@interface FakeCenter : NSObject {
@public
    UNAuthorizationStatus status;
    UNAuthorizationStatus answer;       // what the person chooses when asked
    BOOL cannotAsk;
    int asked;
    NSMutableArray<dispatch_block_t>* held;     // answers that wait, if set
    NSMutableArray<UNNotificationRequest*>* shown;
}
@property (assign) id<UNUserNotificationCenterDelegate> delegate;
@end
@implementation FakeCenter
- (instancetype)init {
    if ((self = [super init])) {
        status = UNAuthorizationStatusNotDetermined;
        answer = UNAuthorizationStatusAuthorized;
        shown = [[NSMutableArray alloc] init];
    }
    return self;
}
- (void)dealloc {
    [shown release];
    [held release];
    [super dealloc];
}
- (NSError*)refusal { return [NSError errorWithDomain:UNErrorDomain code:UNErrorCodeNotificationsNotAllowed userInfo:nil]; }
- (void)later:(dispatch_block_t)work {
    if (held) [held addObject:[[work copy] autorelease]];
    else dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), work);
}
- (void)getNotificationSettingsWithCompletionHandler:(void (^)(UNNotificationSettings*))done {
    FakeSettings* settings = [[[FakeSettings alloc] init] autorelease];
    settings.authorizationStatus = status;
    [self later:^{ done((UNNotificationSettings*)settings); }];
}
- (void)requestAuthorizationWithOptions:(UNAuthorizationOptions)options completionHandler:(void (^)(BOOL, NSError*))done {
    ++asked;
    if (status == UNAuthorizationStatusNotDetermined && !cannotAsk) status = answer;
    const BOOL granted = status == UNAuthorizationStatusAuthorized;
    [self later:^{ done(granted, granted ? nil : [self refusal]); }];
}
- (void)addNotificationRequest:(UNNotificationRequest*)request withCompletionHandler:(void (^)(NSError*))done {
    const BOOL allowed = status == UNAuthorizationStatusAuthorized;
    if (allowed) [shown addObject:request];
    [self later:^{ done(allowed ? nil : [self refusal]); }];
}
@end

// What a click on a notification brings.
@interface FakeNotification : NSObject
@property (retain) UNNotificationRequest* request;
@end
@implementation FakeNotification
- (void)dealloc { self.request = nil; [super dealloc]; }
@end
@interface FakeResponse : NSObject
@property (retain) FakeNotification* notification;
@property (copy) NSString* actionIdentifier;
@end
@implementation FakeResponse
- (void)dealloc { self.notification = nil; self.actionIdentifier = nil; [super dealloc]; }
@end

class tst_macnotifier : public QObject {
    Q_OBJECT
    FakeCenter* m_center = nil;

    UNUserNotificationCenter* center() const { return (UNUserNotificationCenter*)m_center; }
    // Everything the center answered has arrived.
    static void settle() { QTest::qWait(100); }
    void act(UNNotificationRequest* request, NSString* action = UNNotificationDefaultActionIdentifier) {
        FakeResponse* response = [[[FakeResponse alloc] init] autorelease];
        response.notification = [[[FakeNotification alloc] init] autorelease];
        response.notification.request = request;
        response.actionIdentifier = action;
        __block bool done = false;
        id<UNUserNotificationCenterDelegate> delegate = m_center.delegate;
        dispatch_sync(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
            [delegate userNotificationCenter:center() didReceiveNotificationResponse:(UNNotificationResponse*)response withCompletionHandler:^{ done = true; }];
        });
        QVERIFY(done);
    }

private slots:
    void init() { m_center = [[FakeCenter alloc] init]; }
    void cleanup() {
        [m_center release];
        m_center = nil;
    }

    void itAsksOnlyWhenTold() {
        MacNotifier notifier(center(), "library");
        QSignalSpy changed(&notifier, &Notifier::stateChanged);
        notifier.show("F", "Nobody allowed it", 1);
        settle();
        QCOMPARE(notifier.state(), Notifier::State::NotAsked);
        QCOMPARE(m_center->asked, 0);
        QCOMPARE(int(m_center->shown.count), 0);
        notifier.askPermission();
        QTRY_COMPARE(notifier.state(), Notifier::State::Available);
        QCOMPARE(changed.count(), 1);
        notifier.show("50% <b>", "100% \"sure\" %@ <i>", 2);
        QCOMPARE(int(m_center->shown.count), 1);
        QCOMPARE(QString::fromNSString(m_center->shown[0].content.title), "50% <b>");
        QCOMPARE(QString::fromNSString(m_center->shown[0].content.body), "100%% \"sure\" %%@ <i>");
        QVERIFY(!m_center->shown[0].content.sound);
    }

    void aRefusalIsToldApart() {
        m_center->answer = UNAuthorizationStatusDenied;
        MacNotifier notifier(center(), "library");
        QSignalSpy afterRefusal(&notifier, &Notifier::stillNotAsked);
        notifier.askPermission();
        QTRY_COMPARE(notifier.state(), Notifier::State::Refused);
        QCOMPARE(afterRefusal.count(), 0);
        // macOS did not ask at all, such as for an app that is not signed. The person can try again.
        FakeCenter* other = [[[FakeCenter alloc] init] autorelease];
        other->cannotAsk = YES;
        MacNotifier unsignedApp((UNUserNotificationCenter*)other, "library");
        QSignalSpy stillNotAsked(&unsignedApp, &Notifier::stillNotAsked);
        settle();
        QCOMPARE(stillNotAsked.count(), 0);
        unsignedApp.askPermission();
        QTRY_COMPARE(stillNotAsked.count(), 1);
        emit qGuiApp->applicationStateChanged(Qt::ApplicationActive);       // says it once, not at every return
        settle();
        QCOMPARE(stillNotAsked.count(), 1);
        QCOMPARE(other->asked, 1);
        QCOMPARE(unsignedApp.state(), Notifier::State::NotAsked);
        other->cannotAsk = NO;
        unsignedApp.askPermission();
        QTRY_COMPARE(unsignedApp.state(), Notifier::State::Available);
        QCOMPARE(stillNotAsked.count(), 1);
    }

    void anOlderAnswerDoesNotCount() {
        m_center->status = UNAuthorizationStatusDenied;
        m_center->held = [[NSMutableArray alloc] init];
        auto notifier = std::make_unique<MacNotifier>(center(), "library");
        m_center->status = UNAuthorizationStatusAuthorized;
        emit qGuiApp->applicationStateChanged(Qt::ApplicationActive);
        QCOMPARE(int(m_center->held.count), 2);
        m_center->held[1]();
        QTRY_COMPARE(notifier->state(), Notifier::State::Available);
        m_center->held[0]();
        settle();
        QCOMPARE(notifier->state(), Notifier::State::Available);
        // Nor one that comes after the notifier is gone.
        notifier.reset();
        m_center->held[1]();
        settle();
    }

    // In System Settings, at any time.
    void aLaterChangeCounts() {
        m_center->status = UNAuthorizationStatusDenied;
        MacNotifier notifier(center(), "library");
        QTRY_COMPARE(notifier.state(), Notifier::State::Refused);
        m_center->status = UNAuthorizationStatusAuthorized;
        emit qGuiApp->applicationStateChanged(Qt::ApplicationInactive);
        settle();
        QCOMPARE(notifier.state(), Notifier::State::Refused);
        emit qGuiApp->applicationStateChanged(Qt::ApplicationActive);
        QTRY_COMPARE(notifier.state(), Notifier::State::Available);
        // Without coming back to Rill, the next notification finds out.
        m_center->status = UNAuthorizationStatusDenied;
        notifier.show("F", "T", 1);
        QTRY_COMPARE(notifier.state(), Notifier::State::Refused);
        m_center->status = UNAuthorizationStatusAuthorized;
        notifier.show("F", "T", 2);
        QCOMPARE(int(m_center->shown.count), 1);
        QTRY_COMPARE(notifier.state(), Notifier::State::Available);
    }

    void aClickComesBack() {
        m_center->status = UNAuthorizationStatusAuthorized;
        auto notifier = std::make_unique<MacNotifier>(center(), "library");
        QList<qint64> chosen;
        QThread* thread = nullptr;
        connect(notifier.get(), &Notifier::chosen, this, [&](qint64 target) { chosen << target; thread = QThread::currentThread(); });
        const qint64 large = (qint64(1) << 53) + 1;
        notifier->show("F", "One", large);
        notifier->show("12 new articles", "F", 0);
        QCOMPARE(int(m_center->shown.count), 2);
        act(m_center->shown[1]);
        act(m_center->shown[0], UNNotificationDismissActionIdentifier);
        act(m_center->shown[0]);
        QTRY_COMPARE(chosen, (QList<qint64>{0, large}));
        QCOMPARE(thread, QThread::currentThread());
        // Rill quits; a click starts it again with the same library or another one.
        act(m_center->shown[0]);
        notifier.reset();
        QVERIFY(!m_center.delegate);
        settle();
        QCOMPARE(chosen.size(), 2);
        for (const auto& [library, target] : {std::pair{"other", qint64(0)}, {"library", large}}) {
            MacNotifier next(center(), library);
            QSignalSpy spy(&next, &Notifier::chosen);
            act(m_center->shown[0]);
            QTRY_COMPARE(spy.count(), 1);
            QCOMPARE(spy.first().first().toLongLong(), target);
        }
    }

    // Rill is active when the article arrives while its window is not.
    void itShowsWhileRillIsActive() {
        MacNotifier notifier(center(), "library");
        __block UNNotificationPresentationOptions options = 0;
        [m_center.delegate userNotificationCenter:center() willPresentNotification:(UNNotification*)[[[FakeNotification alloc] init] autorelease]
                            withCompletionHandler:^(UNNotificationPresentationOptions value) { options = value; }];
        QCOMPARE(options, UNNotificationPresentationOptionBanner | UNNotificationPresentationOptionList);
    }

    // This test has no bundle, where the real center throws.
    void aBareExecutableHasNone() { QVERIFY(!Notifier::create("library")); }
};

QTEST_MAIN(tst_macnotifier)
#include "tst_macnotifier.moc"
