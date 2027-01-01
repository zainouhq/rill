#include "StoryThumbnail.h"
#include "reader/AddressGuard.h"
#include "reader/ArticleDocument.h"
#include <QBuffer>
#include <QCoreApplication>
#include <QImageReader>
#include <QNetworkAccessManager>
#include <QPainter>
#include <QQmlEngine>
#include <QtConcurrentRun>

namespace {
constexpr int maxBytes = 3 * 1024 * 1024;

QImage decode(QByteArray data) {
    QBuffer buffer(&data);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    const auto format = reader.format();
    if (format != "jpeg" && format != "png" && format != "webp" && format != "gif") return {};
    const auto size = reader.size();
    if (size.width() < 32 || size.height() < 32 || qint64(size.width()) * size.height() > 16000000) return {};
    reader.setAutoTransform(true);
    reader.setScaledSize(size.scaled(384, 384, Qt::KeepAspectRatio));
    const auto image = reader.read();
    if (image.isNull()) return {};
    const int side = qMin(image.width(), image.height());
    return image.copy((image.width() - side) / 2, (image.height() - side) / 2, side, side);
}

QPointer<rill::AddressGuard> s_guard;
}

void StoryThumbnail::setGuard(rill::AddressGuard* guard) { s_guard = guard; }

QVariantMap StoryThumbnail::image() const { return {{"url", m_source}, {"ownServer", m_ownServer}}; }

StoryThumbnail::~StoryThumbnail() {
    if (m_reply) m_reply->abort();
}

void StoryThumbnail::setImage(const QVariantMap& image) {
    const auto next = rill::normalizedImageUrl(image.value("url").toUrl());
    const bool own = image.value("ownServer").toBool();
    if (next == m_source && own == m_ownServer) return;
    const int generation = ++m_generation;
    if (m_reply) m_reply->abort();
    m_source = next;
    m_ownServer = own;
    emit sourceChanged();
    if (ready()) {
        m_raster = {};
        update();
        emit readyChanged();
    }
    if (next.isEmpty()) return;
    if (own) return load();
    if (!s_guard) s_guard = new rill::AddressGuard(qApp);
    s_guard->findReach(next, [self = QPointer(this), generation](rill::AddressGuard::Reach reach) {
        if (self && generation == self->m_generation && reach == rill::AddressGuard::Reach::Public) self->load();
    });
}

void StoryThumbnail::load() {
    auto* engine = qmlEngine(this);
    if (!engine) return;
    QNetworkRequest request(m_source);
    request.setTransferTimeout(10000);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    auto* reply = engine->networkAccessManager()->get(request);
    m_reply = reply;
    reply->setReadBufferSize(maxBytes + 1);
    connect(reply, &QNetworkReply::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > maxBytes) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation = m_generation] {
        if (generation != m_generation || reply->error() != QNetworkReply::NoError
            || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200
            || reply->bytesAvailable() > maxBytes) return;
        QtConcurrent::run(decode, reply->readAll()).then(this, [this, generation](QImage image) {
            if (generation != m_generation || image.isNull()) return;
            m_raster = std::move(image);
            update();
            emit readyChanged();
        });
    });
}

void StoryThumbnail::paint(QPainter* painter) {
    if (!ready()) return;
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    painter->drawImage(boundingRect(), m_raster);
}
