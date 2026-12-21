#pragma once
#include <QKeyEvent>
#include <QWindow>
#include <QtQml/qqmlregistration.h>

// A load finishing or a dialog opening can take focus while a button owns Space.
// Keep repeats out of both window shortcuts and the newly focused text input.
class ButtonKeys : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    Q_INVOKABLE void holdSpace(QWindow* window) {
        if (window) window->installEventFilter(this);
    }

private:
    bool eventFilter(QObject* window, QEvent* event) override {
        if (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress
                && event->type() != QEvent::KeyRelease) return false;
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() != Qt::Key_Space) return false;
        if (!key->isAutoRepeat()) {
            // Pass the release to the button. A fresh press also ends a hold released elsewhere.
            window->removeEventFilter(this);
            return false;
        }
        event->accept();
        return true;
    }
};
