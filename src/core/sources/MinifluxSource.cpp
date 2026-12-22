#include "MinifluxSource.h"
#include "SubscriptionBatch.h"
#include "Url.h"
#include "store/Store.h"
#include "parse/HtmlText.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QtConcurrentRun>
#include <QTimer>
#include <algorithm>
#include <QDataStream>
#include <QCryptographicHash>

namespace rill {
namespace {
QString remoteId(const QJsonValue& value) {
    const auto id = value.toInteger();
    return id > 0 ? QString::number(id) : QString();
}

bool completeList(const QJsonDocument& document) {
    if (!document.isArray()) return false;
    QSet<QString> ids;
    for (const auto& value : document.array()) {
        const auto row = value.toObject();
        const auto id = remoteId(row.value("id"));
        if (id.isEmpty() || ids.contains(id) || row.value("title").toString().trimmed().isEmpty()) return false;
        ids.insert(id);
    }
    return true;
}
}

MinifluxSource::MinifluxSource(const Store& store, AccountRecord account, std::shared_ptr<Keyring> keys, QObject* parent)
    : Source(parent), m_store(store), m_version(store.dataVersion()), m_account(std::move(account)), m_keys(std::move(keys)) {
    m_client.setRequestGuard([this] { return isCurrent(); });
    connect(&store, &Store::accountsChanged, this, [this] {
        if (!isCurrent()) m_client.cancel();
    });
}

bool MinifluxSource::isCurrent() const {
    // PRAGMA data_version changes only for other connections, even when two
    // refreshes commit during the same clock second. Also check local rotations.
    const auto row = m_store.account(m_account.id);
    return row && row->kind == m_account.kind && row->authToken == m_account.authToken
        && row->endpoint == m_account.endpoint && row->username == m_account.username
        && m_version && m_store.dataVersion() == m_version;
}

void MinifluxSource::connectAccount(Callback<Unit> done) {
    using Response = Result<Unit>;
    if (m_connected) return done(Response::success({}));
    // A native keychain prompt can outlive the account job. Only the first
    // completion may release the queue, and a late key must never be used.
    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [done] {
        done(Response::failure("keyring: Keyring timed out. Unlock it and refresh."));
    });
    connect(&m_store, &Store::accountsChanged, timer, [this, timer, done] {
        if (timer->isActive() && !isCurrent()) {
            timer->stop();
            done(Response::failure("Account changed during keyring lookup."));
        }
    });
    timer->start(m_lookupDeadline);
    QtConcurrent::run([keys = m_keys, slot = MinifluxKeyring::slotFor(m_account)] {
        return keys->read(slot).trimmed();
    }).then(this, [this, done, timer](const QByteArray& key) {
        if (!timer->isActive()) return;
        timer->stop();
        if (key.isEmpty()) return done(Response::failure("keyring: Unlock the keyring or sign in again."));
        m_client.authenticate(m_account.endpoint, key, [this, done](Result<QString> result) {
            if (!result.ok) return done(Response::failure(result.error));
            if (result.value != m_account.username)
                return done(Response::failure("auth: This key belongs to a different Miniflux user."));
            m_connected = true;
            done(Response::success({}));
        });
    });
}

void MinifluxSource::fetchSubscriptions(const QList<FeedRecord>&, Callback<SubscriptionSnapshot> done) {
    connectAccount([this, done](Result<Unit> connected) {
        if (!connected.ok) return done(Result<SubscriptionSnapshot>::failure(connected.error));
        listSubscriptions(done);
    });
}

void MinifluxSource::listSubscriptions(Callback<SubscriptionSnapshot> done) {
    // Miniflux returns whole arrays for these endpoints. Cross-check category
    // counts before considering a missing subscription a deletion.
    using Response = Result<SubscriptionSnapshot>;
    m_client.get("categories", QUrlQuery("counts=true"), [this, done](Result<QJsonDocument> categories) {
        if (!categories.ok) return done(Response::failure(categories.error));
        if (!completeList(categories.value)) return done(Response::failure("Invalid Miniflux categories."));
        m_client.get("feeds", {}, [this, done, categories](Result<QJsonDocument> feeds) {
            if (!feeds.ok) return done(Response::failure(feeds.error));
            if (!completeList(feeds.value)) return done(Response::failure("Invalid Miniflux feeds."));
            SubscriptionSnapshot snap;
            snap.authoritative = true;
            snap.atomicImport = true;
            QHash<QString, qint64> counts;
            for (const auto& value : categories.value.array()) {
                const auto row = value.toObject();
                FolderRecord folder;
                folder.remoteId = remoteId(row.value("id"));
                folder.title = row.value("title").toString();
                const auto count = row.value("feed_count").toInteger(-1);
                if (count < 0) return done(Response::failure("Missing or invalid feed counts. Check Miniflux supports categories?counts=true."));
                counts.insert(folder.remoteId, count);
                snap.folders << folder;
            }
            for (const auto& value : feeds.value.array()) {
                const auto row = value.toObject();
                const auto folder = remoteId(row.value("category").toObject().value("id"));
                FeedRecord feed;
                feed.remoteId = remoteId(row.value("id"));
                feed.url = row.value("feed_url").toString();
                feed.siteUrl = row.value("site_url").toString();
                feed.title = row.value("title").toString();
                if (counts.value(folder) <= 0 || !isWebUrl(QUrl(feed.url)))
                    return done(Response::failure("Invalid Miniflux subscription."));
                --counts[folder];
                m_feeds.insert(feed.remoteId);
                snap.feedFolderRemoteIds.insert(feed.remoteId, folder);
                snap.feeds << feed;
            }
            for (const auto remaining : std::as_const(counts))
                if (remaining != 0) return done(Response::failure("Incomplete Miniflux subscriptions."));
            done(Response::success(std::move(snap)));
        });
    });
}

