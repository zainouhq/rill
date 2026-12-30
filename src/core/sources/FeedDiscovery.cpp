#include "FeedDiscovery.h"
#include "FeedRequest.h"
#include "Url.h"
#include "YouTube.h"
#include "parse/HtmlText.h"
#include <QNetworkReply>

namespace rill {

namespace {
using Outcome = Result<QList<FeedCandidate>>;

QList<FeedCandidate> alternates(const QString& body, const QUrl& pageUrl) {
    constexpr qsizetype maxChoices = 50;
    const auto declared = pageUrl.resolved(QUrl(HtmlText::baseHref(body)));
    const auto base = isWebUrl(declared) ? declared : pageUrl;
    QList<FeedCandidate> result, legacy;
    QSet<QUrl> seen, legacySeen;
    bool hasJsonFeed = false;
    HtmlText::visitLinks(body, [&](const HtmlText::Link& link) {
        if (!link.rel.simplified().split(' ').contains("alternate", Qt::CaseInsensitive)) return true;
        const auto type = link.type.section(';', 0, 0).trimmed().toLower();
        const bool generic = type == "application/json";
        if (!generic && type != "application/rss+xml" && type != "application/atom+xml" && type != "application/feed+json")
            return true;
        const auto url = canonicalFeedUrl(base.resolved(QUrl(link.href)).adjusted(QUrl::NormalizePathSegments));
        if (!isWebUrl(url)) return true;
        if (type == "application/feed+json") hasJsonFeed = true;
        if (seen.contains(url)) return true;

        // Generic JSON can also be an API. Keep a bounded fallback for JSON Feed
        // 1.0, used only if there is no explicit JSON Feed alternate.
        if (generic) {
            if (!hasJsonFeed && legacy.size() < maxChoices && !legacySeen.contains(url)) {
                legacySeen.insert(url);
                legacy.append({url, link.title.simplified(), std::nullopt});
            }
            return true;
        }
        seen.insert(url);
        result.append({url, link.title.simplified(), std::nullopt});
        return result.size() < maxChoices;
    });
    if (!hasJsonFeed) {
        for (const auto& candidate : legacy) {
            if (result.size() == maxChoices) break;
            if (!seen.contains(candidate.url)) result.append(candidate);
        }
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
    cancel();
    if (!isWebUrl(url)) {
        done(Outcome::failure("Enter a website or feed URL"));
        return;
    }
    const auto feed = youtubeFeed(url);
    const auto requested = feed.isEmpty() ? canonicalFeedUrl(url) : feed;
    request(requested, {requested, std::move(done), QDeadlineTimer(m_timeoutMs)});
}

void FeedDiscovery::request(const QUrl& url, Search search) {
    auto* reply = FeedRequest::get(m_nam, url, int(search.deadline.remainingTime()));
    m_reply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, url, search = std::move(search)]() mutable {
        if (reply != m_reply) return;
        m_reply.clear();
        if (const auto next = FeedRequest::redirect(reply, int(search.redirects.size()), search.deadline)) {
            if (!next->error.isEmpty()) return search.done(Outcome::failure(next->error));
            search.redirects.append(subscriptionHash(next->target));
            return request(next->target, std::move(search));
        }
        std::optional<QString> body;
        auto fetched = FeedRequest::read(reply, &body);
        const auto finalUrl = canonicalFeedUrl(url);
        if (fetched.error.isEmpty() && !fetched.notModified) {
            fetched.requestedUrl = search.requested.toString();
            fetched.redirectHashes = search.redirects;
            return search.done(Outcome::success({{finalUrl, fetched.feed.title, std::move(fetched)}}));
        }
        if (!body)
            return search.done(Outcome::failure(fetched.notModified ? QStringLiteral("No feed returned") : fetched.error));
        auto choices = alternates(*body, finalUrl);
        if (choices.isEmpty())
            return search.done(Outcome::failure(finalUrl.host() == u"consent.youtube.com"
                ? "YouTube answered with its cookie consent page. The channel's feed address still works: "
                  "https://www.youtube.com/feeds/videos.xml?channel_id=UC…"
                : "No feeds found. Enter a direct feed URL."));
        // A channel's page names its one feed, by the bare title "RSS". There is nothing to choose.
        // Any other link on it is only offered, as on every website.
        const auto feed = choices.first().url;
        if (!search.named && isYouTube(finalUrl) && isYouTube(feed) && feed.scheme() == u"https" && feed.userInfo().isEmpty())
            return request(feed, {feed, std::move(search.done), search.deadline, {}, true});
        search.done(Outcome::success(std::move(choices)));
    });
}

}
