#include "FeedDiscovery.h"
#include "FeedRequest.h"
#include "Url.h"
#include "parse/HtmlText.h"
#include <QNetworkReply>

namespace rill {

namespace {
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
    using Outcome = Result<QList<FeedCandidate>>;
    cancel();
    if (!isWebUrl(url)) {
        done(Outcome::failure("Enter a website or feed URL"));
        return;
    }
    const auto requested = canonicalFeedUrl(url);
    auto* reply = FeedRequest::get(m_nam, requested, m_timeoutMs);
    m_reply = reply;
    auto redirects = std::make_shared<QList<QByteArray>>();
    connect(reply, &QNetworkReply::redirected, this, [reply, redirects](const QUrl& target) {
        redirects->append(subscriptionHash(canonicalFeedUrl(reply->url().resolved(target))));
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, requested, redirects, done = std::move(done)] {
        if (reply != m_reply) return;
        m_reply.clear();
        std::optional<QString> body;
        auto fetched = FeedRequest::read(reply, &body);
        const auto finalUrl = canonicalFeedUrl(reply->url());
        if (fetched.error.isEmpty() && !fetched.notModified) {
            fetched.requestedUrl = requested.toString();
            fetched.redirectHashes = *redirects;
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