void MinifluxSource::fetchItems(const QList<FeedRecord>&, const SyncCursor& cursor, Callback<ItemBatch> done) {
    // changed_after is evaluated on the server. Anchor the checkpoint before
    // entry pagination, including when a previously fast clock is corrected.
    m_checkpoint = m_client.serverTime() ? m_client.serverTime() : cursor.startedAt;
    // Title and body edits do not advance Miniflux changed_at. Revisit the
    // initial content window on manual refresh and the first sync each UTC day.
    const bool full = cursor.refreshContent || !cursor.lastSyncAt || cursor.lastSyncAt / 86400 != m_checkpoint / 86400;
    const auto recent = std::max<qint64>(0, m_checkpoint - 30 * 86400);
    m_since = cursor.lastSyncAt > m_checkpoint ? 0 : std::max<qint64>(0, cursor.lastSyncAt - 300);
    if (!cursor.lastSyncAt) m_since = recent;
    else if (full) m_since = std::min(m_since, recent);
    // When subscriptions disappear, cached IDs may belong to a feed about
    // to be deleted. In that case fetch complete items before reconciliation.
    m_idsOnly = !full;
    for (const auto& feed : m_store.feeds(m_account.id))
        if (!m_feeds.contains(feed.remoteId)) m_idsOnly = false;
    startEntries(std::move(done));
}

void MinifluxSource::startEntries(Callback<ItemBatch> done) {
    // An anonymous file bounds memory independently of article body sizes.
    // The last reference closes it on cancellation, rollback or successful replay.
    m_output.close();
    m_file.reset(std::tmpfile(), [](std::FILE* file) { if (file) std::fclose(file); });
    if (!m_file || !m_output.open(m_file.get(), QIODevice::WriteOnly))
        return done(Result<ItemBatch>::failure("Cannot stage Miniflux articles. Check temporary storage."));
    m_state = {};
    m_seen.clear();
    page(Stream::Unread, 0, -1, 0, std::move(done));
}

void MinifluxSource::drift(Callback<ItemBatch> done) {
    if (m_retried)
        return done(Result<ItemBatch>::failure("Miniflux state changed during import. Refresh again."));
    m_retried = true;
    startEntries(std::move(done));
}

void MinifluxSource::page(Stream stream, int offset, int expected, qint64 previousId, Callback<ItemBatch> done, bool single) {
    QUrlQuery query;
    query.addQueryItem("order", "id");
    query.addQueryItem("direction", "asc");
    const bool ids = m_idsOnly && stream != Stream::Recent;
    query.addQueryItem("limit", ids ? QStringLiteral("1000") : QString::number(m_pageSize));
    // Equal totals cannot detect a deletion followed by an insertion. Require
    // the previous page's last ID at the same position before advancing.
    const bool overlap = offset && !single && (ids || m_pageSize > 1);
    query.addQueryItem("offset", QString::number(offset - int(overlap)));
    if (stream == Stream::Unread) query.addQueryItem("status", "unread");
    if (stream == Stream::Starred) query.addQueryItem("starred", "true");
    if (stream == Stream::Recent) query.addQueryItem("changed_after", QString::number(m_since));
    m_client.get(ids ? "entries/ids" : "entries", query,
                 [this, query, ids, stream, offset, expected, previousId, overlap, done](Result<QJsonDocument> response) {
        using Response = Result<ItemBatch>;
        if (!response.ok) {
            if (!ids && m_client.replyTooLarge() && m_pageSize > 1) {
                m_pageSize /= 10;
                return page(stream, offset, expected, previousId, done);
            }
            // Older versions only have the full entries endpoint.
            if (ids && stream == Stream::Unread && !offset
                && (m_client.lastStatus() == 404 || m_client.lastStatus() == 405 || m_client.lastStatus() == 400)) {
                m_idsOnly = false;
                return startEntries(done);
            }
            if (stream == Stream::Recent && m_client.lastStatus() == 400)
                return done(Response::failure("Miniflux rejected the changed_after filter. Check the server version."));
            return done(Response::failure(response.error));
        }
        const auto body = response.value.object();
        const auto total = body.value("total").toInteger(-1);
        const auto entries = body.value(ids ? "entry_ids" : "entries");
        if (total > 1000000)
            return done(Response::failure("Over one million Miniflux entries. Reduce the list on the server and refresh."));
        if (expected >= 0 && total >= 0 && total != expected) return drift(done);
        if (!entries.isArray() || total < 0) return done(Response::failure("Incomplete Miniflux entry list."));
        auto rows = entries.toArray();
        if (overlap) {
            if (rows.isEmpty()) return drift(done);
            const auto boundary = rows.takeAt(0);
            if ((ids ? boundary : boundary.toObject().value("id")).toInteger() != previousId
                || (!ids && !append(boundary.toObject(), stream)))
                return drift(done);
            if (rows.isEmpty()) return page(stream, offset, expected, previousId, done, true);
        }
        const auto next = offset + rows.size();
        if (total < next || (rows.isEmpty() && next < total))
            return done(Response::failure("Incomplete Miniflux entry list."));
        auto last = previousId;
        for (const auto& value : rows) {
            if (ids) {
                const auto id = value.toInteger();
                if (id <= last) return done(Response::failure("Invalid Miniflux state IDs."));
                auto& set = stream == Stream::Unread ? m_state.unreadRemoteIds : m_state.starredRemoteIds;
                set.insert(QString::number(id));
                last = id;
                continue;
            }
            const auto row = value.toObject();
            const auto id = row.value("id").toInteger();
            if (id <= last || !append(row, stream)) {
                if (m_output.error() != QFileDevice::NoError)
                    return done(Response::failure("Cannot stage Miniflux articles. Check temporary storage."));
                if (id > 0 && (id <= last || m_seen.contains(id))) return drift(done);
                return done(Response::failure("Invalid or inconsistent Miniflux entry."));
            }
            last = id;
        }
        auto advance = [this, stream, next, total, last, done, singleRow = rows.size() == 1] {
            if (next < total) return page(stream, next, total, last, done, singleRow);
            if (stream == Stream::Unread) return page(Stream::Starred, 0, -1, 0, done);
            if (stream == Stream::Starred) return page(Stream::Recent, 0, -1, 0, done);
            finishEntries(done);
        };
        if (!offset || overlap) return advance();
        // A server or the response size limit can restrict us to one row.
        // Recheck the boundary separately after fetching its successor.
        auto check = query;
        check.removeAllQueryItems("limit");
        check.removeAllQueryItems("offset");
        check.addQueryItem("limit", "1");
        check.addQueryItem("offset", QString::number(offset - 1));
        m_client.get(ids ? "entries/ids" : "entries", check, [=, this](Result<QJsonDocument> result) {
            if (!result.ok) return done(Response::failure(result.error));
            const auto body = result.value.object();
            const auto rows = body.value(ids ? "entry_ids" : "entries").toArray();
            if (rows.size() != 1 || body.value("total").toInteger(-1) != total) return drift(done);
            const auto first = rows.first();
            if ((ids ? first : first.toObject().value("id")).toInteger() != previousId
                || (!ids && !append(first.toObject(), stream)))
                return drift(done);
            advance();
        });
    });
}

