// Read Later sync's journal and apply, inside Store (RILL-57). The merge itself is
// sync/ReadLaterMerge; this file keeps it and the Read Later tables in step:
// - a local change marks its link dirty (schema triggers, any connection), and the journal turns
//   the difference between the tables and the merged library into ops, in the same transaction;
// - applying another device's ops or snapshot merges them, then writes the merged result to the
//   tables, also in one transaction.
// The two directions agree by construction: after either one, the tables show exactly the merged
// view, so the journal finds no difference to send back.
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QSqlError>
#include <QSqlQuery>
#include "Log.h"
#include "Schema.h"
#include "Store.h"

namespace rill {

using namespace readlater;

namespace {

QJsonObject objectOf(const QString& text) { return QJsonDocument::fromJson(text.toUtf8()).object(); }
QString textOf(const QJsonValue& v) { return QString::fromUtf8(canonical(v)); }
QString notNull(const QString& text) { return text.isNull() ? QStringLiteral("") : text; }

// A link-only page, as saveReadLater() stores one before extraction.
QString placeholder(const QString& url) { return QStringLiteral("<p><a href=\"%1\">%1</a></p>").arg(url.toHtmlEscaped()); }

}

qint64 Store::readLaterNow() const {
    return m_readLaterClock ? m_readLaterClock() : QDateTime::currentMSecsSinceEpoch();
}

std::function<qint64()> Store::setReadLaterClock(std::function<qint64()> clock) {
    return std::exchange(m_readLaterClock, std::move(clock));
}

// ---- state ----------------------------------------------------------------------------------------

bool Store::loadReadLaterDevice(std::optional<ReadLaterSyncState>& out) const {
    out.reset();
    QSqlQuery q(m_db);
    q.prepare("SELECT device, seq, published, hlc_ms, hlc_counter, installation, snapshot, pending_snapshot, head_dirty, "
              "head_written, head_etag, snapshot_due FROM readlater_sync_device WHERE id = 1");
    if (!exec(q, "readLaterDevice")) return false;
    if (!q.next()) return !q.lastError().isValid();
    ReadLaterSyncState s;
    s.device = q.value(0).toString();
    s.seq = q.value(1).toLongLong();
    s.published = q.value(2).toLongLong();
    s.clock.ms = q.value(3).toLongLong();
    s.clock.counter = q.value(4).toLongLong();
    s.installation = q.value(5).toString();
    s.snapshot = q.value(6).toString();
    s.pendingSnapshot = q.value(7).toString();
    s.headDirty = q.value(8).toBool();
    s.headWritten = q.value(9).toBool();
    s.headEtag = q.value(10).toString();
    s.snapshotDue = q.value(11).toBool();
    out = std::move(s);
    return true;
}

bool Store::saveReadLaterDevice(const ReadLaterSyncState& d) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE readlater_sync_device SET device = ?, seq = ?, published = ?, hlc_ms = ?, hlc_counter = ?, "
              "installation = ?, snapshot = ?, pending_snapshot = ?, head_dirty = ?, head_written = ?, head_etag = ?, "
              "snapshot_due = ? WHERE id = 1");
    q.addBindValue(d.device); q.addBindValue(d.seq); q.addBindValue(d.published);
    q.addBindValue(d.clock.ms); q.addBindValue(d.clock.counter);
    q.addBindValue(notNull(d.installation)); q.addBindValue(notNull(d.snapshot)); q.addBindValue(notNull(d.pendingSnapshot));
    q.addBindValue(d.headDirty ? 1 : 0); q.addBindValue(d.headWritten ? 1 : 0); q.addBindValue(notNull(d.headEtag));
    q.addBindValue(d.snapshotDue ? 1 : 0);
    return exec(q, "saveReadLaterDevice") && q.numRowsAffected() == 1;
}

bool Store::loadReadLaterLibrary(Library& library, const QSet<QString>* urls, bool* unreadable, QSet<QString>* skipped) const {
    library = {};
    if (unreadable) *unreadable = false;
    QSqlQuery ctx(m_db);
    ctx.prepare("SELECT device, seq FROM readlater_sync_context");
    if (!exec(ctx, "readLaterContext")) return false;
    while (ctx.next()) library.ctx[ctx.value(0).toString()] = ctx.value(1).toLongLong();
    if (ctx.lastError().isValid()) return false;
    QSqlQuery labels(m_db);
    labels.prepare("SELECT key, label FROM readlater_sync_labels");
    if (!exec(labels, "readLaterLabels")) return false;
    while (labels.next()) {
        auto label = labelFromJson(QJsonDocument::fromJson(labels.value(1).toString().toUtf8()).array());
        if (!label) {
            qCWarning(rillStore) << "Read Later sync: an unreadable tag label";
            if (skipped && !unreadable) continue;       // read only: its links show the tag's key instead
            if (unreadable) *unreadable = true;
            return false;
        }
        library.labels[labels.value(0).toString()] = std::move(*label);
    }
    if (labels.lastError().isValid()) return false;
    const auto take = [&](const QString& url, const QString& text) {
        QString error;
        auto record = recordFromJson(url, objectOf(text), &error);
        if (!record) {
            qCWarning(rillStore) << "Read Later sync: an unreadable record:" << error;
            if (skipped && urls) {          // only this link waits
                skipped->insert(url);
                return true;
            }
            if (unreadable) *unreadable = true;
            return false;
        }
        library.items[url] = std::move(*record);
        return true;
    };
    QSqlQuery q(m_db);
    if (!urls) {
        q.prepare("SELECT url, record FROM readlater_sync_records");
        if (!exec(q, "readLaterRecords")) return false;
        while (q.next())
            if (!take(q.value(0).toString(), q.value(1).toString())) return false;
        return !q.lastError().isValid();
    }
    q.prepare("SELECT record FROM readlater_sync_records WHERE url = ?");
    for (const QString& url : *urls) {
        q.addBindValue(url);
        if (!exec(q, "readLaterRecord")) return false;
        if (q.next() && !take(url, q.value(0).toString())) return false;
        if (q.lastError().isValid()) return false;
        q.finish();
    }
    return true;
}

bool Store::writeReadLaterRecords(const Library& library, const QSet<QString>& urls) {
    QSqlQuery put(m_db), drop(m_db);
    put.prepare("INSERT OR REPLACE INTO readlater_sync_records(url, record) VALUES (?, ?)");
    drop.prepare("DELETE FROM readlater_sync_records WHERE url = ?");
    for (const QString& url : urls) {
        const auto it = library.items.find(url);
        if (it == library.items.end()) {
            drop.addBindValue(url);
            if (!exec(drop, "readLaterRecords/drop")) return false;
        } else {
            put.addBindValue(url);
            put.addBindValue(textOf(recordToJson(it->second)));
            if (!exec(put, "readLaterRecords/put")) return false;
        }
    }
    return true;
}

bool Store::writeReadLaterLabelsAndContext(const Library& library, const Library& before) {
    QSqlQuery label(m_db), relabel(m_db), ctx(m_db);
    label.prepare("INSERT OR REPLACE INTO readlater_sync_labels(key, label) VALUES (?, ?)");
    relabel.prepare("UPDATE tags SET label = ? WHERE key = ? AND label IS NOT ?");
    ctx.prepare("INSERT OR REPLACE INTO readlater_sync_context(device, seq) VALUES (?, ?)");
    for (const auto& [key, l] : library.labels) {
        const auto old = before.labels.find(key);
        if (old != before.labels.end() && old->second.label == l.label && old->second.hlc == l.hlc && old->second.dot == l.dot)
            continue;
        label.addBindValue(key);
        label.addBindValue(textOf(labelToJson(l)));
        if (!exec(label, "readLaterLabels/put")) return false;
        // A label is the same everywhere it is used: the latest one names the local tag too.
        const QString text = localTagLabel(l.label, key);
        relabel.addBindValue(text); relabel.addBindValue(key); relabel.addBindValue(text);
        if (!exec(relabel, "readLaterLabels/relabel")) return false;
        if (relabel.numRowsAffected() > 0) { signalTagsChanged(); signalArticlesChanged(); }
    }
    for (const auto& [device, seq] : library.ctx) {
        const auto old = before.ctx.find(device);
        if (old != before.ctx.end() && old->second == seq) continue;
        ctx.addBindValue(device); ctx.addBindValue(seq);
        if (!exec(ctx, "readLaterContext/put")) return false;
    }
    return true;
}

