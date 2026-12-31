#pragma once
#include <QObject>
#include <memory>

// Shows notifications on the desktop. One implementation per system; tests record instead.
class Notifier : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    // Whether anything would show one now.
    virtual bool available() const = 0;
    // Both are plain text. `target` comes back when the person chooses the notification.
    virtual void show(const QString& title, const QString& text, qint64 target) = 0;

    // The one for this system, or null where Rill has none.
    static std::unique_ptr<Notifier> create();

signals:
    void availableChanged();
    void chosen(qint64 target);
};
