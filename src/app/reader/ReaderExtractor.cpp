#include "ReaderExtractor.h"
#include "Log.h"
#include "Url.h"
#include "Version.h"
#include "YouTube.h"
#include "parse/HtmlText.h"
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeDatabase>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTimer>
#include <QWebEnginePage>
#include <QWebEngineProfile>
#include <QWebEngineScript>
#include <QWebEngineSettings>

namespace rill {

struct ReaderExtractor::Job {
    QUrl url;                               // what to fetch; empty when the HTML was handed in
    QString html;
    QUrl baseUrl;
    QList<std::function<void(ExtractResult)>> waiters;
    QNetworkReply* reply = nullptr;
    QWebEnginePage* page = nullptr;
    QTimer* deadline = nullptr;
    bool started = false, done = false, publicOnly = false;
    bool answered = false;                  // by any website on the way
};

namespace {
// The fetched page is never loaded as a live document. Readability runs in the ApplicationWorld of
// a blank page whose URL is the article's, on a copy parsed with DOMParser. Such a document has no
// browsing context: its scripts and event handlers never run and its frames, stylesheets and images
// never load, so a page cannot stall, rewrite or track the extraction. Relative links still resolve
// against the article, and the size is not bound by setHtml()'s 2 MB data: URL limit.
//
// Readability's own parse() only returns null when it finds no text at all; anything with even a
// few characters of body text is returned as "successful". That is too permissive for reader mode,
// where a handful of words is not a usable article, so we apply the same minContentLength (140
// characters) Mozilla's own isProbablyReaderable() heuristic uses before accepting the result.
const char* const kWrapper = R"JS(
(function (html) {
  try {
    const doc = new DOMParser().parseFromString(html, "text/html");
    const article = new Readability(doc).parse();
    if (!article || !article.content || (article.length || 0) < 140)
      return JSON.stringify({ ok: false, error: "no article content found" });
    return JSON.stringify({ ok: true, title: article.title || "", byline: article.byline || "", content: article.content });
  } catch (e) {
    return JSON.stringify({ ok: false, error: String(e) });
  }
})(%1[0])
)JS";

// Strips <script>, <style> and <svg> blocks before parsing: Readability discards them anyway, and
// inline scripts and JSON blobs are often most of a page's weight.
QString stripUntrustedBlocks(const QString& html) {
    static const QRegularExpression re(
        QStringLiteral("<script\\b[^>]*>.*?</script\\s*>|<style\\b[^>]*>.*?</style\\s*>|<svg\\b[^>]*>.*?</svg\\s*>"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    QString out = html;
    out.remove(re);
    return out;
}

ExtractResult failure(const QString& error) {
    ExtractResult r;
    r.error = error;
    return r;
}

// The lowercased media type and the charset parameter of the response's Content-Type header.
std::pair<QByteArray, QByteArray> contentType(const QNetworkReply* reply) {
    const QList<QByteArray> parts = reply->rawHeader("Content-Type").split(';');
    QByteArray charset;
    for (qsizetype i = 1; i < parts.size(); ++i)
        if (const QByteArray p = parts[i].trimmed(); p.toLower().startsWith("charset=")) charset = p.mid(8).replace('"', "");
    return {parts.value(0).trimmed().toLower(), charset};
}

// Why the response cannot be an article page, judged from its headers and what has arrived so far;
// empty while it still may be. A response without a Content-Type is sniffed once it is complete.
QString unsuitable(QNetworkReply* reply) {
    if (reply->header(QNetworkRequest::ContentLengthHeader).toLongLong() > ReaderExtractor::kMaxPageBytes
        || reply->bytesAvailable() > ReaderExtractor::kMaxPageBytes)
        return QStringLiteral("page too large for Reader View");
    if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() / 100 != 2) return {};   // the HTTP error says more
    QByteArray type = contentType(reply).first;
    if (type.isEmpty()) {
        if (!reply->isFinished()) return {};
        type = QMimeDatabase().mimeTypeForData(reply->peek(4096)).name().toLatin1();
    }
    if (type == "text/html" || type == "application/xhtml+xml") return {};
    return QStringLiteral("not an HTML page (%1)").arg(QString::fromLatin1(type));
}

ExtractResult parseResult(const QVariant& value) {
    const auto doc = QJsonDocument::fromJson(value.toString().toUtf8());
    if (!doc.isObject()) return failure(QStringLiteral("readability returned no result"));
    const auto o = doc.object();
    ExtractResult r;
    r.ok = o.value("ok").toBool();
    r.error = o.value("error").toString();
    r.title = o.value("title").toString();
    r.byline = o.value("byline").toString();
    r.contentHtml = o.value("content").toString();
    return r;
}

// Readability finds nothing in a video's page, which scripts put together. The page's data names the video.
ExtractResult videoResult(const QString& html) {
    const qsizetype at = html.indexOf(QLatin1String("\"videoDetails\":{"));
    if (at < 0) return failure(QStringLiteral("YouTube did not describe the video"));
    // The rest of the page follows the data. The parser says where.
    QByteArray json = QStringView(html).sliced(html.indexOf(u'{', at)).toUtf8();
    QJsonParseError end;
    QJsonDocument::fromJson(json, &end);
    if (end.error == QJsonParseError::GarbageAtEnd) json.truncate(end.offset);
    const QJsonObject details = QJsonDocument::fromJson(json).object();
    ExtractResult r;
    r.title = details.value("title").toString();
    if (r.title.isEmpty()) return failure(QStringLiteral("YouTube did not describe the video"));
    r.byline = details.value("author").toString();
    const QString text = details.value("shortDescription").toString().trimmed();
    r.ok = !text.isEmpty();
    if (r.ok) r.contentHtml = videoText(text);
    else r.error = QStringLiteral("this video has no description");
    return r;
}
}

static const QString kVideoText = QStringLiteral("<p class=\"rill-video\">");
QString videoText(const QString& text) { return kVideoText + HtmlText::linkedTextToHtml(text) + QStringLiteral("</p>"); }
bool isVideoText(const QString& html) { return html.startsWith(kVideoText); }

ReaderExtractor::ReaderExtractor(QNetworkAccessManager* nam, QObject* parent) : AddressGuard(parent), m_nam(nam) {
    // The QWebEngineProfile is created lazily in ensureProfile() (called when the first page is
    // parsed) rather than here: constructing it requires WebEngine to have been initialised with a
    // GUI application (QtWebEngineQuick::initialize() + QGuiApplication), which a GUILESS test that
    // never parses a page (e.g. one using a fake that overrides extract()) does not do.
    QFile js(":/rill/reader/Readability.js");
    if (js.open(QIODevice::ReadOnly)) m_readabilityJs = QString::fromUtf8(js.readAll());
    else qCWarning(rillReader) << "Readability.js resource missing";
}

ReaderExtractor::~ReaderExtractor() {
    // Nothing may reach callers going away with us. Pages must go before the profile they were made
    // on, including those whose deleteLater() is still pending; deleting a page answers its pending
    // runJavaScript() callback, which then finds its job done.
    for (const auto& job : std::as_const(m_jobs)) {
        job->done = true;
        release(*job);
    }
    qDeleteAll(findChildren<QWebEnginePage*>(Qt::FindDirectChildrenOnly));
    delete m_profile;
}

void ReaderExtractor::ensureProfile() {
    if (m_profile) return;
    m_profile = new QWebEngineProfile(this);            // off-the-record by default
    // The blank page needs no script; Readability runs in the ApplicationWorld, which this does not govern.
    m_profile->settings()->setAttribute(QWebEngineSettings::JavascriptEnabled, false);
    m_profile->settings()->setAttribute(QWebEngineSettings::AutoLoadImages, false);
    m_profile->settings()->setAttribute(QWebEngineSettings::AutoLoadIconsForPage, false);   // or it asks the site for /favicon.ico
    m_profile->settings()->setAttribute(QWebEngineSettings::LocalStorageEnabled, false);
}

void ReaderExtractor::extract(const QUrl& url, std::function<void(ExtractResult)> done) { enqueue(url, false, std::move(done)); }

void ReaderExtractor::extractPublic(const QUrl& url, std::function<void(ExtractResult)> done) { enqueue(url, true, std::move(done)); }

void ReaderExtractor::ifPublic(const JobPtr& job, const QUrl& url, std::function<void()> then) {
    findReach(url, [this, job, then = std::move(then)](Reach reach) {
        if (job->done) return;
        if (reach == Reach::Unknown) return finish(job, failure(QStringLiteral("the address was not found")));
        if (reach == Reach::Local) return finish(job, failure(QStringLiteral("the address is in a local network")));
        then();
    });
}

void ReaderExtractor::enqueue(const QUrl& link, bool publicOnly, std::function<void(ExtractResult)> done) {
    const auto video = youtubeVideo(link);
    const QUrl url = video ? youtubePage(video) : link;
    if (!isWebUrl(url)) return failLater(std::move(done), QStringLiteral("not an http(s) URL"));
    if (!m_nam) return failLater(std::move(done), QStringLiteral("no network access manager"));
    if (m_readabilityJs.isEmpty()) return failLater(std::move(done), QStringLiteral("Readability.js unavailable"));
    for (const auto& job : std::as_const(m_jobs))
        if (job->url == url && job->publicOnly == publicOnly) { job->waiters << std::move(done); return; }
    auto job = std::make_shared<Job>();
    job->url = url;
    job->publicOnly = publicOnly;
    job->waiters << std::move(done);
    m_jobs << job;
    pump();
}

void ReaderExtractor::extractFromHtml(const QString& html, const QUrl& baseUrl, std::function<void(ExtractResult)> done) {
    if (m_readabilityJs.isEmpty()) return failLater(std::move(done), QStringLiteral("Readability.js unavailable"));
    auto job = std::make_shared<Job>();
    job->html = html;
    job->baseUrl = baseUrl;
    job->waiters << std::move(done);
    m_jobs << job;
    pump();
}

void ReaderExtractor::pump() {
    // Newest first: with J held in an always-reader-view feed, the article on screen is the latest
    // request and the ones skipped past can wait. Pages that nobody asked for come after all others
    // and take no place from them.
    for (;;) {
        int running = 0, unasked = 0;
        JobPtr next;
        for (const auto& job : std::as_const(m_jobs)) {
            if (job->started) ++(job->publicOnly ? unasked : running);
            else if (!next || next->publicOnly || !job->publicOnly) next = job;
        }
        if (!next || running + (next->publicOnly ? unasked : 0) >= kMaxConcurrent) return;
        next->started = true;
        start(next);
    }
}

void ReaderExtractor::start(const JobPtr& job) {
    job->deadline = new QTimer(this);
    job->deadline->setSingleShot(true);
    connect(job->deadline, &QTimer::timeout, this, [this, job] { finish(job, failure(QStringLiteral("timed out"))); });
    job->deadline->start(m_deadlineMs);
    if (job->url.isEmpty()) return parse(job);
    if (job->publicOnly) ifPublic(job, job->url, [this, job] { fetch(job); });
    else fetch(job);
}

void ReaderExtractor::fetch(const JobPtr& job) {
    QNetworkRequest req(job->url);
    req.setTransferTimeout(20000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, job->publicOnly ? QNetworkRequest::UserVerifiedRedirectPolicy
                                                                               : QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
    if (youtubeVideo(job->url)) {
        // Asked to keep cookies, YouTube answers with its consent page in some countries.
        req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    }
    job->reply = m_nam->get(req);
    connect(job->reply, &QNetworkReply::metaDataChanged, this, [job] {
        job->answered |= job->reply && job->reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).isValid();
    });
    if (job->publicOnly)
        // reply->url() already names the target by the time redirected() fires, so each hop's source is kept.
        connect(job->reply, &QNetworkReply::redirected, this, [this, job, from = std::make_shared<QUrl>(job->url)](const QUrl& target) {
            if (!isSafeRedirect(std::exchange(*from, target), target))
                return finish(job, failure(QStringLiteral("insecure redirect")));
            ifPublic(job, target, [job] { emit job->reply->redirectAllowed(); });
        });
    // Checked as data arrives, so a download or an endless page is cut off instead of buffered.
    connect(job->reply, &QNetworkReply::readyRead, this, [this, job] {
        if (const QString why = unsuitable(job->reply); !why.isEmpty()) finish(job, failure(why));
    });
    connect(job->reply, &QNetworkReply::finished, this, [this, job] {
        QNetworkReply* reply = std::exchange(job->reply, nullptr);
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            // Qt's error text includes the requested URL, including private paths and queries.
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            return finish(job, failure(status >= 300 ? QStringLiteral("HTTP %1").arg(status)
                                                     : QStringLiteral("Network error %1").arg(int(reply->error()))));
        }
        if (const QString why = unsuitable(reply); !why.isEmpty()) return finish(job, failure(why));
        job->html = HtmlText::decode(reply->readAll(), contentType(reply).second);
        if (youtubeVideo(job->url)) return finish(job, videoResult(job->html));
        job->baseUrl = reply->url().adjusted(QUrl::RemoveUserInfo);     // or every relative link in the text repeats the login
        job->deadline->start(m_deadlineMs);
        parse(job);
    });
}