bool Store::loadReadLaterLocal(const QString& url, std::optional<ReadLaterLocal>& out) const {
    out.reset();
    QSqlQuery q(m_db);
    q.prepare("SELECT a.id, s.uid, s.saved_at, a.published_at, a.title, a.is_read, a.is_starred FROM articles a "
              "JOIN saved_items s ON s.article_id = a.id JOIN feeds f ON f.id = a.feed_id "
              "JOIN accounts ac ON ac.id = f.account_id WHERE ac.kind = 'readlater' AND a.guid = ? ORDER BY a.id LIMIT 1");
    q.addBindValue(url);
    if (!exec(q, "readLaterLocal")) return false;
    if (!q.next()) return !q.lastError().isValid();
    ReadLaterLocal local;
    local.id = q.value(0).toLongLong();
    local.uid = q.value(1).toString();
    local.savedAt = q.value(2).toLongLong();
    local.published = q.value(3).toLongLong();
    local.title = q.value(4).toString();
    local.read = q.value(5).toBool();
    local.starred = q.value(6).toBool();
    q.finish();
    QSqlQuery tags(m_db);
    tags.prepare("SELECT t.key, t.label FROM saved_item_tags l JOIN tags t ON t.id = l.tag_id WHERE l.article_id = ?");
    tags.addBindValue(local.id);
    if (!exec(tags, "readLaterLocal/tags")) return false;
    while (tags.next()) local.tags[tags.value(0).toString()] = tags.value(1).toString();
    if (tags.lastError().isValid()) return false;
    auto highlights = this->highlights(local.id);
    if (!highlights) return false;
    local.highlights = std::move(*highlights);
    out = std::move(local);
    return true;
}

std::optional<qint64> Store::readLaterFeed() {
    QSqlQuery q(m_db);
    q.prepare("SELECT f.id FROM feeds f JOIN accounts a ON a.id = f.account_id WHERE a.kind = 'readlater' ORDER BY f.id LIMIT 1");
    if (!exec(q, "readLaterFeed")) return std::nullopt;
    if (q.next()) return q.value(0).toLongLong();
    q.finish();
    // A library that never opened Read Later in the app: create it as AppController does.
    QSqlQuery account(m_db);
    account.prepare("SELECT id FROM accounts WHERE kind = 'readlater' ORDER BY id LIMIT 1");
    if (!exec(account, "readLaterFeed/account")) return std::nullopt;
    qint64 accountId = 0;
    if (account.next()) accountId = account.value(0).toLongLong();
    account.finish();
    if (!accountId) {
        AccountRecord a; a.kind = "readlater"; a.name = "Read Later";
        accountId = addAccount(a);
        if (!accountId) return std::nullopt;
    }
    QSqlQuery feed(m_db);
    feed.prepare("INSERT INTO feeds(account_id, url, title) VALUES (?, 'rill:readlater', 'Read Later')");
    feed.addBindValue(accountId);
    if (!exec(feed, "readLaterFeed/addFeed")) return std::nullopt;
    signalFeedsChanged();
    return feed.lastInsertId().toLongLong();
}

// ---- journal --------------------------------------------------------------------------------------

bool Store::emitReadLaterOp(ReadLaterSyncState& device, Library& library, const QJsonObject& op, qint64 now, bool& refused) {
    const qint64 seq = device.seq + 1;
    Clock clock = device.clock;
    const QJsonObject stamped = stamp(op, device.device, seq, clock.tick(now, device.device));
    // A local op every other device accepts, or none: one they refuse would stop this journal.
    if (const QString error = checkOp(stamped, device.device, seq); !error.isEmpty()) {
        // No link in the log: a saved link can carry a token.
        qCWarning(rillStore) << "Read Later sync: a change is not journaled:" << error.left(200);
        refused = true;
        return true;
    }
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO readlater_sync_outbox(seq, op) VALUES (?, ?)");
    q.addBindValue(seq);
    q.addBindValue(textOf(stamped));
    if (!exec(q, "readLaterOutbox/put")) return false;
    device.seq = seq;
    device.clock = clock;
    applyOp(library, stamped);
    return true;
}

// The ops that make the merged library show what the tables show for this link. `journaled` is
// false when the link stays as the tables have it, local-only, and must not be written over with the
// merged view: a link sync cannot carry, or a save no op could carry. Any other op that cannot be
// carried is left out on its own: a highlight stays local (the write-back keeps highlights the merge
// has never known), and the rest of the link syncs. Nothing is kept waiting, so a link never sends
// back stale values over what other devices changed meanwhile.
bool Store::journalReadLaterLink(ReadLaterSyncState& device, Library& library, const QString& url, qint64 now,
                                 bool& journaled) {
    journaled = syncableLink(url);
    if (!journaled) {
        // Logged when the link changes, not at every commit: it keeps no mark.
        qCInfo(rillStore) << "Read Later sync: a saved link stays local, it is not http or https or is too long";
        return true;
    }
    std::optional<ReadLaterLocal> local;
    if (!loadReadLaterLocal(url, local)) return false;
    const auto alive = [&] { return linkView(library, url).item; };
    bool refused = false;
    const auto send = [&](const QJsonObject& op) {
        refused = false;
        return emitReadLaterOp(device, library, op, now, refused);
    };
    auto item = alive();
    if (!local) return !item || send(deleteOp(library, url));
    // A page never extracted here is titled by its link: that is no title.
    const QString title = clipText(local->title, kMaxTitleLength);
    const bool titled = !local->title.isEmpty() && local->title != url;
    // A save is never dated past this device's clock (a row saved while the clock ran ahead); the
    // write-back then dates the row as the merge does.
    const qint64 last = std::min(local->published * 1000, now), first = std::min(local->savedAt * 1000, last);
    // A row saved anew (first enrolled, or saved again after a delete) only adds what it holds: it
    // has not removed the tags, star or highlights the item had, which come back with it.
    const bool fresh = !item;
    if (!item) {
        // A new save, or one revived after a delete: a re-save keeps the record's original uid.
        if (!send(saveOp(library, url, local->uid, titled ? std::optional<QString>(title) : std::nullopt, first))) return false;
        if (refused) { journaled = false; return true; }
        item = alive();
    }
    // Saved again since: the list order follows the last save, and a save marks it unread. The row shows
    // the last save's time, so any other time is a new save, also one by a clock that runs behind: a
    // delete elsewhere that never saw it must not take the link.
    if (item && local->published != item->lastSavedAt / 1000) {
        if (!send(saveOp(library, url, local->uid, std::nullopt, last))) return false;
        if (refused) { journaled = false; return true; }
        item = alive();
    }
    if (!item) {
        journaled = false;
        return true;
    }
    const auto differs = [&](bool here, bool shown) { return here != shown && (!fresh || here); };
    if (differs(local->read, item->read) && !send(setOp(library, url, QStringLiteral("read"), local->read))) return false;
    if (differs(local->starred, item->starred) && !send(setOp(library, url, QStringLiteral("starred"), local->starred)))
        return false;
    if (titled && title != item->title && !send(setOp(library, url, QStringLiteral("title"), title))) return false;
    std::map<QString, QString> shownTags;
    for (const auto& [key, label] : item->tagKeys) shownTags[key] = localTagLabel(label, key);
    for (const auto& [key, label] : local->tags) {
        const auto it = shownTags.find(key);
        // Added here, or relabelled: a rename travels as the tag with its new label.
        if ((it == shownTags.end() || it->second != label) && !send(tagOp(library, url, label, key, true))) return false;
    }
    for (const auto& [key, label] : shownTags)
        if (!fresh && !local->tags.count(key) && !send(tagOp(library, url, label, key, false))) return false;
    std::map<QString, HighlightView> shown;
    for (const auto& h : item->highlights) shown.emplace(h.id, h);
    QSet<QString> localIds;
    for (const auto& h : local->highlights) {
        localIds.insert(h.uid);
        const auto& record = library.items.at(url);
        const auto known = record.highlights.find(h.uid);
        if (known == record.highlights.end() || !known->second.made) {
            QString prefix = h.prefix.right(kMaxContextLength);
            if (!prefix.isEmpty() && prefix.front().isLowSurrogate()) prefix.remove(0, 1);
            const Anchor anchor{{}, h.quote, prefix, clipText(h.suffix, kMaxContextLength), h.start, h.end, h.textHash};
            if (!send(highlightOp(library, url, h.uid, anchor))) return false;
            if (refused) continue;            // stays local, with its note
            if (!h.note.isEmpty() && !send(noteOp(library, url, h.uid, h.note))) return false;
            continue;
        }
        const auto it = shown.find(h.uid);
        if (it == shown.end()) continue;          // removed elsewhere: the tables follow below
        const auto note = shownNote(it->second);
        if (h.note != note.text && !send(noteOp(library, url, h.uid, h.note, note.dots))) return false;
    }
    for (const auto& [id, h] : shown)
        if (!fresh && !localIds.contains(id) && !send(unhighlightOp(library, url, id))) return false;
    return true;
}

