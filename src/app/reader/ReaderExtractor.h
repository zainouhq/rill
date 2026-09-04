#pragma once
#include <QNetworkAccessManager>
#include <QObject>
#include <QUrl>
#include <functional>

class QWebEngineProfile;

namespace rill {

struct ExtractResult {
    bool ok = false;
    QString title, byline, contentHtml, error;
};

class ReaderExtractor : public QObject {
    Q_OBJECT
public:
    explicit ReaderExtractor(QNetworkAccessManager* nam, QObject* parent = nullptr);
    virtual void extract(const QUrl& url, std::function<void(ExtractResult)> done);
    virtual void extractFromHtml(const QString& html, const QUrl& baseUrl, std::function<void(ExtractResult)> done);

private:
    void ensureProfile();

    QNetworkAccessManager* m_nam;
    QWebEngineProfile* m_profile = nullptr;
    QString m_readabilityJs;
};

}
