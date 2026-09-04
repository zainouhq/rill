#include "LocalSource.h"
#include "Log.h"
#include "Version.h"
#include "parse/FeedParser.h"
#include <QNetworkReply>
#include <QNetworkRequest>

namespace rill {

LocalSource::LocalSource(QNetworkAccessManager* nam, QObject* parent) : Source(parent), m_nam(nam) {}

void LocalSource::fetchSubscriptions(const QList<FeedRecord>& current, Callback<SubscriptionSnapshot> done) {
    SubscriptionSnapshot s;
    s.feeds = current;
    done(Result<SubscriptionSnapshot>::success(s));
}

void LocalSource::fetchStateIds(Callback<StateSnapshot> done) {
    done(Result<StateSnapshot>::success(StateSnapshot{}));
}

void LocalSource::pushAction(const PendingAction&, const std::optional<ArticleRecord>&, Callback<Unit> done) {
    done(Result<Unit>::success(Unit{}));
}

void LocalSource::fetchItems(const QList<FeedRecord>& feeds, const SyncCursor&, Callback<ItemBatch> done) {
    if (feeds.isEmpty()) { done(Result<ItemBatch>::success(ItemBatch{})); return; }
    m_queue = feeds;
    m_total = feeds.size();
    m_done = 0;
    m_inFlight = 0;
    m_batch = ItemBatch{};
    m_callback = std::move(done);
    startNext();
}

void LocalSource::startNext() {
    while (m_inFlight < m_maxConcurrent && !m_queue.isEmpty()) {
        const FeedRecord feed = m_queue.takeFirst();
        QNetworkRequest req{QUrl(feed.url)};
        req.setTransferTimeout(20000);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
        if (!feed.etag.isEmpty()) req.setRawHeader("If-None-Match", feed.etag.toLatin1());
        if (!feed.lastModified.isEmpty()) req.setRawHeader("If-Modified-Since", feed.lastModified.toLatin1());

        ++m_inFlight;
        QNetworkReply* reply = m_nam->get(req);
        connect(reply, &QNetworkReply::finished, this, [this, reply, feed] {
            reply->deleteLater();
            FeedFetchResult r;
            r.feedId = feed.id;
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status == 304) {
                r.notModified = true;
            } else if (reply->error() != QNetworkReply::NoError) {
                r.error = reply->errorString();
            } else {
                r.etag = QString::fromLatin1(reply->rawHeader("ETag"));
                r.lastModified = QString::fromLatin1(reply->rawHeader("Last-Modified"));
                const ParseResult parsed = FeedParser::parse(reply->readAll(), QUrl(feed.url));
                if (parsed.ok) r.feed = parsed.feed;
                else r.error = parsed.error;
            }
            if (!r.error.isEmpty()) qCInfo(rillSync) << "feed" << feed.url << "failed:" << r.error;
            finishOne(std::move(r));
        });
    }
}

void LocalSource::finishOne(FeedFetchResult result) {
    --m_inFlight;
    ++m_done;
    const qint64 feedId = result.feedId;
    m_batch.results.append(std::move(result));
    emit feedFetched(feedId, m_done, m_total);
    if (m_done == m_total) {
        auto cb = std::move(m_callback);
        m_callback = nullptr;
        cb(Result<ItemBatch>::success(std::move(m_batch)));
        return;
    }
    startNext();
}

}
