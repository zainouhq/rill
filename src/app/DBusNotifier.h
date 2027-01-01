#pragma once
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QHash>
#include <optional>
#include "Notifier.h"

// org.freedesktop.Notifications: https://specifications.freedesktop.org/notification-spec/latest/
// Every call is asynchronous, so a service that hangs never holds up the window.
class DBusNotifier final : public Notifier {
    Q_OBJECT
public:
    explicit DBusNotifier(const QDBusConnection& bus, QObject* parent = nullptr);
    State state() const override { return m_available ? State::Available : State::Unavailable; }
    void show(const QString& title, const QString& text, qint64 target) override;

private slots:
    void actionInvoked(uint id, const QString& action);
    void activationToken(uint id, const QString& token);
    void closed(uint id, uint reason);

private:
    struct Waiting { QString title, text; qint64 target = 0; };
    void look();                                        // whether the service runs or can be started
    void askForMarkup();                                // and then send what waits for it
    void setAvailable(bool available);
    void send(const Waiting& notification);
    QDBusMessage call(const QString& method) const;     // to the service that was asked, never to its successor

    QDBusConnection m_bus;
    QDBusServiceWatcher m_watcher;
    bool m_available = false;
    QString m_name;                                     // the service's own name on the bus. Empty while it does not run: the first call may start it
    int m_owner = 0;                                    // counts the services seen: answers of an earlier one do not count
    std::optional<bool> m_markup;                       // whether the text is read as markup; unknown until first needed
    QList<Waiting> m_waiting;                           // for that answer
    QHash<uint, qint64> m_targets;                      // of what is shown
    QHash<uint, QString> m_tokens;                      // permission to raise the window, sent just before the action
};
