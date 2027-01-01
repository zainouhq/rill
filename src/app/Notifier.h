#pragma once
#include <QObject>
#include <memory>

// Shows notifications on the desktop. One implementation per system; tests record instead.
class Notifier : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    enum class State {
        Available,
        Unavailable,        // nothing would show one
        NotAsked,           // the system wants the person's permission and has not asked for it
        Refused,
    };
    Q_ENUM(State)
    virtual State state() const = 0;
    bool available() const { return state() == State::Available; }
    // Both are plain text. `target` comes back when the person chooses the notification.
    virtual void show(const QString& title, const QString& text, qint64 target) = 0;
    // Where the system wants a permission: has it ask the person, once, and opens its settings for it.
    virtual void askPermission() {}
    virtual void openSettings() {}

    // The one for this system, or null where Rill has none. `library` names the library whose articles it shows.
    static std::unique_ptr<Notifier> create(const QString& library);

signals:
    void stateChanged();
    void stillNotAsked();       // askPermission() changed nothing
    void chosen(qint64 target);
};
