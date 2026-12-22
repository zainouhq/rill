#include "FreshRssSource.h"
#include "SubscriptionBatch.h"
#include "Log.h"
#include "Url.h"
#include "parse/HtmlText.h"
#include <QDateTime>
#include <QSet>

namespace rill {

namespace {
const QString kReadingList = QStringLiteral("user/-/state/com.google/reading-list");
const QString kRead = QStringLiteral("user/-/state/com.google/read");
const QString kStarred = QStringLiteral("user/-/state/com.google/starred");
constexpr int kPageSize = 500;
constexpr int kMaxPages = 10;
constexpr int kInitialIds = 10000;
constexpr int kMaxIdPages = 20;
}

FreshRssSource::FreshRssSource(QNetworkAccessManager* nam, const AccountRecord& account,
                               const QList<FeedRecord>& feeds, const QList<FolderRecord>& folders, QObject* parent)
    : Source(parent), m_client(nam, this) {
    m_client.setEndpoint(account.endpoint);
    m_client.setAuthToken(account.authToken);
    for (const auto& f : feeds) {
        m_feedStreams[f.id] = f.remoteId;
        if (f.folderId && !f.remoteId.isEmpty()) m_folderFeeds[*f.folderId] << f.remoteId;
    }
    for (const auto& f : folders) m_folderStreams[f.id] = f.remoteId;
    m_now = [] { return QDateTime::currentSecsSinceEpoch(); };
}

void FreshRssSource::fetchSubscriptions(const QList<FeedRecord>&, Callback<SubscriptionSnapshot> done) {
    m_client.subscriptionList([done](Result<QList<GReaderSubscription>> r) {
        if (!r.ok) { done(Result<SubscriptionSnapshot>::failure(r.error)); return; }
        SubscriptionSnapshot snap;
        snap.authoritative = true;
        QSet<QString> seenFolders;
        for (const auto& s : r.value) {
            FeedRecord f;
            f.remoteId = s.id; f.url = s.url; f.siteUrl = s.htmlUrl; f.title = s.title;
            snap.feeds << f;
            if (!s.categories.isEmpty()) {
                const auto& cat = s.categories.first();
                snap.feedFolderRemoteIds[s.id] = cat.first;
                if (!seenFolders.contains(cat.first)) { seenFolders.insert(cat.first); FolderRecord fr; fr.remoteId = cat.first; fr.title = cat.second; snap.folders << fr; }
            }
        }
        done(Result<SubscriptionSnapshot>::success(snap));
    });
}

// subscription/list passes titles through FreshRSS's escapeToUnicodeAlternative($title, true).
static QString listedTitle(QString title) {
    static const QList<std::pair<QChar, QChar>> kReplacements{
        {u'&', u'\uFF06'}, {u'<', u'\uFF1C'}, {u'>', u'\uFF1E'}, {u'\'', u'\u2019'}, {u'"', u'\uFF02'},
        {u'^', u'\uFF3E'}, {u'?', u'\uFF1F'}, {u'\\', u'\uFF3C'}, {u'/', u'\uFF0F'}, {u',', u'\uFF0C'}, {u';', u'\uFF1B'}};
    for (const auto& [from, to] : kReplacements) title.replace(from, to);
    return title.trimmed();
}

void FreshRssSource::applySubscriptionChange(const SubscriptionChange& request, Callback<Unit> done) {
    using Kind = SubscriptionChange::Kind;
    m_confirmedSubscriptions.reset();
    auto change = request;
    change.title = change.title.trimmed();
    if (change.kind == Kind::Subscribe) change.url = subscriptionUrl(change.url).toString(QUrl::FullyEncoded);
    // A category named instead of chosen, as for an OPML import, is the label of that name.
    if ((change.kind == Kind::MoveFeed || change.kind == Kind::Subscribe) && !change.folderId && !change.category.trimmed().isEmpty())
        change.folderRemoteId = "user/-/label/" + change.category.trimmed();
    const bool folderChange = change.kind == Kind::RenameFolder || change.kind == Kind::RemoveFolder;
    const bool feedChange = change.kind != Kind::Subscribe && !folderChange;
    // A move without a destination leaves the current category for FreshRSS's default one.
    const bool unfile = change.kind == Kind::MoveFeed && change.folderRemoteId.isEmpty();
    if (!capabilities().subscriptionChanges.contains(change.kind)
        || (feedChange && (change.feedRemoteId.isEmpty() || m_feedStreams.value(change.feedId) != change.feedRemoteId))
        || (folderChange && (change.folderRemoteId.isEmpty() || m_folderStreams.value(change.folderId) != change.folderRemoteId))
        || (change.kind == Kind::Subscribe && change.url.isEmpty())
        || ((change.kind == Kind::RenameFeed || change.kind == Kind::RenameFolder) && change.title.isEmpty())
        || (!change.folderRemoteId.isEmpty() && !change.folderRemoteId.startsWith("user/-/label/"))) {
        done(Result<Unit>::failure("Invalid FreshRSS subscription change"));
        return;
    }

    if (change.batch && change.kind == Kind::Subscribe) return subscribeInBatch(change, std::move(done));

    // FreshRSS may store the permanent redirect target instead of the requested address.
    const auto sameFeed = [change](const FeedRecord& feed) {
        if (change.kind != Kind::Subscribe) return feed.remoteId == change.feedRemoteId;
        const auto url = subscriptionUrl(feed.url);
        return url == subscriptionUrl(change.url)
            || (!change.resolvedUrlHash.isEmpty() && subscriptionHash(url) == change.resolvedUrlHash);
    };
    // FreshRSS finds categories by name, without regard to case on MySQL.
    const auto sameLabel = [](const QString& a, const QString& b) { return a.compare(b, Qt::CaseInsensitive) == 0; };
    // A previous attempt may have committed even if the response never arrived.
    fetchSubscriptions({}, [this, change, unfile, sameFeed, sameLabel, done](Result<SubscriptionSnapshot> before) {
        if (!before.ok) { done(Result<Unit>::failure(before.error)); return; }
        QSet<QString> required(m_feedStreams.cbegin(), m_feedStreams.cend());
        required.remove(QString());
        auto absent = required;
        for (const auto& feed : before.value.feeds) absent.remove(feed.remoteId);
        if (change.kind == Kind::Unsubscribe) absent.remove(change.feedRemoteId);
        if (!absent.isEmpty()) {
            done(Result<Unit>::failure("FreshRSS subscriptions changed. Refresh before editing."));
            return;
        }
        for (const auto& feed : before.value.feeds) required.insert(feed.remoteId);
        if (change.kind == Kind::Unsubscribe) required.remove(change.feedRemoteId);

        const auto& categories = before.value.feedFolderRemoteIds;
        // Category changes cover the feeds in the category; leaving one starts from the current category.
        QSet<QString> members;
        for (auto it = categories.cbegin(); it != categories.cend(); ++it)
            if (!change.folderRemoteId.isEmpty() && it.value() == change.folderRemoteId) members.insert(it.key());
        const QString from = unfile ? categories.value(change.feedRemoteId) : change.folderRemoteId;
        const QString dest = change.kind == Kind::RenameFolder ? "user/-/label/" + change.title : QString();
        const auto name = [](const QString& label) { return label.mid(QStringLiteral("user/-/label/").size()); };

        const auto confirm = [this, change, unfile, sameFeed, sameLabel, required, members, from, dest, name, done](SubscriptionSnapshot snapshot, bool acknowledged = false) {
            auto missing = required;
            const auto& listed = snapshot.feedFolderRemoteIds;
            bool matched = change.kind == Kind::Unsubscribe || change.kind == Kind::RenameFolder || change.kind == Kind::RemoveFolder;
            bool kept = false;   // the category FreshRSS should have left still holds the feed
            QString filed;       // a subscription's category, when it is not the one asked for
            for (const auto& feed : snapshot.feeds) {
                missing.remove(feed.remoteId);
                const auto category = listed.value(feed.remoteId);
                if (change.kind == Kind::RenameFolder) {
                    if (category == from || (members.contains(feed.remoteId) && !sameLabel(category, dest))) matched = false;
                    if (members.contains(feed.remoteId) && category == from) kept = true;
                    continue;
                }
                if (change.kind == Kind::RemoveFolder) {
                    // Another category may differ only in case where FreshRSS stores names case-sensitively.
                    if (category == from || (members.contains(feed.remoteId) && sameLabel(category, from))) matched = false, kept = true;
                    continue;
                }
                if (!sameFeed(feed)) continue;
                if (unfile && sameLabel(category, from)) kept = true;
                if (change.kind == Kind::Subscribe && !change.folderRemoteId.isEmpty() && !sameLabel(category, change.folderRemoteId))
                    filed = category.isEmpty() ? QStringLiteral("its default category") : "“" + name(category) + "”";
                matched = change.kind == Kind::Subscribe
                    || (change.kind != Kind::Unsubscribe
                        && (change.title.isEmpty() || feed.title == change.title || feed.title == listedTitle(change.title))
                        && (unfile ? !sameLabel(category, from)
                                   : change.folderRemoteId.isEmpty() || sameLabel(category, change.folderRemoteId)));
            }
            // FreshRSS may keep a redirect target Rill never saw, or stop at a different hop of a
            // redirect chain. Then the one feed this write added is the subscription, but only
            // when FreshRSS said it subscribed: after a lost reply, the one new feed could be
            // another client's.
            if (change.kind == Kind::Subscribe && !matched && acknowledged) {
                const FeedRecord* added = nullptr;
                int count = 0;
                for (const auto& feed : snapshot.feeds)
                    if (!required.contains(feed.remoteId)) added = &feed, ++count;
                if (count == 1) {
                    matched = true;
                    if (!change.folderRemoteId.isEmpty() && !sameLabel(listed.value(added->remoteId), change.folderRemoteId)) {
                        const auto category = listed.value(added->remoteId);
                        filed = category.isEmpty() ? QStringLiteral("its default category") : "“" + name(category) + "”";
                    }
                }
            }
            if (!matched || !missing.isEmpty()) {
                // FreshRSS answers OK even when it keeps its default category or refuses a name.
                QString error = QStringLiteral("FreshRSS did not confirm the change. Refresh and retry.");
                if (kept && missing.isEmpty() && change.kind == Kind::RenameFolder)
                    error = QStringLiteral("FreshRSS kept the name “%1”. Another category or label may already be named “%2”.")
                                .arg(name(from), change.title);
                else if (kept && missing.isEmpty())
                    error = (unfile ? QStringLiteral("FreshRSS kept the feed in “%1”, probably its default category.")
                                    : QStringLiteral("FreshRSS kept “%1”, probably because it is the default category."))
                                .arg(name(from));
                done(Result<Unit>::failure(error));
                return;
            }
            m_confirmedSubscriptions = std::move(snapshot);
            done(Result<Unit>::success({}, filed.isEmpty() ? QString() : QStringLiteral("FreshRSS keeps this feed in %1.").arg(filed)));
        };

        bool exists = false;
        if (change.kind == Kind::RenameFolder || change.kind == Kind::RemoveFolder) exists = !members.isEmpty();
        else for (const auto& feed : before.value.feeds) exists = exists || sameFeed(feed);
        // A retry after a lost reply finds the change already made: the category is gone,
        // or the feeds Rill has in it are all under the new name.
        const auto local = m_folderFeeds.value(change.folderId);
        bool renamed = change.kind == Kind::RenameFolder && !local.isEmpty();
        for (const auto& stream : local) renamed = renamed && sameLabel(categories.value(stream), dest);
        if ((change.kind == Kind::Subscribe && exists) || (change.kind == Kind::RemoveFolder && !exists)
            || (change.kind == Kind::RenameFolder && !exists && renamed)) {
            confirm(before.value);
            return;
        }
        // Never delete a local feed based on a single unexpected omission.
        if (change.kind == Kind::Unsubscribe && !exists) {
            fetchSubscriptions({}, [confirm, done](Result<SubscriptionSnapshot> after) {
                if (!after.ok) { done(Result<Unit>::failure(after.error)); return; }
                confirm(std::move(after.value));
            });
            return;
        }
        if (change.kind != Kind::Subscribe && (!exists || (unfile && from.isEmpty()))) {
            done(Result<Unit>::failure(change.kind == Kind::RenameFolder || change.kind == Kind::RemoveFolder
                                           ? "Category no longer available" : "Subscription no longer available"));
            return;
        }
        if (change.kind == Kind::RenameFolder) {
            for (const auto& category : categories)
                if (category != from && sameLabel(category, dest)) {
                    done(Result<Unit>::failure(QStringLiteral("FreshRSS already has a category named “%1”.").arg(name(category))));
                    return;
                }
        }
        if (change.cancelled && change.cancelled()) {
            done(Result<Unit>::failure("Subscription change cancelled"));
            return;
        }
        m_client.editSubscription(change, unfile ? from : QString(), [this, confirm, done](Result<Unit> result) {
            // A lost or garbled reply may follow an applied write. Let the listing decide.
            if (!result.ok && !result.error.startsWith("network:") && !result.error.startsWith("bad response:")) {
                done(result);
                return;
            }
            fetchSubscriptions({}, [confirm, done, acknowledged = result.ok](Result<SubscriptionSnapshot> after) {
                if (!after.ok) { done(Result<Unit>::failure(after.error)); return; }
                confirm(std::move(after.value), acknowledged);
            });
        });
    });
}

void FreshRssSource::subscribeInBatch(const SubscriptionChange& change, Callback<Unit> done) {
    using Response = Result<Unit>;
    const auto batch = change.batch;
    QSet<QString> stored(m_feedStreams.cbegin(), m_feedStreams.cend());
    stored.remove(QString());
    const auto send = [this, change, batch, done] {
        if (batch->lists(change)) return done(Response::success({}));
        if (change.cancelled && change.cancelled()) return done(Response::failure("Subscription change cancelled"));
        m_client.editSubscription(change, {}, [this, change, batch, done](Result<Unit> result) {
            if (result.ok) {
                batch->add(change, {}, {});
                return done(Response::success({}));
            }
            // FreshRSS refuses a feed it cannot fetch and one it already has alike. The run's last listing tells.
            if (!result.error.startsWith("network:") && !result.error.startsWith("bad response:")) return done(result);
            // A lost or garbled reply may follow an applied write.
            batch->lost(change);
            batch->dropListing();
            fetchSubscriptions({}, [change, batch, done](Result<SubscriptionSnapshot> after) {
                if (!after.ok) return done(Response::failure(after.error));
                batch->setListing(std::move(after.value));
                if (!batch->lists(change)) return done(Response::failure("FreshRSS did not confirm the change. Refresh and retry."));
                batch->add(change, {}, {});
                done(Response::success({}));
            });
        });
    };
    if (batch->covers(stored)) return send();
    fetchSubscriptions({}, [stored, batch, send, done](Result<SubscriptionSnapshot> before) {
        if (!before.ok) return done(Response::failure(before.error));
        batch->setListing(std::move(before.value));
        if (!batch->covers(stored)) return done(Response::failure("FreshRSS subscriptions changed. Refresh before editing."));
        send();
    });
}

ArticleRecord FreshRssSource::toArticle(const GReaderItem& item, qint64 now) {
    ArticleRecord a;
    a.remoteId = item.id; a.guid = item.id; a.url = item.url; a.author = item.author;
    a.title = item.title.isEmpty() ? QStringLiteral("(untitled)") : HtmlText::titleText(item.title);
    a.contentHtml = item.contentHtml;
    a.summary = HtmlText::summary(item.contentHtml);
    a.publishedAt = item.published > 0 ? item.published : now;
    a.fetchedAt = now;
    a.isRead = item.categories.contains(kRead);
    a.isStarred = item.categories.contains(kStarred);
    a.feedRemoteId = item.feedStreamId;
    return a;
}

ItemBatch FreshRssSource::batchFrom(const QList<GReaderItem>& items, qint64 now) {
    ItemBatch batch;
    QSet<QString> seen;
    for (const auto& it : items) { if (seen.contains(it.id)) continue; seen.insert(it.id); batch.remoteArticles << toArticle(it, now); }
    return batch;
}

void FreshRssSource::fetchItems(const QList<FeedRecord>& /*feeds*/, const SyncCursor& cursor, Callback<ItemBatch> done) {
    // `feeds` is intentionally unused: FreshRSS is authoritative for the subscription list, so this
    // source pulls items by stream (reading-list) rather than per local feed.
    if (cursor.lastSyncAt == 0) fetchInitial(std::move(done));
    else fetchIncremental(cursor.lastSyncAt - 300, std::move(done));
}

void FreshRssSource::fetchInitial(Callback<ItemBatch> done) {
    const qint64 now = m_now();
    // One page each: these ids only pick which contents to pull (the newest unread and starred), so a cut-off
    // here is harmless. The authoritative state comes from fetchStateIds, which pages through everything.
    m_client.streamItemIds(kReadingList, kRead, kInitialIds, QString(), [this, now, done](Result<GReaderIds> unread) {
        if (!unread.ok) { done(Result<ItemBatch>::failure(unread.error)); return; }
        m_client.streamItemIds(kStarred, QString(), kInitialIds, QString(), [this, now, done, unreadIds = unread.value.ids](Result<GReaderIds> starred) {
            if (!starred.ok) { done(Result<ItemBatch>::failure(starred.error)); return; }
            QSet<QString> seen(unreadIds.begin(), unreadIds.end());
            QStringList ids = unreadIds;
            for (const auto& id : starred.value.ids) if (!seen.contains(id)) { seen.insert(id); ids << id; }
            m_client.itemContents(ids, [this, now, done](Result<QList<GReaderItem>> contents) {
                if (!contents.ok) { done(Result<ItemBatch>::failure(contents.error)); return; }
                auto acc = std::make_shared<QList<GReaderItem>>(contents.value);
                fetchPages(now - 30 * 86400, QString(), 0, acc, std::move(done));
            });
        });
    });
}

void FreshRssSource::fetchIncremental(qint64 since, Callback<ItemBatch> done) {
    fetchPages(since, QString(), 0, std::make_shared<QList<GReaderItem>>(), std::move(done));
}

void FreshRssSource::fetchPages(qint64 since, const QString& continuation, int page, std::shared_ptr<QList<GReaderItem>> acc, Callback<ItemBatch> done) {
    m_client.streamContents(kReadingList, since, kPageSize, continuation, [this, since, page, acc, done](Result<GReaderContents> r) {
        if (!r.ok) { done(Result<ItemBatch>::failure(r.error)); return; }
        acc->append(r.value.items);
        if (!r.value.continuation.isEmpty() && page + 1 < kMaxPages) { fetchPages(since, r.value.continuation, page + 1, acc, std::move(done)); return; }
        if (!r.value.continuation.isEmpty()) qCWarning(rillFreshRss) << "stopped after" << kMaxPages << "pages of items; older ones in the window are skipped";
        const ItemBatch batch = batchFrom(*acc, m_now());
        qCInfo(rillFreshRss) << "fetched" << batch.remoteArticles.size() << "item(s) in" << page + 1 << "page(s)";
        done(Result<ItemBatch>::success(batch));
    });
}

// The result is applied as the full remote state, where a missing id reads as "read" or "unstarred": so either
// every page arrives, or this fails (on any page, or past kMaxIdPages) and nothing is applied.
void FreshRssSource::fetchAllIds(const QString& stream, const QString& excludeTag, const QString& continuation, int page,
                                 std::shared_ptr<QStringList> acc, Callback<QStringList> done) {
    m_client.streamItemIds(stream, excludeTag, m_idPageSize, continuation, [this, stream, excludeTag, page, acc, done](Result<GReaderIds> r) {
        if (!r.ok) { done(Result<QStringList>::failure(r.error)); return; }
        acc->append(r.value.ids);
        if (r.value.continuation.isEmpty()) { done(Result<QStringList>::success(*acc)); return; }
        if (page + 1 >= kMaxIdPages) {
            const QString problem = QStringLiteral("bad response: more than %1 ids in %2").arg(acc->size()).arg(stream);
            qCWarning(rillFreshRss).noquote() << problem << "- remote state not applied";
            done(Result<QStringList>::failure(problem));
            return;
        }
        fetchAllIds(stream, excludeTag, r.value.continuation, page + 1, acc, done);
    });
}

void FreshRssSource::fetchStateIds(Callback<StateSnapshot> done) {
    fetchAllIds(kReadingList, kRead, QString(), 0, std::make_shared<QStringList>(), [this, done](Result<QStringList> unread) {
        if (!unread.ok) { done(Result<StateSnapshot>::failure(unread.error)); return; }
        fetchAllIds(kStarred, QString(), QString(), 0, std::make_shared<QStringList>(), [done, unreadIds = unread.value](Result<QStringList> starred) {
            if (!starred.ok) { done(Result<StateSnapshot>::failure(starred.error)); return; }
            StateSnapshot s;
            s.available = true;
            for (const auto& id : unreadIds) s.unreadRemoteIds.insert(id);
            for (const auto& id : starred.value) s.starredRemoteIds.insert(id);
            qCInfo(rillFreshRss) << "remote state:" << s.unreadRemoteIds.size() << "unread," << s.starredRemoteIds.size() << "starred";
            done(Result<StateSnapshot>::success(s));
        });
    });
}

void FreshRssSource::pushReadBatch(const QStringList& remoteIds, Callback<Unit> done) {
    m_client.editTag(remoteIds, kRead, {}, std::move(done));
}

void FreshRssSource::pushUnreadBatch(const QStringList& remoteIds, Callback<Unit> done) {
    m_client.editTag(remoteIds, {}, kRead, std::move(done));
}

void FreshRssSource::pushAction(const PendingAction& action, const std::optional<ArticleRecord>& article, Callback<Unit> done) {
    if (action.action == "mark_all_read") {
        const QStringList parts = action.scope.split('|');
        const QString scope = parts.value(0);
        const qint64 cutoff = parts.value(1).toLongLong();
        QString stream;
        if (scope == "all") stream = kReadingList;
        else if (scope.startsWith("feed:")) stream = m_feedStreams.value(scope.mid(5).toLongLong());
        else if (scope.startsWith("folder:")) stream = m_folderStreams.value(scope.mid(7).toLongLong());
        if (stream.isEmpty()) { done(Result<Unit>::failure("unknown mark-all-read scope " + scope)); return; }
        m_client.markAllAsRead(stream, cutoff > 0 ? cutoff : m_now(), std::move(done));
        return;
    }
    if (!article || article->remoteId.isEmpty()) { done(Result<Unit>::success(Unit{})); return; }   // nothing to push for local-only rows
    QString add, remove;
    if (action.action == "read") add = kRead;
    else if (action.action == "unread") remove = kRead;
    else if (action.action == "star") add = kStarred;
    else if (action.action == "unstar") remove = kStarred;
    else { done(Result<Unit>::failure("unknown action " + action.action)); return; }
    m_client.editTag({article->remoteId}, add, remove, std::move(done));
}

}
