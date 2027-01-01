#pragma once
#import <UserNotifications/UserNotifications.h>
#include "Notifier.h"

@class RillNotificationDelegate;

// The macOS notification center. It answers on threads of its own; everything here happens on the main one.
class MacNotifier final : public Notifier {
public:
    // `library` tells the notifications of one library from those of another: they stay in the center when Rill quits,
    // and a click then starts it again.
    MacNotifier(UNUserNotificationCenter* center, const QString& library, QObject* parent = nullptr);
    ~MacNotifier() override;
    State state() const override { return m_state; }
    void show(const QString& title, const QString& text, qint64 target) override;
    void askPermission() override;
    void openSettings() override;
    void choose(const QString& library, qint64 target);

private:
    void look();                                        // what the person allows now

    UNUserNotificationCenter* m_center;
    RillNotificationDelegate* m_delegate;
    QString m_library;
    State m_state = State::NotAsked;
    int m_look = 0;                                     // the latest question; earlier answers do not count
    bool m_failed = false;                              // macOS would not even ask
};
