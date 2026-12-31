#include "AppController.h"
#include "Url.h"
#include "YouTube.h"
#include <QDateTime>
#include <QPointer>
#include <QTimer>

// The window's services for command-line requests. They report to their caller only: the window
// updates through the store's change signals, and nothing raises it, toasts or answers a dialog.

using namespace rill;

Result<Unit> AppController::openArticle(qint64 id, qint64 accountId) {
    const auto article = m_store.article(id);
    const auto feed = article ? m_store.feed(article->feedId) : std::nullopt;
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    if (!account || (accountId && account->id != accountId))
        return Result<Unit>::failure("No article with that ID in the selected accounts.");
    if (m_accountFilter && m_accountFilter != account->id) setAccountFilter(0);
    // A mode that would not list the article gives way in this window, as the account filter does: Starred for
    // an unstarred article, Unread for a read one. The mode Rill opens in stays the user's.
    const bool read = m_articles.displayedRead(*article), starred = m_articles.displayedStar(*article);
    const auto mode = ViewFilter(viewMode());
    if ((mode == ViewFilter::Starred && !starred) || (mode == ViewFilter::Unread && read))
        applyViewMode(int(read ? ViewFilter::All : ViewFilter::Unread), false);
    // Another connection can add the feed without notifying this sidebar.
    if (account->kind != "readlater" && !m_sidebar.contains(ViewKind::Feed, feed->id)) m_sidebar.rebuild();
    if (account->kind == "readlater") {
        openView(int(ViewKind::ReadLater), 0);
    } else if (m_sidebar.contains(ViewKind::Feed, feed->id)) {
        openFeedView(feed->id);
    } else {
        openView(int(ViewKind::All), 0);
    }
    // As choosing it in the list does. An account that cannot change read state keeps it unread.
    (void)setArticleFlags({id}, true, true);
    emit articleOpenRequested(itemKey(id));
    emit raiseRequested();
    return Result<Unit>::success({});
}

Result<int> AppController::setArticleFlags(const QList<qint64>& ids, bool readFlag, bool value, qint64 accountId) {
    using R = Result<int>;
    const QString verb = readFlag ? (value ? "marked read" : "marked unread") : (value ? "starred" : "unstarred");
    struct Change { qint64 article = 0, account = 0; bool remote = false; };
    // Check every article under the writer lock first, so a sync cannot change them between check and write.
    if (!m_store.beginBulk(/*reserveWriter=*/true)) return R::failure("Could not save article changes.");
    QList<Change> changes;
    QSet<qint64> seen;
    for (const auto id : ids) {
        if (seen.contains(id)) continue;
        seen.insert(id);
        const auto article = m_store.article(id);
        const auto feed = article ? m_store.feed(article->feedId) : std::nullopt;
        const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
        if (!account || (accountId && account->id != accountId)) {
            m_store.endBulk(false);
            return R::failure(QStringLiteral("No article %1 in the selected accounts.").arg(id));
        }
        const auto actions = articleActions(*account);
        if (!(readFlag ? actions.read : actions.star)) {
            m_store.endBulk(false);
            return R::failure(QStringLiteral("Article %1 cannot be %2 in its account.").arg(id).arg(verb));
        }
        if ((readFlag ? article->isRead : article->isStarred) != value) changes.append({id, account->id, actions.remote});
    }
    const auto now = QDateTime::currentSecsSinceEpoch();
    for (const auto& change : changes) {
        if (readFlag) m_store.setRead(change.article, value);
        else m_store.setStarred(change.article, value);
        // The queue keeps one intent per article and axis: a repeat adds nothing, an unsent opposite cancels it.
        if (change.remote)
            m_engine.queue().record(change.account, change.article, readFlag ? (value ? "read" : "unread")
                                                                             : (value ? "star" : "unstar"), now);
    }
    if (!m_store.endBulk()) return R::failure("Could not save article changes.");
    return R::success(int(changes.size()));
}

void AppController::extractArticle(qint64 id, Callback<Unit> done) {
    using R = Result<Unit>;
    const auto article = m_store.article(id);
    const auto feed = article ? m_store.feed(article->feedId) : std::nullopt;
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    if (!account) return done(R::failure("No article with that ID."));
    const bool stale = account->kind != "readlater" && youtubeVideo(QUrl(article->url)) && !isVideoText(article->readerHtml);
    if (!article->readerHtml.isEmpty() && !stale) return done(R::success({}));
    if (!m_extractor || !isWebUrl(QUrl(article->url)))   // feed-supplied: never fetch file: or other schemes
        return done(R::failure("Reader View is unavailable for this article."));
    const bool readLater = account->kind == "readlater";
    m_extractor->extract(QUrl(article->url), [this, id, url = article->url, readLater, done](ExtractResult r) {
        auto save = [this, id, url, readLater, done, r = std::move(r)] {
            if (!r.ok) return done(R::failure(r.error));
            // A saved link takes the page's title and text, as when it was first saved.
            if (readLater) {
                const auto before = savedPageImages(id);
                m_store.setReadLaterContent(id, r.title, r.byline, r.contentHtml);
                savedPageChanged(id, before);
            }
            else if (!m_store.setReaderHtml(id, url, r.contentHtml))
                return done(R::failure("Could not save Reader View for this article."));
            done(R::success({}));
        };
        if (m_store.publishingImport()) m_importEdits.append(std::move(save));
        else save();
    });
}

