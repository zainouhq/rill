#include "FeedDiscovery.h"
#include "FeedRequest.h"
#include "Url.h"
#include "parse/HtmlText.h"
#include <QNetworkReply>

namespace rill {

namespace {
QList<FeedCandidate> alternates(const QString& body, const QUrl& pageUrl) {
    static const QSet<QString> formats{"application/rss+xml", "application/atom+xml", "application/feed+json"};
    QList<FeedCandidate> result;
    QSet<QUrl> seen;
    const auto document = HtmlText::links(body);
    const auto declared = pageUrl.resolved(QUrl(document.baseHref));
    const auto base = isWebUrl(declared) ? declared : pageUrl;
    for (const auto& link : document.links) {
        if (!link.rel.simplified().split(' ').contains("alternate", Qt::CaseInsensitive)) continue;
        if (!formats.contains(link.type.section(';', 0, 0).trimmed().toLower())) continue;
        const auto url = base.resolved(QUrl(link.href)).adjusted(QUrl::RemoveFragment | QUrl::NormalizePathSegments);
        if (!isWebUrl(url) || seen.contains(url)) continue;
        seen.insert(url);
        result.append({url, link.title.simplified(), std::nullopt});
    }
    return result;
}
}

FeedDiscovery::FeedDiscovery(QNetworkAccessManager* nam, QObject* parent) : QObject(parent), m_nam(nam) {}

FeedDiscovery::~FeedDiscovery() { cancel(); }

void FeedDiscovery::cancel() {
    // abort() can emit finished synchronously. Invalidate the reply first.
    auto* reply = m_reply.data();
    m_reply.clear();
    if (reply) reply->abort();
}

void FeedDiscovery::discover(const QUrl& url, Callback<QList<FeedCandidate>> done) {
    using Outcome = Result<QList<FeedCandidate>>;
    cancel();
    if (!isWebUrl(url)) {
        done(Outcome::failure("Enter a website or feed URL"));
        return;
    }
    FeedRecord feed;
    feed.url = url.toString(QUrl::RemoveFragment);
    auto* reply = FeedRequest::get(m_nam, feed, m_timeoutMs);
    m_reply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, done = std::move(done)] {
        if (reply != m_reply) return;
        m_reply.clear();
        std::optional<QString> body;
        auto fetched = FeedRequest::read(reply, &body);
        const auto finalUrl = reply->url().adjusted(QUrl::RemoveFragment);
        if (fetched.error.isEmpty() && !fetched.notModified) {
            done(Outcome::success({{finalUrl, fetched.feed.title, std::move(fetched)}}));
            return;
        }
        if (!body) {
            done(Outcome::failure(fetched.notModified ? QStringLiteral("No feed returned") : fetched.error));
            return;
        }
        auto choices = alternates(*body, finalUrl);
        if (choices.isEmpty()) done(Outcome::failure("No feeds found. Enter a direct feed URL."));
        else done(Outcome::success(std::move(choices)));
    });
}

}
