#pragma once
#include <QObject>
#include <QQuickWebEngineProfile>
#include <QMutex>
#include <QSet>
#include <QStringList>
#include <QVariant>
#include <QWebEngineUrlRequestInfo>
#include <QWebEngineUrlRequestInterceptor>
#include <QtQml/qqmlregistration.h>
#include <atomic>
#include "reader/OfflineImageCache.h"

// Each rendered article pane owns its guard. Website has a separate, unfiltered profile.
class ArticleImagePolicy : public QObject {
    Q_OBJECT
    QML_ELEMENT
public:
    // `images` serves the stored copies of saved pages' images, when there is a cache.
    Q_INVOKABLE void install(QQuickWebEngineProfile* profile, rill::OfflineImageCache* images = nullptr) {
        m_guard = new Guard(profile);
        profile->setUrlRequestInterceptor(m_guard);
        if (images) profile->installUrlSchemeHandler(rill::OfflineImageCache::kScheme, images->schemeHandler());
    }

    // `savedAccount`: the Read Later account of the page shown. `copies`: the local addresses its
    // document names, the only stored copies it may load.
    Q_INVOKABLE void setImagePolicy(bool automatic, bool once, const QVariant& savedAccount = QVariant(),
                                    const QStringList& copies = {}) {
        m_guard->policy = automatic ? Automatic : once ? ImagesOnly : Blocked;
        m_guard->savedAccount = savedAccount.toLongLong();
        const QMutexLocker lock(&m_guard->mutex);
        m_guard->copies = QSet<QString>(copies.cbegin(), copies.cend());
    }

private:
    enum Policy { Blocked, ImagesOnly, Automatic };
    struct Guard : QWebEngineUrlRequestInterceptor {
        using QWebEngineUrlRequestInterceptor::QWebEngineUrlRequestInterceptor;
        std::atomic<Policy> policy{Blocked};
        std::atomic<qint64> savedAccount{0};
        QMutex mutex;
        QSet<QString> copies;

        void interceptRequest(QWebEngineUrlRequestInfo& request) override {
            const Policy mode = policy.load();
            const auto url = request.requestUrl();
            const auto scheme = url.scheme();
            // A stored copy is an image of the saved page shown, one its document names, requested
            // by the page itself, while images load automatically. Anything else naming one is
            // refused: a feed's own markup, or a frame inside the page, which could otherwise tell
            // which images have copies. A frame from the page's own site reaches only its copies.
            if (scheme == QLatin1String(rill::OfflineImageCache::kScheme)) {
                const qint64 account = savedAccount.load();
                bool own = account > 0 && url.path().startsWith(u'/' + QString::number(account) + u'/');
                if (own) { const QMutexLocker lock(&mutex); own = copies.contains(url.toString()); }
                const QUrl from = request.initiator(), page = request.firstPartyUrl();
                const bool fromPage = !from.host().isEmpty() && from.scheme() == page.scheme() && from.host() == page.host()
                                      && from.port() == page.port();
                request.block(!(mode == Automatic && own && fromPage && request.resourceType() == QWebEngineUrlRequestInfo::ResourceTypeImage));
                return;
            }
            if (mode == Automatic) return;
            if (scheme == u"data" || scheme == u"about") return;
            if (mode == ImagesOnly && request.resourceType() == QWebEngineUrlRequestInfo::ResourceTypeImage
                && (scheme == u"http" || scheme == u"https")) return;
            request.block(true);
        }
    };
    Guard* m_guard = nullptr;  // owned by the profile, installed before the first load
};
