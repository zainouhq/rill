#pragma once
#include <QEvent>
#include <QPointer>
#include <QWindow>
#include <QtQml/qqmlregistration.h>
#include <utility>

// Says when a window is on screen again after it was not: hidden, minimized or on another workspace. QML's own
// `visible` and `visibility` stay the same on another workspace, and `active` says nothing if another window gets the
// focus.
class WindowReturn : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QWindow* window READ window WRITE setWindow NOTIFY windowChanged)
public:
    QWindow* window() const { return m_window; }
    void setWindow(QWindow* window) {
        if (window == m_window) return;
        if (m_window) m_window->removeEventFilter(this);
        m_window = window;
        m_exposed = window && window->isExposed();
        if (window) window->installEventFilter(this);
        emit windowChanged();
    }

signals:
    void windowChanged();
    void returned();

private:
    bool eventFilter(QObject* object, QEvent* event) override {
        if (object == m_window && event->type() == QEvent::Expose) {
            // Queued: the window handles the event itself first.
            if (const bool exposed = m_window->isExposed(); std::exchange(m_exposed, exposed) != exposed && exposed)
                QMetaObject::invokeMethod(this, &WindowReturn::returned, Qt::QueuedConnection);
        }
        return false;
    }

    QPointer<QWindow> m_window;
    bool m_exposed = false;
};