void MinifluxSource::finishEntries(Callback<ItemBatch> done) {
    using Response = Result<ItemBatch>;
    // A state change between streams can make a complete-looking list
    // contradict the other responses. Do not clear flags on that evidence.
    for (auto it = m_seen.cbegin(); it != m_seen.cend(); ++it) {
        const auto id = QString::number(it.key());
        if (it->read == m_state.unreadRemoteIds.contains(id)
            || it->starred != m_state.starredRemoteIds.contains(id)) return drift(done);
    }
    if (m_idsOnly) {
        // An older article can become starred after pruning. Never publish
        // flags for a row that was neither cached nor in the recent window.
        const auto cached = m_store.remoteIdsForAccount(m_account.id);
        auto missing = [&](const QSet<QString>& ids) {
            return std::any_of(ids.begin(), ids.end(), [&](const QString& id) {
                return !cached.contains(id) && !m_seen.contains(id.toLongLong());
            });
        };
        if (missing(m_state.unreadRemoteIds) || missing(m_state.starredRemoteIds)) {
            m_idsOnly = false;
            return startEntries(done);
        }
    }
    if (!m_output.flush()) return done(Response::failure("Cannot stage Miniflux articles. Check temporary storage."));
    m_output.close();
    m_state.available = true;
    ItemBatch batch;
    batch.checkpoint = m_checkpoint;
    batch.replay = [file = m_file, count = m_seen.size()](const ItemBatch::Visitor& visit) {
        QFile input;
        if (std::fseek(file.get(), 0, SEEK_SET) || !input.open(file.get(), QIODevice::ReadOnly)) return false;
        QDataStream in(&input);
        for (qsizetype i = 0; i < count; ++i) {
            ArticleRecord a;
            in >> a.remoteId >> a.feedRemoteId >> a.url >> a.publishedAt >> a.isRead >> a.isStarred
               >> a.title >> a.author >> a.contentHtml;
            if (in.status() != QDataStream::Ok) return false;
            a.guid = a.remoteId;
            a.title = HtmlText::titleText(a.title);
            a.summary = HtmlText::summary(a.contentHtml);
            if (!visit(std::move(a))) return false;
        }
        return true;
    };
    m_seen.clear();
    done(Response::success(std::move(batch)));
}

