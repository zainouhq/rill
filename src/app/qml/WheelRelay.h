#pragma once
#include <QCoreApplication>
#include <QPointer>
#include <QQuickItem>
#include <QWheelEvent>
#include <QtQml/qqmlregistration.h>

// Scrolls a page from beside it. Hands the page the wheel event itself, so the speed, the momentum and the
// phases of a trackpad stay those of a scroll over the page.
class WheelRelay : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QQuickItem* page MEMBER m_page NOTIFY pageChanged)
public:
    using QQuickItem::QQuickItem;

signals:
    void pageChanged();

protected:
    void wheelEvent(QWheelEvent* event) override {
        event->ignore();
        if (!m_page || !m_page->isVisible() || !m_page->isEnabled() || m_page->width() < 4 || m_page->height() < 4) return;
        const QPointF at = mapToItem(m_page, event->position());
        if (m_page->contains(at)) return;                  // the page has seen it
        // Just inside the left edge there is only the margin of the document. Further in, a wide code block
        // or a player would take the scroll for itself.
        const QPointF inside(1, qBound(1.0, at.y(), m_page->height() - 1));
        // Chromium's view is a child of the item in QML.
        const auto children = m_page->childItems();
        for (auto child = children.crbegin(); child != children.crend(); ++child) {
            if (!(*child)->isVisible() || !(*child)->isEnabled()) continue;
            const QPointF local = m_page->mapToItem(*child, inside);
            if (!(*child)->contains(local)) continue;
            QWheelEvent copy(local, m_page->mapToGlobal(inside), event->pixelDelta(), event->angleDelta(), event->buttons(),
                             event->modifiers(), event->phase(), event->inverted(), event->source(), event->pointingDevice());
            copy.setTimestamp(event->timestamp());
            copy.ignore();
            QCoreApplication::sendEvent(*child, &copy);
            if (!copy.isAccepted()) continue;
            event->accept();
            return;
        }
    }

private:
    QPointer<QQuickItem> m_page;
};
