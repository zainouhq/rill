#include "ReaderExtractor.h"
#include "Log.h"
#include "Version.h"
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QWebEnginePage>
#include <QWebEngineProfile>
#include <QWebEngineScript>
#include <QWebEngineSettings>

namespace rill {

namespace {
// Readability's own parse() only returns null when it finds no text at all; anything with even a
// few characters of body text is returned as "successful". That is too permissive for reader mode,
// where a handful of words is not a usable article, so we apply the same minContentLength (140
// characters) Mozilla's own isProbablyReaderable() heuristic uses before accepting the result.
const char* const kWrapper = R"JS(
(function () {
  try {
    const doc = document.cloneNode(true);
    const article = new Readability(doc).parse();
    if (!article || !article.content || (article.length || 0) < 140)
      return JSON.stringify({ ok: false, error: "no article content found" });
    return JSON.stringify({ ok: true, title: article.title || "", byline: article.byline || "", content: article.content });
  } catch (e) {
    return JSON.stringify({ ok: false, error: String(e) });
  }
})()
)JS";
}

ReaderExtractor::ReaderExtractor(QNetworkAccessManager* nam, QObject* parent) : QObject(parent), m_nam(nam) {
    // The QWebEngineProfile is created lazily in ensureProfile() (called from extractFromHtml)
    // rather than here: constructing it requires WebEngine to have been initialised with a GUI
    // application (QtWebEngineQuick::initialize() + QGuiApplication), which a GUILESS test that
    // never calls extractFromHtml (e.g. one using a fake that overrides extract()) does not do.
    QFile js(":/rill/reader/Readability.js");
    if (js.open(QIODevice::ReadOnly)) m_readabilityJs = QString::fromUtf8(js.readAll());
    else qCWarning(rillReader) << "Readability.js resource missing";
}

void ReaderExtractor::ensureProfile() {
    if (m_profile) return;
    m_profile = new QWebEngineProfile(this);            // off-the-record by default
    m_profile->settings()->setAttribute(QWebEngineSettings::AutoLoadImages, false);
    m_profile->settings()->setAttribute(QWebEngineSettings::JavascriptEnabled, true);
    m_profile->settings()->setAttribute(QWebEngineSettings::LocalStorageEnabled, false);
}

void ReaderExtractor::extract(const QUrl& url, std::function<void(ExtractResult)> done) {
    if (!m_nam) { ExtractResult r; r.error = "no network access manager"; done(r); return; }
    QNetworkRequest req(url);
    req.setTransferTimeout(20000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
    QNetworkReply* reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, done = std::move(done)] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            ExtractResult r; r.error = reply->errorString();
            done(r);
            return;
        }
        extractFromHtml(QString::fromUtf8(reply->readAll()), reply->url(), done);
    });
}

void ReaderExtractor::extractFromHtml(const QString& html, const QUrl& baseUrl, std::function<void(ExtractResult)> done) {
    if (m_readabilityJs.isEmpty()) { ExtractResult r; r.error = "Readability.js unavailable"; done(r); return; }
    ensureProfile();
    auto* page = new QWebEnginePage(m_profile, this);
    connect(page, &QWebEnginePage::loadFinished, this, [this, page, done = std::move(done)](bool ok) {
        if (!ok) { page->deleteLater(); ExtractResult r; r.error = "page failed to load"; done(r); return; }
        page->runJavaScript(m_readabilityJs + "\n" + QString::fromLatin1(kWrapper), QWebEngineScript::ApplicationWorld,
                            [page, done](const QVariant& value) {
            page->deleteLater();
            ExtractResult r;
            const auto doc = QJsonDocument::fromJson(value.toString().toUtf8());
            if (!doc.isObject()) { r.error = "readability returned no result"; done(r); return; }
            const auto o = doc.object();
            r.ok = o.value("ok").toBool();
            r.error = o.value("error").toString();
            r.title = o.value("title").toString();
            r.byline = o.value("byline").toString();
            r.contentHtml = o.value("content").toString();
            if (!r.ok) qCInfo(rillReader) << "extraction failed:" << r.error;
            done(r);
        });
    });
    page->setHtml(html, baseUrl);
}

}
