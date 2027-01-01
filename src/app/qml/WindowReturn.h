#pragma once
#include <QEvent>
#include <QPointer>
#include <QWindow>
#include <QtQml/qqmlregistration.h>
#include <utility>

// Says when a window is on screen again after it was not: hidden, minimized or on another workspace. QML's own
// `visible` and `visibility` stay the same on another workspace, and `active` says nothing if another window gets the
// focus. Also brings one forward.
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

    // Wherever it is. On its own, raising leaves a minimized window where it is on macOS.
    static void bringForward(QWindow* window) {
        if (window->windowStates().testFlag(Qt::WindowMinimized)) window->setWindowStates(window->windowStates() & ~Qt::WindowMinimized);
        window->raise();
        window->requestActivate();
    }
    Q_INVOKABLE void bringForward() { if (m_window) bringForward(m_window); }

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