void AppController::fetchArrivedPage(const Store::ArrivedPage& page, bool opened, std::function<void(const ArrivedPages::Outcome&)> done) {
    if (!m_extractor || !isWebUrl(QUrl(page.url))) return done({false, QStringLiteral("reader unavailable")});
    auto extracted = [self = QPointer(this), page, opened, done = std::move(done)](ExtractResult r) {
        if (!self) return;
        // The other request for this page, by itself or by a person, may have stored the text meanwhile.
        const bool named = page.byRule && !r.title.isEmpty();       // a video without a description has a title
        if (!r.ok && !named && !self->hasReaderHtml(page.id)) return done({false, r.error, r.answered});
        auto save = [self, page, opened, done, r = std::move(r)] {
            if (!self) return;
            const auto article = self->m_store.article(page.id);
            if (!article || !article->readerHtml.isEmpty()) {       // deleted, or it has its text by now
                if (article && opened) self->cacheSavedPage(page.id);
                return done({true, {}, r.answered});
            }
            const auto images = opened ? self->savedPageImages(page.id) : QSet<QString>();
            // A link of another device keeps its title, whatever the website calls the page.
            self->m_store.setReadLaterContent(page.id, page.byRule ? r.title : QString(), r.byline, r.contentHtml);
            // The addresses of its images are the website's choice, so they wait until the page is opened.
            if (opened) self->savedPageChanged(page.id, images);
            done({self->hasReaderHtml(page.id), r.ok ? QStringLiteral("could not write the library") : r.error, r.ok || r.answered});
        };
        if (self->m_store.publishingImport()) self->m_importEdits.append(std::move(save));
        else save();
    };
    if (opened) m_extractor->extract(QUrl(page.url), std::move(extracted));
    else m_extractor->extractPublic(QUrl(page.url), std::move(extracted));
}

void AppController::subscribeFeed(const QString& input, qint64 accountId, const QString& title, FeedDiscovery& discovery,
                                  std::function<bool()> cancelled, Callback<qint64> done) {
    using R = Result<qint64>;
    const auto account = accountId ? m_store.account(accountId) : m_store.accountByKind("local");
    if (!account) return done(R::failure("No account with that ID."));
    const bool remote = account->kind != "local";
    if (account->kind == "readlater"
        || (remote && !m_engine.capabilities(*account).subscriptionChanges.contains(SubscriptionChange::Kind::Subscribe)))
        return done(R::failure("This account cannot subscribe to feeds."));
    const auto url = subscriptionUrl(input);
    if (url.isEmpty()) return done(R::failure("Not a feed URL."));
    if (remote && !url.userInfo().isEmpty())
        return done(R::failure("Use a feed address without embedded credentials for remote subscriptions."));
    if (m_store.subscribed(account->id, url)) return done(R::failure("Already subscribed."));
    discovery.discover(url, [this, id = account->id, title, cancelled, done](Result<QList<FeedCandidate>> result) {
        if (!result.ok) return done(R::failure(result.error));
        if (!result.value.first().validated) return done(R::failure("That link is a website, not a feed."));
        commitSubscription(id, result.value.first(), title, {}, cancelled, done);
    });
}

void AppController::unsubscribeFeed(qint64 feedId, std::function<bool()> cancelled, Callback<Store::FeedCounts> done) {
    using R = Result<Store::FeedCounts>;
    const auto feed = m_store.feed(feedId);
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    if (!account) return done(R::failure("No feed with that ID."));
    if (account->kind == "readlater") return done(R::failure("Read Later is not a subscription."));
    const auto counts = m_store.feedCounts(feedId);
    if (!counts) return done(R::failure("Cannot read the library."));
    if (isEditable(*feed)) {
        if (!m_store.removeFeed(feedId)) return done(R::failure("Could not remove the subscription."));
        return done(R::success(*counts));
    }
    if (!m_engine.capabilities(*account).subscriptionChanges.contains(SubscriptionChange::Kind::Unsubscribe)
        || feed->remoteId.isEmpty())
        return done(R::failure("This account cannot unsubscribe from feeds."));
    SubscriptionChange change{SubscriptionChange::Kind::Unsubscribe};
    change.accountId = feed->accountId;
    change.feedId = feedId;
    change.feedRemoteId = feed->remoteId;
    change.cancelled = std::move(cancelled);
    m_engine.applySubscriptionChange(change, [counts = *counts, done](Result<Unit> result) {
        done(result.ok ? R::success(counts) : R::failure(result.error));
    });
}