bool MinifluxSource::append(const QJsonObject& entry, Stream stream) {
    ArticleRecord a;
    a.remoteId = a.guid = remoteId(entry.value("id"));
    a.feedRemoteId = remoteId(entry.value("feed_id"));
    // JSON Feed items can be linkless. Never pass non-web addresses to
    // consumers, and keep treating missing or mistyped fields as corruption.
    if (!entry.value("url").isString()) return false;
    const auto link = entry.value("url").toString();
    if (isWebUrl(QUrl(link))) a.url = link;
    const auto status = entry.value("status").toString();
    if (!m_feeds.contains(a.feedRemoteId) || (status != "read" && status != "unread")
        || !entry.value("starred").isBool()) return false;
    a.isRead = status == "read";
    a.isStarred = entry.value("starred").toBool();
    if (stream == Stream::Unread && a.isRead) return false;
    if (stream == Stream::Starred && !a.isStarred) return false;
    if (stream == Stream::Unread) m_state.unreadRemoteIds.insert(a.remoteId);
    if (stream == Stream::Starred) m_state.starredRemoteIds.insert(a.remoteId);
    const auto published = QDateTime::fromString(entry.value("published_at").toString(), Qt::ISODate);
    if (!published.isValid() || published.timeSpec() == Qt::LocalTime || !entry.value("title").isString()
        || !entry.value("content").isString()) return false;
    a.publishedAt = published.toSecsSinceEpoch();
    const qint64 id = entry.value("id").toInteger();
    const auto digest = QCryptographicHash::hash(link.toUtf8(), QCryptographicHash::Sha256);
    const auto prior = m_seen.constFind(id);
    if (prior != m_seen.cend()) {
        return prior->feed == a.feedRemoteId.toLongLong() && prior->urlHash == digest
            && prior->published == a.publishedAt && prior->read == a.isRead && prior->starred == a.isStarred;
    }
    m_seen.insert(id, {a.feedRemoteId.toLongLong(), a.publishedAt, digest, a.isRead, a.isStarred});
    QDataStream out(&m_output);
    out << a.remoteId << a.feedRemoteId << a.url << a.publishedAt << a.isRead << a.isStarred
        << entry.value("title").toString() << entry.value("author").toString() << entry.value("content").toString();
    return out.status() == QDataStream::Ok;
}

void MinifluxSource::fetchStateIds(Callback<StateSnapshot> done) {
    done(Result<StateSnapshot>::success(std::move(m_state)));
}


void MinifluxSource::pushAction(const PendingAction& action, const std::optional<ArticleRecord>& article, Callback<Unit> done) {
    // Map each intent to the state it asks for, never to a blind toggle.
    const bool read = action.action == "read" || action.action == "unread";
    const bool star = action.action == "star" || action.action == "unstar";
    if (!read && !star) return done(Result<Unit>::failure("Unsupported Miniflux change " + action.action));
    if (!article || article->remoteId.isEmpty()) return done(Result<Unit>::success({}));
    const auto entry = article->remoteId.toLongLong();
    if (entry <= 0) return done(Result<Unit>::failure("Invalid Miniflux entry"));
    connectAccount([this, action, read, entry, done](Result<Unit> connected) {
        if (!connected.ok) return done(connected);
        if (read) setStatus({entry}, action.action, done);
        else setStarred(entry, action.action == "star", done);
    });
}

void MinifluxSource::pushStatus(const QStringList& remoteIds, const QString& status, Callback<Unit> done) {
    QList<qint64> entries;
    for (const auto& id : remoteIds) {
        const auto entry = id.toLongLong();
        if (entry <= 0) return done(Result<Unit>::failure("Invalid Miniflux entry"));
        entries << entry;
    }
    connectAccount([this, entries, status, done](Result<Unit> connected) {
        if (!connected.ok) return done(connected);
        setStatus(entries, status, done);
    });
}

void MinifluxSource::setStatus(const QList<qint64>& entries, const QString& status, Callback<Unit> done) {
    // Setting a status is idempotent, so a retry after a lost reply is harmless.
    QJsonArray ids;
    for (auto entry : entries) ids.append(entry);
    m_client.send("PUT", "entries", QJsonObject{{"entry_ids", ids}, {"status", status}}, [done](Result<QJsonDocument> r) {
        done(r.ok ? Result<Unit>::success({}) : Result<Unit>::failure(r.error));
    });
}

void MinifluxSource::setStarred(qint64 entry, bool starred, Callback<Unit> done) {
    // The bookmark endpoint only toggles. A previous attempt may have been applied
    // even though its reply was lost, so read the current flag before every toggle.
    const auto path = "entries/" + QString::number(entry);
    m_client.get(path, {}, [this, entry, starred, path, done](Result<QJsonDocument> current) {
        if (!current.ok) {
            // Miniflux answers in JSON when the entry is gone, for example after
            // cleanup. Nothing remains to change, and a refresh drops the row.
            if (m_client.lastStatus() == 404 && !m_client.lastErrorMessage().isEmpty())
                return done(Result<Unit>::success({}));
            return done(Result<Unit>::failure(current.error));
        }
        const auto row = current.value.object();
        if (row.value("id").toInteger() != entry || !row.value("starred").isBool())
            return done(Result<Unit>::failure("bad response: Invalid Miniflux entry."));
        if (row.value("starred").toBool() == starred) return done(Result<Unit>::success({}));
        m_client.send("PUT", path + "/bookmark", {}, [done](Result<QJsonDocument> r) {
            done(r.ok ? Result<Unit>::success({}) : Result<Unit>::failure(r.error));
        });
    });
}


struct MinifluxSource::Edit {
    explicit Edit(SubscriptionChange request) : change(std::move(request)) {}
    SubscriptionChange change;
    QSet<QString> required;   // feeds that must still be listed after the write
    QString category;         // where the feed goes
    QString created;          // feed ID returned by a subscription
    bool posted = false;      // this attempt sent the subscription
    bool titled = false;      // a subscription's chosen title has been sent
    bool retitled = false;    // and sent once more after its request was lost
    bool refused = false;     // the last write was definitely refused
    QString reason;           // the server's explanation of that refusal
};