void ReaderExtractor::parse(const JobPtr& job) {
    ensureProfile();
    job->page = new QWebEnginePage(m_profile, this);
    connect(job->page, &QWebEnginePage::loadFinished, this, [this, job](bool ok) {
        if (!ok) return finish(job, failure(QStringLiteral("page failed to load")));
        const QByteArray html = QJsonDocument(QJsonArray{stripUntrustedBlocks(std::exchange(job->html, {}))}).toJson(QJsonDocument::Compact);
        job->page->runJavaScript(m_readabilityJs + "\n" + QString::fromLatin1(kWrapper).arg(QString::fromUtf8(html)),
                                 QWebEngineScript::ApplicationWorld, [this, job](const QVariant& value) {
            if (!job->done) finish(job, parseResult(value));    // done: timed out, or the extractor is going away
        });
    }, Qt::SingleShotConnection);
    job->page->setHtml(QStringLiteral("<!doctype html><title></title>"), job->baseUrl);
}

void ReaderExtractor::finish(JobPtr job, ExtractResult result) {
    if (job->done) return;
    job->done = true;
    result.answered = job->answered;
    m_jobs.removeOne(job);
    release(*job);
    if (!result.ok) qCInfo(rillReader) << "Reader extraction failed";
    pump();                                 // first: a callback may destroy the extractor
    for (const auto& done : std::as_const(job->waiters)) done(result);
}

void ReaderExtractor::release(Job& job) {
    if (QNetworkReply* reply = std::exchange(job.reply, nullptr)) {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (QWebEnginePage* page = std::exchange(job.page, nullptr)) {
        page->disconnect(this);
        page->deleteLater();
    }
    if (QTimer* timer = std::exchange(job.deadline, nullptr)) {
        timer->stop();
        timer->deleteLater();
    }
}

void ReaderExtractor::failLater(std::function<void(ExtractResult)> done, const QString& error) {
    QTimer::singleShot(0, this, [done = std::move(done), error] { done(failure(error)); });
}

}
