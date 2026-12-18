#pragma once
#include <QObject>
#include <QQuickWebEngineProfile>
#include <QWebEngineUrlRequestInfo>
#include <QWebEngineUrlRequestInterceptor>
#include <QtQml/qqmlregistration.h>
#include <atomic>

// Each rendered article pane owns its guard. Website has a separate, unfiltered profile.
class ArticleImagePolicy : public QObject {
    Q_OBJECT
    QML_ELEMENT
public:
    Q_INVOKABLE void install(QQuickWebEngineProfile* profile) {
        m_guard = new Guard(profile);
        profile->setUrlRequestInterceptor(m_guard);
    }

    Q_INVOKABLE void setImagePolicy(bool automatic, bool once) {
        m_guard->policy = automatic ? Automatic : once ? ImagesOnly : Blocked;
    }

private:
    enum Policy { Blocked, ImagesOnly, Automatic };
    struct Guard : QWebEngineUrlRequestInterceptor {
        using QWebEngineUrlRequestInterceptor::QWebEngineUrlRequestInterceptor;
        std::atomic<Policy> policy{Blocked};

        void interceptRequest(QWebEngineUrlRequestInfo& request) override {
            const Policy mode = policy.load();
            if (mode == Automatic) return;
            const auto scheme = request.requestUrl().scheme();
            if (scheme == u"data" || scheme == u"about") return;
            if (mode == ImagesOnly && request.resourceType() == QWebEngineUrlRequestInfo::ResourceTypeImage
                && (scheme == u"http" || scheme == u"https")) return;
            request.block(true);
        }
    };
    Guard* m_guard = nullptr;  // owned by the profile, installed before the first load
};