namespace {
bool validId(const QString& id) {
    const auto value = id.toLongLong();
    return value > 0 && QString::number(value) == id;
}
const FolderRecord* categoryNamed(const SubscriptionSnapshot& snapshot, const QString& title, const QString& except = {}) {
    // Miniflux compares category names without regard to case.
    for (const auto& folder : snapshot.folders)
        if (folder.remoteId != except && folder.title.compare(title, Qt::CaseInsensitive) == 0) return &folder;
    return nullptr;
}
const FeedRecord* listedFeed(const SubscriptionSnapshot& snapshot, const QString& remoteId) {
    for (const auto& feed : snapshot.feeds)
        if (feed.remoteId == remoteId) return &feed;
    return nullptr;
}
const FolderRecord* listedCategory(const SubscriptionSnapshot& snapshot, const QString& remoteId) {
    for (const auto& folder : snapshot.folders)
        if (folder.remoteId == remoteId) return &folder;
    return nullptr;
}
}

void MinifluxSource::applySubscriptionChange(const SubscriptionChange& request, Callback<Unit> done) {
    using Kind = SubscriptionChange::Kind;
    using Response = Result<Unit>;
    m_confirmedSubscriptions.reset();
    auto edit = std::make_shared<Edit>(request);
    auto& change = edit->change;
    change.title = change.title.trimmed();
    change.category = change.category.trimmed();
    if (change.kind == Kind::Subscribe) change.url = subscriptionUrl(change.url).toString(QUrl::FullyEncoded);
    const bool folderChange = change.kind == Kind::RenameFolder || change.kind == Kind::RemoveFolder;
    const bool feedChange = change.kind != Kind::Subscribe && !folderChange;
    // Only this account's rows, bound to the remote IDs chosen when the edit was queued.
    const auto feed = change.feedId ? m_store.feed(change.feedId) : std::nullopt;
    const auto folder = change.folderId ? m_store.folder(change.folderId) : std::nullopt;
    if (!capabilities().subscriptionChanges.contains(change.kind)
        || (feedChange && (!feed || feed->accountId != m_account.id || feed->remoteId != change.feedRemoteId
                           || !validId(change.feedRemoteId)))
        || ((folderChange || change.folderId) && (!folder || folder->accountId != m_account.id
                                                  || folder->remoteId != change.folderRemoteId
                                                  || !validId(change.folderRemoteId)))
        || (change.kind == Kind::Subscribe && change.url.isEmpty())
        || ((change.kind == Kind::RenameFeed || change.kind == Kind::RenameFolder) && change.title.isEmpty()))
        return done(Response::failure("Invalid Miniflux subscription change"));
    if (change.kind == Kind::MoveFeed && change.folderRemoteId.isEmpty() && change.category.isEmpty())
        return done(Response::failure("Miniflux keeps every feed in a category. Enter a category name."));
    if (change.batch && change.batch->lists(change)) return done(Response::success({}));
    connectAccount([this, edit, done](Result<Unit> connected) {
        if (!connected.ok) return done(connected);
        if (const auto& batch = edit->change.batch) {
            QSet<QString> stored;
            for (const auto& feed : m_store.feeds(m_account.id))
                if (!feed.remoteId.isEmpty()) stored.insert(feed.remoteId);
            if (batch->covers(stored)) {
                const auto before = *batch->listing();
                return planChange(edit, before, done);
            }
        }
        // A previous attempt may have committed even if its reply never arrived.
        listForEdit(edit, [this, edit, done](Result<SubscriptionSnapshot> before) {
            if (!before.ok) return done(Response::failure(before.error));
            planChange(edit, before.value, done);
        });
    });
}

void MinifluxSource::listForEdit(const std::shared_ptr<Edit>& edit, Callback<SubscriptionSnapshot> done) {
    const auto batch = edit->change.batch;
    if (batch) batch->dropListing();
    listSubscriptions([batch, done](Result<SubscriptionSnapshot> listed) {
        if (batch && listed.ok) batch->setListing(listed.value);
        done(std::move(listed));
    });
}

