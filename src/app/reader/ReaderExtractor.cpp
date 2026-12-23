#include "ReaderExtractor.h"
#include "Log.h"
#include "Url.h"
#include "Version.h"
#include "parse/HtmlText.h"
#include <QFile>
#include <QHostInfo>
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
#include <QtEndian>
#include <algorithm>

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
}

ReaderExtractor::ReaderExtractor(QNetworkAccessManager* nam, QObject* parent) : QObject(parent), m_nam(nam) {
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

bool ReaderExtractor::isPublic(const QHostAddress& address, const QList<QNetworkAddressEntry>& own) {
    static const auto subnet = [](const char* text) { return QHostAddress::parseSubnet(QString::fromLatin1(text)); };
    // Not on the internet either: carriers (and Tailscale), protocol assignments, test networks some VPNs use.
    static const QList inner{subnet("100.64.0.0/10"), subnet("192.0.0.0/24"), subnet("198.18.0.0/15")};
    static const auto translated = subnet("64:ff9b::/96"), global = subnet("2000::/3"), sixToFour = subnet("2002::/16"), teredo = subnet("2001::/32");
    bool v4 = false;
    QHostAddress a(address.toIPv4Address(&v4));                 // ::ffff:192.168.0.1 is 192.168.0.1
    if (!v4 && address.isInSubnet(translated)) {                // and so is 64:ff9b::192.168.0.1, behind a NAT64
        const auto bytes = address.toIPv6Address();
        a = QHostAddress(qFromBigEndian<quint32>(bytes.c + 12));
        v4 = true;
    }
    if (!v4) a = address;
    if (!a.isGlobal() || a.isPrivateUse() || a.isUniqueLocalUnicast()
        || std::any_of(inner.begin(), inner.end(), [&](const auto& net) { return a.isInSubnet(net); })) return false;
    // The two older ways to put an IPv4 address into an IPv6 one; no website needs them.
    if (!v4 && (!a.isInSubnet(global) || a.isInSubnet(sixToFour) || a.isInSubnet(teredo))) return false;
    // At home every device has a global IPv6 address, and its network is a /64 even where the entry says /128.
    return std::none_of(own.begin(), own.end(), [&](const QNetworkAddressEntry& entry) {
        if (entry.ip().protocol() != a.protocol() || entry.prefixLength() <= 0) return a == entry.ip();
        return a.isInSubnet(entry.ip(), v4 ? entry.prefixLength() : std::min(entry.prefixLength(), 64));
    });
}

void ReaderExtractor::lookUp(const QString& host, std::function<void(const QList<QHostAddress>&)> done) {
    QHostInfo::lookupHost(host, this, [done = std::move(done)](const QHostInfo& info) { done(info.addresses()); });
}

// The request that follows looks the name up again and finds this answer in Qt's cache, except when it
// expires in between: Qt cannot be told which address to ask.
void ReaderExtractor::ifPublic(const JobPtr& job, const QUrl& url, std::function<void()> then) {
    lookUp(url.host(), [this, job, then = std::move(then)](const QList<QHostAddress>& addresses) {
        if (job->done) return;
        if (addresses.isEmpty()) return finish(job, failure(QStringLiteral("the address was not found")));
        QList<QNetworkAddressEntry> own;
        for (const auto& interface : QNetworkInterface::allInterfaces()) own << interface.addressEntries();
        if (!std::all_of(addresses.begin(), addresses.end(), [&](const QHostAddress& a) { return isPublic(a, own); })) return finish(job, failure(QStringLiteral("the address is in a local network")));
        then();
    });
}

void ReaderExtractor::enqueue(const QUrl& url, bool publicOnly, std::function<void(ExtractResult)> done) {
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
    // request and the ones skipped past can wait.
    for (;;) {
        int running = 0;
        JobPtr next;
        for (const auto& job : std::as_const(m_jobs)) {
            if (job->started) ++running;
            else next = job;
        }
        if (!next || running >= kMaxConcurrent) return;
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
    job->reply = m_nam->get(req);
    if (job->publicOnly)
        // reply->url() already names the target by the time redirected() fires, so each hop's source is kept.
        connect(job->reply, &QNetworkReply::redirected, this, [this, job, from = std::make_shared<QUrl>(job->url)](const QUrl& target) {
            if (!isWebUrl(target) || (std::exchange(*from, target).scheme() == "https" && target.scheme() != "https"))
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
        job->baseUrl = reply->url();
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

void ReaderExtractor::finish(JobPtr job, const ExtractResult& result) {
    if (job->done) return;
    job->done = true;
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
