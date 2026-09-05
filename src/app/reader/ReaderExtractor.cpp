#include "ReaderExtractor.h"
#include "Log.h"
#include "Version.h"
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QTimer>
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

const char* const kCspMeta = "<meta http-equiv=\"Content-Security-Policy\" content=\"script-src 'none'\">";

// Strips <script>, <style> and <svg> blocks from a fetched page before it is ever handed to
// QWebEnginePage::setHtml(): the extractor only needs the markup Readability walks, and a page's
// own scripts/styles are both a safety liability (they run before Readability does its work) and
// dead weight in the payload we ship into the renderer.
QString stripUntrustedBlocks(const QString& html) {
    static const QRegularExpression re(
        QStringLiteral("<script\\b[^>]*>.*?</script\\s*>|<style\\b[^>]*>.*?</style\\s*>|<svg\\b[^>]*>.*?</svg\\s*>"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    QString out = html;
    out.remove(re);
    return out;
}

// Belt-and-braces alongside the stripping above: even if some script-bearing markup slips through
// (e.g. inside an attribute Readability later reconstructs), the CSP meta stops it from executing
// once the page is loaded. Readability itself still runs, via runJavaScript() in the
// ApplicationWorld, which page-level CSP does not restrict.
QString injectCsp(const QString& html) {
    static const QRegularExpression headTag(QStringLiteral("<head[^>]*>"), QRegularExpression::CaseInsensitiveOption);
    const auto m = headTag.match(html);
    if (m.hasMatch()) {
        QString out = html;
        out.insert(m.capturedEnd(), QString::fromLatin1(kCspMeta));
        return out;
    }
    return QStringLiteral("<head>%1</head>").arg(QString::fromLatin1(kCspMeta)) + html;
}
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
        const QByteArray bytes = reply->readAll();
        QStringDecoder decoder = QStringDecoder::decoderForHtml(bytes);
        extractFromHtml(decoder.decode(bytes), reply->url(), done);
    });
}

void ReaderExtractor::extractFromHtml(const QString& html, const QUrl& baseUrl, std::function<void(ExtractResult)> done) {
    if (m_readabilityJs.isEmpty()) { ExtractResult r; r.error = "Readability.js unavailable"; done(r); return; }
    ensureProfile();
    auto* page = new QWebEnginePage(m_profile, this);

    // `finished` is shared by the load callback and the timeout timer so exactly one of them ever
    // calls `done`/deletes the page, however the extraction ends (success, load failure, a second
    // navigation racing the first, or a page that never finishes loading at all).
    auto finished = std::make_shared<bool>(false);
    auto sharedDone = std::make_shared<std::function<void(ExtractResult)>>(std::move(done));
    auto* timer = new QTimer(this);
    timer->setSingleShot(true);

    connect(timer, &QTimer::timeout, this, [page, finished, sharedDone] {
        if (*finished) return;
        *finished = true;
        page->deleteLater();
        ExtractResult r; r.ok = false; r.error = "timed out";
        (*sharedDone)(r);
    });
    timer->start(25000);

    // Qt::SingleShotConnection: a meta-refresh or script-driven navigation inside the fetched page
    // can fire loadFinished a second time; without this the connection would still be live and
    // `done` could be invoked twice.
    connect(page, &QWebEnginePage::loadFinished, this, [this, page, finished, sharedDone, timer](bool ok) {
        if (*finished) return;
        if (!ok) {
            *finished = true;
            timer->stop(); timer->deleteLater();
            page->deleteLater();
            ExtractResult r; r.error = "page failed to load"; (*sharedDone)(r); return;
        }
        page->runJavaScript(m_readabilityJs + "\n" + QString::fromLatin1(kWrapper), QWebEngineScript::ApplicationWorld,
                            [page, finished, sharedDone, timer](const QVariant& value) {
            if (*finished) return;
            *finished = true;
            timer->stop(); timer->deleteLater();
            page->deleteLater();
            ExtractResult r;
            const auto doc = QJsonDocument::fromJson(value.toString().toUtf8());
            if (!doc.isObject()) { r.error = "readability returned no result"; (*sharedDone)(r); return; }
            const auto o = doc.object();
            r.ok = o.value("ok").toBool();
            r.error = o.value("error").toString();
            r.title = o.value("title").toString();
            r.byline = o.value("byline").toString();
            r.contentHtml = o.value("content").toString();
            if (!r.ok) qCInfo(rillReader) << "extraction failed:" << r.error;
            (*sharedDone)(r);
        });
    }, Qt::SingleShotConnection);

    page->setHtml(injectCsp(stripUntrustedBlocks(html)), baseUrl);
}

}