void MinifluxSource::planChange(const std::shared_ptr<Edit>& edit, const SubscriptionSnapshot& before, Callback<Unit> done) {
    using Kind = SubscriptionChange::Kind;
    using Response = Result<Unit>;
    const auto& change = edit->change;
    QSet<QString> listed;
    for (const auto& feed : before.feeds) listed.insert(feed.remoteId);
    for (const auto& feed : m_store.feeds(m_account.id))
        if (!feed.remoteId.isEmpty() && !listed.contains(feed.remoteId)
            && (change.kind != Kind::Unsubscribe || feed.remoteId != change.feedRemoteId))
            return done(Response::failure("Miniflux subscriptions changed. Refresh before editing."));
    edit->required = listed;
    if (change.kind == Kind::Unsubscribe) edit->required.remove(change.feedRemoteId);

    const auto* feed = listedFeed(before, change.feedRemoteId);
    const auto* category = listedCategory(before, change.folderRemoteId);
    const auto name = category ? category->title : QString();
    switch (change.kind) {
    case Kind::Subscribe: {
        if (change.batch && change.batch->lists(change)) return done(Response::success({}));
        const auto url = subscriptionUrl(change.url);
        for (const auto& listed : before.feeds) {
            const auto existing = subscriptionUrl(listed.url);
            if (existing == url || (!change.resolvedUrlHash.isEmpty() && subscriptionHash(existing) == change.resolvedUrlHash))
                return confirmChange(edit, before, {}, done);
        }
        if (!change.folderRemoteId.isEmpty() && !category) return done(Response::failure("Category no longer available"));
        // A category named instead of chosen, as an OPML import's, is matched by name or created first.
        const auto* destination = category ? category : change.category.isEmpty() ? nullptr : categoryNamed(before, change.category);
        if (!destination && !change.category.isEmpty())
            return createCategory(edit, [this, edit, done](const SubscriptionSnapshot& after) { planChange(edit, after, done); }, done);
        QJsonObject body{{"feed_url", change.url}};
        if (destination) {
            edit->category = destination->remoteId;
            body.insert("category_id", destination->remoteId.toLongLong());
        }
        edit->posted = true;
        return writeChange(edit, "POST", "feeds", body, done);
    }
    case Kind::RenameFeed:
        if (!feed) return done(Response::failure("Subscription no longer available"));
        if (feed->title == change.title) return confirmChange(edit, before, {}, done);
        return writeChange(edit, "PUT", "feeds/" + change.feedRemoteId, {{"title", change.title}}, done);
    case Kind::MoveFeed:
        if (!feed) return done(Response::failure("Subscription no longer available"));
        return moveFeed(edit, before, done);
    case Kind::Unsubscribe:
        if (!feed) {
            // Never delete a local feed based on a single unexpected omission.
            return listSubscriptions([this, edit, done](Result<SubscriptionSnapshot> after) {
                if (!after.ok) return done(Response::failure(after.error));
                confirmChange(edit, after.value, {}, done);
            });
        }
        return writeChange(edit, "DELETE", "feeds/" + change.feedRemoteId, {}, done);
    case Kind::RenameFolder:
        if (!category) return done(Response::failure("Category no longer available"));
        if (category->title == change.title) return confirmChange(edit, before, {}, done);
        if (const auto* taken = categoryNamed(before, change.title, change.folderRemoteId))
            return done(Response::failure(QStringLiteral("Miniflux already has a category named “%1”.").arg(taken->title)));
        return writeChange(edit, "PUT", "categories/" + change.folderRemoteId, {{"title", change.title}}, done);
    case Kind::RemoveFolder: {
        if (!category) return confirmChange(edit, before, {}, done);
        // Miniflux deletes a category's feeds and all their entries, starred ones included.
        // Refuse unless the server lists the category as empty. A feed another client moves
        // in after this listing is still deleted: no supported version can delete a category
        // only while it is empty, and the Google Reader API's disable-tag, which moves feeds
        // out first, loses such a feed too (RILL-65).
        int feeds = 0;
        for (auto it = before.feedFolderRemoteIds.cbegin(); it != before.feedFolderRemoteIds.cend(); ++it)
            feeds += it.value() == change.folderRemoteId;
        if (feeds)
            return done(Response::failure(QStringLiteral("Miniflux would delete %1 with “%2”. Move or unsubscribe %3 first.")
                                              .arg(feeds == 1 ? QStringLiteral("its feed") : QStringLiteral("its %1 feeds").arg(feeds),
                                                   name, feeds == 1 ? QStringLiteral("it") : QStringLiteral("them"))));
        if (before.folders.size() <= 1)
            return done(Response::failure("Miniflux needs at least one category. Create another before removing this one."));
        return writeChange(edit, "DELETE", "categories/" + change.folderRemoteId, {}, done);
    }
    case Kind::CreateFolder:
        break;
    }
    done(Response::failure("Invalid Miniflux subscription change"));
}

void MinifluxSource::moveFeed(const std::shared_ptr<Edit>& edit, const SubscriptionSnapshot& before, Callback<Unit> done) {
    using Response = Result<Unit>;
    const auto& change = edit->change;
    const auto* destination = change.folderRemoteId.isEmpty() ? categoryNamed(before, change.category)
                                                              : listedCategory(before, change.folderRemoteId);
    if (!destination && !change.folderRemoteId.isEmpty()) return done(Response::failure("Category no longer available"));
    if (!destination)
        return createCategory(edit, [this, edit, done](const SubscriptionSnapshot& after) { moveFeed(edit, after, done); }, done);
    edit->category = destination->remoteId;
    const auto* feed = listedFeed(before, change.feedRemoteId);
    if (!feed) return done(Response::failure("Subscription no longer available"));
    const bool titleMatches = change.title.isEmpty() || feed->title == change.title;
    if (titleMatches && before.feedFolderRemoteIds.value(feed->remoteId) == edit->category)
        return confirmChange(edit, before, {}, done);
    QJsonObject body{{"category_id", edit->category.toLongLong()}};
    if (!change.title.isEmpty()) body.insert("title", change.title);
    writeChange(edit, "PUT", "feeds/" + change.feedRemoteId, body, done);
}

void MinifluxSource::createCategory(const std::shared_ptr<Edit>& edit, std::function<void(const SubscriptionSnapshot&)> next,
                                    Callback<Unit> done) {
    using Response = Result<Unit>;
    // A lost reply may follow a created category. Look it up by name before using it.
    if (edit->change.cancelled && edit->change.cancelled()) return done(Response::failure("Subscription change cancelled"));
    m_client.send("POST", "categories", {{"title", edit->change.category}}, [this, edit, next, done](Result<QJsonDocument> created) {
        if (!created.ok && created.error.startsWith("auth:")) return done(Response::failure(created.error));
        const auto batch = edit->change.batch;
        const auto row = created.value.object();
        if (const auto id = remoteId(row.value("id")); batch && batch->listing() && !id.isEmpty()
                && row.value("title").toString().compare(edit->change.category, Qt::CaseInsensitive) == 0) {
            batch->addCategory(id, row.value("title").toString());
            const auto after = *batch->listing();
            return next(after);
        }
        // Another client may have made the category that Miniflux refuses to make twice.
        const bool ours = created.ok || m_client.lastStatus() < 400 || m_client.lastStatus() >= 500;
        listForEdit(edit, [edit, next, done, created, batch, ours](Result<SubscriptionSnapshot> after) {
            if (!after.ok) return done(Response::failure(created.ok ? after.error : created.error));
            const auto* category = categoryNamed(after.value, edit->change.category);
            if (!category)
                return done(Response::failure(created.ok ? QStringLiteral("Miniflux did not confirm the new category. Refresh and retry.")
                                                         : created.error));
            if (batch && ours) batch->addCategory(category->remoteId, category->title);
            next(after.value);
        });
    });
}

