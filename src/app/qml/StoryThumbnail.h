#pragma once
#include <QImage>
#include <QNetworkReply>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QtQml/qqmlregistration.h>

// Only a small raster reaches the scene graph. Never pass feed URLs to a
// QML Image loader (local schemes, shared cookies and URL diagnostics).
class StoryThumbnail : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QUrl source READ source WRITE setSource NOTIFY sourceChanged FINAL)
    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged FINAL)
public:
    ~StoryThumbnail() override;
    QUrl source() const { return m_source; }
    void setSource(const QUrl& url);
    bool ready() const { return !m_image.isNull(); }
    void paint(QPainter* painter) override;
signals:
    void sourceChanged();
    void readyChanged();
private:
    QUrl m_source;
    QPointer<QNetworkReply> m_reply;
    QImage m_image;
    int m_generation = 0;
};