// Writes the merged view of one link to the Read Later tables.
bool Store::materializeReadLater(const Library& library, const QString& url, const Library* before) {
    const auto link = linkView(library, url);
    std::optional<ReadLaterLocal> local;
    if (!loadReadLaterLocal(url, local)) return false;
    if (!link.item) {
        if (!local) return true;
        const auto record = library.items.find(url);
        if (std::any_of(local->highlights.begin(), local->highlights.end(), [&](const HighlightRecord& h) {
                return record == library.items.end() || !record->second.highlights.count(h.uid);
            }))
            qCWarning(rillStore) << "Read Later sync: a link removed elsewhere takes highlights with it that never synced";
        QSqlQuery drop(m_db);
        drop.prepare("DELETE FROM articles WHERE id = ?");
        drop.addBindValue(local->id);
        if (!exec(drop, "readLaterMaterialize/delete")) return false;
        signalArticlesChanged();
        signalTagsChanged();
        signalHighlightsChanged(local->id);
        return true;
    }
    const ItemView& item = *link.item;
    const qint64 published = item.lastSavedAt / 1000, savedAt = item.savedAt / 1000;
    const qint64 nowS = readLaterNow() / 1000;
    qint64 id = 0;
    if (!local) {
        const auto feed = readLaterFeed();
        if (!feed) return false;
        ArticleRecord a;
        a.feedId = *feed; a.guid = url; a.url = url; a.title = item.title;
        a.contentHtml = placeholder(url);
        a.publishedAt = published; a.fetchedAt = published;
        a.isRead = item.read; a.isStarred = item.starred;
        id = insertRemoteArticle(a);
        if (id <= 0) return false;
        // Its uid is the item's, unless another saved article here already has it.
        QSqlQuery save(m_db);
        save.prepare("INSERT INTO saved_items(article_id, uid, saved_at) SELECT ?, CASE WHEN EXISTS "
                     "(SELECT 1 FROM saved_items WHERE uid = ?) THEN lower(hex(randomblob(16))) ELSE ? END, ?");
        save.addBindValue(id); save.addBindValue(item.uid); save.addBindValue(item.uid); save.addBindValue(savedAt);
        if (!exec(save, "readLaterMaterialize/save")) return false;
        local = ReadLaterLocal{};
        local->id = id;
    } else {
        id = local->id;
        // Only what differs: rewriting an unchanged unread flag would still bump its unread revision,
        // and a pending confirmation would then skip the item. A local title longer than sync
        // carries stays whole while the merged one is its beginning.
        QStringList sets;
        QVariantList binds;
        if (local->read != item.read) { sets << "is_read = ?"; binds << (item.read ? 1 : 0); }
        if (local->starred != item.starred) { sets << "is_starred = ?"; binds << (item.starred ? 1 : 0); }
        if (local->title != item.title && clipText(local->title, kMaxTitleLength) != item.title) {
            sets << "title = ?";
            binds << item.title;
        }
        if (local->published != published) {
            sets << "published_at = ?" << "fetched_at = ?";
            binds << published << published;
        }
        if (!sets.isEmpty()) {
            QSqlQuery q(m_db);
            q.prepare(QStringLiteral("UPDATE articles SET %1 WHERE id = ?").arg(sets.join(", ")));
            for (const auto& b : binds) q.addBindValue(b);
            q.addBindValue(id);
            if (!exec(q, "readLaterMaterialize/article")) return false;
            signalArticlesChanged(!item.read && local->read ? id : 0);
        }
        // The local row keeps its uid while it is one of the item's (same link saved on two
        // devices); a revived row takes the original.
        if (local->savedAt != savedAt || !item.uids.contains(local->uid)) {
            QSqlQuery q(m_db);
            q.prepare("UPDATE saved_items SET saved_at = ?, uid = CASE WHEN ? OR EXISTS (SELECT 1 FROM saved_items "
                      "WHERE uid = ?) THEN uid ELSE ? END WHERE article_id = ?");
            q.addBindValue(savedAt); q.addBindValue(item.uids.contains(local->uid) ? 1 : 0);
            q.addBindValue(item.uid); q.addBindValue(item.uid); q.addBindValue(id);
            if (!exec(q, "readLaterMaterialize/savedItem")) return false;
        }
    }
    // Tags: exactly the item's.
    QList<qint64> tagIds;
    bool tagsChanged = false;
    for (const auto& [key, label] : item.tagKeys) {
        const QString text = localTagLabel(label, key);
        const auto existing = tagIdByKey(key);
        if (!existing) return false;
        qint64 tagId = *existing;
        if (!tagId) {
            QSqlQuery add(m_db);
            add.prepare("INSERT INTO tags(label, key) VALUES (?, ?)");
            add.addBindValue(text); add.addBindValue(key);
            if (!exec(add, "readLaterMaterialize/tag")) return false;
            tagId = add.lastInsertId().toLongLong();
            tagsChanged = true;
        } else {
            QSqlQuery relabel(m_db);
            relabel.prepare("UPDATE tags SET label = ? WHERE id = ? AND label IS NOT ?");
            relabel.addBindValue(text); relabel.addBindValue(tagId); relabel.addBindValue(text);
            if (!exec(relabel, "readLaterMaterialize/relabel")) return false;
            tagsChanged |= relabel.numRowsAffected() > 0;
        }
        tagIds << tagId;
        if (!local->tags.count(key)) {
            QSqlQuery link(m_db);
            link.prepare("INSERT OR IGNORE INTO saved_item_tags(article_id, tag_id) VALUES (?, ?)");
            link.addBindValue(id); link.addBindValue(tagId);
            if (!exec(link, "readLaterMaterialize/link")) return false;
            tagsChanged = true;
        }
    }
    if (std::any_of(local->tags.begin(), local->tags.end(), [&](const auto& kv) {
            return std::none_of(item.tagKeys.begin(), item.tagKeys.end(), [&](const auto& t) { return t.first == kv.first; });
        })) {
        QSqlQuery unlink(m_db);
        QString sql = QStringLiteral("DELETE FROM saved_item_tags WHERE article_id = ?");
        if (!tagIds.isEmpty()) sql += QStringLiteral(" AND tag_id NOT IN (%1)").arg(QStringList(tagIds.size(), QStringLiteral("?")).join(','));
        unlink.prepare(sql);
        unlink.addBindValue(id);
        for (auto t : tagIds) unlink.addBindValue(t);
        if (!exec(unlink, "readLaterMaterialize/unlink")) return false;
        tagsChanged = true;
    }
    if (tagsChanged) { signalTagsChanged(); signalArticlesChanged(); }
    // Highlights: exactly the item's live ones, placed where they were made. A row already here keeps
    // its own placement (RILL-55 re-anchors it locally); only its note follows.
    std::map<QString, const HighlightRecord*> rows;
    for (const auto& h : local->highlights) rows.emplace(h.uid, &h);
    bool highlightsChanged = false;
    QSet<QString> keep;
    for (const auto& h : item.highlights) {
        keep.insert(h.id);
        const QString note = shownNote(h).text;
        const qint64 noted = h.noteHlc ? h.noteHlc->ms / 1000 : nowS;
        const auto row = rows.find(h.id);
        if (row != rows.end()) {
            if (row->second->note == note) continue;
            QSqlQuery q(m_db);
            q.prepare("UPDATE highlights SET note = ?, updated_at = ? WHERE id = ?");
            q.addBindValue(notNull(note)); q.addBindValue(noted); q.addBindValue(row->second->id);
            if (!exec(q, "readLaterMaterialize/note")) return false;
        } else {
            const Anchor& a = *h.anchor;
            QSqlQuery q(m_db);
            q.prepare("INSERT INTO highlights(uid, article_id, quote, prefix, suffix, start_offset, end_offset, text_hash, note, "
                      "created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
            q.addBindValue(h.id); q.addBindValue(id); q.addBindValue(notNull(a.quote)); q.addBindValue(notNull(a.prefix));
            q.addBindValue(notNull(a.suffix)); q.addBindValue(a.start); q.addBindValue(a.end); q.addBindValue(notNull(a.textHash));
            q.addBindValue(notNull(note)); q.addBindValue(nowS); q.addBindValue(note.isEmpty() ? nowS : noted);
            if (!exec(q, "readLaterMaterialize/highlight")) return false;
        }
        highlightsChanged = true;
    }
    // A highlight the merge has never known was never sent (no op could carry it): it stays. One the
    // merge knew before this write (a join or a compaction collected it) goes like any other.
    const auto known = [&](const QString& id) {
        for (const Library* lib : {&library, before}) {
            if (!lib) continue;
            const auto record = lib->items.find(url);
            if (record != lib->items.end() && record->second.highlights.count(id)) return true;
        }
        return false;
    };
    for (const auto& h : local->highlights) {
        if (keep.contains(h.uid)) continue;
        if (!known(h.uid)) continue;
        QSqlQuery q(m_db);
        q.prepare("DELETE FROM highlights WHERE id = ?");
        q.addBindValue(h.id);
        if (!exec(q, "readLaterMaterialize/unhighlight")) return false;
        highlightsChanged = true;
    }
    if (highlightsChanged) signalHighlightsChanged(id);
    return true;
}

std::optional<QSet<QString>> Store::readLaterMarks() const {
    QSqlQuery q(m_db);
    q.prepare("SELECT url FROM readlater_sync_dirty");
    if (!exec(q, "readLaterMarks")) return std::nullopt;
    QSet<QString> out;
    while (q.next()) out.insert(q.value(0).toString());
    if (q.lastError().isValid()) return std::nullopt;
    return out;
}

bool Store::clearReadLaterMarks(const QSet<QString>& keep) {
    QSqlQuery clear(m_db), mark(m_db);
    clear.prepare("DELETE FROM readlater_sync_dirty");
    if (!exec(clear, "readLaterMarks/clear")) return false;
    mark.prepare("INSERT OR IGNORE INTO readlater_sync_dirty(url) VALUES (?)");
    for (const QString& url : keep) {
        mark.addBindValue(url);
        if (!exec(mark, "readLaterMarks/keep")) return false;
    }
    return true;
}

bool Store::journalReadLaterChanges() {
    if (!m_readLaterJournal) return true;
    const auto marked = readLaterMarks();
    if (!marked) return false;
    if (marked->isEmpty()) return true;
    QStringList urls(marked->begin(), marked->end());
    urls.sort();
    std::optional<ReadLaterSyncState> device;
    if (!loadReadLaterDevice(device)) return false;
    // Links that keep their mark: their stored sync state cannot be read, so their local change is
    // not in the merged state yet. They are tried again at every pass, and nothing overwrites them
    // from the merged state meanwhile (see readLaterMarks callers).
    QSet<QString> keep;
    if (device) {
        QSet<QString> set(urls.begin(), urls.end());
        Library library;
        bool unreadable = false;
        QSet<QString> skipped;
        if (!loadReadLaterLibrary(library, &set, &unreadable, &skipped)) {
            // Labels or context this version cannot read: sync waits, the user's write does not.
            return unreadable;
        }
        keep = skipped;
        set.subtract(skipped);
        Library before;
        before.labels = library.labels;
        before.ctx = library.ctx;
        const qint64 now = readLaterNow();
        QStringList journaled;
        for (const QString& url : urls) {
            if (skipped.contains(url)) continue;
            bool complete = false;
            if (!journalReadLaterLink(*device, library, url, now, complete)) return false;
            if (complete) journaled << url;
        }
        if (!writeReadLaterRecords(library, set) || !writeReadLaterLabelsAndContext(library, before)
            || !saveReadLaterDevice(*device))
            return false;
        // Now the tables show the merged view: a revived item gets back its uid, tags and notes.
        for (const QString& url : journaled)
            if (!materializeReadLater(library, url)) return false;
    }
    return clearReadLaterMarks(keep);
}

// ---- public API -----------------------------------------------------------------------------------

bool Store::enableReadLaterSync(const QString& deviceId) {
    if (!validDeviceId(deviceId) || !m_readLaterJournal) return false;
    if (!beginBulk(true)) return false;
    std::optional<ReadLaterSyncState> device;
    bool ok = loadReadLaterDevice(device);
    if (ok && device) {
        const bool same = device->device == deviceId;
        return endBulk(true) && same;
    }
    if (ok) {
        // Every saved article becomes ordinary ops: saves, read and starred, titles, tags,
        // highlights and notes.
        QSqlQuery add(m_db), mark(m_db);
        add.prepare("INSERT INTO readlater_sync_device(id, device) VALUES (1, ?)");
        add.addBindValue(deviceId);
        mark.prepare("INSERT OR IGNORE INTO readlater_sync_dirty(url) SELECT a.guid FROM articles a "
                     "JOIN saved_items s ON s.article_id = a.id");
        ok = exec(add, "enableReadLaterSync") && exec(mark, "enableReadLaterSync/enroll") && journalReadLaterChanges();
    }
    return endBulk(ok) && ok;
}

std::optional<ReadLaterSyncState> Store::readLaterSyncState() const {
    if (!m_readLaterJournal) return std::nullopt;
    std::optional<ReadLaterSyncState> device;
    if (!loadReadLaterDevice(device) || !device) return std::nullopt;
    QSqlQuery q(m_db);
    q.prepare("SELECT device, seq FROM readlater_sync_context");
    if (!exec(q, "readLaterSyncState/context")) return std::nullopt;
    while (q.next()) device->context[q.value(0).toString()] = q.value(1).toLongLong();
    if (q.lastError().isValid()) return std::nullopt;
    for (auto [sql, into] : {std::pair{"SELECT device, name FROM readlater_sync_snapshots", &device->joined},
                             std::pair{"SELECT device, etag FROM readlater_sync_heads", &device->heads}}) {
        QSqlQuery names(m_db);
        names.prepare(QLatin1String(sql));
        if (!exec(names, "readLaterSyncState/devices")) return std::nullopt;
        while (names.next()) into->insert(names.value(0).toString(), names.value(1).toString());
        if (names.lastError().isValid()) return std::nullopt;
    }
    return device;
}

bool Store::journalReadLater() {
    if (!m_readLaterJournal || !beginBulk(true)) return false;
    const bool ok = journalReadLaterChanges();
    return endBulk(ok) && ok;
}

std::optional<ReadLaterOutgoing> Store::readLaterOutgoing(int maxOps) {
    if (!m_readLaterJournal || maxOps < 1 || !beginBulk(true)) return std::nullopt;
    std::optional<ReadLaterSyncState> device;
    bool ok = journalReadLaterChanges() && loadReadLaterDevice(device);
    QList<QJsonObject> ops;
    if (ok && device) {
        QSqlQuery q(m_db);
        q.prepare("SELECT seq, op FROM readlater_sync_outbox ORDER BY seq LIMIT ?");
        q.addBindValue(std::min(maxOps, kSegmentMaxOps));
        ok = exec(q, "readLaterOutgoing");
        qint64 text = 0;
        while (ok && q.next()) {
            const QString op = q.value(1).toString();
            text += op.size();
            if (!ops.isEmpty() && text > kSegmentMaxText) break;
            ops << objectOf(op);
        }
        ok = ok && !q.lastError().isValid();
    }
    if (!endBulk(ok) || !ok || !device) return std::nullopt;
    ReadLaterOutgoing out;
    if (ops.isEmpty()) return out;
    out.first = parseDot(ops.first().value("dot").toString())->second;
    out.last = parseDot(ops.last().value("dot").toString())->second;
    out.name = segmentName(out.first, out.last);
    out.data = encodeSegment(device->device, ops);
    return out;
}

bool Store::markReadLaterPublished(qint64 last) {
    if (!m_readLaterJournal || !beginBulk(true)) return false;
    std::optional<ReadLaterSyncState> device;
    bool ok = loadReadLaterDevice(device) && device && last <= device->seq;
    if (ok) {
        QSqlQuery drop(m_db), mark(m_db);
        drop.prepare("DELETE FROM readlater_sync_outbox WHERE seq <= ?");
        drop.addBindValue(last);
        mark.prepare("UPDATE readlater_sync_device SET published = MAX(published, ?), head_dirty = 1 WHERE id = 1");
        mark.addBindValue(last);
        ok = exec(drop, "markReadLaterPublished") && exec(mark, "markReadLaterPublished/device");
    }
    return endBulk(ok) && ok;
}

namespace {
ReadLaterApply refused(Refusal why, const QString& error) {
    ReadLaterApply r;
    r.refusal = why;
    r.error = error;
    return r;
}
}

ReadLaterApply Store::applyReadLaterSegment(const QString& device, const QByteArray& data) {
    if (!m_readLaterJournal) return refused(Refusal::Invalid, QStringLiteral("This library cannot sync."));
    if (!validDeviceId(device)) return refused(Refusal::Invalid, QStringLiteral("Invalid device id."));
    const qint64 now = readLaterNow();
    // Checked whole before anything is written.
    const auto decoded = decodeSegment(data, device, now);
    if (!decoded.ok()) return refused(decoded.refusal, decoded.error);
    const Segment& segment = decoded.segment;
    if (!beginBulk(true)) return refused(Refusal::None, QStringLiteral("Could not write the library."));
    std::optional<ReadLaterSyncState> self;
    bool ok = journalReadLaterChanges() && loadReadLaterDevice(self);
    // Links whose local change is still waiting to become ops: never written over (see the journal).
    const auto waiting = ok ? readLaterMarks() : std::nullopt;
    ok = ok && waiting.has_value();
    ReadLaterApply result;
    if (ok && !self) result = refused(Refusal::Invalid, QStringLiteral("Read Later sync is off."));
    else if (ok && self->device == device)
        result = refused(Refusal::Invalid, QStringLiteral("Ops under this library's own device id are never applied."));
    if (!ok || result.refusal != Refusal::None) {
        endBulk(ok);
        if (!ok) result.error = QStringLiteral("Could not read the library.");
        return result;
    }
    // Another device cannot have seen ops this library never published: such a file comes from a second
    // installation using this device id (a copied profile, a restored backup), and applying its
    // deletes or replacements would discard this library's unsent edits.
    for (const auto& op : segment.ops) {
        if (highestSeqOf(op, self->device) > self->published) {
            endBulk(true);
            return refused(Refusal::Duplicate, QStringLiteral("%1 has seen ops of this library that it never published: "
                                                              "another installation uses the device id %2.")
                                                 .arg(segmentName(segment.first, segment.last), self->device));
        }
    }
    QSet<QString> urls;
    for (const auto& op : segment.ops) urls.insert(op.value("url").toString());
    Library library;
    bool unreadable = false;
    ok = loadReadLaterLibrary(library, &urls, &unreadable);
    if (!ok && unreadable) {
        endBulk(true);
        return refused(Refusal::Unreadable, QStringLiteral("%1 touches a link whose stored sync state this version cannot "
                                                           "read; it waits.").arg(segmentName(segment.first, segment.last)));
    }
    const qint64 have = ok ? (library.ctx.count(device) ? library.ctx.at(device) : 0) : 0;
    if (ok && segment.first > have + 1) {
        endBulk(true);
        return refused(Refusal::Gap, QStringLiteral("%1 starts at op %2; the next expected is %3.")
                                         .arg(segmentName(segment.first, segment.last)).arg(segment.first).arg(have + 1));
    }
    Library before;
    before.labels = library.labels;
    before.ctx = library.ctx;
    QSet<QString> changed;
    for (const auto& op : segment.ops) {
        const auto parts = parseDot(op.value("dot").toString());
        const auto hlc = op.value("hlc").toArray();
        self->clock.observe(hlc.at(0).toInteger(), hlc.at(1).toInteger());
        if (!ok || parts->second <= have) continue;
        applyOp(library, op);
        changed.insert(op.value("url").toString());
        ++result.applied;
    }
    if (result.applied > 0) self->headDirty = true;       // the others learn what this device has applied
    ok = ok && writeReadLaterRecords(library, changed) && writeReadLaterLabelsAndContext(library, before)
         && saveReadLaterDevice(*self);
    for (const QString& url : changed)
        if (ok && !waiting->contains(url)) ok = materializeReadLater(library, url);
    ok = ok && clearReadLaterMarks(*waiting);
    if (!endBulk(ok) || !ok) return refused(Refusal::None, QStringLiteral("Could not apply %1.").arg(segmentName(segment.first, segment.last)));
    result.ok = true;
    return result;
}

// Writes `after` where it differs from `before` (whole libraries), then the tables to match.
static QSet<QString> changedLinks(const Library& before, const Library& after) {
    QSet<QString> out;
    for (const auto& [url, r] : before.items) {
        const auto it = after.items.find(url);
        if (it == after.items.end() || canonical(recordToJson(r)) != canonical(recordToJson(it->second))) out.insert(url);
    }
    for (const auto& [url, r] : after.items)
        if (!before.items.count(url)) out.insert(url);
    return out;
}

ReadLaterApply Store::joinReadLaterSnapshot(const QString& device, const QString& name, const QByteArray& data) {
    return joinReadLater(device, name, data, false);
}

ReadLaterApply Store::adoptReadLaterSnapshot(const QString& name, const QByteArray& data) {
    std::optional<ReadLaterSyncState> self;
    if (!m_readLaterJournal || !loadReadLaterDevice(self) || !self)
        return refused(Refusal::Invalid, QStringLiteral("Read Later sync is off."));
    return joinReadLater(self->device, name, data, true);
}

ReadLaterApply Store::joinReadLater(const QString& device, const QString& name, const QByteArray& data, bool adopt) {
    if (!m_readLaterJournal) return refused(Refusal::Invalid, QStringLiteral("This library cannot sync."));
    if (!validDeviceId(device)) return refused(Refusal::Invalid, QStringLiteral("Invalid device id."));
    // The name carries a hash of the bytes: other bytes under it are a damaged or unfinished upload.
    // Decoded first all the same, to tell a newer Rill's file from a damaged one.
    const auto decoded = decodeSnapshot(data, device, adopt ? std::nullopt : std::optional<qint64>(readLaterNow()));
    if (decoded.refusal == Refusal::Newer) return refused(decoded.refusal, decoded.error);
    if (!snapshotNameMatches(name, data))
        return refused(Refusal::Unreadable, QStringLiteral("%1 does not match its name.").arg(name));
    if (!decoded.ok()) return refused(decoded.refusal, decoded.error);
    if (!beginBulk(true)) return refused(Refusal::None, QStringLiteral("Could not write the library."));
    std::optional<ReadLaterSyncState> self;
    bool ok = journalReadLaterChanges() && loadReadLaterDevice(self);
    const auto waiting = ok ? readLaterMarks() : std::nullopt;
    ok = ok && waiting.has_value();
    if (ok && (!self || (self->device == device) != adopt)) {
        endBulk(true);
        return refused(Refusal::Invalid, self ? QStringLiteral("A snapshot under this library's own device id is never joined.")
                                              : QStringLiteral("Read Later sync is off."));
    }
    if (ok && highestSeqOf(decoded.snapshot.library, self->device) > self->published) {
        endBulk(true);
        return refused(Refusal::Duplicate, QStringLiteral("%1 has seen ops of this library that it never published: another "
                                                          "installation uses the device id %2.").arg(name, self->device));
    }
    Library library;
    bool unreadable = false;
    ok = ok && loadReadLaterLibrary(library, nullptr, &unreadable);
    if (!ok && unreadable) {
        endBulk(true);
        return refused(Refusal::Unreadable, QStringLiteral("%1 waits: stored sync state here cannot be read.").arg(name));
    }
    ReadLaterApply result;
    if (ok) {
        const Library joined = join(library, decoded.snapshot.library);
        const QSet<QString> changed = changedLinks(library, joined);
        result.applied = int(changed.size());
        // Joining also brings this device's clock up to the snapshot writer's: otherwise a device
        // whose clock runs behind would order its next edits before what it has just seen.
        self->clock.observe(decoded.snapshot.hlcMs, decoded.snapshot.hlcCounter);
        self->headDirty = true;
        if (adopt) {
            self->snapshot = name;
            self->pendingSnapshot.clear();
            self->snapshotDue = false;
        }
        ok = writeReadLaterRecords(joined, changed) && writeReadLaterLabelsAndContext(joined, library)
             && saveReadLaterDevice(*self);
        if (ok && !adopt) {
            QSqlQuery joinedName(m_db);
            joinedName.prepare("INSERT OR REPLACE INTO readlater_sync_snapshots(device, name) VALUES (?, ?)");
            joinedName.addBindValue(device);
            joinedName.addBindValue(name);
            ok = exec(joinedName, "joinReadLaterSnapshot/name");
        }
        for (const QString& url : changed)
            if (ok && !waiting->contains(url)) ok = materializeReadLater(joined, url, &library);
        ok = ok && clearReadLaterMarks(*waiting);
    }
    if (!endBulk(ok) || !ok) return refused(Refusal::None, QStringLiteral("Could not join %1.").arg(name));
    result.ok = true;
    return result;
}

std::optional<ReadLaterOutgoing> Store::prepareReadLaterSnapshot(qint64 maxBytes, qint64 retentionMs) {
    if (!m_readLaterJournal || !beginBulk(true)) return std::nullopt;
    std::optional<ReadLaterSyncState> self;
    bool ok = journalReadLaterChanges() && loadReadLaterDevice(self) && self.has_value();
    if (ok) {
        // A snapshot covering unpublished ops would show other devices dots they cannot have.
        const auto unsent = readLaterUnsent();
        if (!unsent) ok = false;
        else if (*unsent) {
            endBulk(true);          // refused, not failed
            return std::nullopt;
        }
    }
    Library library;
    ok = ok && loadReadLaterLibrary(library, nullptr);
    ReadLaterOutgoing out;
    if (ok) {
        out.last = self->seq;
        out.data = encodeSnapshot(self->device, compact(library, readLaterNow(), retentionMs), self->clock.ms, self->clock.counter);
        if (out.data.size() > maxBytes) {
            out.data.clear();
        } else {
            out.name = snapshotName(self->seq, out.data);
            self->pendingSnapshot = out.name;
            ok = saveReadLaterDevice(*self);
        }
    }
    if (!endBulk(ok) || !ok) return std::nullopt;
    return out;
}

// One change to the device's own row, in its own transaction.
bool Store::updateReadLaterDevice(const std::function<void(ReadLaterSyncState&)>& change) {
    if (!m_readLaterJournal || !beginBulk(true)) return false;
    std::optional<ReadLaterSyncState> self;
    bool ok = loadReadLaterDevice(self) && self.has_value();
    if (ok) {
        change(*self);
        ok = saveReadLaterDevice(*self);
    }
    return endBulk(ok) && ok;
}

bool Store::forgetReadLaterSnapshot() {
    return updateReadLaterDevice([](ReadLaterSyncState& self) { self.pendingSnapshot.clear(); });
}

bool Store::setReadLaterHeadWritten(const QString& etag) {
    return updateReadLaterDevice([&](ReadLaterSyncState& self) {
        self.headEtag = etag;
        self.headWritten = true;
        self.headDirty = false;
    });
}

bool Store::markReadLaterFilesLost() {
    return updateReadLaterDevice([](ReadLaterSyncState& self) {
        self.snapshot.clear();          // announcing a file that is gone would keep readers waiting for it
        self.headEtag.clear();
        self.headDirty = true;
        self.snapshotDue = true;
    });
}

bool Store::setReadLaterInstallation(const QString& installation) {
    return updateReadLaterDevice([&](ReadLaterSyncState& self) { self.installation = installation; });
}

std::optional<QList<QJsonObject>> Store::readLaterOutbox() const {
    QSqlQuery q(m_db);
    q.prepare("SELECT op FROM readlater_sync_outbox ORDER BY seq");
    if (!exec(q, "readLaterOutbox")) return std::nullopt;
    QList<QJsonObject> out;
    while (q.next()) out << objectOf(q.value(0).toString());
    if (q.lastError().isValid()) return std::nullopt;
    return out;
}

std::optional<qint64> Store::readLaterUnsent() const {
    QSqlQuery q(m_db);
    q.prepare("SELECT COUNT(*) FROM readlater_sync_outbox");
    if (!exec(q, "readLaterUnsent") || !q.next()) return std::nullopt;
    return q.value(0).toLongLong();
}

bool Store::setReadLaterHeadSeen(const QString& device, const QString& etag) {
    if (!m_readLaterJournal || !beginBulk(true)) return false;
    QSqlQuery q(m_db);
    if (etag.isEmpty()) {
        q.prepare("DELETE FROM readlater_sync_heads WHERE device = ?");
        q.addBindValue(device);
    } else {
        q.prepare("INSERT OR REPLACE INTO readlater_sync_heads(device, etag) VALUES (?, ?)");
        q.addBindValue(device); q.addBindValue(etag);
    }
    const bool ok = exec(q, "setReadLaterHeadSeen");
    return endBulk(ok) && ok;
}

bool Store::replaceReadLaterDevice(const QString& deviceId, const QString& installation) {
    if (!m_readLaterJournal || !validDeviceId(deviceId) || !beginBulk(true)) return false;
    std::optional<ReadLaterSyncState> self;
    Library library;
    bool ok = journalReadLaterChanges() && loadReadLaterDevice(self) && self && loadReadLaterLibrary(library, nullptr)
              && !library.ctx.count(deviceId);
    const auto outbox = ok ? readLaterOutbox() : std::nullopt;
    ok = ok && outbox.has_value();
    if (ok) {
        const Renumbering change{self->device, self->published, deviceId};
        const Library after = renumbered(library, change);
        QSqlQuery clear(m_db), put(m_db), context(m_db);
        clear.prepare("DELETE FROM readlater_sync_outbox");
        put.prepare("INSERT INTO readlater_sync_outbox(seq, op) VALUES (?, ?)");
        // The old id's entry can only shrink to what it published, which writing the context leaves alone.
        context.prepare("DELETE FROM readlater_sync_context WHERE device = ?");
        context.addBindValue(self->device);
        Library before = library;
        before.ctx.erase(self->device);
        ok = exec(clear, "replaceReadLaterDevice/outbox") && exec(context, "replaceReadLaterDevice/context")
             && writeReadLaterRecords(after, changedLinks(library, after)) && writeReadLaterLabelsAndContext(after, before);
        qint64 seq = 0;
        for (const auto& op : *outbox) {
            put.addBindValue(++seq);
            put.addBindValue(textOf(renumbered(op, change)));
            if (ok) ok = exec(put, "replaceReadLaterDevice/op");
        }
        self->device = deviceId;
        self->installation = installation;
        self->seq = seq;
        self->published = 0;
        self->snapshot.clear();
        self->pendingSnapshot.clear();
        self->headEtag.clear();
        self->headWritten = false;
        self->headDirty = true;
        // What was published under the old id may not be at this location, or not announced: a head
        // that was never written is never written now. A snapshot under the new id has all of it.
        self->snapshotDue = true;
        ok = ok && saveReadLaterDevice(*self);
    }
    return endBulk(ok) && ok;
}

// ---- the location ---------------------------------------------------------------------------------

std::optional<ReadLaterLocation> Store::readLaterLocation() const {
    if (!m_readLaterJournal) return std::nullopt;
    QSqlQuery q(m_db);
    q.prepare("SELECT endpoint, username, secret_ref, connected_at, last_success FROM readlater_sync_location WHERE id = 1");
    if (!exec(q, "readLaterLocation") || !q.next()) return std::nullopt;
    return ReadLaterLocation{q.value(0).toString(), q.value(1).toString(), q.value(2).toString(),
                             q.value(3).toLongLong(), q.value(4).toLongLong()};
}

bool Store::connectReadLater(const ReadLaterLocation& location, const QString& deviceId, const QString& installation) {
    if (!m_readLaterJournal || !beginBulk(true)) return false;
    std::optional<ReadLaterSyncState> self;
    bool ok = loadReadLaterDevice(self);
    if (ok && !self) {
        ok = enableReadLaterSync(deviceId) && loadReadLaterDevice(self) && self;
        if (ok) self->installation = installation;
    }
    if (ok) {
        // ETags belong to the files of one location. The rest stays: what this library has applied and
        // published is true wherever it goes, and files missing at this location are written again.
        self->headEtag.clear();
        self->headDirty = true;
        if (!self->headWritten) {
            // It never got as far as announcing anything. What it took from other devices may have come
            // from another location than this one, where nothing else would bring it.
            QSqlQuery others(m_db);
            others.prepare("SELECT EXISTS(SELECT 1 FROM readlater_sync_context WHERE device != ?)");
            others.addBindValue(self->device);
            ok = exec(others, "connectReadLater/context") && others.next();
            self->snapshotDue |= ok && others.value(0).toBool();
        }
        ok = ok && saveReadLaterDevice(*self);
    }
    if (ok) {
        QSqlQuery heads(m_db), put(m_db);
        heads.prepare("DELETE FROM readlater_sync_heads");
        put.prepare("INSERT OR REPLACE INTO readlater_sync_location(id, endpoint, username, secret_ref, connected_at, last_success) "
                    "VALUES (1, ?, ?, ?, ?, ?)");
        put.addBindValue(location.endpoint); put.addBindValue(location.username); put.addBindValue(location.secretRef);
        put.addBindValue(location.connectedAt); put.addBindValue(location.lastSuccess);
        ok = exec(heads, "connectReadLater/heads") && exec(put, "connectReadLater");
    }
    return endBulk(ok) && ok;
}

bool Store::disconnectReadLater() {
    if (!m_readLaterJournal || !beginBulk(true)) return false;
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM readlater_sync_location");
    const bool ok = exec(q, "disconnectReadLater");
    return endBulk(ok) && ok;
}

bool Store::setReadLaterSynced(qint64 at) {
    if (!m_readLaterJournal || !beginBulk(true)) return false;
    QSqlQuery q(m_db);
    q.prepare("UPDATE readlater_sync_location SET last_success = ? WHERE id = 1");
    q.addBindValue(at);
    const bool ok = exec(q, "setReadLaterSynced");
    return endBulk(ok) && ok;
}

std::optional<QSet<QString>> Store::readLaterLinks() const {
    QSqlQuery q(m_db);
    q.prepare("SELECT a.guid FROM articles a JOIN saved_items s ON s.article_id = a.id");
    if (!exec(q, "readLaterLinks")) return std::nullopt;
    QSet<QString> out;
    while (q.next()) out.insert(q.value(0).toString());
    if (q.lastError().isValid()) return std::nullopt;
    return out;
}

std::optional<LibraryView> Store::readLaterSyncView() const {
    if (schemaVersion() != schema::kVersion) return std::nullopt;
    Library library;
    if (!loadReadLaterLibrary(library, nullptr)) return std::nullopt;
    return view(library);
}

std::optional<Store::ReadLaterExport> Store::readLaterExport() const {
    if (schemaVersion() != schema::kVersion) return std::nullopt;
    std::optional<ReadLaterSyncState> device;
    const auto links = readLaterLinks();
    const auto marks = readLaterMarks();
    if (!links || !marks || !loadReadLaterDevice(device)) return std::nullopt;
    ReadLaterExport out;
    if (device) {
        QSqlQuery q(m_db);
        q.prepare("SELECT url FROM readlater_sync_records");
        if (!exec(q, "readLaterExport")) return std::nullopt;
        QSet<QString> urls, skipped;
        while (q.next()) urls.insert(q.value(0).toString());
        if (q.lastError().isValid()) return std::nullopt;
        Library library;
        if (!loadReadLaterLibrary(library, &urls, nullptr, &skipped)) return std::nullopt;
        out.view = view(library);
        out.unreadable = int(skipped.size());
    }
    std::map<QString, ItemView> items;
    for (auto& item : out.view.items)
        // Deleted here a moment ago, and not journaled yet.
        if (links->contains(item.url) || !marks->contains(item.url)) items.emplace(item.url, std::move(item));
    for (const QString& url : *links) {
        std::optional<ReadLaterLocal> local;
        if (!loadReadLaterLocal(url, local)) return std::nullopt;
        if (!local) continue;
        auto [at, onlyHere] = items.try_emplace(url);
        ItemView& item = at->second;
        if (onlyHere) {
            item.uid = local->uid;
            item.uids = {local->uid};
            item.url = url;
            item.savedAt = local->savedAt * 1000;
            item.lastSavedAt = local->published * 1000;
        }
        item.title = local->title.isEmpty() ? url : local->title;
        item.read = local->read;
        item.starred = local->starred;
        item.tags.clear();
        item.tagKeys.clear();
        for (const auto& [key, label] : local->tags) {
            item.tags << label;
            item.tagKeys.push_back({key, label});
        }
        item.tags.sort();
        std::map<QString, HighlightView> merged;
        for (auto& h : item.highlights) merged.emplace(h.id, std::move(h));
        QList<std::pair<qint64, HighlightView>> highlights;
        for (const auto& h : local->highlights) {
            auto known = merged.extract(h.uid);
            HighlightView shown = known ? std::move(known.mapped()) : HighlightView{};
            const auto note = shownNote(shown);
            if (!known || note.text != h.note) {
                // Edited here since, or never synced. The copies the note never showed stay beside it.
                QStringList unseen;
                for (qsizetype i = 0; i < shown.conflicts.size(); ++i)
                    if (!std::all_of(shown.conflictDots.at(i).begin(), shown.conflictDots.at(i).end(),
                                     [&](const QString& dot) { return note.dots.contains(dot); }))
                        unseen << shown.conflicts.at(i);
                shown.id = h.uid;
                shown.note = h.note.isEmpty() ? std::nullopt : std::optional<QString>(h.note);
                shown.conflicts = unseen;
            }
            shown.quote = h.quote;
            highlights << std::pair{h.start, std::move(shown)};
        }
        // Without a mark the tables show all the merge does, so nothing should be left; with one, it was
        // removed here.
        if (!marks->contains(url))
            for (auto& [id, h] : merged) highlights << std::pair{h.anchor ? h.anchor->start : 0, std::move(h)};
        std::sort(highlights.begin(), highlights.end(), [](const auto& a, const auto& b) {
            return std::pair(a.first, a.second.id) < std::pair(b.first, b.second.id);
        });
        item.highlights.clear();
        for (auto& [start, h] : highlights) item.highlights << std::move(h);
    }
    out.view.items.clear();
    for (auto& [url, item] : items) out.view.items << std::move(item);
    return out;
}

bool Store::readLaterArrivedPage(std::optional<ArrivedPage>& out, const std::function<bool(const ArrivedPage&)>& eligible,
                                 std::optional<qint64> articleId) const {
    out.reset();
    std::optional<ReadLaterSyncState> device;
    if (!loadReadLaterDevice(device)) return false;
    QSqlQuery q(m_db);
    q.setForwardOnly(true);
    // CROSS JOIN: from the saved pages to their articles, never through every article. IS NULL: without reading
    // the texts that are here, unlike a comparison.
    q.prepare(QStringLiteral("SELECT a.id, s.uid, a.url, a.title, s.text_wanted, r.url, r.record FROM saved_items s "
                             "CROSS JOIN articles a ON a.id = s.article_id LEFT JOIN readlater_sync_records r ON r.url = a.guid "
                             "WHERE a.reader_html IS NULL AND (s.text_wanted OR r.url IS NOT NULL)%1 "
                             "ORDER BY a.published_at DESC, a.id DESC")
                  .arg(articleId ? QStringLiteral(" AND a.id = ?") : QString()));
    if (articleId) q.addBindValue(*articleId);
    if (!exec(q, "readLaterArrivedPage")) return false;
    // A page a person saved here was fetched when it was saved, whether or not that gave a text.
    const auto savedElsewhere = [&] {
        if (!device) return false;
        const auto record = recordFromJson(q.value(5).toString(), objectOf(q.value(6).toString()));
        return record && !record->saves.empty()
            && std::none_of(record->saves.begin(), record->saves.end(), [&](const auto& save) {
                   const auto dot = parseDot(save.first);
                   return !dot || dot->first == device->device;
               });
    };
    while (q.next()) {
        const ArrivedPage page{q.value(0).toLongLong(), q.value(1).toString(), q.value(2).toString(), q.value(3).toString(), q.value(4).toBool()};
        if (!eligible(page) || (!page.byRule && !savedElsewhere())) continue;
        out = page;
        return true;
    }
    return !q.lastError().isValid();
}

bool Store::dismissReadLaterNote(const QString& url, const QString& highlightId, const std::function<bool(const HighlightView&)>& shown) {
    if (!m_readLaterJournal || !beginBulk(true)) return false;
    std::optional<ReadLaterSyncState> self;
    bool ok = journalReadLaterChanges() && loadReadLaterDevice(self) && self.has_value();
    const auto waiting = ok ? readLaterMarks() : std::nullopt;
    ok = ok && waiting.has_value();
    const QSet<QString> urls{url};
    Library library;
    ok = ok && loadReadLaterLibrary(library, &urls);
    bool dismissed = false;
    if (ok) {
        // Only a note shown apart from any saved item: recoverable with a deleted item, or recovered.
        const auto link = linkView(library, url);
        const auto lists = [&](const QList<HighlightView>& notes) {
            return std::any_of(notes.begin(), notes.end(), [&](const HighlightView& h) { return h.id == highlightId && (!shown || shown(h)); });
        };
        const bool listed = (link.deleted && lists(link.deleted->recoverable)) || (link.recovered && lists(link.recovered->notes));
        if (listed) {
            Library before;
            before.labels = library.labels;
            before.ctx = library.ctx;
            bool refusedOp = false;
            // The removal covers what this library has seen of the highlight: those notes leave every
            // list, on every device.
            ok = emitReadLaterOp(*self, library, unhighlightOp(library, url, highlightId), readLaterNow(), refusedOp)
                 && !refusedOp && writeReadLaterRecords(library, urls) && writeReadLaterLabelsAndContext(library, before)
                 && saveReadLaterDevice(*self) && (waiting->contains(url) || materializeReadLater(library, url))
                 && clearReadLaterMarks(*waiting);
            dismissed = ok;
        }
    }
    return endBulk(ok) && dismissed;
}

std::optional<QString> Store::savedItemNotes(qint64 articleId) const {
    const auto rows = highlights(articleId);
    if (!rows) return std::nullopt;
    QStringList parts;
    for (const auto& h : *rows) parts << h.uid + u' ' + QString::number(h.note.size()) + u' ' + h.note;
    parts.sort();
    return QString::fromLatin1(QCryptographicHash::hash(parts.join(u'\n').toUtf8(), QCryptographicHash::Sha256).toHex());
}

bool Store::removeSavedItem(qint64 articleId, const std::optional<QString>& shown, bool* changed) {
    if (changed) *changed = false;
    if (!beginBulk(true)) return false;
    if (shown && savedItemNotes(articleId) != shown) {
        if (changed) *changed = true;
        endBulk(true);
        return false;
    }
    QSqlQuery drop(m_db);
    drop.prepare("DELETE FROM articles WHERE id = ? AND id IN (SELECT article_id FROM saved_items)");
    drop.addBindValue(articleId);
    const bool ok = exec(drop, "removeSavedItem");
    const bool removed = ok && drop.numRowsAffected() == 1;
    if (removed) {
        signalArticlesChanged();
        signalTagsChanged();
        signalHighlightsChanged(articleId);
    }
    return endBulk(ok) && removed;
}

}