void MinifluxSource::writeChange(const std::shared_ptr<Edit>& edit, const QByteArray& verb, const QString& path,
                                 const QJsonObject& body, Callback<Unit> done) {
    using Response = Result<Unit>;
    if (edit->change.cancelled && edit->change.cancelled()) return done(Response::failure("Subscription change cancelled"));
    m_client.send(verb, path, body, [this, edit, done](Result<QJsonDocument> result) {
        if (!result.ok && result.error.startsWith("auth:")) return done(Response::failure(result.error));
        // A definite refusal created nothing, including a proxy's 403 that is reported as a
        // network problem. Only an answered or lost write may own the feed listed next.
        const int status = m_client.lastStatus();
        edit->refused = !result.ok && status >= 400 && status < 500 && status != 408 && status != 429;
        edit->reason = edit->refused ? m_client.lastErrorMessage() : QString();
        if (edit->refused && !edit->titled) edit->posted = false;
        if (const auto id = remoteId(result.value.object().value("feed_id")); result.ok && !id.isEmpty()) edit->created = id;
        if (const auto& change = edit->change; change.batch && !edit->titled) {
            if (result.ok && !edit->created.isEmpty()) {
                change.batch->add(change, edit->created, edit->category);
                if (change.title.isEmpty() || (change.cancelled && change.cancelled())) return done(Response::success({}));
                edit->titled = true;
                return writeChange(edit, "PUT", "feeds/" + edit->created, {{"title", change.title}}, done);
            }
            // Miniflux explains with a 500 that it cannot fetch the feed, or that it has the feed under its
            // redirect target. The run's last listing tells whether the feed is there after all.
            if (status == 500 && !m_client.lastErrorMessage().isEmpty()) return done(Response::failure(result.error));
            if (edit->refused) {
                // The listing may be out of date: another client may have added the feed or deleted the category.
                change.batch->dropListing();
                return done(Response::failure(result.error));
            }
            change.batch->lost(change);
        } else if (change.batch && result.ok && result.value.object().value("title").toString() == change.title) {
            return done(Response::success({}));
        }
        // A lost or garbled reply may follow an applied write, and Miniflux may already
        // hold the requested state. Let a fresh listing decide.
        listForEdit(edit, [this, edit, done, error = result.ok ? QString() : result.error](Result<SubscriptionSnapshot> after) {
            if (!after.ok) return done(Response::failure(error.isEmpty() ? after.error : error));
            confirmChange(edit, after.value, error, done);
        });
    });
}

