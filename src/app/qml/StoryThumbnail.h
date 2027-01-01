#pragma once
#include <QImage>
#include <QNetworkReply>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

namespace rill { class AddressGuard; }

// Only a small raster reaches the scene graph. Never pass feed URLs to a
// QML Image loader (local schemes, shared cookies and URL diagnostics).
// The row asks for its image by itself, so only a public address gets the request, or a server
// that the person chose. Redirects are not followed.
class StoryThumbnail : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QVariantMap image READ image WRITE setImage NOTIFY sourceChanged FINAL)   // AppController::storyThumbnail()
    Q_PROPERTY(QUrl source READ source NOTIFY sourceChanged FINAL)
    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged FINAL)
public:
    ~StoryThumbnail() override;
    QVariantMap image() const;
    void setImage(const QVariantMap& image);
    QUrl source() const { return m_source; }
    bool ready() const { return !m_raster.isNull(); }
    void paint(QPainter* painter) override;
    // For a test that says itself where its server is.
    static void setGuard(rill::AddressGuard* guard);
signals:
    void sourceChanged();
    void readyChanged();
private:
    void load();
    QUrl m_source;
    bool m_ownServer = false;
    QPointer<QNetworkReply> m_reply;
    QImage m_raster;
    int m_generation = 0;
};
