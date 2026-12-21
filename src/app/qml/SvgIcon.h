#pragma once
#include <QPainter>
#include <QQuickPaintedItem>
#include <QSvgRenderer>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

// Only Rill's bundled, monochrome artwork comes through here. Favicons stay ordinary images.
class SvgIcon : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QUrl source READ source WRITE setSource NOTIFY sourceChanged FINAL)
    Q_PROPERTY(bool ready READ ready NOTIFY sourceChanged FINAL)
    Q_PROPERTY(QColor color READ color WRITE setColor NOTIFY colorChanged FINAL)
public:
    QUrl source() const { return m_source; }
    bool ready() const { return m_ready; }
    QColor color() const { return m_color; }

    void setSource(const QUrl& source) {
        if (m_source == source) return;
        m_source = source;
        m_ready = source.scheme() == u"qrc" && m_svg.load(u':' + source.path());
        update();
        emit sourceChanged();
    }

    void setColor(const QColor& color) {
        if (m_color == color) return;
        m_color = color;
        update();
        emit colorChanged();
    }

    void paint(QPainter* painter) override {
        if (!m_ready) return;
        // Tint the rendered alpha mask on the item's own surface, including on the software backend.
        m_svg.render(painter, boundingRect());
        painter->setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter->fillRect(boundingRect(), m_color);
    }

signals:
    void sourceChanged();
    void colorChanged();

private:
    QSvgRenderer m_svg;
    QUrl m_source;
    QColor m_color;
    bool m_ready = false;
};