void MinifluxSource::confirmChange(const std::shared_ptr<Edit>& edit, const SubscriptionSnapshot& snapshot,
                                   const QString& writeError, Callback<Unit> done) {
    using Kind = SubscriptionChange::Kind;
    const auto& change = edit->change;
    auto missing = edit->required;
    for (const auto& feed : snapshot.feeds) missing.remove(feed.remoteId);
    const auto* feed = listedFeed(snapshot, change.feedRemoteId);
    const auto* category = listedCategory(snapshot, change.folderRemoteId);
    bool matched = false;
    const FeedRecord* subscribed = nullptr;
    switch (change.kind) {
    case Kind::Subscribe: {
        const auto url = subscriptionUrl(change.url);
        for (const auto& listed : snapshot.feeds) {
            const auto existing = subscriptionUrl(listed.url);
            if (listed.remoteId == edit->created || existing == url
                || (!change.resolvedUrlHash.isEmpty() && subscriptionHash(existing) == change.resolvedUrlHash))
                subscribed = &listed;
        }
        matched = subscribed;
        if (change.batch && subscribed && edit->posted)
            change.batch->add(change, subscribed->remoteId, snapshot.feedFolderRemoteIds.value(subscribed->remoteId));
        break;
    }
    case Kind::RenameFeed: matched = feed && feed->title == change.title; break;
    case Kind::MoveFeed:
        matched = feed && snapshot.feedFolderRemoteIds.value(feed->remoteId) == edit->category
            && (change.title.isEmpty() || feed->title == change.title);
        break;
    case Kind::Unsubscribe: matched = !feed; break;
    case Kind::RenameFolder: matched = category && category->title == change.title; break;
    case Kind::RemoveFolder: matched = !category; break;
    case Kind::CreateFolder: break;
    }
    if (matched && change.kind == Kind::RemoveFolder && !missing.isEmpty()) {
        // Feeds listed before the delete are gone. Another client may have moved them into the
        // category, so Miniflux deleted them with it, or removed them itself. Either way the
        // category is gone and a retry cannot help. The copies Rill stored are the last ones
        // until the next refresh reconciles them away, so say what was lost. A feed added on
        // the server since the last refresh has no local title or copies yet.
        QString title;
        qsizetype held = 0;
        for (const auto& local : m_store.feeds(m_account.id))
            if (missing.contains(local.remoteId)) title = local.title, ++held;
        const bool one = missing.size() == 1;
        const auto lost = !one ? QStringLiteral("%1 feeds").arg(missing.size())
                        : title.isEmpty() ? QStringLiteral("a feed")
                                          : QStringLiteral("“%1”").arg(title);
        const auto copies = held == 0 ? QString()
            : held == missing.size() ? QStringLiteral(" Rill keeps %1 local copies until the next refresh.")
                                           .arg(one ? QStringLiteral("its") : QStringLiteral("their"))
                                     : QStringLiteral(" Rill keeps local copies of %1 of them until the next refresh.").arg(held);
        return done(Result<Unit>::failure(
            QStringLiteral("Miniflux removed the category, but %1 %2 also gone from the server, with %3 articles, "
                           "starred ones included. Another client may have moved %4 into the category or removed %4.%5")
                .arg(lost, one ? QStringLiteral("is") : QStringLiteral("are"), one ? QStringLiteral("its") : QStringLiteral("their"),
                     one ? QStringLiteral("it") : QStringLiteral("them"), copies)));
    }
    if (!matched || !missing.isEmpty()) {
        const bool definite = !writeError.isEmpty() && !writeError.startsWith("network:") && !writeError.startsWith("bad response:");
        return done(Result<Unit>::failure(definite || (!writeError.isEmpty() && missing.isEmpty()) ? writeError
                                          : QStringLiteral("Miniflux did not confirm the change. Refresh and retry.")));
    }
    // Miniflux takes no title when subscribing. Send the chosen one once the feed this
    // attempt subscribed is listed, never to a feed that was already there, and once
    // more if that request was lost. The subscription stands either way, so say what
    // the server kept instead.
    QString notice;
    const bool retitle = subscribed && !change.title.isEmpty() && subscribed->title != change.title;
    if (subscribed && !edit->posted) {
        // Possibly from an earlier attempt whose reply was lost: never rename what may be another client's feed.
        notice = QStringLiteral("This feed is already on Miniflux as “%1”.").arg(subscribed->title);
        if (retitle) notice += QStringLiteral(" Rename it to “%1” in Edit subscription.").arg(change.title);
    } else if (retitle && change.cancelled && change.cancelled()) {
        notice = QStringLiteral("Subscribed. Miniflux kept the name “%1”.").arg(subscribed->title);
    } else if (retitle) {
        if (!edit->titled || (!edit->refused && !edit->retitled)) {
            edit->retitled = edit->titled;
            edit->titled = true;
            edit->created = subscribed->remoteId;
            return writeChange(edit, "PUT", "feeds/" + subscribed->remoteId, {{"title", change.title}}, done);
        }
        notice = QStringLiteral("Subscribed. Miniflux kept the name “%1”%2.")
                     .arg(subscribed->title, edit->reason.isEmpty() ? QString() : ": " + edit->reason.chopped(edit->reason.endsWith('.')));
    }
    // A batch stores its last listing instead.
    if (!change.batch) m_confirmedSubscriptions = snapshot;
    done(Result<Unit>::success({}, notice));
}


void MinifluxSource::fetchFullText(const ArticleRecord& article, Callback<QString> done) {
    using Response = Result<QString>;
    const auto entry = article.remoteId.toLongLong();
    if (entry <= 0) return done(Response::failure("Invalid Miniflux entry"));
    const auto path = "entries/" + QString::number(entry);
    connectAccount([this, path, feedText = HtmlText::toPlainText(article.contentHtml), done](Result<Unit> connected) {
        if (!connected.ok) return done(Response::failure(connected.error));
        // Without update_content the server only reads the page; the stored entry stays as it is.
        // An error status, such as the 500 Miniflux sends when its scraper fails, concerns this
        // article alone. Only a missing or stalled response says the server is unreachable.
        const auto failed = [this](const QString& error) {
            return error.startsWith("network:") && m_client.lastStatus() >= 400
                ? QStringLiteral("Miniflux could not extract this article") : error;
        };
        m_client.get(path + "/fetch-content", {}, [this, path, feedText, failed, done](Result<QJsonDocument> result) {
            if (!result.ok) return done(Response::failure(failed(result.error)));
            const auto content = result.value.object().value("content");
            const auto text = content.isString() ? HtmlText::toPlainText(content.toString()) : QString();
            if (text.isEmpty()) return done(Response::failure("Miniflux found no full text"));
            // When its scraper finds nothing, Miniflux returns the stored entry instead. Refreshes
            // skip content edits, so compare with the server's copy, not only with Rill's.
            m_client.get(path, {}, [text, feedText, failed, html = content.toString(), done](Result<QJsonDocument> stored) {
                // A copy Rill cannot check stays a fallback behind its own extractor.
                const auto fallback = [&](const QString& error, bool keep) {
                    auto r = Response::failure(error);
                    if (keep && text != feedText) r.value = html;
                    return r;
                };
                if (!stored.ok) return done(fallback(failed(stored.error), true));
                const auto row = stored.value.object();
                const auto current = row.value("content");
                if (!current.isString()) return done(fallback(QStringLiteral("Invalid Miniflux entry."), true));
                if (HtmlText::toPlainText(current.toString()) != text && text != feedText) return done(Response::success(html));
                // A crawler feed's stored copy is either the crawled article or, after a failed
                // crawl, the summary. Nothing tells them apart, so offer it only as a fallback.
                auto r = Response::failure(QStringLiteral("Miniflux found no full text"));
                if (row.value("feed").toObject().value("crawler").toBool()) r.value = current.toString();
                done(r);
            });
        });
    });
}
}
