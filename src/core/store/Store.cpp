#include "Store.h"
#include "FilePermissions.h"
#include <chrono>
#include "Schema.h"
#include "Url.h"
#include "Log.h"
#include "parse/HtmlText.h"
#include <QUuid>
#include <QCryptographicHash>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>
#include <QFile>
#include <QFileInfo>
#include <QUrl>
#include <QScopeGuard>
#include <QThread>
#include <algorithm>
#include <tuple>
#include <atomic>

namespace rill {

namespace {

bool hasLibraryColumns(const QSqlDatabase& db) {
    QSqlQuery q(db);
    return q.exec("SELECT f.address_revision, f.resolved_url_hash, a.unread_revision, a.source_guid, "
                  "a.address_revision, p.address_revision, d.parent_id "
                  "FROM feeds f, articles a, pruned_articles p, folders d LIMIT 0");
}

bool hasFeedPreferences(const QSqlDatabase& db) {
    QSqlQuery q(db);
    return q.exec("SELECT reading_mode FROM feeds LIMIT 0");
}

bool hasTagTables(const QSqlDatabase& db) {
    QSqlQuery q(db);
    return q.exec("SELECT i.article_id, i.uid, i.saved_at, t.id, t.label, t.key, l.article_id, l.tag_id "
                  "FROM saved_items i, tags t, saved_item_tags l LIMIT 0");
}

bool hasHighlightTable(const QSqlDatabase& db) {
    QSqlQuery q(db);
    return q.exec("SELECT id, uid, article_id, quote, prefix, suffix, start_offset, end_offset, text_hash, note, "
                  "created_at, updated_at FROM highlights LIMIT 0");
}

bool hasReadLaterSyncTables(const QSqlDatabase& db) {
    QSqlQuery q(db);
    return q.exec("SELECT d.device, d.seq, d.published, d.hlc_ms, d.hlc_counter, r.url, r.record, l.key, l.label, "
                  "c.device, c.seq, o.seq, o.op, s.device, s.name, x.url FROM readlater_sync_device d, readlater_sync_records r, "
                  "readlater_sync_labels l, readlater_sync_context c, readlater_sync_outbox o, readlater_sync_snapshots s, "
                  "readlater_sync_dirty x LIMIT 0")
           && q.exec("SELECT d.installation, d.snapshot, d.pending_snapshot, d.head_dirty, d.head_written, d.head_etag, "
                     "d.snapshot_due, h.device, h.etag, l.endpoint, l.username, l.secret_ref, l.connected_at, l.last_success "
                     "FROM readlater_sync_device d, readlater_sync_heads h, readlater_sync_location l LIMIT 0");
}

bool hasFilterColumns(const QSqlDatabase& db) {
    QSqlQuery q(db);
    return q.exec("SELECT a.filtered, r.id, r.pattern, r.is_regex, r.match_title, r.match_summary, r.enabled "
                  "FROM articles a, filter_rules r LIMIT 0");
}

bool hasRuleActions(const QSqlDatabase& db) {
    QSqlQuery q(db);
    return q.exec("SELECT r.match_author, r.match_text, r.match_link, r.acts, r.mark_read, r.star, r.save_later, r.notify, r.account_id, r.folder_id, "
                  "r.feed_id, f.backlog_revision, p.gone, p.url, p.published_at, n.article_id, n.rule_id, m.feed_id, i.text_wanted "
                  "FROM filter_rules r, feeds f, pruned_articles p, rule_matches n, refilter_feeds m, saved_items i LIMIT 0");
}

// Rules hide an article unless it is starred. Read Later rows are never flagged.
constexpr auto kVisible = "(a.filtered = 0 OR a.is_starred = 1)";

Store::FilterBudget s_filterBudget;
int s_orderedWindow = 4096;   // rows read in list order before an account or folder falls back to its feeds
Store::PageQueryObserver s_pageQueryObserver;
Store::DecisionReuse s_decisionReuse;

bool hasQueueColumns(const QSqlDatabase& db) {
    QSqlQuery q(db);
    return q.exec("SELECT id, account_id, article_id, action, scope, created_at, attempts, delivery_started FROM pending_actions LIMIT 0");
}

// The auth token lives in this database (accounts.auth_token); keep the file and its WAL/SHM
// siblings readable/writable only by the owner, regardless of the process umask.
void restrictPermissions(const QString& path) {
    // SQLite keeps its files beside the target of a symbolic link.
    const QString library = QFileInfo(path).canonicalFilePath();
    if (library.isEmpty()) return;
    for (const QString& p : {library, library + QStringLiteral("-wal"), library + QStringLiteral("-shm")}) {
        if (QFile::exists(p) && !restrictToOwner(p))
            qCWarning(rillStore) << "failed to restrict permissions on" << p;
    }
}

bool runQuery(QSqlQuery& q, const char* what) {
    if (!q.exec()) {
        qCWarning(rillStore) << what << "failed:" << q.lastError().text() << q.lastQuery();
        return false;
    }
    return true;
}

QVariant optId(const std::optional<qint64>& v) { return v ? QVariant(*v) : QVariant(); }

// QSqlQuery runs one statement at a time. Split on ";\n" but keep
// CREATE TRIGGER ... BEGIN ... END bodies together.
QStringList splitStatements(const QString& script) {
    QStringList out;
    QString current;
    for (const QString& piece : script.split(";\n")) {
        current += piece;
        const QString t = current.trimmed();
        if (t.isEmpty()) { current.clear(); continue; }
        const bool inTrigger = t.contains("CREATE TRIGGER", Qt::CaseInsensitive) && !t.endsWith("END", Qt::CaseInsensitive);
        if (inTrigger) { current += ";\n"; continue; }
        out << t;
        current.clear();
    }
    return out;
}
QVariant nullIfEmpty(const QString& s) { return s.isEmpty() ? QVariant() : QVariant(s); }
// feeds.title is NOT NULL but does allow ''; a default-constructed (null) QString binds as SQL
// NULL and would violate that constraint, so coerce null to empty before binding.
QVariant notNullText(const QString& s) { return QVariant(s.isNull() ? QString(QLatin1String("")) : s); }

AccountRecord accountFrom(const QSqlQuery& q) {
    AccountRecord a;
    a.id = q.value("id").toLongLong();
    a.kind = q.value("kind").toString();
    a.name = q.value("name").toString();
    a.endpoint = q.value("endpoint").toString();
    a.username = q.value("username").toString();
    a.authToken = q.value("auth_token").toString();
    a.markReadOnScroll = q.value("mark_read_on_scroll").toBool();
    a.lastSyncAt = q.value("last_sync_at").toLongLong();
    a.lastError = q.value("last_error").toString();
    return a;
}

FolderRecord folderFrom(const QSqlQuery& q) {
    FolderRecord f;
    f.id = q.value("id").toLongLong();
    f.accountId = q.value("account_id").toLongLong();
    f.remoteId = q.value("remote_id").toString();
    if (!q.value("parent_id").isNull()) f.parentId = q.value("parent_id").toLongLong();
    f.title = q.value("title").toString();
    f.sortOrder = q.value("sort_order").toInt();
    return f;
}

FeedRecord feedFrom(const QSqlQuery& q) {
    FeedRecord f;
    f.id = q.value("id").toLongLong();
    f.accountId = q.value("account_id").toLongLong();
    if (!q.value("folder_id").isNull()) f.folderId = q.value("folder_id").toLongLong();
    f.remoteId = q.value("remote_id").toString();
    f.url = q.value("url").toString();
    f.siteUrl = q.value("site_url").toString();
    f.title = q.value("title").toString();
    f.iconPath = q.value("icon_path").toString();
    f.etag = q.value("etag").toString();
    f.lastModified = q.value("last_modified").toString();
    f.addressRevision = q.value("address_revision").toLongLong();
    f.resolvedUrlHash = q.value("resolved_url_hash").toByteArray();
    f.readingMode = static_cast<ReadingMode>(q.value("reading_mode").toInt());
    f.failCount = q.value("fail_count").toInt();
    f.lastError = q.value("last_error").toString();
    f.nextRefreshAt = q.value("next_refresh_at").toLongLong();
    f.sortOrder = q.value("sort_order").toInt();
    return f;
}

} // namespace

Store::Store(QObject* parent) : QObject(parent) {}

Store::~Store() {
    if (m_db.isOpen()) m_db.close();
    m_db = QSqlDatabase();
    if (!m_connectionName.isEmpty()) QSqlDatabase::removeDatabase(m_connectionName);
}

bool Store::connectDatabase(const QString& path, bool readOnly, QString* error) {
    static std::atomic<int> counter = 0;   // connections open on several threads
    m_connectionName = QStringLiteral("rill_%1").arg(++counter);
    m_db = QSqlDatabase::addDatabase("QSQLITE", m_connectionName);
    if (readOnly) m_db.setConnectOptions("QSQLITE_OPEN_READONLY");
    m_db.setDatabaseName(path);
    if (!m_db.open()) {
        if (error) *error = m_db.lastError().text();
        return false;
    }
    return true;
}

// Have SQLite manage the WAL and shared memory under its own locks. mode=rw
// cannot create a missing database. Never use this connection for a query
// requested by the caller, a migration or a data change.
static bool inspectWal(const QString& library) {
    static std::atomic<int> counter = 0;
    const QString name = QStringLiteral("rill_idle_wal_%1").arg(++counter);
    const auto cleanup = qScopeGuard([&] { QSqlDatabase::removeDatabase(name); });
    auto db = QSqlDatabase::addDatabase("QSQLITE", name);
    db.setConnectOptions("QSQLITE_OPEN_URI");
    db.setDatabaseName(QUrl::fromLocalFile(library).toString(QUrl::FullyEncoded) + "?mode=rw");
    if (!db.open()) return false;
    QSqlQuery q(db);
    return q.exec("SELECT 1 FROM sqlite_master LIMIT 1") && q.next();
}

// The last connection to close writes a log left by a crashed writer into the library and deletes it. A refused
// library keeps both, so let that last connection be a read-only one, which can do neither.
static void closeUnchanged(QSqlDatabase& writable, const QString& path) {
    const QString library = QFileInfo(path).canonicalFilePath();
    if (library.isEmpty() || QFileInfo(library + "-wal").size() == 0) return writable.close();
    static std::atomic<int> counter = 0;
    const QString name = QStringLiteral("rill_keep_wal_%1").arg(++counter);
    const auto cleanup = qScopeGuard([&] { QSqlDatabase::removeDatabase(name); });
    auto reader = QSqlDatabase::addDatabase("QSQLITE", name);
    reader.setConnectOptions("QSQLITE_OPEN_READONLY");
    reader.setDatabaseName(path);
    // Reading makes it join the log's shared locks.
    if (reader.open()) QSqlQuery(reader).exec("SELECT 1 FROM sqlite_master LIMIT 1");
    writable.close();
}

bool Store::openSnapshot(const QString& path, QString* error) {
    const auto fail = [&](const QString& message) {
        if (error) *error = message;
        m_db.close();
        return false;
    };
    QString reason;
    if (!connectDatabase(path, true, &reason)) return fail("Cannot open the library read-only: " + reason);
    // The first read fixes the snapshot. A lock, or a WAL library in a read-only
    // directory without its shared-memory file, fails here.
    QSqlError problem;
    const auto readVersion = [&]() -> std::optional<int> {
        if (!m_db.transaction()) { problem = m_db.lastError(); return {}; }
        QSqlQuery q(m_db);
        if (!q.exec("SELECT version FROM schema_version") || !q.next()) { problem = q.lastError(); return {}; }
        return q.value(0).toInt();
    };
    auto version = readVersion();
#ifdef Q_OS_MACOS
    // Apple SQLite cannot create missing WAL files on a read-only handle.
    // For a standalone, checkpointed copy, let SQLite initialize them and
    // retry once on the original read-only connection. Never bypass locking
    // or try to recover a journal left by a writer.
    if (!version && problem.nativeErrorCode() == QStringLiteral("14")) { // SQLITE_CANTOPEN
        const QString library = QFileInfo(path).canonicalFilePath();
        if (!library.isEmpty() && !QFileInfo::exists(library + "-wal") && !QFileInfo::exists(library + "-shm")
            && !QFileInfo::exists(library + "-journal")) {
            m_db.close();
            if (inspectWal(library) && m_db.open()) version = readVersion();
        }
    }
#endif
    if (!version) return fail("Cannot read the library: " + problem.text());
    if (*version < schema::kOldestReadable)
        return fail("The library needs an upgrade. Quit any running Rill first. Open it once in Rill, then retry.");
    if (*version > schema::kVersion) return fail("The library was created by a newer version of Rill.");
    if (!hasLibraryColumns(m_db) || !hasFeedPreferences(m_db) || !hasQueueColumns(m_db) || !hasFilterColumns(m_db))
        return fail("Incompatible library schema.");
    return true;
}

void Store::removeIdleWal(const QString& path) {
    // SQLite keeps its files beside the target of a symbolic link.
    const QString library = QFileInfo(path).canonicalFilePath();
    // A writable close checkpoints the log, so only touch an empty one. A writer
    // that commits and crashes after this check has its committed log
    // checkpointed here, exactly as Rill's next open would recover it.
    const QFileInfo log(library + "-wal");
    if (library.isEmpty() || !log.exists() || log.size() != 0) return;
    // On the last close SQLite removes the log unless it uses PERSIST_WAL.
    inspectWal(library);
}

std::optional<qint64> Store::unreadTotal(qint64 accountId, bool includeHidden) const {
    QSqlQuery q(m_db);
    QString sql = "SELECT count(*) FROM articles a WHERE a.is_read = 0";
    if (!includeHidden) sql += QStringLiteral(" AND ") + kVisible;
    if (accountId) sql += " AND a.feed_id IN (SELECT id FROM feeds WHERE account_id = ?)";
    if (!q.prepare(sql)) return {};
    if (accountId) q.addBindValue(accountId);
    if (!q.exec() || !q.next()) return {};
    return q.value(0).toLongLong();
}

bool Store::open(const QString& path, QString* error) {
    m_openError = OpenError::Unreadable;   // until the schema check says otherwise
    if (!connectDatabase(path, false, error)) return false;
    QSqlQuery q(m_db);
    if (!q.exec("PRAGMA foreign_keys = ON"))
        qCWarning(rillStore) << "PRAGMA foreign_keys failed:" << q.lastError().text();
    // Check the schema before switching to WAL, which rewrites the file header: a library this
    // build refuses must keep every byte.
    const bool ok = initializeSchema(error);
    // Not before the check: a refused file keeps its permissions. The WAL files take over the library's.
    if (ok && path != ":memory:") restrictPermissions(path);
    if (ok && path != ":memory:" && !q.exec("PRAGMA journal_mode = WAL"))
        qCWarning(rillStore) << "PRAGMA journal_mode failed:" << q.lastError().text();
    // The first read in WAL mode creates its files. Have it now: on Windows they take over the folder's permissions
    // instead of the library's.
    if (ok && path != ":memory:" && !q.exec("SELECT 1 FROM sqlite_master LIMIT 1"))
        qCWarning(rillStore) << "opening the WAL failed:" << q.lastError().text();
    // Both return a row. An unfetched result keeps a statement "in progress" on this
    // connection, and Qt's QSQLITE driver then refuses to COMMIT any later transaction.
    q.finish();
    m_readLaterJournal = ok;
    if (!ok) closeUnchanged(m_db, path);
    else if (path != ":memory:") restrictPermissions(path);   // the WAL files
    return ok;
}

bool Store::isOpen() const { return m_db.isOpen(); }

std::optional<qint64> Store::dataVersion() const {
    QSqlQuery q(m_db);
    if (!q.exec("PRAGMA data_version") || !q.next()) return std::nullopt;
    return q.value(0).toLongLong();
}

std::optional<qint64> Store::readConsistently(const std::function<bool(qint64)>& read) const {
    // A window can require several statements. Retry the whole read, bounded
    // so a busy writer cannot keep the UI thread here indefinitely.
    for (int attempt = 0; attempt < 3; ++attempt) {
        const auto version = dataVersion();
        if (!version || !read(*version)) return std::nullopt;
        if (dataVersion() == version) return version;
    }
    return std::nullopt;
}

bool Store::exec(QSqlQuery& query, const char* what) const {
    // SQLite can abort just one statement, leaving earlier writes committable.
    // Some errors can also end the transaction, so issue no further statements.
    if (m_bulkFailed) return false;
    if (runQuery(query, what)) return true;
    if (m_bulkDepth) m_bulkFailed = true;
    return false;
}

bool Store::beginBulk(bool reserveWriter) {
    if (m_bulkFailed) return false;
    if (m_bulkDepth == 0) {
        ++m_bulkSerial;   // rules read in an earlier transaction may be stale
        m_suppliedFeeds.clear();
        QSqlQuery begin(m_db);
        if (!begin.exec(reserveWriter ? "BEGIN IMMEDIATE" : "BEGIN")) {
            qCWarning(rillStore) << "beginBulk failed:" << begin.lastError().text();
            emit bulkWriteFailed();
            return false;
        }
    }
    ++m_bulkDepth;
    return true;
}

bool Store::endBulk(bool success) {
    Q_ASSERT(m_bulkDepth > 0);
    if (!success) m_bulkFailed = true;
    // Read Later changes become sync ops in the transaction that made them.
    if (m_bulkDepth == 1 && !m_bulkFailed && !journalReadLaterChanges()) m_bulkFailed = true;
    // A feed that moved into or out of a folder may be under other rules now.
    if (m_bulkDepth == 1 && !m_bulkFailed && m_pendingFeedsChanged && !refilterMovedFeeds()) m_bulkFailed = true;
    if (--m_bulkDepth > 0) return !m_bulkFailed;
    const bool abort = std::exchange(m_bulkFailed, false);
    const bool committed = !abort && m_db.commit();
    if (!committed) {
        if (!abort) qCWarning(rillStore) << "commit failed:" << m_db.lastError().text();
        m_db.rollback();
    }
    const bool syncResult = std::exchange(m_pendingSyncResult, false);
    const bool feeds = std::exchange(m_pendingFeedsChanged, false);
    const bool articles = std::exchange(m_pendingArticlesChanged, false);
    const auto markedUnread = std::exchange(m_pendingUnread, {});
    const auto flags = std::exchange(m_pendingFlags, {});
    const bool queue = std::exchange(m_pendingQueueChanged, false);
    const bool rules = std::exchange(m_pendingRulesChanged, false);
    const bool tags = std::exchange(m_pendingTagsChanged, false);
    const auto highlighted = std::exchange(m_pendingHighlights, {});
    const auto removedActions = std::exchange(m_removedActions, {});
    const QSet<qint64> feedStates = std::exchange(m_pendingFeedStateChanged, {});
    if (!committed) {
        m_filterSerial = 0;   // the cached rules may describe the rolled-back state
        ++m_writeStamp;       // and so may index choices made inside the batch
        emit bulkWriteFailed();
        return false;
    }
    if (rules) emit filterRulesChanged();
    if (syncResult) emit accountsChanged();
    if (feeds) emit feedsChanged();
    if (tags) emit tagsChanged();       // before articles: a list reloading for a tag finds its row
    for (qint64 articleId : highlighted) emit highlightsChanged(articleId);
    if (articles) emit articlesChanged(markedUnread, flags);
    for (qint64 feedId : feedStates) emit feedStateChanged(feedId);
    if (queue) emit pendingActionsChanged({});
    else if (!removedActions.isEmpty()) emit pendingActionsChanged(removedActions);
    return true;
}

bool Store::inTransaction(const std::function<bool()>& write) {
    if (m_bulkDepth > 0) return write();
    if (!beginBulk(/*reserveWriter=*/true)) return false;
    return endBulk(write());
}

void Store::finishImport() {
    if (!m_importThread) return;
    m_importThread->wait();
    m_importThread = nullptr;
    QSqlQuery(m_db).exec(QStringLiteral("PRAGMA busy_timeout = %1").arg(m_busyTimeout));
    emit importReleased();
}

void Store::publishImport(QObject* context, const std::function<bool()>& current,
                          std::function<QString(Store&)> write, std::function<void(QString)> done) {
    if (publishingImport()) return done("An import is already in progress");
    // A private in-memory library cannot be opened by a second connection.
    const bool memory = m_db.databaseName() == ":memory:";
    auto writer = memory ? nullptr : std::make_unique<Store>();
    auto& db = memory ? *this : *writer;
    if ((!memory && !db.open(m_db.databaseName())) || !db.beginBulk(true))
        return done("Cannot start account import");
    if (!current()) {
        db.endBulk(false);
        return done("Library changed during import. Refresh again.");
    }
    auto publish = [write = std::move(write)](Store& target) {
        auto error = write(target);
        if (!target.endBulk(error.isEmpty()) && error.isEmpty()) error = "Cannot commit account import";
        return error;
    };
    if (memory) return done(publish(db));

    // No active queries cross the thread boundary. Move the reserved connection,
    // keeping the lock from the freshness check through the final commit.
    connect(&db, &Store::accountsChanged, this, &Store::accountsChanged);
    connect(&db, &Store::feedsChanged, this, &Store::feedsChanged);
    connect(&db, &Store::articlesChanged, this, &Store::articlesChanged);
    connect(&db, &Store::pendingActionsChanged, this, &Store::pendingActionsChanged);
    connect(&db, &Store::filterRulesChanged, this, &Store::filterRulesChanged);
    auto error = std::make_shared<QString>();
    auto* thread = QThread::create([target = writer.get(), publish = std::move(publish), error] {
        std::unique_ptr<Store> owner(target);
        *error = publish(*target);
    });
    if (!db.m_db.moveToThread(thread)) {
        delete thread;
        db.endBulk(false);
        return done("Cannot start account import worker");
    }
    writer.release()->moveToThread(thread);
    // Synchronous operations that require an immediate result must return
    // their normal failure to the caller instead of freezing behind our own
    // writer. Restore the connection's timeout before draining queued edits.
    QSqlQuery timeout(m_db);
    if (timeout.exec("PRAGMA busy_timeout") && timeout.next()) {
        m_busyTimeout = timeout.value(0).toInt();
        timeout.finish();
        timeout.exec("PRAGMA busy_timeout = 0");
    }
    m_importThread = thread;
    thread->setParent(this); // QThread::create joins during shutdown.
    // Drain UI edits after either commit or rollback, before the next account.
    connect(thread, &QThread::finished, this, [this, thread] {
        if (m_importThread == thread) finishImport();
    });
    connect(thread, &QThread::finished, context, [done = std::move(done), error] { done(*error); });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void Store::signalFeedsChanged() {
    ++m_writeStamp;
    m_filterSerial = 0;   // a limited rule may cover other feeds now
    if (m_bulkDepth > 0) { m_pendingFeedsChanged = true; return; }
    emit feedsChanged();
}

void Store::signalArticlesChanged(qint64 markedUnread, qint64 flagId) {
    ++m_writeStamp;
    // A structural change anywhere in a bulk invalidates the narrow hint.
    if (!flagId) m_pendingFlags.clear();
    else if (!m_pendingArticlesChanged || !m_pendingFlags.isEmpty()) m_pendingFlags.insert(flagId);
    if (markedUnread) m_pendingUnread.insert(markedUnread);
    if (m_bulkDepth > 0) { m_pendingArticlesChanged = true; return; }
    emit articlesChanged(std::exchange(m_pendingUnread, {}), std::exchange(m_pendingFlags, {}));
}

void Store::signalFeedStateChanged(qint64 feedId) {
    if (m_bulkDepth > 0) { m_pendingFeedStateChanged.insert(feedId); return; }
    emit feedStateChanged(feedId);
}

void Store::signalTagsChanged() {
    if (m_bulkDepth > 0) { m_pendingTagsChanged = true; return; }
    emit tagsChanged();
}

void Store::signalHighlightsChanged(qint64 articleId) {
    if (m_bulkDepth > 0) { m_pendingHighlights.insert(articleId); return; }
    emit highlightsChanged(articleId);
}

void Store::signalPendingActionsChanged() {
    if (m_bulkDepth > 0) { m_pendingQueueChanged = true; return; }
    emit pendingActionsChanged({});
}

bool Store::outdated() const { return schemaVersion() < schema::kVersion; }

int Store::schemaVersion() const {
    QSqlQuery q(m_db);
    if (!q.exec("SELECT version FROM schema_version") || !q.next()) return 0;
    return q.value(0).toInt();
}

bool Store::initializeSchema(QString* error) {
    QSqlQuery q(m_db);
    const auto fail = [&](const QString& message) {
        if (error) *error = message;
        return false;
    };
    const auto refuse = [&](OpenError kind, const QString& message) {
        m_openError = kind;
        return fail(message);
    };
    if (!q.exec("BEGIN IMMEDIATE")) return fail(q.lastError().text());
    auto rollback = qScopeGuard([&] { m_db.rollback(); });
    if (!q.exec("SELECT 1 FROM sqlite_master WHERE type='table' AND name='schema_version'"))
        return fail(q.lastError().text());
    const bool exists = q.next();
    q.finish();
    const int version = exists ? schemaVersion() : 1;
    if (exists) {
        // Old development builds also used version 1. Check both feature sets
        // before any writes, including when opening a sibling branch's database.
        if (version > schema::kVersion)
            return refuse(OpenError::Newer, QStringLiteral("The library was created by a newer version of Rill."));
        if (version < 1 || !hasLibraryColumns(m_db))
            return refuse(OpenError::Incompatible, QStringLiteral("Incompatible development database. Keep it as a backup and use a new --db path."));
    } else {
        for (const QString& stmt : splitStatements(QString::fromUtf8(schema::kSchema))) {
            if (!q.exec(stmt)) return fail(q.lastError().text());
        }
    }
    if (version == 1) {
        for (const auto& stmt : splitStatements(QString::fromUtf8(schema::kUpgradeToV2)))
            if (!q.exec(stmt)) return fail(q.lastError().text());
    }
    if (version < 3) {
        for (const auto& stmt : splitStatements(QString::fromUtf8(schema::kUpgradeToV3)))
            if (!q.exec(stmt)) return fail(q.lastError().text());
    }
    if (version < 4) {
        for (const auto& stmt : splitStatements(QString::fromUtf8(schema::kUpgradeToV4)))
            if (!q.exec(stmt)) return fail(q.lastError().text());
    }
    if (version < 5) {
        for (const auto& stmt : splitStatements(QString::fromUtf8(schema::kUpgradeToV5)))
            if (!q.exec(stmt)) return fail(q.lastError().text());
    }
    if (version < 6) {
        for (const auto& stmt : splitStatements(QString::fromUtf8(schema::kUpgradeToV6)))
            if (!q.exec(stmt)) return fail(q.lastError().text());
    }
    if (version < 7) {
        for (const auto& stmt : splitStatements(QString::fromUtf8(schema::kUpgradeToV7)))
            if (!q.exec(stmt)) return fail(q.lastError().text());
    }
    if (version < 8) {
        for (const auto& stmt : splitStatements(QString::fromUtf8(schema::kUpgradeToV8)))
            if (!q.exec(stmt)) return fail(q.lastError().text());
    }
    if (version < 9) {
        for (const auto& stmt : splitStatements(QString::fromUtf8(schema::kUpgradeToV9)))
            if (!q.exec(stmt)) return fail(q.lastError().text());
    }
    if (!hasFeedPreferences(m_db))
        return refuse(OpenError::Incompatible, QStringLiteral("Incompatible feed preferences. Keep the original database as a backup."));
    if (version < 10) {
        for (const auto& stmt : splitStatements(QString::fromUtf8(schema::kUpgradeToV10)))
            if (!q.exec(stmt)) return fail(q.lastError().text());
    }
    if (version < 11) {
        for (const auto& stmt : splitStatements(QString::fromUtf8(schema::kUpgradeToV11)))
            if (!q.exec(stmt)) return fail(q.lastError().text());
    }
    if (version < 12) {
        for (const auto& stmt : splitStatements(QString::fromUtf8(schema::kUpgradeToV12)))
            if (!q.exec(stmt)) return fail(q.lastError().text());
    }
    if (!hasFilterColumns(m_db) || !hasRuleActions(m_db))
        return refuse(OpenError::Incompatible, QStringLiteral("Incompatible article rules. Keep the original database as a backup."));
    if (!hasTagTables(m_db))
        return refuse(OpenError::Incompatible, QStringLiteral("Incompatible Read Later tags. Keep the original database as a backup."));
    if (!hasHighlightTable(m_db))
        return refuse(OpenError::Incompatible, QStringLiteral("Incompatible highlights. Keep the original database as a backup."));
    if (!hasReadLaterSyncTables(m_db))
        return refuse(OpenError::Incompatible, QStringLiteral("Incompatible Read Later sync. Keep the original database as a backup."));
    if (schemaVersion() != schema::kVersion || !hasQueueColumns(m_db))
        return refuse(OpenError::Incompatible, QStringLiteral("Incompatible action queue. Keep the original database as a backup."));
    q.finish();
    if (!m_db.commit()) return fail(m_db.lastError().text());
    rollback.dismiss();
    m_openError = OpenError::None;
    return true;
}

// ---- accounts ----------------------------------------------------------

namespace {
// New providers must define a stable identity here before Store will save them.
// Compare legacy rows on read so even libraries with duplicates need no migration.
using AccountIdentity = std::tuple<QString, QString, QString>;
std::optional<AccountIdentity> accountIdentity(const AccountRecord& a) {
    if (a.kind == "local" || a.kind == "readlater") return AccountIdentity{a.kind, {}, {}};
    QString user;
    if (a.kind == "freshrss") user = a.username.trimmed();
    else if (a.kind == "miniflux") {
        const auto id = a.username.toLongLong();
        if (id <= 0) return {};
        user = QString::number(id);
    } else return {};
    const auto endpoint = accountEndpoint(a.endpoint, a.kind == "freshrss");
    if (user.isEmpty() || endpoint.isEmpty()) return {};
    return AccountIdentity{a.kind, endpoint, user};
}
}

qint64 Store::matchingAccount(const AccountRecord& a) const {
    const auto identity = accountIdentity(a);
    if (!identity) return 0;
    QSqlQuery q(m_db);
    q.prepare("SELECT id, endpoint, username FROM accounts WHERE kind=? ORDER BY id");
    q.addBindValue(a.kind);
    if (!exec(q, "matchingAccount")) return 0;
    AccountRecord existing;
    existing.kind = a.kind;
    while (q.next()) {
        // An address saved with credentials names the same server as the one setup asks for now.
        QUrl endpoint(q.value(1).toString());
        endpoint.setUserInfo({});
        existing.endpoint = endpoint.toString(QUrl::FullyEncoded);
        existing.username = q.value(2).toString();
        if (accountIdentity(existing) == identity) return q.value(0).toLongLong();
    }
    if (q.lastError().isValid() && m_bulkDepth) m_bulkFailed = true;
    return 0;
}

qint64 Store::addAccount(const AccountRecord& a, qint64* duplicate) {
    if (duplicate) *duplicate = 0;
    if (!accountIdentity(a) || !beginBulk(/*reserveWriter=*/true)) return 0;
    const auto existing = matchingAccount(a);
    const auto id = existing ? 0 : insertAccount(a);
    if (!endBulk()) return 0;
    if (duplicate) *duplicate = existing;
    return id;
}

qint64 Store::insertAccount(const AccountRecord& a) {
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO accounts(kind, name, endpoint, username, auth_token, mark_read_on_scroll, last_sync_at, last_error) "
              "VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
    q.addBindValue(a.kind); q.addBindValue(a.name); q.addBindValue(nullIfEmpty(a.endpoint));
    q.addBindValue(nullIfEmpty(a.username)); q.addBindValue(nullIfEmpty(a.authToken));
    q.addBindValue(a.markReadOnScroll ? 1 : 0); q.addBindValue(a.lastSyncAt); q.addBindValue(nullIfEmpty(a.lastError));
    if (!exec(q, "addAccount")) return 0;
    signalFeedsChanged();
    if (m_bulkDepth) m_pendingSyncResult = true;
    else emit accountsChanged();
    return q.lastInsertId().toLongLong();
}

QList<AccountRecord> Store::accounts() const {
    QList<AccountRecord> out;
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM accounts ORDER BY id");
    exec(q, "accounts");
    while (q.next()) out.append(accountFrom(q));
    return out;
}

std::optional<AccountRecord> Store::account(qint64 id) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM accounts WHERE id = ?");
    q.addBindValue(id);
    if (exec(q, "account") && q.next()) return accountFrom(q);
    return std::nullopt;
}

std::optional<AccountRecord> Store::accountByKind(const QString& kind) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM accounts WHERE kind = ? ORDER BY id LIMIT 1");
    q.addBindValue(kind);
    if (exec(q, "accountByKind") && q.next()) return accountFrom(q);
    return std::nullopt;
}

void Store::updateAccount(const AccountRecord& a) {
    QSqlQuery q(m_db);
    // Identity is immutable. Credentials have their own compare-and-swap path.
    q.prepare("UPDATE accounts SET name=?, mark_read_on_scroll=?, last_sync_at=?, last_error=? WHERE id=?");
    q.addBindValue(a.name);
    q.addBindValue(a.markReadOnScroll ? 1 : 0); q.addBindValue(a.lastSyncAt); q.addBindValue(nullIfEmpty(a.lastError));
    q.addBindValue(a.id);
    if (exec(q, "updateAccount")) emit accountsChanged();
}

bool Store::setAccountSyncResult(qint64 id, std::optional<qint64> lastSyncAt, const QString& error) {
    if (!beginBulk()) return false;
    QSqlQuery q(m_db);
    if (lastSyncAt) {
        // A complete sync ends the backlog of a server's feeds: the first one that of every feed,
        // a later one that of each feed whose first articles it brought. Local feeds are fetched one
        // by one, so writeArticles ends theirs.
        q.prepare("UPDATE feeds SET backlog_revision = address_revision WHERE account_id = ? "
                  "AND COALESCE(backlog_revision, -1) < 0 AND EXISTS (SELECT 1 FROM accounts ac "
                  "WHERE ac.id = feeds.account_id AND ac.kind NOT IN ('local', 'readlater') "
                  "AND (COALESCE(ac.last_sync_at, 0) = 0 OR feeds.backlog_revision = -1))");
        q.addBindValue(id);
        if (!exec(q, "setAccountSyncResult/backlog")) return endBulk(false);
    }
    q.prepare(lastSyncAt ? "UPDATE accounts SET last_sync_at = ?, last_error = ? WHERE id = ?"
                         : "UPDATE accounts SET last_error = ? WHERE id = ?");
    if (lastSyncAt) q.addBindValue(*lastSyncAt);
    q.addBindValue(nullIfEmpty(error));
    q.addBindValue(id);
    if (!exec(q, "setAccountSyncResult") || q.numRowsAffected() != 1) return endBulk(false);
    m_pendingSyncResult = true;
    return endBulk();
}

void Store::setAccountAuthToken(qint64 id, const QString& token) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE accounts SET auth_token = ? WHERE id = ?");
    q.addBindValue(nullIfEmpty(token)); q.addBindValue(id);
    if (exec(q, "setAccountAuthToken")) emit accountsChanged();
}

bool Store::setAccountMarkReadOnScroll(qint64 id, bool on) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE accounts SET mark_read_on_scroll = ? WHERE id = ?");
    q.addBindValue(on ? 1 : 0); q.addBindValue(id);
    if (!exec(q, "setAccountMarkReadOnScroll") || !q.numRowsAffected()) return false;
    emit accountsChanged();
    return true;
}

bool Store::replaceCredential(const AccountRecord& previous, const QString& reference) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE accounts SET auth_token=?, last_error=NULL WHERE id=? AND kind=? AND endpoint=? "
              "AND username=? AND auth_token IS ?");
    q.addBindValue(reference);
    q.addBindValue(previous.id);
    q.addBindValue(previous.kind);
    q.addBindValue(previous.endpoint);
    q.addBindValue(previous.username);
    q.addBindValue(nullIfEmpty(previous.authToken));
    if (!exec(q, "replaceCredential") || q.numRowsAffected() != 1) return false;
    emit accountsChanged();
    return true;
}

bool Store::removeAccount(qint64 id, const std::optional<QString>& expectedToken) {
    const int rules = filterRuleCount();
    QSqlQuery q(m_db);
    q.prepare(expectedToken ? "DELETE FROM accounts WHERE id = ? AND auth_token IS ?" : "DELETE FROM accounts WHERE id = ?");
    q.addBindValue(id);
    if (expectedToken) q.addBindValue(nullIfEmpty(*expectedToken));
    if (!exec(q, "removeAccount") || q.numRowsAffected() != 1) return false;
    signalFeedsChanged();
    if (filterRuleCount() != rules) {   // those limited to it went with it
        if (m_bulkDepth) m_pendingRulesChanged = true;
        else emit filterRulesChanged();
    }
    signalArticlesChanged();
    emit accountsChanged();
    signalPendingActionsChanged();
    return true;
}

// ---- folders -----------------------------------------------------------

// Follow only local ancestors in this account. A legal destination must reach a root
// without passing through the moved folder, leaving room for its deepest child.
bool Store::validParent(qint64 accountId, qint64 parentId, qint64 movingId, int height) const {
    QSqlQuery q(m_db);
    q.prepare("WITH RECURSIVE ancestors(id, account_id, depth) AS ("
              " SELECT ?, id, 1 FROM accounts WHERE id = ? AND kind = 'local'"
              " UNION ALL SELECT f.parent_id, f.account_id, a.depth + 1 FROM ancestors a"
              " JOIN folders f ON f.id = a.id AND f.account_id = a.account_id"
              " WHERE f.remote_id IS NULL AND f.id != ? AND a.depth <= ?)"
              " SELECT 1 FROM ancestors WHERE id IS NULL");
    q.addBindValue(parentId); q.addBindValue(accountId); q.addBindValue(movingId); q.addBindValue(kMaxFolderDepth - height);
    return exec(q, "validParent") && q.next();
}

qint64 Store::upsertFolder(const FolderRecord& f) {
    // Wait for any concurrent move before checking whether a new child fits.
    if (!f.parentId || m_bulkDepth) return findOrInsertFolder(f);
    if (!beginBulk(/*reserveWriter=*/true)) return 0;
    const auto id = findOrInsertFolder(f);
    return endBulk(id != 0) ? id : 0;
}

qint64 Store::findOrInsertFolder(const FolderRecord& f) {
    if (f.parentId && (!f.remoteId.isEmpty() || !validParent(f.accountId, *f.parentId, 0, 1))) return 0;
    QSqlQuery find(m_db);
    if (!f.remoteId.isEmpty()) {
        find.prepare("SELECT id FROM folders WHERE account_id = ? AND remote_id = ?");
        find.addBindValue(f.accountId); find.addBindValue(f.remoteId);
    } else {
        find.prepare("SELECT id FROM folders WHERE account_id = ? AND parent_id IS ? AND remote_id IS NULL AND title = ? "
                     "ORDER BY id LIMIT 1");
        find.addBindValue(f.accountId); find.addBindValue(optId(f.parentId)); find.addBindValue(notNullText(f.title));
    }
    if (!exec(find, "upsertFolder/find")) return 0;
    if (find.next()) {
        const qint64 id = find.value(0).toLongLong();
        find.finish();
        // Unchanged rows stay quiet: reconcile upserts every folder on every sync, and each
        // feedsChanged resets the sidebar, accounts and article list models.
        QSqlQuery q(m_db);
        q.prepare("UPDATE folders SET title = ?, sort_order = ? WHERE id = ? AND (title IS NOT ? OR sort_order IS NOT ?)");
        q.addBindValue(notNullText(f.title)); q.addBindValue(f.sortOrder); q.addBindValue(id);
        q.addBindValue(notNullText(f.title)); q.addBindValue(f.sortOrder);
        if (!exec(q, "updateFolder")) return 0;
        if (q.numRowsAffected() > 0) signalFeedsChanged();
        return id;
    }
    return insertFolder(f);
}

qint64 Store::insertFolder(const FolderRecord& f) {
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO folders(account_id, remote_id, title, sort_order, parent_id) VALUES (?, ?, ?, ?, ?)");
    q.addBindValue(f.accountId); q.addBindValue(nullIfEmpty(f.remoteId)); q.addBindValue(notNullText(f.title));
    q.addBindValue(f.sortOrder); q.addBindValue(optId(f.parentId));
    if (!exec(q, "insertFolder")) return 0;
    signalFeedsChanged();
    return q.lastInsertId().toLongLong();
}

// Keep the account in both joins, including for databases with a stale feed assignment.
static const QString folderTree = QStringLiteral(
    "WITH RECURSIVE tree(id, account_id, depth) AS ("
    " SELECT id, account_id, 1 FROM folders WHERE id = ?"
    " UNION ALL SELECT f.id, f.account_id, t.depth + 1 FROM tree t"
    " JOIN folders f ON f.account_id = t.account_id AND f.parent_id = t.id"
    " WHERE t.depth < %1) ").arg(kMaxFolderDepth);
static const QString folderFeeds = folderTree + QStringLiteral(
    "SELECT f.id FROM tree t JOIN feeds f ON f.account_id = t.account_id AND f.folder_id = t.id");

QSet<qint64> Store::folderFeedIds(qint64 folderId, bool* ok) const {
    if (ok) *ok = false;
    QSet<qint64> ids;
    QSqlQuery q(m_db);
    q.prepare(folderFeeds);
    q.addBindValue(folderId);
    if (!exec(q, "folderFeedIds")) return {};
    while (q.next()) ids.insert(q.value(0).toLongLong());
    if (q.lastError().isValid()) return {};
    if (ok) *ok = true;
    return ids;
}

std::optional<FolderRecord> Store::folder(qint64 id) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM folders WHERE id = ?");
    q.addBindValue(id);
    if (exec(q, "folder") && q.next()) return folderFrom(q);
    return std::nullopt;
}

bool Store::setFolderRemoteId(qint64 id, const QString& remoteId) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE folders SET remote_id = ? WHERE id = ? AND remote_id IS NOT NULL");
    q.addBindValue(remoteId); q.addBindValue(id);
    return exec(q, "setFolderRemoteId") && q.numRowsAffected() == 1;
}

bool Store::moveFolder(qint64 id, std::optional<qint64> parentId, const QString& newTitle) {
    // Reserve the writer before reading either side of the move. An enclosing bulk
    // transaction already keeps the reads and the update in the same snapshot.
    return inTransaction([&] { return writeFolderMove(id, parentId, newTitle); });
}

bool Store::writeFolderMove(qint64 id, std::optional<qint64> parentId, const QString& newTitle) {
    QSqlQuery q(m_db);
    q.prepare(folderTree + "SELECT f.account_id, f.parent_id, (SELECT MAX(depth) FROM tree) "
              "FROM folders f JOIN accounts a ON a.id = f.account_id "
              "WHERE f.id = ? AND f.remote_id IS NULL AND a.kind = 'local'");
    q.addBindValue(id); q.addBindValue(id);
    if (!exec(q, "moveFolder/find") || !q.next()) return false;
    const auto accountId = q.value(0).toLongLong();
    const auto oldParent = q.value(1);
    const int height = q.value(2).toInt();
    q.finish();
    if (parentId && !validParent(accountId, *parentId, id, height)) return false;
    if (newTitle.isNull() && (parentId ? oldParent.toLongLong() == *parentId : oldParent.isNull())) return true;
    q.prepare("UPDATE folders SET parent_id = ?, title = COALESCE(?, title), "
              "sort_order = CASE WHEN parent_id IS ? THEN sort_order ELSE 0 END WHERE id = ? AND account_id = ?");
    q.addBindValue(optId(parentId)); q.addBindValue(newTitle); q.addBindValue(optId(parentId));
    q.addBindValue(id); q.addBindValue(accountId);
    if (!exec(q, "moveFolder") || q.numRowsAffected() != 1) return false;
    signalFeedsChanged();
    return true;
}

// Match subscriptions(): a legacy foreign folder is displayed at root.
static const QString ownedFolder = QStringLiteral(
    "(SELECT id FROM folders WHERE id=feeds.folder_id AND account_id=feeds.account_id)");

// Use the same ancestry and depth checks for the preview and again inside the
// write transaction. A feed has height zero, so it fits in the deepest folder.
bool Store::canReparent(const SubscriptionMove& move) const {
    const auto account = this->account(move.accountId);
    if (!account || account->kind != "local") return false;
    if (move.anchor) {
        // The target may have moved since this sidebar was built.
        const auto key = *move.anchor;
        if (key == move.item) return false;
        QSqlQuery q(m_db);
        if (key.kind == ViewKind::Feed)
            q.prepare("SELECT " + ownedFolder + " FROM feeds WHERE account_id=? AND id=?");
        else if (key.kind == ViewKind::Folder)
            q.prepare("SELECT parent_id FROM folders WHERE account_id=? AND id=?");
        else return false;
        q.addBindValue(move.accountId); q.addBindValue(key.id);
        if (!exec(q, "canReparent/target") || !q.next() || q.value(0).toLongLong() != move.parentId) return false;
    }
    if (move.item.kind == ViewKind::Feed) {
        const auto f = feed(move.item.id);
        if (!f || f->accountId != move.accountId || !f->remoteId.isEmpty()) return false;
        if (move.parentId && !validParent(move.accountId, move.parentId, 0, 0)) return false;
        return true;
    }
    if (move.item.kind != ViewKind::Folder) return false;
    const auto f = folder(move.item.id);
    if (!f || f->accountId != move.accountId || !f->remoteId.isEmpty()) return false;
    // Imported names can repeat. Moving within the same parent must still
    // work, but an interactive move must not create a new collision.
    if (f->parentId.value_or(0) != move.parentId) {
        QSqlQuery sibling(m_db);
        sibling.prepare("SELECT COUNT(*) FROM folders WHERE account_id = ? AND parent_id IS ? "
                        "AND remote_id IS NULL AND title = ? AND id != ?");
        sibling.addBindValue(move.accountId);
        sibling.addBindValue(move.parentId ? QVariant(move.parentId) : QVariant());
        sibling.addBindValue(f->title); sibling.addBindValue(f->id);
        if (!exec(sibling, "canReparent/name") || !sibling.next() || sibling.value(0).toInt()) return false;
    }
    if (move.parentId) {
        QSqlQuery q(m_db);
        q.prepare(folderTree + "SELECT MAX(depth) FROM tree");
        q.addBindValue(f->id);
        if (!exec(q, "canReparent") || !q.next() ||
            !validParent(move.accountId, move.parentId, f->id, q.value(0).toInt())) return false;
    }
    return true;
}

bool Store::reorderSubscription(const SubscriptionMove& move) {
    if (!beginBulk(/*reserveWriter=*/true)) return false;
    const bool ok = canReparent(move) && writeSiblingOrder(move);
    if (ok) signalFeedsChanged();
    return endBulk(ok);
}

// Only the destination needs new ranks. Gaps left at the old parent do
// not change its order. Read every sibling, including filtered rows.
bool Store::writeSiblingOrder(const SubscriptionMove& move) {
    QSqlQuery q(m_db);
    const auto accountId = move.accountId;
    const QVariant parentId = move.parentId ? QVariant(move.parentId) : QVariant();
    const auto parentColumn = move.parentId ? QStringLiteral("folder_id") : ownedFolder;
    q.prepare("SELECT 0 AS is_feed, id, sort_order, NULL AS name FROM folders WHERE account_id = ? AND parent_id IS ? "
              "UNION ALL SELECT 1, id, sort_order, title FROM feeds WHERE account_id = ? AND " + parentColumn + " IS ? "
              "ORDER BY sort_order, is_feed, name COLLATE NOCASE, id");
    q.addBindValue(accountId); q.addBindValue(parentId);
    q.addBindValue(accountId); q.addBindValue(parentId);
    if (!exec(q, "reorder/siblings")) return false;
    QList<SubscriptionKey> siblings;
    while (q.next()) {
        SubscriptionKey key{q.value(0).toBool() ? ViewKind::Feed : ViewKind::Folder, q.value(1).toLongLong()};
        if (key != move.item) siblings.append(key);
    }
    if (q.lastError().isValid()) return false;
    q.finish();

    auto pos = siblings.size();
    if (move.anchor) {
        pos = siblings.indexOf(*move.anchor);
        if (pos < 0) return false; // target moved or disappeared
        if (move.after) ++pos;
    }
    siblings.insert(pos, move.item);

    // New subscriptions default to zero and follow the manually ordered set.
    QSqlQuery folders(m_db), feeds(m_db);
    folders.prepare("UPDATE folders SET parent_id = ?, sort_order = ? WHERE account_id = ? AND id = ?");
    feeds.prepare("UPDATE feeds SET folder_id = ?, sort_order = ? WHERE account_id = ? AND id = ?");
    int position = -siblings.size();
    for (const auto& key : std::as_const(siblings)) {
        auto& update = key.kind == ViewKind::Folder ? folders : feeds;
        update.bindValue(0, parentId); update.bindValue(1, position++);
        update.bindValue(2, accountId); update.bindValue(3, key.id);
        if (!exec(update, "reorder/write") || update.numRowsAffected() != 1) return false;
    }
    return true;
}

QList<FolderRecord> Store::folders(qint64 accountId, bool* ok) const {
    if (ok) *ok = false;
    QList<FolderRecord> out;
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM folders WHERE account_id = ? ORDER BY sort_order, id");
    q.addBindValue(accountId);
    if (!exec(q, "folders")) return {};
    while (q.next()) out.append(folderFrom(q));
    if (ok) *ok = !q.lastError().isValid();
    return out;
}

SubscriptionTree Store::subscriptions(qint64 accountId, bool* ok) const {
    SubscriptionTree tree;
    QSet<qint64> ids;
    bool foldersRead = false, feedsRead = false;
    for (const auto& folder : folders(accountId, &foldersRead)) {
        tree.folders[folder.parentId.value_or(0)].append(folder);
        ids.insert(folder.id);
    }
    for (const auto& feed : feeds(accountId, &feedsRead)) {
        const auto parent = feed.folderId.value_or(0);
        tree.feeds[ids.contains(parent) ? parent : 0].append(feed);
    }
    if (ok) *ok = foldersRead && feedsRead;
    return tree;
}

// A mark_all_read scope names its feed or folder by id ("feed:<id>|<cutoff>"). Once that row is gone the
// action can never be pushed, and while queued it holds back applyRemoteState's read pass for that scope.
int Store::removeScopedActions(const QString& scope) {
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM pending_actions WHERE action = 'mark_all_read' AND (scope = ? OR scope LIKE ?)");
    q.addBindValue(scope); q.addBindValue(scope + "|%");
    return exec(q, "removeScopedActions") ? q.numRowsAffected() : 0;
}

bool Store::removeFolder(qint64 id) {
    // Promotion, deletion and cleanup must also roll back together when this
    // is a standalone editor action outside a sync transaction.
    if (!beginBulk(/*reserveWriter=*/true)) return false;
    const auto f = folder(id);
    if (!f) return endBulk(false);
    QSqlQuery q(m_db);
    for (const auto* sql : {"UPDATE folders SET parent_id = ?, sort_order = 0 WHERE account_id = ? AND parent_id = ?",
                            "UPDATE feeds SET folder_id = ?, sort_order = 0 WHERE account_id = ? AND folder_id = ?"}) {
        q.prepare(sql);
        q.addBindValue(optId(f->parentId)); q.addBindValue(f->accountId); q.addBindValue(id);
        if (!exec(q, "removeFolder/promote")) return endBulk(false);
    }
    const int rules = filterRuleCount();
    q.prepare("DELETE FROM folders WHERE id = ?");
    q.addBindValue(id);
    if (!exec(q, "removeFolder") || q.numRowsAffected() != 1) return endBulk(false);
    if (filterRuleCount() != rules) m_pendingRulesChanged = true;   // those limited to it went with it
    if (removeScopedActions(QStringLiteral("folder:%1").arg(id)) > 0) signalPendingActionsChanged();
    signalFeedsChanged();
    return endBulk();
}

// ---- feeds -------------------------------------------------------------

static bool ownsFolder(const QSqlDatabase& db, const FeedRecord& feed) {
    if (!feed.folderId) return true;
    QSqlQuery q(db);
    q.prepare("SELECT 1 FROM folders WHERE id = ? AND account_id = ?");
    q.addBindValue(*feed.folderId); q.addBindValue(feed.accountId);
    return runQuery(q, "ownsFolder") && q.next();
}

qint64 Store::upsertFeed(const FeedRecord& f) {
    qint64 id = 0;
    return inTransaction([&] { return (id = writeSubscription(f)) != 0; }) ? id : 0;
}

qint64 Store::writeSubscription(const FeedRecord& f) {
    if (!ownsFolder(m_db, f)) return 0;
    const auto findId = [this](const char* sql, qint64 accountId, const QString& key) -> qint64 {
        QSqlQuery q(m_db);
        q.prepare(sql);
        q.addBindValue(accountId); q.addBindValue(key);
        return exec(q, "upsertFeed/find") && q.next() ? q.value(0).toLongLong() : 0;
    };
    // A remote feed keeps its id when its URL changes: matching on url alone would insert a new row
    // and leave reconcile to delete the old one, cascading away starred and unread articles that
    // incremental sync never brings back.
    qint64 id = f.remoteId.isEmpty() ? 0 : findId("SELECT id FROM feeds WHERE account_id = ? AND remote_id = ?", f.accountId, f.remoteId);
    if (id == 0) id = findId("SELECT id FROM feeds WHERE account_id = ? AND url = ?", f.accountId, f.url);
    if (id != 0) {
        const QVariantList values{optId(f.folderId), nullIfEmpty(f.remoteId), f.url, nullIfEmpty(f.siteUrl), notNullText(f.title), f.sortOrder};
        QSqlQuery q(m_db);
        // Another website has another icon. A page of the same host can have its own too.
        // A replacement stream under the same address brings its articles again, as a new backlog.
        q.prepare("UPDATE feeds SET backlog_revision = CASE WHEN remote_id IS NULL OR remote_id IS ? THEN backlog_revision END, "
                  "icon_path = CASE WHEN site_url IS ? THEN icon_path END, "
                  "folder_id = ?, remote_id = ?, url = ?, site_url = ?, title = ?, sort_order = ? WHERE id = ? AND "
                  "(folder_id IS NOT ? OR remote_id IS NOT ? OR url IS NOT ? OR site_url IS NOT ? OR title IS NOT ? OR sort_order IS NOT ?)");
        q.addBindValue(nullIfEmpty(f.remoteId));
        q.addBindValue(nullIfEmpty(f.siteUrl));
        for (const auto& v : values) q.addBindValue(v);
        q.addBindValue(id);
        for (const auto& v : values) q.addBindValue(v);
        if (!exec(q, "upsertFeed/update")) return 0;
        if (q.numRowsAffected() > 0) signalFeedsChanged();
        return id;
    }
    id = insertFeedRow(f);
    if (id) signalFeedsChanged();
    return id;
}

qint64 Store::insertFeedRow(const FeedRecord& f) {
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO feeds(account_id, folder_id, remote_id, url, site_url, title, icon_path, reading_mode, sort_order, etag, last_modified, resolved_url_hash) "
              "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    q.addBindValue(f.accountId); q.addBindValue(optId(f.folderId)); q.addBindValue(nullIfEmpty(f.remoteId));
    q.addBindValue(f.url); q.addBindValue(nullIfEmpty(f.siteUrl)); q.addBindValue(notNullText(f.title));
    q.addBindValue(nullIfEmpty(f.iconPath)); q.addBindValue(static_cast<int>(f.readingMode)); q.addBindValue(f.sortOrder);
    q.addBindValue(nullIfEmpty(f.etag)); q.addBindValue(nullIfEmpty(f.lastModified));
    q.addBindValue(f.resolvedUrlHash);
    if (!exec(q, "upsertFeed/insert") || q.numRowsAffected() != 1) return 0;
    return q.lastInsertId().toLongLong();
}

int Store::subscriptionCount(qint64 accountId) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT COUNT(*) FROM feeds WHERE account_id = ?");
    q.addBindValue(accountId);
    return exec(q, "subscriptionCount") && q.next() ? q.value(0).toInt() : -1;
}

QList<FeedRecord> Store::feeds(std::optional<qint64> accountId, bool* ok) const {
    if (ok) *ok = false;
    QList<FeedRecord> out;
    QSqlQuery q(m_db);
    if (accountId) {
        q.prepare("SELECT * FROM feeds WHERE account_id = ? ORDER BY sort_order, title COLLATE NOCASE, id");
        q.addBindValue(*accountId);
    } else {
        q.prepare("SELECT * FROM feeds ORDER BY account_id, sort_order, title COLLATE NOCASE, id");
    }
    if (!exec(q, "feeds")) return {};
    while (q.next()) out.append(feedFrom(q));
    if (ok) *ok = !q.lastError().isValid();
    return out;
}

std::optional<QList<FeedRecord>> Store::feedSummaries(qint64 accountId) const {
    // As in the sidebar, a stale or foreign parent means a root subscription.
    QString sql = "SELECT f.id, f.account_id, d.id, f.title, f.url FROM feeds f "
                  "LEFT JOIN folders d ON d.id = f.folder_id AND d.account_id = f.account_id ";
    if (accountId) sql += "WHERE f.account_id = ? ";
    sql += "ORDER BY f.account_id, f.sort_order, f.title COLLATE NOCASE, f.id";
    QSqlQuery q(m_db);
    if (!q.prepare(sql)) return {};
    if (accountId) q.addBindValue(accountId);
    if (!q.exec()) return {};
    QList<FeedRecord> rows;
    while (q.next()) {
        FeedRecord f;
        f.id = q.value(0).toLongLong();
        f.accountId = q.value(1).toLongLong();
        if (!q.value(2).isNull()) f.folderId = q.value(2).toLongLong();
        f.title = q.value(3).toString();
        f.url = q.value(4).toString();
        rows.append(f);
    }
    if (q.lastError().isValid()) return {};
    return rows;
}

std::optional<QList<FolderRecord>> Store::folderSummaries(qint64 accountId) const {
    // As in the sidebar, a stale or foreign parent means a root folder.
    QString sql = "SELECT d.id, d.account_id, p.id, d.title FROM folders d "
                  "LEFT JOIN folders p ON p.id = d.parent_id AND p.account_id = d.account_id ";
    if (accountId) sql += "WHERE d.account_id = ? ";
    sql += "ORDER BY d.account_id, d.sort_order, d.id";
    QSqlQuery q(m_db);
    if (!q.prepare(sql)) return {};
    if (accountId) q.addBindValue(accountId);
    if (!q.exec()) return {};
    QList<FolderRecord> rows;
    while (q.next()) {
        FolderRecord f;
        f.id = q.value(0).toLongLong();
        f.accountId = q.value(1).toLongLong();
        if (!q.value(2).isNull()) f.parentId = q.value(2).toLongLong();
        f.title = q.value(3).toString();
        rows.append(f);
    }
    if (q.lastError().isValid()) return {};
    return rows;
}

std::optional<QList<AccountRecord>> Store::accountSummaries(qint64 accountId) const {
    QSqlQuery q(m_db);
    if (!q.prepare(accountId ? "SELECT id, kind, name FROM accounts WHERE id = ?" : "SELECT id, kind, name FROM accounts ORDER BY id"))
        return {};
    if (accountId) q.addBindValue(accountId);
    if (!q.exec()) return {};
    QList<AccountRecord> rows;
    while (q.next()) {
        AccountRecord a;
        a.id = q.value(0).toLongLong();
        a.kind = q.value(1).toString();
        a.name = q.value(2).toString();
        rows.append(a);
    }
    if (q.lastError().isValid()) return {};
    return rows;
}

std::optional<FeedRecord> Store::feed(qint64 id) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM feeds WHERE id = ?");
    q.addBindValue(id);
    if (exec(q, "feed") && q.next()) return feedFrom(q);
    return std::nullopt;
}

bool Store::updateFeed(const FeedRecord& f) {
    return inTransaction([&] { return writeFeedUpdate(f); });
}

bool Store::writeFeedUpdate(const FeedRecord& f) {
    // An unvalidated URL change cannot carry the old publisher's destination
    // or validators. writeFeed guards the revision observed by the caller.
    const auto current = feed(f.id);
    if (!current || current->addressRevision != f.addressRevision) return false;
    if (current->url == f.url) return writeFeed(f);
    auto changed = f;
    changed.resolvedUrlHash.clear();
    changed.etag.clear();
    changed.lastModified.clear();
    return writeFeed(changed);
}

bool Store::writeFeed(const FeedRecord& f) {
    // A legacy foreign assignment appears at the account root. Save it there on
    // the next edit, but refuse any attempt to assign a different foreign folder.
    QSqlQuery q(m_db);
    q.prepare("WITH destination AS (SELECT id FROM folders WHERE id=? AND account_id=?) "
              "UPDATE feeds SET folder_id=(SELECT id FROM destination), remote_id=?, url=?, site_url=?, title=?, icon_path=?, "
              "etag=?, last_modified=?, reading_mode=?, fail_count=?, last_error=?, next_refresh_at=?, sort_order=?, "
              "address_revision=address_revision+(url<>? OR (COALESCE(length(resolved_url_hash),0)>0 "
              "AND resolved_url_hash IS NOT ?)), resolved_url_hash=? "
              "WHERE id=? AND account_id=? AND address_revision=? AND (? IS NULL OR folder_id=? OR EXISTS (SELECT 1 FROM destination))");
    q.addBindValue(optId(f.folderId)); q.addBindValue(f.accountId);
    q.addBindValue(nullIfEmpty(f.remoteId)); q.addBindValue(f.url);
    q.addBindValue(nullIfEmpty(f.siteUrl)); q.addBindValue(notNullText(f.title)); q.addBindValue(nullIfEmpty(f.iconPath));
    q.addBindValue(nullIfEmpty(f.etag)); q.addBindValue(nullIfEmpty(f.lastModified));
    q.addBindValue(static_cast<int>(f.readingMode)); q.addBindValue(f.failCount); q.addBindValue(nullIfEmpty(f.lastError));
    q.addBindValue(f.nextRefreshAt); q.addBindValue(f.sortOrder);
    q.addBindValue(f.url); q.addBindValue(f.resolvedUrlHash); q.addBindValue(f.resolvedUrlHash);
    q.addBindValue(f.id); q.addBindValue(f.accountId); q.addBindValue(f.addressRevision);
    q.addBindValue(optId(f.folderId)); q.addBindValue(optId(f.folderId));
    if (!exec(q, "updateFeed") || q.numRowsAffected() != 1) return false;
    signalFeedsChanged();
    return true;
}

bool Store::editFeedDetails(const FeedRecord& f, bool move) {
    return inTransaction([&] { return writeFeedDetails(f, move); });
}

bool Store::writeFeedDetails(const FeedRecord& f, bool move) {
    // A rename keeps the current folder, including moves made by another writer.
    // As in updateFeed, a legacy cross-account assignment becomes a root feed.
    QSqlQuery q(m_db);
    q.prepare("UPDATE feeds SET title=?, sort_order=CASE WHEN ? AND folder_id IS NOT ? THEN 0 ELSE sort_order END, "
              "folder_id=(SELECT id FROM folders WHERE account_id=feeds.account_id "
              "AND id=CASE WHEN ? THEN ? ELSE feeds.folder_id END) "
              "WHERE id=? AND account_id=? AND address_revision=? AND "
              "(? IS NULL OR EXISTS (SELECT 1 FROM folders WHERE id=? AND account_id=feeds.account_id))");
    const auto destination = move ? optId(f.folderId) : QVariant();
    q.addBindValue(notNullText(f.title)); q.addBindValue(move); q.addBindValue(destination);
    q.addBindValue(move); q.addBindValue(destination);
    q.addBindValue(f.id); q.addBindValue(f.accountId); q.addBindValue(f.addressRevision);
    q.addBindValue(destination); q.addBindValue(destination);
    if (!exec(q, "editFeedDetails") || q.numRowsAffected() != 1) return false;
    signalFeedsChanged();
    return true;
}

bool Store::setFeedReadingMode(qint64 id, ReadingMode mode) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE feeds SET reading_mode=? WHERE id=? AND reading_mode<>?");
    q.addBindValue(static_cast<int>(mode)); q.addBindValue(id); q.addBindValue(static_cast<int>(mode));
    if (!exec(q, "setFeedReadingMode")) return false;
    if (q.numRowsAffected()) signalFeedsChanged();
    return true;
}

bool Store::setFeedIcon(const FeedRecord& f, const QString& path) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE feeds SET icon_path=? WHERE id=? AND address_revision=? AND site_url=?");
    q.addBindValue(path); q.addBindValue(f.id); q.addBindValue(f.addressRevision); q.addBindValue(f.siteUrl);
    if (!exec(q, "setFeedIcon") || q.numRowsAffected() != 1) return false;
    signalFeedStateChanged(f.id);
    return true;
}

bool Store::subscribed(qint64 accountId, const QUrl& url, qint64 exceptId, const QByteArray& resolved,
                       const QByteArray& legacyResolved) const {
    return subscribedFeed(accountId, url, exceptId, resolved, legacyResolved).has_value();
}

std::optional<qint64> Store::subscribedFeed(qint64 accountId, const QUrl& url, qint64 exceptId, const QByteArray& resolved,
                                            const QByteArray& legacyResolved) const {
    const auto requested = subscriptionHash(url);
    const auto legacyRequested = legacyRootHash(url);
    for (const auto& f : feeds(accountId)) {
        if (f.id == exceptId) continue;
        const auto stored = subscriptionHash(subscriptionUrl(f.url));
        if (!f.resolvedUrlHash.isEmpty() && (f.resolvedUrlHash == legacyRequested || f.resolvedUrlHash == legacyResolved))
            return f.id;
        if (stored == requested || f.resolvedUrlHash == requested
            || (!resolved.isEmpty() && (stored == resolved || f.resolvedUrlHash == resolved))) return f.id;
    }
    return std::nullopt;
}

bool Store::saveValidatedFeed(const FeedRecord& f, const QList<ParsedItem>& items, qint64 fetchedAt, bool move,
                              const QByteArray& legacyResolved, QList<RuleNotice>* notices) {
    // The editor needs the final commit result. Reserve the writer before checking
    // ownership so the destination cannot change between validation and insertion.
    if (m_bulkDepth || !beginBulk(/*reserveWriter=*/true)) return false;
    const auto owner = account(f.accountId);
    const auto url = subscriptionUrl(f.url);
    if (!owner || owner->kind != "local" || url.isEmpty()
        || subscribed(f.accountId, url, f.id, f.resolvedUrlHash, legacyResolved)) return endBulk(false);
    qint64 id = f.id;
    if (id) {
        const auto current = feed(id);
        if (!current || current->accountId != f.accountId || current->addressRevision != f.addressRevision
            || !ownsFolder(m_db, f)) return endBulk(false);
        auto edited = f;
        // An address-only edit may have waited for a concurrent reorder.
        if (!move) edited.folderId = current->folderId;
        edited.readingMode = current->readingMode;
        edited.sortOrder = current->folderId == edited.folderId ? current->sortOrder : 0;
        edited.remoteId = current->remoteId;
        if (!writeFeed(edited)) return endBulk(false);
        // Changing the requested alias invalidates in-flight requests, but the
        // same verified publisher still owns its history and pruning records.
        const bool sameRoot = !legacyResolved.isEmpty() && current->resolvedUrlHash == legacyResolved;
        if (current->url != f.url && !f.resolvedUrlHash.isEmpty() && (current->resolvedUrlHash == f.resolvedUrlHash || sameRoot)) {
            for (const auto& table : {QStringLiteral("articles"), QStringLiteral("pruned_articles")}) {
                QSqlQuery q(m_db);
                q.prepare("UPDATE " + table + " SET address_revision=address_revision+1 WHERE feed_id=? AND address_revision=?");
                q.addBindValue(id); q.addBindValue(current->addressRevision);
                if (!exec(q, "retainPublisherHistory")) return endBulk(false);
            }
            QSqlQuery q(m_db);
            q.prepare("UPDATE feeds SET backlog_revision=backlog_revision+1 WHERE id=? AND backlog_revision=?");
            q.addBindValue(id); q.addBindValue(current->addressRevision);
            if (!exec(q, "retainPublisherHistory/backlog")) return endBulk(false);
        }
    } else {
        if (!ownsFolder(m_db, f)) return endBulk(false);
        id = insertFeedRow(f);
        if (!id) return endBulk(false);
        signalFeedsChanged();
    }
    // A corrected address of the same publisher can bring new articles. No server state follows.
    if (!upsertArticles(id, items, fetchedAt).ok) return endBulk(false);
    const auto done = runArrivalRules(f.accountId);
    if (done && notices) *notices = done->notify;
    return endBulk(done.has_value());
}

void Store::updateFeedState(const FeedRecord& f) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE feeds SET icon_path=?, etag=?, last_modified=?, fail_count=?, last_error=?, next_refresh_at=?, resolved_url_hash=? WHERE id=? AND address_revision=?");
    q.addBindValue(nullIfEmpty(f.iconPath)); q.addBindValue(nullIfEmpty(f.etag)); q.addBindValue(nullIfEmpty(f.lastModified));
    q.addBindValue(f.failCount); q.addBindValue(nullIfEmpty(f.lastError)); q.addBindValue(f.nextRefreshAt);
    q.addBindValue(f.resolvedUrlHash); q.addBindValue(f.id); q.addBindValue(f.addressRevision);
    if (exec(q, "updateFeedState") && q.numRowsAffected() == 1) signalFeedStateChanged(f.id);
}

std::optional<Store::FeedCounts> Store::feedCounts(qint64 id) const {
    QSqlQuery q(m_db);
    q.setForwardOnly(true);
    q.prepare("SELECT id, is_starred FROM articles WHERE feed_id=? ORDER BY id");
    q.addBindValue(id);
    if (!exec(q, "feedCounts")) return std::nullopt;
    // Equal totals can hide a replaced article or a different set of stars.
    FeedCounts counts;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (q.next()) {
        const bool starred = q.value(1).toBool();
        ++counts.articles;
        counts.starred += starred;
        hash.addData(QByteArray::number(q.value(0).toLongLong()) + (starred ? '*' : '-'));
    }
    if (q.lastError().isValid()) return std::nullopt;
    counts.fingerprint = hash.result();
    return counts;
}

bool Store::removeFeed(qint64 id) {
    if (!beginBulk()) return false;
    const int rules = filterRuleCount();
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM feeds WHERE id = ?");
    q.addBindValue(id);
    if (!exec(q, "removeFeed") || q.numRowsAffected() != 1) return endBulk(false);
    if (filterRuleCount() != rules) m_pendingRulesChanged = true;   // those limited to it went with it
    removeScopedActions(QStringLiteral("feed:%1").arg(id));
    signalFeedsChanged();
    signalArticlesChanged();
    signalPendingActionsChanged();   // the cascade may also have taken article actions
    return endBulk();
}

// ---- articles ----------------------------------------------------------

namespace {

const char* const kArticleColumns =
    "id, feed_id, remote_id, guid, url, title, author, published_at, summary, content_html, "
    "body_text, reader_html, is_read, is_starred, fetched_at, filtered";

ArticleRecord articleFrom(const QSqlQuery& q) {
    ArticleRecord a;
    a.id = q.value(0).toLongLong();
    a.feedId = q.value(1).toLongLong();
    a.remoteId = q.value(2).toString();
    a.guid = q.value(3).toString();
    a.url = q.value(4).toString();
    a.title = q.value(5).toString();
    a.author = q.value(6).toString();
    a.publishedAt = q.value(7).toLongLong();
    a.summary = q.value(8).toString();
    a.contentHtml = q.value(9).toString();
    a.bodyText = q.value(10).toString();
    a.readerHtml = q.value(11).toString();
    a.isRead = q.value(12).toBool();
    a.isStarred = q.value(13).toBool();
    a.fetchedAt = q.value(14).toLongLong();
    a.filtered = q.value(15).toBool();
    return a;
}

// Decimal IDs supplied by the model can exceed SQLite's bind limit.
QString articleIds(const auto& ids) {
    QStringList numbers;
    for (qint64 id : ids) numbers << QString::number(id);
    return numbers.join(',');
}

// For one-shot searches keep a read cursor open through both vocabulary
// lookup and result iteration. This also works inside an existing transaction.
bool pinSnapshot(QSqlQuery& cursor) {
    cursor.setForwardOnly(true);
    return cursor.exec("SELECT 1 FROM main.sqlite_master LIMIT 1") && cursor.next();
}

ArticlePage readPage(QSqlQuery& q, bool highlight) {
    ArticlePage page;
    auto& out = page.rows;
    if (!runQuery(q, "readPage")) return {{}, {}, false};
    while (q.next()) {
        out.append(articleFrom(q));
        if (highlight) out.last().markedTitle = q.value(16).toString();
    }
    if (q.lastError().isValid()) return {{}, {}, false};
    return page;
}

// "a.id, a.feed_id, ..." for queries that alias the articles table as `a`.
QString aliasedColumns(Store::Fields fields) {
    if (fields == Store::Fields::List)
        return QStringLiteral("a.id, a.feed_id, NULL, NULL, a.url, a.title, a.author, a.published_at, a.summary, "
                              "NULL, NULL, NULL, a.is_read, a.is_starred, a.fetched_at, a.filtered");
    return "a." + QString::fromLatin1(kArticleColumns).replace(", ", ", a.");
}

QString includeIds(const QString& condition, const auto& ids) {
    if (ids.isEmpty()) return condition;
    return "(" + condition + " OR a.id IN (" + articleIds(ids) + "))";
}
} // namespace

QString Store::viewWhere(const ViewSelector& view, QVariantList& binds, const QSet<qint64>& sticky) const {
    QString where;
    switch (view.kind) {
    case ViewKind::All: where = "1 = 1"; break;
    case ViewKind::ReadLater:
        where = "a.feed_id IN (SELECT f.id FROM feeds f JOIN accounts ac ON ac.id = f.account_id WHERE ac.kind = 'readlater')"; break;
    case ViewKind::Folder: binds << view.id; where = "a.feed_id IN (" + folderFeeds + ")"; break;
    case ViewKind::Feed: binds << view.id; where = "a.feed_id = ?"; break;
    case ViewKind::Tag: binds << view.id; where = "a.id IN (SELECT article_id FROM saved_item_tags WHERE tag_id = ?)"; break;
    // Outside the sticky clause too: a row kept on screen leaves with its day.
    case ViewKind::Today:
        binds << view.day.start << view.day.end;
        where = "a.published_at >= ? AND a.published_at < ?";
        break;
    }
    if (view.accountId != 0) {
        binds << view.accountId;
        where += " AND a.feed_id IN (SELECT id FROM feeds WHERE account_id = ?)";
    }
    // Outside the sticky clause: a row kept on screen never brings back a hidden one.
    if (!view.includeHidden) where += QStringLiteral(" AND ") + kVisible;
    if (view.filter == ViewFilter::All) return where;
    QString filter = view.filter == ViewFilter::Unread ? "a.is_read = 0" : "a.is_starred = 1";
    where += " AND " + includeIds(filter, sticky);
    return where;
}

bool Store::retainRead(QSet<qint64>& ids) const {
    if (ids.isEmpty()) return true;
    QSqlQuery q(m_db);
    q.prepare("SELECT id FROM articles WHERE is_read = 1 AND id IN (" + articleIds(ids) + ')');
    if (!exec(q, "retainRead")) return false;
    QSet<qint64> stillRead;
    while (q.next()) stillRead.insert(q.value(0).toLongLong());
    if (q.lastError().isValid()) return false;
    ids = std::move(stillRead);
    return true;
}

SearchQuery Store::resolveSearch(const ViewSelector& view, const SearchQuery& query,
                                 const QSet<qint64>& hidden, const QSet<qint64>& sticky) const {
    SearchQuery resolved(query.text(), query.mode());
    if (query.isEmpty()) return resolved;
    QVariantList binds;
    // A dimmed row is still part of the visible vocabulary until cleared.
    auto where = viewWhere(view, binds, sticky);
    if (!hidden.isEmpty()) where += " AND a.id NOT IN (" + articleIds(hidden) + ')';
    resolved.m_expression = query.match(m_db, where, binds);
    resolved.m_resolvedView = view;
    return resolved;
}

std::optional<QString> Store::searchMatch(QSqlQuery& snapshot, const ViewSelector& view, const SearchQuery& query,
                                          const QSet<qint64>& hidden, const QSet<qint64>& sticky) const {
    if (query.isEmpty()) return QString();
    if (query.m_resolvedView == view) return query.m_expression;
    if (!pinSnapshot(snapshot)) return std::nullopt;
    return resolveSearch(view, query, hidden, sticky).m_expression;
}

// Unread actions cover all matching pages, independently of sticky rows in the list.
std::optional<QString> Store::unreadWhere(QSqlQuery& snapshot, const ViewSelector& view, QVariantList& binds, const SearchQuery& query,
                                           const QSet<qint64>& excludedAccounts, const ArticleFlagPreviews& previews) const {
    // Keep the search tied to its selected view. Only the stored flag predicate
    // needs to admit rows whose read or star changes are still queued.
    auto scope = view;
    if ((view.filter == ViewFilter::Unread && !previews.unreadChanges.isEmpty()) ||
        (view.filter == ViewFilter::Starred && !previews.star.isEmpty()))
        scope.filter = ViewFilter::All;
    QString where = viewWhere(scope, binds);
    if (!query.isEmpty()) {
        const auto match = searchMatch(snapshot, view, query);
        if (!match) return std::nullopt;
        if (match->isEmpty()) return where + " AND 0";
        where += " AND a.id IN (SELECT rowid FROM articles_fts WHERE articles_fts MATCH ?)";
        binds << *match;
    }
    if (!excludedAccounts.isEmpty()) {
        where += " AND a.feed_id NOT IN (SELECT id FROM feeds WHERE account_id IN ("
            + QStringList(excludedAccounts.size(), "?").join(',') + "))";
        for (auto id : excludedAccounts) binds << id;
    }
    return where;
}

UpsertResult Store::upsertArticles(qint64 feedId, const QList<ParsedItem>& items, qint64 fetchedAt, bool complete) {
    UpsertResult result;
    if (!beginBulk()) return {};
    const bool saved = writeArticles(feedId, items, fetchedAt, result, complete);
    if (saved && (result.inserted || result.updated)) signalArticlesChanged();
    if (!endBulk(saved)) return {};
    result.ok = true;
    return result;
}

bool Store::writeArticles(qint64 feedId, const QList<ParsedItem>& items, qint64 fetchedAt, UpsertResult& result, bool complete) {
    const auto subscription = feed(feedId);
    const auto* rules = filterState();
    if (!subscription || !rules) return false;
    const auto revision = subscription->addressRevision;
    QSqlQuery backlog(m_db);
    backlog.prepare("SELECT backlog_revision FROM feeds WHERE id = ?");
    backlog.addBindValue(feedId);
    if (!exec(backlog, "upsertArticles/backlog") || !backlog.next()) return false;
    const bool fetchedBefore = !backlog.isNull(0);
    // Another address is another publisher, unless it serves articles that are already here.
    bool samePublisher = fetchedBefore && backlog.value(0).toLongLong() == revision;
    backlog.finish();
    struct Arrival { qint64 id; QList<qint64> rules; QString otherGuid; };
    QList<Arrival> arrived;      // new articles and the rules to act on them
    QSet<qint64> seen, earlier;  // articles in this response, and the revisions of those known from another address
    // An article from another address, stored or deleted, shows the same publisher when an entry has its
    // identifier and link, or its link and date. Without a link it takes the identifier and the date.
    const auto noteOtherAddresses = [&](const ParsedItem& it) {
        if (!revision) return true;   // the address has never changed
        static const QString sql = [] {
            QStringList parts;
            for (const auto& [table, byDate] : {std::pair{"articles", "articles_feed_pub"}, std::pair{"pruned_articles", "pruned_articles_published"}})
                parts << QStringLiteral("SELECT address_revision FROM %1 WHERE feed_id = :feed AND guid IN (:guid, :split, :repeated) "
                                        "AND url IS :url AND (url IS NOT NULL OR published_at = :date)").arg(table)
                      << QStringLiteral("SELECT address_revision FROM %1 INDEXED BY %2 WHERE feed_id = :feed AND published_at = :date "
                                        "AND url = :url").arg(table, byDate);
            return parts.join(" UNION ");
        }();
        QSqlQuery q(m_db);
        q.prepare(sql);
        q.bindValue(":feed", feedId); q.bindValue(":url", nullIfEmpty(it.url));
        q.bindValue(":guid", it.guid); q.bindValue(":split", it.splitGuid); q.bindValue(":repeated", it.repeatedGuid);
        q.bindValue(":date", it.publishedAt.isValid() ? QVariant(it.publishedAt.toSecsSinceEpoch()) : QVariant());
        if (!exec(q, "upsertArticles/otherAddresses")) return false;
        while (q.next()) {
            if (const auto other = q.value(0).toLongLong(); other != revision) { earlier << other; samePublisher = true; }
        }
        return !q.lastError().isValid();
    };
    for (const auto& it : items) {
        const qint64 published = it.publishedAt.isValid() ? it.publishedAt.toSecsSinceEpoch() : fetchedAt;
        const QString body = HtmlText::toPlainText(it.contentHtml);
        const FilterInput input{it.title, it.summary, it.author, body, it.url, feedId};
        const bool filtered = rules->hides(input);
        const QVariant url = nullIfEmpty(it.url), author = nullIfEmpty(it.author);
        QSqlQuery find(m_db);
        // GUIDs belong to publishers. Across address changes match the link as
        // well. Within one revision a publisher may edit the link of an item.
        find.prepare("SELECT id, url, title, address_revision FROM articles "
                     "WHERE feed_id=? AND guid=? AND source_guid IS NULL "
                     "UNION ALL SELECT id, url, title, address_revision FROM articles "
                     "WHERE feed_id=? AND source_guid=?");
        find.addBindValue(feedId); find.addBindValue(it.guid);
        find.addBindValue(feedId); find.addBindValue(it.guid);
        if (!exec(find, "upsertArticles/find")) return false;
        qint64 match = 0, matchRevision = revision;
        bool conflict = false;
        while (find.next()) {
            const bool sameLink = find.value(1).toString() == it.url
                && (!it.url.isEmpty() || find.value(2).toString() == it.title);
            if (sameLink || find.value(3).toLongLong() == revision) {
                match = find.value(0).toLongLong();
                matchRevision = find.value(3).toLongLong();
            }
            if (sameLink) break;
            conflict = true;
        }
        if (find.lastError().isValid()) return false;
        find.finish();
        if (!match && !it.repeatedGuid.isEmpty()) {
            // A previously unique item can acquire a disambiguated key on retry.
            // Reuse its original row only for the same publisher and matching article.
            QSqlQuery original(m_db);
            original.prepare("SELECT id FROM articles WHERE feed_id=? AND guid=? AND address_revision=? "
                             "AND url IS ? AND title=? AND (? IS NULL OR published_at=?)");
            const QVariant date = it.publishedAt.isValid() ? QVariant(published) : QVariant();
            original.addBindValue(feedId); original.addBindValue(it.repeatedGuid); original.addBindValue(revision);
            original.addBindValue(url); original.addBindValue(it.title);
            original.addBindValue(date); original.addBindValue(date);
            if (!exec(original, "upsertArticles/original")) return false;
            if (original.next()) match = original.value(0).toLongLong();
            if (original.lastError().isValid()) return false;
        }
        if (!match && !it.splitGuid.isEmpty()) {
            // The other way round: the feed no longer repeats the identifier of this article.
            QSqlQuery split(m_db);
            split.prepare("SELECT id FROM articles WHERE feed_id=? AND guid=? AND address_revision=?");
            split.addBindValue(feedId); split.addBindValue(it.splitGuid); split.addBindValue(revision);
            if (!exec(split, "upsertArticles/split")) return false;
            if (split.next()) match = split.value(0).toLongLong();
            if (split.lastError().isValid()) return false;
        }
        if (match) {
            // An entry repeated in this response says nothing about what was here before.
            if (!seen.contains(match)) samePublisher = true;
            seen << match;
            if (matchRevision != revision) {
                earlier << matchRevision;
                // An address in between left its own record when it proved to be the same publisher.
                if (!noteOtherAddresses(it)) return false;
            }
            QSqlQuery q(m_db);
            q.prepare("UPDATE articles SET reader_html=CASE WHEN url IS ? THEN reader_html END, "
                      "url=?, title=?, author=?, summary=?, content_html=?, body_text=?, address_revision=?, filtered=? WHERE id=? "
                      "AND (url IS NOT ? OR title IS NOT ? OR author IS NOT ? OR content_html IS NOT ? OR address_revision<>?)");
            q.addBindValue(url);
            q.addBindValue(url); q.addBindValue(it.title); q.addBindValue(author); q.addBindValue(it.summary);
            q.addBindValue(it.contentHtml); q.addBindValue(body); q.addBindValue(revision); q.addBindValue(filtered ? 1 : 0);
            q.addBindValue(match);
            q.addBindValue(url); q.addBindValue(it.title); q.addBindValue(author); q.addBindValue(it.contentHtml);
            q.addBindValue(revision);
            if (!exec(q, "upsertArticles/update")) return false;
            if (q.numRowsAffected() > 0) ++result.updated;
            continue;
        }
        // prune() left a tombstone: the feed still serves an article it deleted as old and read, and
        // re-inserting it would bring it back as unread on every fetch. Touching seen_at keeps the
        // tombstone alive for as long as the feed carries the item.
        QSqlQuery pruned(m_db);
        pruned.prepare("UPDATE pruned_articles SET seen_at = ? WHERE feed_id = ? AND guid IN (?, ?) AND address_revision = ? AND gone = 0");
        pruned.addBindValue(fetchedAt); pruned.addBindValue(feedId); pruned.addBindValue(it.guid); pruned.addBindValue(it.splitGuid);
        pruned.addBindValue(revision);
        if (!exec(pruned, "upsertArticles/pruned")) return false;
        if (pruned.numRowsAffected() > 0) { samePublisher = true; continue; }
        if (!noteOtherAddresses(it)) return false;
        // Leave the original row intact. Only conflicting rows need a separate
        // storage key for UNIQUE(feed_id, guid). Look them up by source_guid.
        const auto guid = conflict ? QUuid::createUuid().toString(QUuid::WithoutBraces) : it.guid;
        QSqlQuery q(m_db);
        q.prepare("INSERT INTO articles(feed_id, guid, url, title, author, published_at, summary, content_html, body_text, "
                  "fetched_at, address_revision, source_guid, filtered) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
        q.addBindValue(feedId); q.addBindValue(guid); q.addBindValue(url); q.addBindValue(it.title);
        q.addBindValue(author); q.addBindValue(published); q.addBindValue(it.summary);
        q.addBindValue(it.contentHtml); q.addBindValue(body); q.addBindValue(fetchedAt);
        q.addBindValue(revision); q.addBindValue(conflict ? QVariant(it.guid) : QVariant()); q.addBindValue(filtered ? 1 : 0);
        if (!exec(q, "upsertArticles/insert") || q.numRowsAffected() != 1) return false;
        ++result.inserted;
        const qint64 id = q.lastInsertId().toLongLong();
        seen << id;
        if (fetchedBefore && !rules->act.isEmpty())
            if (const auto matches = rules->act.matchingRules(input); !matches.isEmpty()) arrived.append({id, matches, it.splitGuid});
    }
    QSqlQuery settle(m_db);
    settle.prepare("UPDATE feeds SET backlog_revision = address_revision WHERE id = ? AND backlog_revision IS NOT address_revision");
    settle.addBindValue(feedId);
    if (!exec(settle, "upsertArticles/settle")) return false;
    // The same publisher at another address: nothing it had is new, deleted or not. These records only
    // keep rules from acting again, so they are marked as gone and do not stop an entry from being stored.
    for (auto old : std::as_const(earlier)) {
        QSqlQuery q(m_db);
        q.prepare("UPDATE pruned_articles SET address_revision = ?, gone = 1 WHERE feed_id = ? AND address_revision = ?");
        q.addBindValue(revision); q.addBindValue(feedId); q.addBindValue(old);
        if (!exec(q, "upsertArticles/keepPruned")) return false;
        q.prepare("INSERT OR IGNORE INTO pruned_articles(feed_id, guid, url, published_at, seen_at, address_revision, gone) "
                  "SELECT feed_id, COALESCE(source_guid, guid), url, published_at, ?, ?, 1 FROM articles WHERE feed_id = ? AND address_revision = ?");
        q.addBindValue(fetchedAt); q.addBindValue(revision); q.addBindValue(feedId); q.addBindValue(old);
        if (!exec(q, "upsertArticles/keepKnown")) return false;
    }
    if (!samePublisher) arrived.clear();
    QSet<QString> listed;
    if (!arrived.isEmpty()) for (const auto& it : items) listed << it.guid << it.splitGuid;
    for (const auto& [id, matches, otherGuid] : std::as_const(arrived)) {
        // An article with the same link and date that is no longer in the feed, stored or deleted, is
        // this one under another identifier. The title can be part of it. SQLite would search every
        // record of the feed without the index named.
        QSqlQuery q(m_db);
        q.prepare("SELECT o.id FROM articles a JOIN articles o ON o.feed_id = a.feed_id AND o.published_at = a.published_at "
                  "AND o.url IS a.url AND o.address_revision = a.address_revision WHERE a.id = ?");
        q.addBindValue(id);
        if (!exec(q, "upsertArticles/known")) return false;
        bool known = false;
        while (q.next()) known |= !seen.contains(q.value(0).toLongLong());
        q.prepare("SELECT p.guid FROM articles a CROSS JOIN pruned_articles p INDEXED BY pruned_articles_published "
                  "ON p.feed_id = a.feed_id AND p.published_at = a.published_at "
                  "AND p.url IS a.url AND p.address_revision = a.address_revision WHERE a.id = ?");
        q.addBindValue(id);
        if (!exec(q, "upsertArticles/knownDeleted")) return false;
        while (q.next()) known |= !listed.contains(q.value(0).toString());
        if (!known && !noteArrival(id, matches, otherGuid)) return false;
    }
    // Only a complete fetch can show that the publisher dropped a pruned item.
    // Otherwise a corrected entry would come back as unread on the next refresh.
    if (complete && !items.isEmpty()) {
        QSqlQuery expire(m_db);
        expire.prepare("UPDATE pruned_articles SET gone = 1 WHERE feed_id = ? AND seen_at < ? AND gone = 0");
        expire.addBindValue(feedId); expire.addBindValue(fetchedAt);
        if (!exec(expire, "upsertArticles/expirePruned")) return false;
    }
    return true;
}

qint64 Store::insertRemoteArticle(const ArticleRecord& a, qint64 uniqueInAccount, bool preserveMissingUrl) {
    qint64 id = 0;
    return inTransaction([&] { return (id = writeRemoteArticle(a, uniqueInAccount, preserveMissingUrl)) != 0; }) ? id : 0;
}

qint64 Store::writeRemoteArticle(const ArticleRecord& a, qint64 uniqueInAccount, bool preserveMissingUrl) {
    // Check both keys in the existing lookup, before the batch can commit.
    // The remote ID may already belong to a row from an earlier refresh.
    QSqlQuery find(m_db);
    QString sql = QStringLiteral("SELECT id, feed_id, guid, remote_id, url, title, author, summary, content_html, body_text FROM articles WHERE (feed_id = ? AND guid = ?)");
    const bool checkRemote = uniqueInAccount && !a.remoteId.isEmpty();
    if (checkRemote)
        sql += " OR (remote_id = ? AND EXISTS (SELECT 1 FROM feeds f WHERE f.id = articles.feed_id AND f.account_id = ?))";
    find.prepare(sql);
    find.addBindValue(a.feedId); find.addBindValue(a.guid);
    if (checkRemote) {
        find.addBindValue(a.remoteId);
        find.addBindValue(uniqueInAccount);
    }
    const QString body = a.bodyText.isEmpty() ? HtmlText::toPlainText(a.contentHtml.isEmpty() ? a.readerHtml : a.contentHtml) : a.bodyText;
    const auto* rules = filterState();
    if (!rules) return 0;
    const auto input = [&](const QString& link) { return FilterInput{a.title, a.summary, a.author, body, link, a.feedId}; };
    if (!m_suppliedFeeds.contains(a.feedId)) {
        QSqlQuery supplied(m_db);
        supplied.prepare("UPDATE feeds SET backlog_revision = -1 WHERE id = ? AND backlog_revision IS NULL");
        supplied.addBindValue(a.feedId);
        if (!exec(supplied, "insertRemoteArticle/backlog")) return 0;
        m_suppliedFeeds.insert(a.feedId);
    }
    if (!exec(find, "insertRemoteArticle/find")) return 0;
    if (find.next()) {
        const qint64 id = find.value(0).toLongLong();
        // An explicitly linkless entry has no replacement address for an
        // existing Reader copy. Avoid firing FTS triggers for identical rows.
        const auto url = preserveMissingUrl && a.url.isEmpty() ? find.value(4).toString() : a.url;
        const bool unchanged = a.readerHtml.isEmpty() && find.value(3).toString() == a.remoteId
            && find.value(4).toString() == url && find.value(5).toString() == a.title
            && find.value(6).toString() == a.author && find.value(7).toString() == a.summary
            && find.value(8).toString() == a.contentHtml && find.value(9).toString() == body;
        if (checkRemote && (find.value(1).toLongLong() != a.feedId || find.value(2).toString() != a.guid || find.next())) {
            qCWarning(rillStore) << "Conflicting remote article identity for account" << uniqueInAccount << "feed" << a.feedId;
            return 0;
        }
        if (unchanged) return id;
        QSqlQuery q(m_db);
        q.prepare("UPDATE articles SET remote_id=?, url=?, title=?, author=?, summary=?, content_html=?, body_text=?, "
                  "reader_html=COALESCE(?, CASE WHEN url IS ? THEN reader_html END), filtered=? WHERE id=?");
        q.addBindValue(nullIfEmpty(a.remoteId)); q.addBindValue(nullIfEmpty(url)); q.addBindValue(a.title);
        q.addBindValue(nullIfEmpty(a.author)); q.addBindValue(a.summary); q.addBindValue(a.contentHtml); q.addBindValue(body);
        q.addBindValue(nullIfEmpty(a.readerHtml)); q.addBindValue(nullIfEmpty(url)); q.addBindValue(rules->hides(input(url)) ? 1 : 0);
        q.addBindValue(id);
        if (!exec(q, "insertRemoteArticle/update")) return 0;
        signalArticlesChanged();
        return id;
    }
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO articles(feed_id, remote_id, guid, url, title, author, published_at, summary, content_html, body_text, "
              "reader_html, is_read, is_starred, fetched_at, filtered) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    q.addBindValue(a.feedId); q.addBindValue(nullIfEmpty(a.remoteId)); q.addBindValue(a.guid); q.addBindValue(nullIfEmpty(a.url));
    q.addBindValue(a.title); q.addBindValue(nullIfEmpty(a.author)); q.addBindValue(a.publishedAt); q.addBindValue(a.summary);
    q.addBindValue(a.contentHtml); q.addBindValue(body); q.addBindValue(nullIfEmpty(a.readerHtml));
    q.addBindValue(a.isRead ? 1 : 0); q.addBindValue(a.isStarred ? 1 : 0); q.addBindValue(a.fetchedAt);
    q.addBindValue(rules->hides(input(a.url)) ? 1 : 0);
    if (!exec(q, "insertRemoteArticle/insert")) return 0;
    signalArticlesChanged();
    const qint64 id = q.lastInsertId().toLongLong();
    return rules->act.isEmpty() || noteArrival(id, rules->act.matchingRules(input(a.url))) ? id : 0;
}

QList<ArticleRecord> Store::articles(const ViewSelector& view, int limit, int offset, Fields fields,
                                     const QSet<qint64>& hidden) const {
    return queryArticles(view, {}, limit, offset, fields, hidden, {}, {}).rows;
}

ArticlePage Store::articlePage(const ViewSelector& view, const SearchQuery& query, std::optional<ArticleCursor> after,
                               const QSet<qint64>& hidden, const QSet<qint64>& sticky, int limit) const {
    if (limit <= 0) return {};
    auto page = queryArticles(view, query, qint64(limit) + 1, 0, Fields::List, hidden, after, sticky);
    if (page.rows.size() > limit) {
        page.rows.removeLast();
        const auto& last = page.rows.last();
        page.next = ArticleCursor{last.publishedAt, last.id};
    }
    return page;
}

ArticlePage Store::newerArticles(const ViewSelector& view, const SearchQuery& query, ArticleCursor before,
                                  const QSet<qint64>& hidden, const QSet<qint64>& sticky, int limit) const {
    if (limit <= 0) return {};
    auto page = queryArticles(view, query, qint64(limit) + 1, 0, Fields::List, hidden, before, sticky, Scan::Newer);
    // Keep the first omitted key as the exclusive upper bound for refreshing this window.
    if (page.rows.size() > limit) {
        const auto boundary = page.rows.takeLast();
        page.next = ArticleCursor{boundary.publishedAt, boundary.id};
    }
    std::reverse(page.rows.begin(), page.rows.end());
    return page;
}

std::optional<ArticleRecord> Store::nextUnreadAfter(const ViewSelector& view, const SearchQuery& query, ArticleCursor after,
                                                    const QSet<qint64>& hidden, const QSet<qint64>& sticky,
                                                    const QList<qint64>& alsoUnread) const {
    const auto hit = queryArticles(view, query, 1, 0, Fields::List, hidden, after, sticky, Scan::Unread, alsoUnread);
    if (hit.rows.isEmpty()) return std::nullopt;
    return hit.rows.first();
}

ArticlePage Store::queryArticles(const ViewSelector& view, const SearchQuery& query, qint64 limit, int offset,
                                 Fields fields, const QSet<qint64>& hidden, std::optional<ArticleCursor> after,
                                 const QSet<qint64>& sticky, Scan scan, const QList<qint64>& alsoUnread) const {
    QSqlQuery snapshot(m_db);
    const auto match = searchMatch(snapshot, view, query, hidden, sticky);
    if (!match) return {{}, {}, false};
    if (match->isEmpty() && !query.isEmpty()) return {};
    QVariantList binds;
    QString from = "articles a";
    if (!match->isEmpty()) {
        from = searchSource(*match);
        binds << *match;
    }
    const bool flagged = view.filter != ViewFilter::All || scan == Scan::Unread;
    // A feed under Unread, Starred or Next unread: SQLite reads the flag's index, which walks every
    // flagged row of the library to find the feed's few. Behind a large backlog elsewhere, the
    // feed's own index is the shorter walk.
    if (match->isEmpty() && view.kind == ViewKind::Feed && flagged) {
        const auto backlog = walksOwnFeeds(view);
        if (!backlog) return {{}, {}, false};
        if (*backlog) from = QStringLiteral("articles a INDEXED BY articles_feed_pub");
    }
    // A tag holds a few saved articles. Under a flag SQLite would walk the flag's index over the
    // whole library to find them; starting from the tag's links reads only its own rows.
    if (match->isEmpty() && view.kind == ViewKind::Tag) {
        from = QStringLiteral("saved_item_tags l CROSS JOIN articles a ON a.id = l.article_id AND l.tag_id = ?");
        binds << view.id;
    }
    QString where = viewWhere(view, binds, sticky);
    const bool highlight = !match->isEmpty() && fields == Fields::List;
    const bool filterIds = highlight && limit > 0 && hidden.size() > limit;
    if (!filterIds && !hidden.isEmpty()) where += " AND a.id NOT IN (" + articleIds(hidden) + ')';
    if (scan == Scan::Unread) where += " AND " + includeIds("a.is_read = 0", alsoUnread);
    if (after) {
        where += scan == Scan::Newer ? " AND (a.published_at, a.id) > (?, ?)" : " AND (a.published_at, a.id) < (?, ?)";
        binds << after->publishedAt << after->id;
    }
    if (!match->isEmpty()) where.prepend("articles_fts MATCH ? AND ");
    const auto order = scan == Scan::Newer ? "a.published_at, a.id" : "a.published_at DESC, a.id DESC";
    // An account or folder can hold most of the library. Its feeds' own index then collects and
    // sorts all of its articles for every page. First take the newest rows of the whole library,
    // in list order, and keep the scope's. A full page from that window is exact: every row of
    // the scope above its last one is in the window too. So is a short page from a window that
    // reached the end of the list. Otherwise the scope is sparse and falls through. The window
    // is at most 32768 rows, and a version 4 library, without the index that orders it, skips it.
    const bool scoped = view.kind == ViewKind::Folder || (view.kind == ViewKind::All && view.accountId != 0);
    if (scoped && match->isEmpty() && offset <= 0 && limit > 0 && limit <= std::max(s_orderedWindow, 32768)
        && hasOrderedIndex()) {
        // The window and its size must come from one snapshot, or deletions in between could
        // make a short page look like the end of the list.
        if (!snapshot.isActive() && !pinSnapshot(snapshot)) return {{}, {}, false};
        const qint64 window = std::clamp<qint64>(16 * limit, s_orderedWindow, std::max(s_orderedWindow, 32768));
        QVariantList recentBinds;
        QString recent = QStringLiteral("SELECT id FROM articles");
        if (after) {
            recent += scan == Scan::Newer ? " WHERE (published_at, id) > (?, ?)" : " WHERE (published_at, id) < (?, ?)";
            recentBinds << after->publishedAt << after->id;
        }
        recent += scan == Scan::Newer ? " ORDER BY published_at, id LIMIT ?" : " ORDER BY published_at DESC, id DESC LIMIT ?";
        recentBinds << window;
        QSqlQuery w(m_db);
        w.setForwardOnly(true);
        // CROSS JOIN keeps the window as the outer loop.
        w.prepare(QStringLiteral("SELECT %1 FROM (%2) w CROSS JOIN articles a ON a.id = w.id WHERE %3 ORDER BY %4 LIMIT ?")
                      .arg(aliasedColumns(fields), recent, where, order));
        for (const auto& b : recentBinds) w.addBindValue(b);
        for (const auto& b : binds) w.addBindValue(b);
        w.addBindValue(limit);
        auto page = readPage(w, false);
        if (!page.ok || page.rows.size() >= limit) return page;
        QSqlQuery size(m_db);
        size.prepare("SELECT COUNT(*) FROM (" + recent + ')');
        for (const auto& b : recentBinds) size.addBindValue(b);
        if (!exec(size, "queryArticles/window") || !size.next()) return {{}, {}, false};
        if (size.value(0).toLongLong() < window) return page;
    }
    // A large scope that is thin among the newest rows (an account that stopped syncing, an
    // archive folder) would still sort all of its articles. Each feed's own index yields its
    // newest rows in list order, so merging them reads at most `limit` rows per feed. Feeds
    // smaller than that would be read whole either way, so under All the merge runs only when
    // the scope holds clearly more articles than it would read. Unread, Starred and Next unread
    // otherwise walk every flagged row of the library through the flag's index; the merge walks
    // at most the scope's rows, so it runs when walksOwnFeeds() says the backlog is the longer walk.
    if (scoped && match->isEmpty() && offset <= 0 && limit > 0) {
        if (!snapshot.isActive() && !pinSnapshot(snapshot)) return {{}, {}, false};   // one snapshot for every feed
        QVariantList feedBinds;
        const QString feedsSql = scopeFeeds(view, feedBinds);
        QSqlQuery scope(m_db);
        scope.prepare(feedsSql);
        for (const auto& b : feedBinds) scope.addBindValue(b);
        if (!exec(scope, "queryArticles/scopeFeeds")) return {{}, {}, false};
        QList<qint64> scopeFeeds;
        while (scope.next()) scopeFeeds << scope.value(0).toLongLong();
        if (scope.lastError().isValid()) return {{}, {}, false};
        bool merge = false;
        if (!flagged) {
            // The scope's articles, and how many of them the merge would read: up to a page per feed.
            QSqlQuery size(m_db);
            size.prepare("SELECT SUM(n), SUM(MIN(n, ?)) FROM (SELECT COUNT(*) AS n FROM articles WHERE feed_id IN ("
                         + feedsSql + ") GROUP BY feed_id)");
            size.addBindValue(limit);
            for (const auto& b : feedBinds) size.addBindValue(b);
            if (!exec(size, "queryArticles/scopeSize") || !size.next()) return {{}, {}, false};
            merge = size.value(0).toLongLong() > 3 * size.value(1).toLongLong() / 2;
        } else {
            const auto backlog = walksOwnFeeds(view);
            if (!backlog) return {{}, {}, false};
            merge = *backlog;
        }
        if (merge) {
            // Only keys per feed: the page's rows are read once, at the end.
            QList<ArticleCursor> merged;
            ViewSelector one = view;
            one.kind = ViewKind::Feed; one.accountId = 0;
            QVariantList oneBinds;                       // the feed id first, then any filter values
            QString oneWhere = viewWhere(one, oneBinds, sticky);
            if (!hidden.isEmpty()) oneWhere += " AND a.id NOT IN (" + articleIds(hidden) + ')';
            if (scan == Scan::Unread) oneWhere += " AND " + includeIds("a.is_read = 0", alsoUnread);
            if (after) {
                oneWhere += scan == Scan::Newer ? " AND (a.published_at, a.id) > (?, ?)" : " AND (a.published_at, a.id) < (?, ?)";
                oneBinds << after->publishedAt << after->id;
            }
            oneBinds << limit;
            QSqlQuery keys(m_db);
            keys.setForwardOnly(true);
            // The feed's index, never a flag's: a flag index would walk the whole library per feed.
            keys.prepare(QStringLiteral("SELECT a.published_at, a.id FROM articles a INDEXED BY articles_feed_pub "
                                        "WHERE %1 ORDER BY %2 LIMIT ?").arg(oneWhere, order));
            for (const auto feed : std::as_const(scopeFeeds)) {
                oneBinds[0] = feed;
                for (int i = 0; i < oneBinds.size(); ++i) keys.bindValue(i, oneBinds[i]);
                if (!exec(keys, "queryArticles/feedKeys")) return {{}, {}, false};
                while (keys.next()) merged << ArticleCursor{keys.value(0).toLongLong(), keys.value(1).toLongLong()};
                if (keys.lastError().isValid()) return {{}, {}, false};
                keys.finish();
            }
            if (scan == Scan::Newer) std::sort(merged.begin(), merged.end());
            else std::sort(merged.begin(), merged.end(), std::greater<>());
            if (merged.size() > limit) merged.resize(limit);
            QList<qint64> ids;
            for (const auto& key : std::as_const(merged)) ids << key.id;
            QHash<qint64, ArticleRecord> rows;
            for (auto& row : articlesByIds(ids, fields)) rows.insert(row.id, std::move(row));
            ArticlePage page;
            for (const auto id : std::as_const(ids)) {
                if (!rows.contains(id)) return {{}, {}, false};   // the snapshot holds every key read above
                page.rows << rows.take(id);
            }
            return page;
        }
    }
    QSqlQuery q(m_db);
    q.setForwardOnly(true);
    auto sql = QStringLiteral("SELECT %1 FROM %2 WHERE %3 ORDER BY %4 LIMIT ?")
                   .arg(highlight ? QStringLiteral("a.id") : aliasedColumns(fields), from, where, order);
    if (filterIds) {
        // For long clear-read sessions, stream ordered keys through the existing
        // set instead of parsing thousands of exclusions on every page.
        if (!snapshot.isActive() && !pinSnapshot(snapshot)) return {{}, {}, false};
        q.prepare(sql);
        for (const auto& b : binds) q.addBindValue(b);
        q.addBindValue(limit + hidden.size() + std::max(0, offset));
        if (!runQuery(q, "visibleArticleIds")) return {{}, {}, false};
        QList<qint64> visible;
        while (visible.size() < limit && q.next()) {
            const auto id = q.value(0).toLongLong();
            if (hidden.contains(id)) continue;
            if (offset > 0) { --offset; continue; }
            visible << id;
        }
        if (q.lastError().isValid()) return {{}, {}, false};
        if (visible.isEmpty()) return {};
        q.finish();
        sql = "SELECT id FROM articles WHERE id IN (" + articleIds(visible) + ')';
        binds.clear();
    } else {
        binds << limit;
        if (offset > 0) {
            sql += " OFFSET ?";
            binds << offset;
        }
    }
    if (highlight) {
        // Sort only IDs. A candidate displaced by a later match must not
        // incur an FTS content read and title highlight during the sort.
        // Scan the page range once for highlighting instead of one MATCH cursor
        // per row. Unary + prevents SQLite from using rowid as a lookup key.
        sql = QStringLiteral("WITH page AS MATERIALIZED (%1) "
                             "SELECT %2, highlight(articles_fts, 0, char(1), char(2)) "
                             "FROM articles_fts f JOIN articles a ON a.id = f.rowid "
                             "WHERE articles_fts MATCH ? AND f.rowid BETWEEN "
                             "(SELECT MIN(id) FROM page) AND (SELECT MAX(id) FROM page) "
                             "AND +f.rowid IN (SELECT id FROM page) ORDER BY %3")
                  .arg(sql, aliasedColumns(fields), order);
    }
    if (highlight) binds << *match;
    if (s_pageQueryObserver) s_pageQueryObserver(sql, binds);
    q.prepare(sql);
    for (const auto& b : binds) q.addBindValue(b);
    return readPage(q, highlight);
}

std::optional<ArticleRecord> Store::article(qint64 id) const {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT %1 FROM articles WHERE id = ?").arg(kArticleColumns));
    q.addBindValue(id);
    if (exec(q, "article") && q.next()) return articleFrom(q);
    return std::nullopt;
}

QList<ArticleRecord> Store::articlesByIds(const QList<qint64>& ids, Fields fields) const {
    QList<ArticleRecord> out;
    constexpr int kChunk = 500;   // stay well under SQLite's bound-parameter limit
    for (int i = 0; i < ids.size(); i += kChunk) {
        const QList<qint64> chunk = ids.mid(i, kChunk);
        QStringList marks;
        for (int j = 0; j < chunk.size(); ++j) marks << QStringLiteral("?");
        QSqlQuery q(m_db);
        q.prepare(QStringLiteral("SELECT %1 FROM articles a WHERE a.id IN (%2)").arg(aliasedColumns(fields), marks.join(',')));
        for (qint64 id : chunk) q.addBindValue(id);
        if (!exec(q, "articlesByIds")) return out;
        while (q.next()) out.append(articleFrom(q));
    }
    return out;
}

std::optional<ArticleRecord> Store::articleByRemoteId(qint64 accountId, const QString& remoteId,
                                                      std::optional<qint64> feedId) const {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT %1 FROM articles WHERE remote_id = ? "
                             "AND feed_id IN (SELECT id FROM feeds WHERE account_id = ?) "
                             "AND (? IS NULL OR feed_id = ?) LIMIT 2").arg(kArticleColumns));
    q.addBindValue(remoteId);
    q.addBindValue(accountId);
    q.addBindValue(optId(feedId));
    q.addBindValue(optId(feedId));
    if (!exec(q, "articleByRemoteId") || !q.next()) return std::nullopt;
    const auto article = articleFrom(q);
    if (q.next()) return std::nullopt; // Ambiguous without a feed.
    return article;
}

// One transaction each, so a Read Later change and its sync ops commit together.
void Store::setRead(qint64 articleId, bool read) {
    if (!beginBulk()) return;
    QSqlQuery q(m_db);
    q.prepare("UPDATE articles SET is_read = ? WHERE id = ?");
    q.addBindValue(read ? 1 : 0); q.addBindValue(articleId);
    const bool ok = exec(q, "setRead");
    if (ok) signalArticlesChanged(read ? 0 : articleId, articleId);
    endBulk(ok);
}

void Store::setStarred(qint64 articleId, bool starred) {
    if (!beginBulk()) return;
    QSqlQuery q(m_db);
    q.prepare("UPDATE articles SET is_starred = ? WHERE id = ?");
    q.addBindValue(starred ? 1 : 0); q.addBindValue(articleId);
    const bool ok = exec(q, "setStarred");
    if (ok) signalArticlesChanged(0, articleId);
    endBulk(ok);
}

bool Store::setReaderHtml(qint64 articleId, const QString& url, const QString& html) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE articles SET reader_html = ? WHERE id = ? AND url IS ?");
    q.addBindValue(html); q.addBindValue(articleId); q.addBindValue(nullIfEmpty(url));
    if (!exec(q, "setReaderHtml") || q.numRowsAffected() != 1) return false;
    signalArticlesChanged();
    return true;
}

bool Store::visitUnread(const ViewSelector& view, qint64 cutoffFetchedAt, const SearchQuery& query,
                        const QSet<qint64>& excludedAccounts, const ArticleFlagPreviews& previews,
                        const std::function<void(qint64, qint64, ArticleCursor)>& visit) const {
    QVariantList binds;
    // Keep account, folder, search and cutoff in SQL. Include newly unread
    // rows and check starred membership against the same flags as the UI.
    QSqlQuery snapshot(m_db);
    const auto where = unreadWhere(snapshot, view, binds, query, excludedAccounts, previews);
    if (!where) return false;
    const auto unread = includeIds("a.is_read = 0", previews.unreadChanges.keys());
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT a.id, a.unread_revision, a.is_starred, a.published_at FROM articles a "
                             "WHERE %1 AND a.fetched_at <= ? AND %2").arg(unread, *where));
    q.addBindValue(cutoffFetchedAt);
    for (const auto& b : binds) q.addBindValue(b);
    if (!exec(q, "unreadSnapshot")) return false;
    while (q.next()) {
        const auto id = q.value(0).toLongLong();
        if (previews.read.value(id)) continue;
        if (view.filter == ViewFilter::Starred && !previews.star.value(id, q.value(2).toBool())) continue;
        // Each earlier queued transition to unread fires articles_unread_revision.
        visit(id, q.value(1).toLongLong() + previews.unreadChanges.value(id), ArticleCursor{q.value(3).toLongLong(), id});
    }
    return !q.lastError().isValid();
}

QHash<qint64, qint64> Store::unreadSnapshot(const ViewSelector& view, qint64 cutoffFetchedAt,
                                             const SearchQuery& query, const QSet<qint64>& excludedAccounts,
                                             const ArticleFlagPreviews& previews, bool* ok) const {
    if (ok) *ok = false;
    QHash<qint64, qint64> revisions;
    if (!visitUnread(view, cutoffFetchedAt, query, excludedAccounts, previews,
                     [&](qint64 id, qint64 revision, ArticleCursor) { revisions.insert(id, revision); }))
        return {};
    if (ok) *ok = true;
    return revisions;
}

std::optional<Store::UnreadSplit> Store::unreadAround(const ViewSelector& view, qint64 cutoffFetchedAt, ArticleCursor pivot,
                                                      const SearchQuery& query, const QSet<qint64>& excludedAccounts,
                                                      const ArticleFlagPreviews& previews) const {
    UnreadSplit split;
    const bool ok = visitUnread(view, cutoffFetchedAt, query, excludedAccounts, previews,
                                [&](qint64 id, qint64 revision, ArticleCursor at) {
        if (at > pivot) split.newer.insert(id, revision);
        else if (at < pivot) split.older.insert(id, revision);
    });
    if (!ok) return std::nullopt;
    return split;
}

MarkAllReadResult Store::markAllRead(const ViewSelector& view, qint64 cutoffFetchedAt, const QSet<qint64>& excludedAccounts) {
    const auto snapshot = unreadSnapshot(view, cutoffFetchedAt, {}, excludedAccounts);
    return markReadByIds(snapshot.keys(), snapshot, {}, view.includeHidden);
}

MarkAllReadResult Store::markReadByIds(const QList<qint64>& ids, const QHash<qint64, qint64>& revisions,
                                       const QSet<qint64>& excludedAccounts, bool includeHidden) {
    MarkAllReadResult result;
    // Share the confirmation snapshot. Only idsByAccount determines membership.
    result.unreadRevisions = revisions;
    if (ids.isEmpty() || !beginBulk()) return {};
    constexpr int kChunk = 500;
    for (qsizetype i = 0; i < ids.size(); i += kChunk) {
        const auto chunk = ids.mid(i, kChunk);
        const auto marks = QStringList(chunk.size(), QStringLiteral("?")).join(',');
        // A refresh may have deleted or read some rows since the confirmation opened.
        // Recheck inside the write transaction so only changed rows queue a remote read.
        QSqlQuery sel(m_db);
        // A rule may have hidden a confirmed row since. It stays unread.
        sel.prepare(QStringLiteral("SELECT a.id, f.account_id, a.unread_revision FROM articles a JOIN feeds f ON f.id = a.feed_id "
                                   "WHERE a.is_read = 0 AND a.id IN (%1)%2")
                        .arg(marks, includeHidden ? QString() : QStringLiteral(" AND ") + kVisible));
        for (qint64 id : chunk) sel.addBindValue(id);
        if (!exec(sel, "markReadByIds/select")) { endBulk(false); return {}; }
        QList<qint64> eligible;
        while (sel.next()) {
            const auto id = sel.value(0).toLongLong();
            if (excludedAccounts.contains(sel.value(1).toLongLong())) continue;
            if (!revisions.isEmpty() && revisions.value(id, -1) != sel.value(2).toLongLong()) continue;
            eligible << id;
            if (revisions.isEmpty()) result.unreadRevisions.insert(id, sel.value(2).toLongLong());
            result.idsByAccount[sel.value(1).toLongLong()] << id;
        }
        if (sel.lastError().isValid()) { endBulk(false); return {}; }
        if (eligible.isEmpty()) continue;
        QSqlQuery q(m_db);
        q.prepare(QStringLiteral("UPDATE articles SET is_read = 1 WHERE is_read = 0 AND id IN (%1)")
                  .arg(QStringList(eligible.size(), QStringLiteral("?")).join(',')));
        for (qint64 id : eligible) q.addBindValue(id);
        if (!exec(q, "markReadByIds/update")) { endBulk(false); return {}; }
        result.changed += q.numRowsAffected();
    }
    if (result.changed > 0) signalArticlesChanged();
    if (!endBulk()) return {};
    return result;
}

// The caller holds the writer transaction through queue reconciliation. An
// unread revision changes even if the user later toggles back to read.
std::optional<UndoReadResult> Store::undoMarkRead(qint64 accountId, const QList<qint64>& ids,
                                                   const QHash<qint64, qint64>& revisions) {
    Q_ASSERT(m_bulkDepth > 0);
    UndoReadResult result;
    constexpr int chunkSize = 500;
    for (qsizetype i = 0; i < ids.size(); i += chunkSize) {
        const auto chunk = ids.mid(i, chunkSize);
        QSqlQuery select(m_db);
        select.prepare(QStringLiteral("SELECT a.id, a.unread_revision, a.is_read FROM articles a JOIN feeds f ON f.id=a.feed_id "
                                      "WHERE f.account_id=? AND a.id IN (%1)")
                           .arg(QStringList(chunk.size(), QStringLiteral("?")).join(',')));
        select.addBindValue(accountId);
        for (auto id : chunk) select.addBindValue(id);
        if (!exec(select, "undoMarkRead/select")) return std::nullopt;
        QList<qint64> restore;
        while (select.next()) {
            const auto id = select.value(0).toLongLong();
            if (!select.value(2).toBool()) result.keptUnread.insert(id);
            else if (select.value(1).toLongLong() != revisions.value(id, -1)) result.keptRead << id;
            else restore << id;
        }
        if (select.lastError().isValid()) return std::nullopt;
        if (restore.isEmpty()) continue;
        QSqlQuery update(m_db);
        update.prepare(QStringLiteral("UPDATE articles SET is_read=0 WHERE id IN (%1)")
                           .arg(QStringList(restore.size(), QStringLiteral("?")).join(',')));
        for (auto id : restore) update.addBindValue(id);
        if (!exec(update, "undoMarkRead/update") || update.numRowsAffected() != restore.size()) return std::nullopt;
        result.restored.append(restore);
        for (auto id : restore) signalArticlesChanged(id);
    }
    // A second connection can revive a cleared row without notifying our model.
    for (auto id : result.keptUnread) signalArticlesChanged(id);
    return result;
}

// The address as given, unless a login is in it.
static QString withoutLogin(const QString& address) {
    const QUrl url(address);
    return url.userInfo().isEmpty() ? address : url.toString(QUrl::RemoveUserInfo);
}

qint64 Store::saveReadLater(qint64 feedId, const QString& url, qint64 now, const QString& exact) {
    const QString link = withoutLogin(url);
    // The row and its saved item commit together, so a save never leaves an article without its uid.
    // Each of these writes reads first: take the writer up front, so another connection's commit in
    // between cannot fail the write. The same holds for the tag changes below.
    if (!beginBulk(true)) return 0;
    qint64 id = 0;
    QSqlQuery find(m_db);
    const QString section = withoutLogin(exact);
    find.prepare("SELECT id FROM articles WHERE feed_id = ? AND guid IN (?, ?, ?, ?) ORDER BY guid = ? DESC, guid = ? DESC, guid = ? DESC LIMIT 1");
    find.addBindValue(feedId);
    for (const auto& address : {exact, url, section, link, exact, url, section}) find.addBindValue(address);
    if (!exec(find, "saveReadLater/find")) return endBulk(false), 0;
    if (find.next()) id = find.value(0).toLongLong();
    find.finish();
    if (!id && !exact.isEmpty()) {
        // An earlier version stored a page with the login it was saved with. Few links have one, and only the index is read.
        find.prepare("SELECT id, guid FROM articles WHERE feed_id = ? AND guid LIKE '%://%@%' ORDER BY id DESC");
        find.addBindValue(feedId);
        if (!exec(find, "saveReadLater/login")) return endBulk(false), 0;
        while (!id && find.next())
            if (const QString stored = withoutLogin(find.value(1).toString()); stored == link || stored == section) id = find.value(0).toLongLong();
        find.finish();
    }
    if (id) {
        QSqlQuery q(m_db);
        q.prepare("UPDATE articles SET is_read = 0, published_at = ?, fetched_at = ? WHERE id = ?");
        q.addBindValue(now); q.addBindValue(now); q.addBindValue(id);
        if (!exec(q, "saveReadLater/revive")) return endBulk(false), 0;
        signalArticlesChanged(id);
    } else {
        ArticleRecord a;
        a.feedId = feedId; a.guid = link; a.url = link; a.title = link;
        a.contentHtml = QStringLiteral("<p><a href=\"%1\">%1</a></p>").arg(link.toHtmlEscaped());
        a.publishedAt = now; a.fetchedAt = now;
        id = insertRemoteArticle(a);
    }
    const bool saved = id > 0 && ensureSavedItem(id, now);
    return endBulk(saved) && saved ? id : 0;
}

bool Store::saveForRule(const ArticleRecord& article, int& saved) {
    // Feed-supplied: an address without a scheme is not completed to one, as it is for a person.
    if (!isWebUrl(QUrl(article.url))) return true;
    auto target = readLaterUrl(article.url);
    target.setUserInfo({});                             // a relative link has the feed's own login, which must not sync
    // Nor must the feed's whole address, which a link such as "#entry" stands for. It has no page to save.
    if (const auto source = this->feed(article.feedId)) {
        auto own = QUrl(source->url);
        own.setUserInfo({});
        if (subscriptionHash(target) == subscriptionHash(own)
            || (!source->resolvedUrlHash.isEmpty() && subscriptionHash(QUrl(article.url)) == source->resolvedUrlHash)) return true;
    }
    const auto url = target.toString();
    const auto feed = readLaterFeed();
    if (!feed) return false;
    QSqlQuery find(m_db);
    find.prepare("SELECT 1 FROM articles WHERE feed_id = ? AND guid IN (?, ?, ?)");   // a person's may have its login, from an earlier version
    find.addBindValue(*feed); find.addBindValue(url); find.addBindValue(readLaterUrl(article.url).toString());
    find.addBindValue(normalizeWebUrl(article.url).toString());
    if (!exec(find, "saveForRule/find")) return false;
    if (find.next()) return true;
    find.finish();
    const auto id = saveReadLater(*feed, url, readLaterNow() / 1000);
    if (!id) return false;
    // Without a title its page gives it one. An address is none, and may have a login. Without a login but with a
    // space in it, it may be the start of a sentence.
    const auto title = article.title.trimmed();
    const QUrl address(title);
    const bool untitled = title == HtmlText::kUntitled
        || (isWebUrl(address) && (!address.userInfo().isEmpty() || std::none_of(title.cbegin(), title.cend(), [](QChar c) { return c.isSpace(); })));
    QSqlQuery q(m_db);
    q.prepare("UPDATE articles SET title = COALESCE(?, title), author = ? WHERE id = ?");
    q.addBindValue(untitled ? QVariant() : nullIfEmpty(title));
    q.addBindValue(nullIfEmpty(article.author)); q.addBindValue(id);
    if (!exec(q, "saveForRule/title")) return false;
    q.prepare("UPDATE saved_items SET text_wanted = 1 WHERE article_id = ?");
    q.addBindValue(id);
    if (!exec(q, "saveForRule/text")) return false;
    ++saved;
    return true;
}

// The reader resolves relative links against the address it fetched, login included.
static QString withoutLogins(QString html, const QUrl& page) {
    if (!page.userInfo().isEmpty() || page.host().isEmpty()) return html;
    const QRegularExpression login(QStringLiteral("(https?://)[^/?#@\"'<>\\s]*@(?=%1(?![\\w.-]))")
                                       .arg(QRegularExpression::escape(page.host(QUrl::FullyEncoded))), QRegularExpression::CaseInsensitiveOption);
    return html.replace(login, QStringLiteral("\\1"));
}

void Store::setReadLaterContent(qint64 articleId, const QString& title, const QString& author, const QString& text) {
    const auto saved = article(articleId);
    const QString html = saved ? withoutLogins(text, QUrl(saved->url)) : text;
    // An empty field is no content: keep whatever an earlier save stored rather than blank it.
    const QVariant content = nullIfEmpty(html);
    QSqlQuery q(m_db);
    // What a rule saved has its article's title. Only an article without one takes the website's.
    q.prepare("UPDATE articles SET title = CASE WHEN title <> url AND EXISTS (SELECT 1 FROM saved_items s WHERE s.article_id = articles.id "
              "AND s.text_wanted) THEN title ELSE COALESCE(?, title) END, author = COALESCE(?, author), content_html = COALESCE(?, content_html), "
              "reader_html = COALESCE(?, reader_html), body_text = COALESCE(?, body_text) WHERE id = ?");
    q.addBindValue(nullIfEmpty(title)); q.addBindValue(nullIfEmpty(author)); q.addBindValue(content); q.addBindValue(content);
    q.addBindValue(nullIfEmpty(HtmlText::toPlainText(html))); q.addBindValue(articleId);
    if (!beginBulk()) return;
    const bool ok = exec(q, "setReadLaterContent");
    if (ok) signalArticlesChanged();
    endBulk(ok);
}

bool Store::savedPages(const std::function<bool(const SavedPage&)>& visit, std::optional<qint64> articleId) const {
    return visitSavedPages(articleId ? QStringLiteral(" AND a.id = ? ORDER BY a.fetched_at DESC, a.id DESC")
                                     : QStringLiteral(" ORDER BY a.fetched_at DESC, a.id DESC"),
                           articleId ? QVariantList{*articleId} : QVariantList{}, visit);
}

bool Store::savedPagesAfter(qint64 afterId, int limit, const std::function<bool(const SavedPage&)>& visit) const {
    // The unary plus keeps SQLite on the feed index: ordered by rowid it would scan every article.
    return visitSavedPages(QStringLiteral(" AND +a.id > ? ORDER BY +a.id LIMIT ?"), {afterId, limit}, visit);
}

bool Store::visitSavedPages(const QString& tail, const QVariantList& binds, const std::function<bool(const SavedPage&)>& visit) const {
    QSqlQuery q(m_db);
    q.setForwardOnly(true);
    q.prepare(QStringLiteral("SELECT a.id, f.account_id, a.url, a.content_html, "
                             "CASE WHEN a.reader_html IS a.content_html THEN NULL ELSE a.reader_html END FROM articles a "
                             "JOIN feeds f ON f.id = a.feed_id WHERE a.feed_id IN "
                             "(SELECT rf.id FROM feeds rf JOIN accounts ac ON ac.id = rf.account_id WHERE ac.kind = 'readlater')") + tail);
    for (const QVariant& v : binds) q.addBindValue(v);
    if (!exec(q, "savedPages")) return false;
    while (q.next())
        if (!visit({q.value(0).toLongLong(), q.value(1).toLongLong(), q.value(2).toString(), q.value(3).toString(), q.value(4).toString()}))
            return true;
    if (q.lastError().isValid()) {
        qCWarning(rillStore) << "savedPages:" << q.lastError().text();
        return false;
    }
    return true;
}

// ---- Read Later tags --------------------------------------------------

namespace {
// Zero-width joiners hold emoji sequences and some scripts' letters together. Tag characters
// (U+E0020-E007F) spell out subdivision flags such as Scotland's after a black flag. Those are the
// only invisible characters a label keeps.
bool joiner(char32_t c) { return c == 0x200C || c == 0x200D; }
bool tagCharacter(char32_t c) { return c >= 0xE0020 && c <= 0xE007F; }
// A subdivision flag spells its region in tag digits and small letters, then CANCEL TAG.
bool regionTag(char32_t c) { return (c >= 0xE0030 && c <= 0xE0039) || (c >= 0xE0061 && c <= 0xE007A); }
}

QString Store::tagLabel(const QString& text) {
    // Control and format characters (zero-width spaces, byte order marks, direction overrides,
    // stray tag characters) would make a tag that looks like another, or like nothing. Whole code
    // points: format characters beyond the Basic Multilingual Plane come as surrogate pairs.
    const auto points = text.normalized(QString::NormalizationForm_C).simplified().toUcs4();
    QList<char32_t> kept, region;
    kept.reserve(points.size());
    bool flag = false;                  // after a black flag, collecting its region in `region`
    for (const char32_t c : points) {
        const auto category = QChar::category(c);
        if (tagCharacter(c)) {
            // Only a whole, well-formed region after a black flag stays; any other tag characters go.
            if (flag && c == 0xE007F && !region.isEmpty()) kept << region << c;
            if (flag && regionTag(c)) region << c;
            else { flag = false; region.clear(); }
            continue;
        }
        flag = c == 0x1F3F4;
        region.clear();
        if (category == QChar::Other_Control || (category == QChar::Other_Format && !joiner(c))) continue;
        kept << c;
    }
    if (std::all_of(kept.cbegin(), kept.cend(), [](char32_t c) { return joiner(c) || QChar::isSpace(c); })) return {};
    // A dropped character can leave a letter and its accent apart: compose them again.
    return QString::fromUcs4(kept.constData(), kept.size()).simplified().normalized(QString::NormalizationForm_C);
}

QString Store::tagKey(const QString& text) {
    // Joiners change how a label draws, never which word it is: "Ru<ZWJ>st" is Rust. They go first,
    // so a letter and an accent they kept apart compose. Emoji they join (👩‍💻) key as their parts.
    QString key = tagLabel(text);
    key.removeIf([](QChar c) { return joiner(c.unicode()); });
    // Compatibility forms (full-width letters, ligatures) and case, including ß, ẞ and SS, fold
    // together. Folding, upper-casing and folding again applies the full mappings that folding
    // one character at a time would miss.
    return key.simplified().normalized(QString::NormalizationForm_KC).toCaseFolded().toUpper().toCaseFolded()
        .normalized(QString::NormalizationForm_KC);
}

// The article becomes a saved item if it belongs to Read Later. savedAt 0 dates it by its arrival.
bool Store::ensureSavedItem(qint64 articleId, qint64 savedAt) {
    QSqlQuery insert(m_db);
    insert.prepare("INSERT OR IGNORE INTO saved_items(article_id, uid, saved_at) "
                   "SELECT a.id, lower(hex(randomblob(16))), COALESCE(?, a.fetched_at) FROM articles a "
                   "JOIN feeds f ON f.id = a.feed_id JOIN accounts ac ON ac.id = f.account_id "
                   "WHERE a.id = ? AND ac.kind = 'readlater'");
    insert.addBindValue(savedAt > 0 ? QVariant(savedAt) : QVariant(QMetaType::fromType<qint64>()));
    insert.addBindValue(articleId);
    if (!exec(insert, "ensureSavedItem")) return false;
    QSqlQuery found(m_db);
    found.prepare("SELECT 1 FROM saved_items WHERE article_id = ?");
    found.addBindValue(articleId);
    return exec(found, "ensureSavedItem/found") && found.next();
}

std::optional<bool> Store::hasSavedItems() const {
    QSqlQuery q(m_db);
    q.prepare("SELECT EXISTS(SELECT 1 FROM saved_items)");
    if (!exec(q, "hasSavedItems") || !q.next()) return std::nullopt;
    return q.value(0).toBool();
}

std::optional<QString> Store::savedItemUid(qint64 articleId) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT uid FROM saved_items WHERE article_id = ?");
    q.addBindValue(articleId);
    if (!exec(q, "savedItemUid")) return std::nullopt;
    if (q.next()) return q.value(0).toString();
    if (q.lastError().isValid()) return std::nullopt;
    return QString();
}

namespace {
// Tags list by name the same way in every locale: accented letters beside their base letter, then
// by the full key, then oldest first.
void sortTags(QList<TagRecord>& tags) {
    struct Keyed { QString base, key; TagRecord tag; };
    std::vector<Keyed> keyed;
    keyed.reserve(tags.size());
    for (auto& tag : tags) {
        const QString key = Store::tagKey(tag.label);
        QString base = key.normalized(QString::NormalizationForm_KD);
        base.removeIf([](QChar c) { return c.category() == QChar::Mark_NonSpacing; });
        keyed.push_back({std::move(base), key, std::move(tag)});
    }
    std::sort(keyed.begin(), keyed.end(), [](const Keyed& a, const Keyed& b) {
        return std::tie(a.base, a.key, a.tag.id) < std::tie(b.base, b.key, b.tag.id);
    });
    tags.clear();
    for (auto& k : keyed) tags.append(std::move(k.tag));
}
}

std::optional<QList<TagRecord>> Store::tags() const {
    QSqlQuery q(m_db);
    q.prepare("SELECT t.id, t.label, COUNT(l.article_id) FROM tags t LEFT JOIN saved_item_tags l ON l.tag_id = t.id GROUP BY t.id");
    if (!exec(q, "tags")) return std::nullopt;
    QList<TagRecord> out;
    while (q.next()) out.append({q.value(0).toLongLong(), q.value(1).toString(), q.value(2).toInt()});
    if (q.lastError().isValid()) return std::nullopt;
    sortTags(out);
    return out;
}

std::optional<QList<TagRecord>> Store::articleTags(qint64 articleId) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT t.id, t.label FROM saved_item_tags l JOIN tags t ON t.id = l.tag_id WHERE l.article_id = ?");
    q.addBindValue(articleId);
    if (!exec(q, "articleTags")) return std::nullopt;
    QList<TagRecord> out;
    while (q.next()) out.append({q.value(0).toLongLong(), q.value(1).toString(), 1});
    if (q.lastError().isValid()) return std::nullopt;
    sortTags(out);
    return out;
}

std::optional<qint64> Store::tagIdByKey(const QString& key) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT id FROM tags WHERE key = ?");
    q.addBindValue(key);
    if (!exec(q, "tagIdByKey")) return std::nullopt;
    return q.next() ? q.value(0).toLongLong() : 0;
}

namespace {
QString tagLabelError(const QString& label) {
    if (Store::tagKey(label).isEmpty()) return QStringLiteral("Enter a tag name.");
    if (Store::tagLabel(label).toUcs4().size() > Store::kMaxTagLength)
        return QStringLiteral("Tag names can be at most %1 characters long.").arg(Store::kMaxTagLength);
    return {};
}
const QString kTagWriteFailed = QStringLiteral("Could not save the tag.");
TagChange tagFound(qint64 id) { TagChange r; r.id = id; return r; }
TagChange tagRefused(const QString& error) { TagChange r; r.error = error; return r; }
}

// Inside the caller's transaction.
TagChange Store::findOrCreateTag(const QString& label) {
    if (const auto error = tagLabelError(label); !error.isEmpty()) return tagRefused(error);
    const QString key = tagKey(label);
    const auto existing = tagIdByKey(key);
    if (!existing) return tagRefused(kTagWriteFailed);
    if (*existing) return tagFound(*existing);
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO tags(label, key) VALUES (?, ?)");
    q.addBindValue(tagLabel(label));
    q.addBindValue(key);
    if (!exec(q, "createTag")) return tagRefused(kTagWriteFailed);
    signalTagsChanged();
    return tagFound(q.lastInsertId().toLongLong());
}

TagChange Store::createTag(const QString& label) {
    if (const auto error = tagLabelError(label); !error.isEmpty()) return tagRefused(error);
    if (!beginBulk(true)) return tagRefused(kTagWriteFailed);
    auto result = findOrCreateTag(label);
    if (!endBulk(result.ok()) && result.ok()) return tagRefused(kTagWriteFailed);
    return result;
}

TagChange Store::tagArticle(qint64 articleId, const QString& label) {
    if (const auto error = tagLabelError(label); !error.isEmpty()) return tagRefused(error);
    if (!beginBulk(true)) return tagRefused(kTagWriteFailed);
    if (!ensureSavedItem(articleId)) {
        // Nothing was written unless the lookup itself failed.
        const bool failed = m_bulkFailed;
        endBulk(!failed);
        return tagRefused(failed ? kTagWriteFailed : QStringLiteral("Only articles saved to Read Later can have tags."));
    }
    auto result = findOrCreateTag(label);
    if (result.ok()) {
        QSqlQuery q(m_db);
        q.prepare("INSERT OR IGNORE INTO saved_item_tags(article_id, tag_id) VALUES (?, ?)");
        q.addBindValue(articleId);
        q.addBindValue(result.id);
        if (!exec(q, "tagArticle")) result = tagRefused(kTagWriteFailed);
        else if (q.numRowsAffected() > 0) { signalTagsChanged(); signalArticlesChanged(); }
    }
    if (!endBulk(result.ok()) && result.ok()) return tagRefused(kTagWriteFailed);
    return result;
}

bool Store::untagArticle(qint64 articleId, qint64 tagId) {
    if (!beginBulk(true)) return false;
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM saved_item_tags WHERE article_id = ? AND tag_id = ?");
    q.addBindValue(articleId);
    q.addBindValue(tagId);
    const bool ok = exec(q, "untagArticle");
    if (ok && q.numRowsAffected() > 0) { signalTagsChanged(); signalArticlesChanged(); }
    return endBulk(ok);
}

TagChange Store::renameTag(qint64 id, const QString& label) {
    if (const auto error = tagLabelError(label); !error.isEmpty()) return tagRefused(error);
    if (!beginBulk(true)) return tagRefused(kTagWriteFailed);
    const QString key = tagKey(label);
    auto result = tagFound(id);
    QSqlQuery current(m_db);
    current.prepare("SELECT label FROM tags WHERE id = ?");
    current.addBindValue(id);
    const auto other = exec(current, "renameTag/current") ? tagIdByKey(key) : std::nullopt;
    if (!other) {
        result = tagRefused(kTagWriteFailed);
    } else if (!current.next()) {
        result = tagRefused(QStringLiteral("This tag no longer exists."));
    } else if (*other && *other != id) {
        QSqlQuery named(m_db);
        named.prepare("SELECT label FROM tags WHERE id = ?");
        named.addBindValue(*other);
        if (!exec(named, "renameTag/conflict") || !named.next()) result = tagRefused(kTagWriteFailed);
        else {
            result = tagRefused(QStringLiteral("A tag named “%1” already exists.").arg(named.value(0).toString()));
            result.conflictId = *other;
            result.conflictLabel = named.value(0).toString();
        }
    } else if (current.value(0).toString() != tagLabel(label)) {
        QSqlQuery q(m_db);
        q.prepare("UPDATE tags SET label = ?, key = ? WHERE id = ?");
        q.addBindValue(tagLabel(label));
        q.addBindValue(key);
        q.addBindValue(id);
        if (!exec(q, "renameTag")) result = tagRefused(kTagWriteFailed);
        else signalTagsChanged();
    }
    // A refused rename wrote nothing: end it as a success, which is no failed write.
    const bool refused = !result.ok() && result.error != kTagWriteFailed;
    if (!endBulk(result.ok() || refused) && result.ok()) return tagRefused(kTagWriteFailed);
    return result;
}

bool Store::mergeTags(qint64 from, qint64 into) {
    if (from == into || !beginBulk(true)) return false;
    QSqlQuery both(m_db);
    both.prepare("SELECT COUNT(*) FROM tags WHERE id IN (?, ?)");
    both.addBindValue(from);
    both.addBindValue(into);
    bool ok = exec(both, "mergeTags/exist") && both.next() && both.value(0).toInt() == 2;
    both.finish();
    if (ok) {
        // OR IGNORE: an article carrying both tags keeps one link.
        QSqlQuery move(m_db);
        move.prepare("INSERT OR IGNORE INTO saved_item_tags(article_id, tag_id) SELECT article_id, ? FROM saved_item_tags WHERE tag_id = ?");
        move.addBindValue(into);
        move.addBindValue(from);
        QSqlQuery unlink(m_db);
        unlink.prepare("DELETE FROM saved_item_tags WHERE tag_id = ?");
        unlink.addBindValue(from);
        QSqlQuery drop(m_db);
        drop.prepare("DELETE FROM tags WHERE id = ?");
        drop.addBindValue(from);
        ok = exec(move, "mergeTags/move") && exec(unlink, "mergeTags/unlink") && exec(drop, "mergeTags/drop")
             && drop.numRowsAffected() == 1;
    }
    if (ok) { signalTagsChanged(); signalArticlesChanged(); }
    return endBulk(ok) && ok;
}

bool Store::removeTag(qint64 id) {
    if (!beginBulk(true)) return false;
    QSqlQuery unlink(m_db);
    unlink.prepare("DELETE FROM saved_item_tags WHERE tag_id = ?");
    unlink.addBindValue(id);
    QSqlQuery drop(m_db);
    drop.prepare("DELETE FROM tags WHERE id = ?");
    drop.addBindValue(id);
    const bool ok = exec(unlink, "removeTag/unlink") && exec(drop, "removeTag") && drop.numRowsAffected() == 1;
    if (ok) { signalTagsChanged(); signalArticlesChanged(); }
    return endBulk(ok) && ok;
}

// ---- highlights --------------------------------------------------------

namespace {
// An empty text column, never NULL: Qt binds a null QString as NULL.
QString notNull(const QString& text) { return text.isNull() ? QStringLiteral("") : text; }
constexpr auto kHighlightColumns = "id, uid, article_id, quote, prefix, suffix, start_offset, end_offset, text_hash, note, created_at, updated_at";
HighlightRecord highlightFrom(const QSqlQuery& q) {
    HighlightRecord h;
    h.id = q.value(0).toLongLong(); h.uid = q.value(1).toString(); h.articleId = q.value(2).toLongLong();
    h.quote = q.value(3).toString(); h.prefix = q.value(4).toString(); h.suffix = q.value(5).toString();
    h.start = q.value(6).toLongLong(); h.end = q.value(7).toLongLong(); h.textHash = q.value(8).toString();
    h.note = q.value(9).toString(); h.createdAt = q.value(10).toLongLong(); h.updatedAt = q.value(11).toLongLong();
    return h;
}
}

std::optional<QList<HighlightRecord>> Store::highlights(qint64 articleId) const {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT %1 FROM highlights WHERE article_id = ? ORDER BY start_offset, id").arg(kHighlightColumns));
    q.addBindValue(articleId);
    if (!exec(q, "highlights")) return std::nullopt;
    QList<HighlightRecord> out;
    while (q.next()) out.append(highlightFrom(q));
    if (q.lastError().isValid()) return std::nullopt;
    return out;
}

std::optional<HighlightRecord> Store::highlight(qint64 id) const {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT %1 FROM highlights WHERE id = ?").arg(kHighlightColumns));
    q.addBindValue(id);
    if (!exec(q, "highlight") || !q.next()) return std::nullopt;
    return highlightFrom(q);
}

qint64 Store::addHighlight(const HighlightRecord& h, qint64 now) {
    if (h.quote.isEmpty() || h.quote.size() > kMaxHighlightLength || h.note.size() > kMaxNoteLength
        || h.start < 0 || h.end - h.start != h.quote.size() || h.textHash.isEmpty())
        return 0;
    if (!beginBulk(true)) return 0;
    if (!ensureSavedItem(h.articleId)) return endBulk(!m_bulkFailed), 0;
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO highlights(uid, article_id, quote, prefix, suffix, start_offset, end_offset, text_hash, note, created_at, updated_at) "
              "VALUES (lower(hex(randomblob(16))), ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    q.addBindValue(h.articleId); q.addBindValue(h.quote); q.addBindValue(notNull(h.prefix)); q.addBindValue(notNull(h.suffix));
    q.addBindValue(h.start); q.addBindValue(h.end); q.addBindValue(h.textHash); q.addBindValue(notNull(h.note));
    q.addBindValue(now); q.addBindValue(now);
    const bool ok = exec(q, "addHighlight");
    const qint64 id = ok ? q.lastInsertId().toLongLong() : 0;
    if (ok) signalHighlightsChanged(h.articleId);
    return endBulk(ok) ? id : 0;
}

bool Store::noteStillShown(const HighlightRecord& existing, const std::optional<QString>& shown, bool* changed) {
    if (!shown || *shown == existing.note) return true;
    if (changed) *changed = true;
    return false;
}

bool Store::setHighlightNote(qint64 id, const QString& note, qint64 now, const std::optional<QString>& shown, bool* changed) {
    if (changed) *changed = false;
    if (note.size() > kMaxNoteLength) return false;
    if (!beginBulk(true)) return false;
    const auto existing = highlight(id);
    if (!existing || !noteStillShown(*existing, shown, changed)) return endBulk(!m_bulkFailed), false;
    QSqlQuery q(m_db);
    q.prepare("UPDATE highlights SET note = ?, updated_at = ? WHERE id = ?");
    q.addBindValue(notNull(note)); q.addBindValue(now); q.addBindValue(id);
    const bool ok = exec(q, "setHighlightNote") && q.numRowsAffected() == 1;
    if (ok) signalHighlightsChanged(existing->articleId);
    return endBulk(ok);
}

bool Store::removeHighlight(qint64 id, const std::optional<QString>& shown, bool* changed) {
    if (changed) *changed = false;
    if (!beginBulk(true)) return false;
    const auto existing = highlight(id);
    if (!existing || !noteStillShown(*existing, shown, changed)) return endBulk(!m_bulkFailed), false;
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM highlights WHERE id = ?");
    q.addBindValue(id);
    const bool ok = exec(q, "removeHighlight") && q.numRowsAffected() == 1;
    if (ok) signalHighlightsChanged(existing->articleId);
    return endBulk(ok);
}

bool Store::moveHighlights(const QList<HighlightRecord>& moved) {
    if (moved.isEmpty()) return true;
    if (!beginBulk(true)) return false;
    bool ok = true;
    for (const auto& h : moved) {
        QSqlQuery q(m_db);
        q.prepare("UPDATE highlights SET prefix = ?, suffix = ?, start_offset = ?, end_offset = ?, text_hash = ? "
                  "WHERE id = ? AND quote = ?");
        q.addBindValue(notNull(h.prefix)); q.addBindValue(notNull(h.suffix)); q.addBindValue(h.start); q.addBindValue(h.end);
        q.addBindValue(h.textHash); q.addBindValue(h.id); q.addBindValue(h.quote);
        if (!(ok = exec(q, "moveHighlights"))) break;
    }
    return endBulk(ok);
}

QSet<QString> Store::remoteIdsForAccount(qint64 accountId) const {
    QSet<QString> out;
    QSqlQuery q(m_db);
    q.prepare("SELECT a.remote_id FROM articles a JOIN feeds f ON f.id = a.feed_id WHERE f.account_id = ? AND a.remote_id IS NOT NULL");
    q.addBindValue(accountId);
    if (!exec(q, "remoteIdsForAccount")) return out;
    while (q.next()) out.insert(q.value(0).toString());
    return out;
}

RemoteStateResult Store::applyRemoteState(qint64 accountId, const QSet<QString>& unread, const QSet<QString>& starred,
                                          const std::optional<QHash<QString, RemoteStateIds>>& byFeed) {
    RemoteStateResult result;
    if (byFeed && (!unread.isEmpty() || !starred.isEmpty())) return {};
    if (byFeed && byFeed->isEmpty()) return {.ok = true};
    if (!beginBulk()) return {};

    // A pending mark_all_read means the user's bulk "read" intent hasn't reached the server yet:
    // applying the server's still-stale unread list would flip those articles back to unread now,
    // then flip them again once the queued action lands. Hold the read pass back for its scope only.
    bool gateAll = false;
    QSet<qint64> gatedFeeds, gatedFolders;
    {
        QSqlQuery pq(m_db);
        pq.prepare("SELECT scope FROM pending_actions WHERE account_id = ? AND action = 'mark_all_read'");
        pq.addBindValue(accountId);
        if (exec(pq, "applyRemoteState/markAllReadScopes")) {
            while (pq.next()) {
                const QString scope = pq.value(0).toString().section('|', 0, 0);
                if (scope.startsWith("feed:")) gatedFeeds.insert(scope.mid(5).toLongLong());
                else if (scope.startsWith("folder:")) gatedFolders.insert(scope.mid(7).toLongLong());
                else gateAll = true;   // "all", or a scope we can't place
            }
        }
    }

    QSqlQuery q(m_db);
    // A queued star should not prevent a remote read from arriving, or vice versa.
    q.prepare("SELECT a.id, a.remote_id, a.is_read, a.is_starred, a.feed_id, f.folder_id, "
              "EXISTS (SELECT 1 FROM pending_actions p WHERE p.article_id = a.id AND p.account_id = f.account_id AND p.action IN ('read','unread')), "
              "EXISTS (SELECT 1 FROM pending_actions p WHERE p.article_id = a.id AND p.account_id = f.account_id AND p.action IN ('star','unstar')), f.remote_id "
              "FROM articles a JOIN feeds f ON f.id = a.feed_id WHERE f.account_id = ? AND a.remote_id IS NOT NULL");
    q.addBindValue(accountId);
    QSet<QString> seen;
    if (exec(q, "applyRemoteState/select")) {
        while (q.next()) {
            const qint64 id = q.value(0).toLongLong();
            const QString rid = q.value(1).toString();
            bool wantRead, wantStar;
            if (!byFeed) {
                // A bare ID cannot describe independent flags for two feeds.
                const auto before = seen.size();
                seen.insert(rid);
                if (before == seen.size()) {
                    qCWarning(rillStore) << "Ambiguous article state for account" << accountId << "article" << id;
                    endBulk(false);
                    return {};
                }
                wantRead = !unread.contains(rid);
                wantStar = starred.contains(rid);
            } else {
                const auto feed = byFeed->constFind(q.value(8).toString());
                if (feed == byFeed->cend()) continue;
                wantRead = !feed->unreadRemoteIds.contains(rid);
                wantStar = feed->starredRemoteIds.contains(rid);
            }
            const bool readGated = gateAll || q.value(6).toBool() || gatedFeeds.contains(q.value(4).toLongLong())
                                   || (!q.value(5).isNull() && gatedFolders.contains(q.value(5).toLongLong()));
            if (!readGated && q.value(2).toBool() != wantRead) { setRead(id, wantRead); ++result.readChanged; }
            if (!q.value(7).toBool() && q.value(3).toBool() != wantStar) { setStarred(id, wantStar); ++result.starChanged; }
        }
    }
    if (!endBulk()) return {};
    result.ok = true;
    return result;
}

int Store::unreadCount(const ViewSelector& view, const SearchQuery& query,
                       const QSet<qint64>& excludedAccounts, bool* ok) const {
    if (ok) *ok = false;
    QVariantList binds;
    QSqlQuery snapshot(m_db);
    const auto where = unreadWhere(snapshot, view, binds, query, excludedAccounts);
    if (!where) return {};
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT COUNT(*) FROM articles a WHERE a.is_read = 0 AND %1").arg(*where));
    for (const auto& b : binds) q.addBindValue(b);
    if (!exec(q, "unreadCount") || !q.next()) return 0;
    if (ok) *ok = true;
    return q.value(0).toInt();
}

QList<qint64> Store::unreadAccountIds(const ViewSelector& view, const SearchQuery& query, bool* ok) const {
    if (ok) *ok = false;
    QList<qint64> out;
    QVariantList binds;
    QSqlQuery snapshot(m_db);
    const auto where = unreadWhere(snapshot, view, binds, query);
    if (!where) return {};
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT DISTINCT f.account_id FROM articles a JOIN feeds f ON f.id = a.feed_id "
                             "WHERE a.is_read = 0 AND %1").arg(*where));
    for (const auto& b : binds) q.addBindValue(b);
    if (!exec(q, "unreadAccountIds")) return out;
    while (q.next()) out.append(q.value(0).toLongLong());
    if (q.lastError().isValid()) return {};
    if (ok) *ok = true;
    return out;
}

QList<ArticleRecord> Store::search(const ViewSelector& view, const SearchQuery& query, int limit, Fields fields, int offset,
                                   const QSet<qint64>& hidden, bool* ok) const {
    ArticlePage page;
    if (!query.isEmpty()) page = queryArticles(view, query, limit, offset, fields, hidden, {}, {});
    if (ok) *ok = page.ok;
    return std::move(page.rows);
}

QList<ArticleRecord> Store::searchAmong(const QList<qint64>& ids, const SearchQuery& query, Fields fields, bool* ok) const {
    if (ok) *ok = false;
    if (ids.isEmpty() || query.isEmpty()) {
        if (ok) *ok = true;
        return {};
    }
    QSqlQuery snapshot(m_db);
    if (!pinSnapshot(snapshot)) return {};
    // Resolve against the entire subset, never against separate chunks.
    const auto where = "a.id IN (" + articleIds(ids) + ')';
    const auto match = query.match(m_db, where, {});
    if (!match) return {};
    QList<ArticleRecord> out;
    if (!match->isEmpty()) {
        QSqlQuery q(m_db);
        q.prepare(QStringLiteral("SELECT %1 FROM articles_fts f JOIN articles a ON a.id = f.rowid "
                                 "WHERE articles_fts MATCH ? AND %2").arg(aliasedColumns(fields), where));
        q.addBindValue(*match);
        if (!q.exec()) { qCWarning(rillStore) << "searchAmong" << q.lastError().text(); return {}; }
        while (q.next()) out.append(articleFrom(q));
        if (q.lastError().isValid()) return {};
    }
    if (ok) *ok = true;
    return out;
}

UnreadCounts Store::unreadCounts(bool includeHidden, std::optional<DayInterval> today) const {
    UnreadCounts c;
    QHash<qint64, qint64> parents;
    {
        QSqlQuery q(m_db);
        q.prepare("SELECT f.id, p.id FROM folders f JOIN folders p ON p.id = f.parent_id AND p.account_id = f.account_id");
        exec(q, "unreadCounts/parents");
        while (q.next()) parents.insert(q.value(0).toLongLong(), q.value(1).toLongLong());
    }
    QHash<qint64, qint64> feedFolder;
    QHash<qint64, bool> feedIsReadLater;
    QHash<qint64, qint64> feedAccount;
    {
        QSqlQuery q(m_db);
        q.prepare("SELECT f.id, d.id, f.account_id, ac.kind FROM feeds f JOIN accounts ac ON ac.id = f.account_id "
                  "LEFT JOIN folders d ON d.id = f.folder_id AND d.account_id = f.account_id");
        exec(q, "unreadCounts/feeds");
        while (q.next()) {
            const qint64 id = q.value(0).toLongLong();
            if (!q.value(1).isNull()) feedFolder[id] = q.value(1).toLongLong();
            feedAccount[id] = q.value(2).toLongLong();
            feedIsReadLater[id] = q.value(3).toString() == "readlater";
        }
    }
    const auto addToFolders = [&](QHash<qint64, int>& counts, qint64 feedId, int n) {
        auto id = feedFolder.value(feedId);
        for (int depth = 0; id && depth < kMaxFolderDepth; ++depth) {
            counts[id] += n;
            id = parents.value(id);
        }
    };
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT a.feed_id, COUNT(*) FROM articles a WHERE a.is_read = 0%1 GROUP BY a.feed_id")
                  .arg(includeHidden ? QString() : QStringLiteral(" AND ") + kVisible));
    exec(q, "unreadCounts/perFeed");
    while (q.next()) {
        const qint64 feedId = q.value(0).toLongLong();
        const int n = q.value(1).toInt();
        c.perFeed[feedId] = n;
        c.total += n;
        addToFolders(c.perFolder, feedId, n);
        if (feedIsReadLater.value(feedId)) c.readLater += n;
        c.perAccount[feedAccount.value(feedId)] += n;
    }
    QSqlQuery starredQ(m_db);
    starredQ.prepare("SELECT feed_id, COUNT(*) FROM articles WHERE is_starred = 1 GROUP BY feed_id");
    exec(starredQ, "unreadCounts/starred");
    while (starredQ.next()) {
        const qint64 feedId = starredQ.value(0).toLongLong();
        const int n = starredQ.value(1).toInt();
        c.starredPerFeed[feedId] = n;
        c.starred += n;
        addToFolders(c.starredPerFolder, feedId, n);
        if (feedIsReadLater.value(feedId)) c.readLaterStarred += n;
        c.starredPerAccount[feedAccount.value(feedId)] += n;
    }
    for (const bool starred : {false, true}) {
        QSqlQuery tagged(m_db);
        // The links drive the join: from the flag's side it would read every unread article, tags or not.
        tagged.prepare(QStringLiteral("SELECT l.tag_id, COUNT(*) FROM saved_item_tags l CROSS JOIN articles a ON a.id = l.article_id "
                                      "WHERE %1 GROUP BY l.tag_id")
                           .arg(starred ? QStringLiteral("a.is_starred = 1")
                                        : QStringLiteral("a.is_read = 0") + (includeHidden ? QString() : QStringLiteral(" AND ") + kVisible)));
        exec(tagged, "unreadCounts/tags");
        while (tagged.next()) (starred ? c.starredPerTag : c.perTag)[tagged.value(0).toLongLong()] = tagged.value(1).toInt();
    }
    if (!today) return c;
    // Both scans use the flag's (flag, published_at) index.
    const auto visible = includeHidden ? QString() : QStringLiteral(" AND ") + kVisible;
    for (const bool starred : {false, true}) {
        QSqlQuery day(m_db);
        day.prepare(QStringLiteral("SELECT a.feed_id, COUNT(*) FROM articles a WHERE %1 "
                                   "AND a.published_at >= ? AND a.published_at < ?%2 GROUP BY a.feed_id")
                        .arg(starred ? QStringLiteral("a.is_starred = 1") : QStringLiteral("a.is_read = 0"),
                             starred ? QString() : visible));
        day.addBindValue(today->start);
        day.addBindValue(today->end);
        exec(day, "unreadCounts/today");
        while (day.next()) {
            const int n = day.value(1).toInt();
            (starred ? c.todayStarred : c.today) += n;
            (starred ? c.todayStarredPerAccount : c.todayPerAccount)[feedAccount.value(day.value(0).toLongLong())] += n;
        }
    }
    return c;
}

int Store::prune(int retentionDays, qint64 now, const QList<qint64>& accountIds, const QList<qint64>& keep) {
    // Rows with a queued action stay: the FK cascade would drop the action and the server would never learn.
    QString where = QStringLiteral(
        "is_read = 1 AND is_starred = 0 AND published_at < ? AND feed_id NOT IN "
        "(SELECT f.id FROM feeds f JOIN accounts ac ON ac.id = f.account_id WHERE ac.kind = 'readlater') "
        "AND NOT EXISTS (SELECT 1 FROM pending_actions p WHERE p.article_id = articles.id)");
    if (!accountIds.isEmpty())
        where += " AND feed_id IN (SELECT id FROM feeds WHERE account_id IN ("
            + QStringList(accountIds.size(), "?").join(',') + "))";
    if (!keep.isEmpty()) where += " AND id NOT IN (" + articleIds(keep) + ')';
    const qint64 cutoff = now - qint64(retentionDays) * 86400;
    if (!beginBulk()) return 0;
    // Every row leaves a tombstone. It stops the next fetch of a local feed that still carries the
    // article from re-inserting it as unread. An article may return once its feed has dropped it, and
    // a server's article at any time, with the server's flags. The tombstone stays, so noteArrival
    // knows that it is not new.
    QSqlQuery mark(m_db);
    // Historical rows cannot suppress a different publisher's current items.
    mark.prepare("INSERT OR REPLACE INTO pruned_articles(feed_id, guid, url, published_at, seen_at, address_revision) "
                 "SELECT feed_id, COALESCE(source_guid, guid), url, published_at, ?, address_revision FROM articles WHERE "
                 "(remote_id IS NOT NULL OR address_revision = (SELECT address_revision FROM feeds WHERE id = articles.feed_id)) AND " + where);
    mark.addBindValue(now); mark.addBindValue(cutoff);
    for (auto id : accountIds) mark.addBindValue(id);
    int n = 0;
    if (exec(mark, "prune/tombstones")) {
        QSqlQuery q(m_db);
        q.prepare("DELETE FROM articles WHERE " + where);
        q.addBindValue(cutoff);
        for (auto id : accountIds) q.addBindValue(id);
        if (exec(q, "prune")) n = q.numRowsAffected();
    }
    if (n > 0) signalArticlesChanged();
    return endBulk() ? n : 0;
}

// ---- rules --------------------------------------------------------------

namespace {
QString busy() { return QStringLiteral("The library is busy. Try again in a moment."); }
QString tooSlow(const FilterRule& rule) {
    return QStringLiteral("“%1” is too slow to run on every article. Simplify the pattern.").arg(rule.pattern);
}
// The first rule whose matches cost more than the budget allows, if any. The
// slowest match is left out, so one pause of the thread cannot reject a rule.
std::optional<qint64> overBudget(const ContentFilter::Stats& stats, const Store::FilterBudget& budget) {
    for (auto it = stats.cbegin(); it != stats.cend(); ++it) {
        const auto samples = it->evaluations - 1;
        const auto spent = it->nanos - it->worstNanos;
        const int enough = std::max(budget.minSamples, 1);
        // Long texts can cost so much that waiting for a fair average would freeze the window.
        if (samples >= enough ? spent > budget.maxAverageNanos * samples : spent > budget.maxAverageNanos * enough * 20)
            return it.key();
    }
    return std::nullopt;
}
FilterRule normalized(FilterRule rule) {
    if (!rule.regex || rule.pattern.trimmed().isEmpty()) rule.pattern = rule.pattern.simplified();
    if (rule.kind == FilterRule::Kind::Hide) rule.markRead = rule.star = rule.saveLater = rule.notify = false;
    if (rule.feedId) rule.folderId = 0;
    if (rule.feedId || rule.folderId) rule.accountId = 0;
    return rule;
}
// What a rule sees of article `a`. The last columns are only read for a rule that needs them: a rule
// change goes through the whole library, and the text is long. Its start is cut in bytes, at most
// three for each unit of UTF-16: SQLite ends a text at a NUL, which the matcher reads past.
QString inputColumns(ContentFilter::Reads reads) {
    QString sql = QStringLiteral("a.feed_id, a.title, a.summary");
    if (reads.author) sql += QStringLiteral(", a.author");
    if (reads.link) sql += QStringLiteral(", a.url");
    if (reads.text) sql += QStringLiteral(", substr(CAST(a.body_text AS BLOB), 1, %1)").arg(3 * (ContentFilter::kMaxTextLength + 1));
    return sql;
}
FilterInput inputFrom(const QSqlQuery& q, int column, ContentFilter::Reads reads) {
    FilterInput article;
    article.feedId = q.value(column).toLongLong();
    article.title = q.value(++column).toString();
    article.summary = q.value(++column).toString();
    if (reads.author) article.author = q.value(++column).toString();
    if (reads.link) article.link = q.value(++column).toString();
    if (reads.text) article.text = QString::fromUtf8(q.value(++column).toByteArray());
    return article;
}
bool hides(const FilterRule& rule) { return rule.enabled && rule.kind == FilterRule::Kind::Hide; }
}

Store::FilterBudget Store::setFilterBudget(FilterBudget budget) { return std::exchange(s_filterBudget, budget); }
int Store::setOrderedWindow(int rows) { return std::exchange(s_orderedWindow, std::max(rows, 1)); }

Store::PageQueryObserver Store::setPageQueryObserver(PageQueryObserver observer) {
    return std::exchange(s_pageQueryObserver, std::move(observer));
}

QString Store::scopeFeeds(const ViewSelector& view, QVariantList& binds) const {
    if (view.kind == ViewKind::Feed) {
        binds << view.id;
        return QStringLiteral("SELECT ?");
    }
    QString sql = QStringLiteral("SELECT id FROM feeds WHERE 1 = 1");
    if (view.kind == ViewKind::Folder) { sql += " AND id IN (" + folderFeeds + ')'; binds << view.id; }
    if (view.accountId != 0) { sql += " AND account_id = ?"; binds << view.accountId; }
    return sql;
}

std::optional<bool> Store::walksOwnFeeds(const ViewSelector& view) const {
    QVariantList binds;
    const auto feeds = scopeFeeds(view, binds);
    QString key = QString::number(int(view.filter)) + '|' + feeds;
    for (const auto& b : std::as_const(binds)) key += '|' + b.toString();
    // The answer only picks an index, never rows. It holds until this Store writes articles or
    // feeds or another connection commits. One that took many index rows to count is kept a while
    // longer, so a sync committing feed after feed does not pay for it on every page. After a
    // drastic change (the backlog read, a large import) such an answer can pick the slower index
    // until it expires: no worse than that page cost before the choice existed, or the original walk.
    const auto version = dataVersion();
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (const auto known = m_backlogDecisions.constFind(key); known != m_backlogDecisions.cend()) {
        const bool current = version && known->version == version && known->stamp == m_writeStamp;
        const bool dear = known->read > s_decisionReuse.minRead && now - known->at < s_decisionReuse.maxAgeMs;
        if (current || dear) return known->answer;
    }
    const auto counted = flaggedBacklogExceeds(view.filter, feeds, binds);
    if (!counted) return std::nullopt;
    if (version) m_backlogDecisions.insert(key, {counted->first, counted->second, now, m_writeStamp, version});
    return counted->first;
}

Store::DecisionReuse Store::setDecisionReuse(DecisionReuse reuse) { return std::exchange(s_decisionReuse, reuse); }

std::optional<std::pair<bool, qint64>> Store::flaggedBacklogExceeds(ViewFilter filter, const QString& feedsSql,
                                                                    const QVariantList& feedBinds) const {
    // Count both sides through their indexes, each only up to a bound that doubles until one of
    // them is counted whole. That reads up to about twelve times the smaller of the scope and half
    // the backlog, so neither a large scope nor a large backlog is read whole just to decide. Past
    // the last bound both sides exceed a million rows: the scope's own index reads at most the
    // scope, so it is preferred. (A scope that holds
    // most of such a backlog would have done better with the flag's index; at that size neither
    // count is affordable on every change.) The second value is how many index rows were read.
    const qint64 cap = s_decisionReuse.cap;
    QSqlQuery size(m_db), backlog(m_db);
    size.prepare("SELECT COUNT(*) FROM (SELECT 1 FROM articles WHERE feed_id IN (" + feedsSql + ") LIMIT ?)");
    backlog.prepare(filter == ViewFilter::Starred ? "SELECT COUNT(*) FROM (SELECT 1 FROM articles WHERE is_starred = 1 LIMIT ?)"
                                                  : "SELECT COUNT(*) FROM (SELECT 1 FROM articles WHERE is_read = 0 LIMIT ?)");
    qint64 read = 0;
    for (qint64 bound = 1024; bound <= cap; bound *= 2) {
        for (int i = 0; i < feedBinds.size(); ++i) size.bindValue(i, feedBinds[i]);
        size.bindValue(int(feedBinds.size()), bound + 1);
        if (!exec(size, "flaggedBacklog/scope") || !size.next()) return std::nullopt;
        const qint64 rows = size.value(0).toLongLong();
        size.finish();
        backlog.bindValue(0, 2 * bound + 1);
        if (!exec(backlog, "flaggedBacklog") || !backlog.next()) return std::nullopt;
        const qint64 flagged = backlog.value(0).toLongLong();
        backlog.finish();
        read += rows + flagged;
        if (rows <= bound) return std::pair{flagged > 2 * rows, read};   // the scope counted whole; the backlog past twice it
        if (flagged <= 2 * bound) return std::pair{false, read};         // the backlog counted whole; the scope holds over half
    }
    return std::pair{true, read};
}

bool Store::hasOrderedIndex() const {
    if (!m_orderedIndex) {
        QSqlQuery q(m_db);
        if (!q.exec("SELECT 1 FROM sqlite_master WHERE type = 'index' AND name = 'articles_published'")) return false;
        m_orderedIndex = q.next();
    }
    return *m_orderedIndex;
}

bool Store::FilterState::hides(const FilterInput& article) const {
    return !hide.isEmpty() && !readLaterFeeds.contains(article.feedId) && hide.matchingRule(article).has_value();
}

std::optional<QList<FilterRule>> Store::loadFilterRules() const {
    QSqlQuery q(m_db);
    q.setForwardOnly(true);
    if (!q.exec("SELECT id, pattern, is_regex, match_title, match_summary, enabled, match_author, match_text, match_link, "
                "acts, mark_read, star, account_id, folder_id, feed_id, save_later, notify FROM filter_rules ORDER BY id")) {
        qCWarning(rillStore) << "filterRules failed:" << q.lastError().text();
        return std::nullopt;
    }
    QList<FilterRule> rules;
    while (q.next()) {
        FilterRule r;
        r.id = q.value(0).toLongLong();
        r.pattern = q.value(1).toString();
        r.regex = q.value(2).toBool();
        r.title = q.value(3).toBool();
        r.summary = q.value(4).toBool();
        r.enabled = q.value(5).toBool();
        r.author = q.value(6).toBool();
        r.text = q.value(7).toBool();
        r.link = q.value(8).toBool();
        r.kind = q.value(9).toBool() ? FilterRule::Kind::Act : FilterRule::Kind::Hide;
        r.markRead = q.value(10).toBool();
        r.star = q.value(11).toBool();
        r.accountId = q.value(12).toLongLong();
        r.folderId = q.value(13).toLongLong();
        r.feedId = q.value(14).toLongLong();
        r.saveLater = q.value(15).toBool();
        r.notify = q.value(16).toBool();
        rules << r;
    }
    if (q.lastError().isValid()) return std::nullopt;
    return rules;
}

QList<FilterRule> Store::filterRules() const { return loadFilterRules().value_or(QList<FilterRule>{}); }

bool Store::hasActiveFilters() const {
    QSqlQuery q(m_db);
    if (!q.exec("SELECT EXISTS (SELECT 1 FROM filter_rules WHERE enabled = 1 AND acts = 0)") || !q.next()) return true;
    return q.value(0).toBool();
}

std::optional<qint64> Store::hiddenCount() const {
    QSqlQuery q(m_db);
    if (!q.exec(QStringLiteral("SELECT COUNT(*) FROM articles a WHERE NOT ") + kVisible) || !q.next()) return std::nullopt;
    return q.value(0).toLongLong();
}

// Another connection may change the rules between transactions. Inside one,
// the rules read first are the rules every write of that transaction sees.
const Store::FilterState* Store::filterState() const {
    if (m_filterState && m_bulkDepth > 0 && m_filterSerial == m_bulkSerial) return m_filterState.get();
    const auto rules = loadFilterRules();
    if (!rules) return nullptr;
    QSqlQuery q(m_db);
    if (!q.exec("SELECT f.id FROM feeds f JOIN accounts ac ON ac.id = f.account_id WHERE ac.kind = 'readlater'")) return nullptr;
    QSet<qint64> readLater;
    while (q.next()) readLater.insert(q.value(0).toLongLong());
    if (q.lastError().isValid()) return nullptr;
    auto state = std::make_shared<FilterState>();
    state->rules = *rules;
    // Compile the rules only when they change.
    if (m_filterState && m_filterState->rules == *rules) {
        state->hide = m_filterState->hide;
        state->act = m_filterState->act;
    } else {
        QList<FilterRule> hide, act;
        for (const auto& rule : *rules) (rule.kind == FilterRule::Kind::Hide ? hide : act) << rule;
        state->hide = ContentFilter(hide);
        state->act = ContentFilter(act);
    }
    // Which feeds a limited rule covers changes on its own, when a feed or folder moves.
    for (const auto& rule : *rules) {
        if (!rule.enabled || !rule.limited()) continue;
        const auto feeds = ruleFeeds(rule);
        if (!feeds) return nullptr;
        (rule.kind == FilterRule::Kind::Hide ? state->hide : state->act).limitTo(rule.id, *feeds);
    }
    state->readLaterFeeds = std::move(readLater);
    m_filterState = std::move(state);
    m_filterSerial = m_bulkDepth > 0 ? m_bulkSerial : 0;
    return m_filterState.get();
}

std::optional<QSet<qint64>> Store::ruleFeeds(const FilterRule& rule) const {
    if (rule.feedId) return QSet<qint64>{rule.feedId};
    if (rule.folderId) {
        bool ok = false;
        const auto feeds = folderFeedIds(rule.folderId, &ok);
        return ok ? std::optional(feeds) : std::nullopt;
    }
    QSqlQuery q(m_db);
    q.prepare("SELECT id FROM feeds WHERE account_id = ?");
    q.addBindValue(rule.accountId);
    if (!exec(q, "ruleFeeds")) return std::nullopt;
    QSet<qint64> feeds;
    while (q.next()) feeds.insert(q.value(0).toLongLong());
    if (q.lastError().isValid()) return std::nullopt;
    return feeds;
}

int Store::filterRuleCount() const {
    QSqlQuery q(m_db);
    return q.exec("SELECT COUNT(*) FROM filter_rules") && q.next() ? q.value(0).toInt() : -1;
}

QString Store::applyFilterRules(bool enforceBudget, const QList<qint64>& feeds) {
    Q_ASSERT(m_bulkDepth > 0);
    m_filterSerial = 0;
    const auto* state = filterState();
    if (!state) return busy();
    const auto budget = s_filterBudget;
    ContentFilter::Stats stats;
    QList<qint64> hide, show;
    QSqlQuery q(m_db);
    q.setForwardOnly(true);
    const auto reads = state->hide.reads();
    int row = 0;
    if (!q.exec("SELECT a.id, a.filtered, " + inputColumns(reads) + " FROM articles a"
                + (feeds.isEmpty() ? QString() : " WHERE a.feed_id IN (" + articleIds(feeds) + ')'))) return busy();
    while (q.next()) {
        const auto id = q.value(0).toLongLong();
        const auto article = inputFrom(q, 2, reads);
        const bool want = !state->readLaterFeeds.contains(article.feedId)
            && state->hide.matchingRule(article, enforceBudget ? &stats : nullptr);
        if (want != q.value(1).toBool()) (want ? hide : show) << id;
        if (enforceBudget && (reads.text || ++row % 32 == 0)) {
            if (const auto slow = overBudget(stats, budget)) {
                for (const auto& rule : state->rules) if (rule.id == *slow) return tooSlow(rule);
                return tooSlow({});
            }
        }
    }
    if (q.lastError().isValid()) return busy();
    q.finish();
    if (enforceBudget) {
        if (const auto slow = overBudget(stats, budget)) {
            for (const auto& rule : state->rules) if (rule.id == *slow) return tooSlow(rule);
            return tooSlow({});
        }
    }
    constexpr int kChunk = 500;
    for (const auto& [ids, value] : {std::pair{&hide, 1}, std::pair{&show, 0}}) {
        for (qsizetype i = 0; i < ids->size(); i += kChunk) {
            const auto chunk = ids->mid(i, kChunk);
            QSqlQuery update(m_db);
            update.prepare(QStringLiteral("UPDATE articles SET filtered = %1 WHERE id IN (%2)").arg(value).arg(articleIds(chunk)));
            if (!exec(update, "applyFilterRules")) return busy();
        }
    }
    if (!hide.isEmpty() || !show.isEmpty()) signalArticlesChanged();
    return {};
}

bool Store::refilterMovedFeeds() {
    QSqlQuery q(m_db);
    q.prepare("SELECT feed_id FROM refilter_feeds");
    if (!exec(q, "refilterMovedFeeds")) return false;
    QList<qint64> feeds;
    while (q.next()) feeds << q.value(0).toLongLong();
    if (q.lastError().isValid()) return false;
    q.finish();
    if (feeds.isEmpty()) return true;
    if (!applyFilterRules(false, feeds).isEmpty()) return false;
    q.prepare("DELETE FROM refilter_feeds");
    return exec(q, "refilterMovedFeeds/clear");
}

bool Store::noteArrival(qint64 articleId, const QList<qint64>& rules, const QString& otherGuid) {
    QSqlQuery q(m_db);
    // Address revisions tell publishers apart. A server's feed keeps its articles whatever its address.
    q.prepare("INSERT INTO rule_matches(article_id, rule_id) SELECT a.id, ? FROM articles a JOIN feeds f ON f.id = a.feed_id "
              "WHERE a.id = ? AND f.backlog_revision >= 0 AND (a.remote_id IS NOT NULL OR f.backlog_revision = f.address_revision) "
              "AND NOT EXISTS (SELECT 1 FROM pruned_articles p WHERE p.feed_id = a.feed_id AND p.guid IN (COALESCE(a.source_guid, a.guid), ?) "
              "AND (a.remote_id IS NOT NULL OR p.address_revision = f.address_revision))");
    for (auto rule : rules) {
        q.bindValue(0, rule); q.bindValue(1, articleId);
        q.bindValue(2, otherGuid);
        if (!exec(q, "noteArrival")) return false;
    }
    return true;
}

bool Store::hasArrivedArticles(qint64 accountId) const {
    QSqlQuery q(m_db);
    // CROSS JOIN starts from the few matches. SQLite would start from every article of the account.
    q.prepare("SELECT 1 FROM rule_matches n CROSS JOIN articles a ON a.id = n.article_id "
              "CROSS JOIN feeds f ON f.id = a.feed_id WHERE f.account_id = ? LIMIT 1");
    q.addBindValue(accountId);
    return !exec(q, "hasArrivedArticles") || q.next();   // a failed lookup leaves the answer to the run
}

std::optional<RuleActions> Store::runArrivalRules(qint64 accountId, const std::optional<QSet<QString>>& remoteFeeds) {
    const auto fail = [this] { endBulk(false); return std::nullopt; };
    if (!beginBulk(/*reserveWriter=*/true)) return std::nullopt;
    QSqlQuery q(m_db);
    q.setForwardOnly(true);
    // A rule switched off since then does nothing.
    q.prepare("SELECT n.article_id, f.remote_id, a.is_read = 0 AND MAX(r.mark_read AND r.enabled), a.is_starred = 0 AND MAX(r.star AND r.enabled), "
              "MAX(r.save_later AND r.enabled), a.url, a.title, a.author, a.feed_id, MAX(r.notify AND r.enabled), "
              "a.is_read = 0 AND MAX(r.notify AND r.mark_read AND r.enabled) FROM rule_matches n CROSS JOIN filter_rules r ON r.id = n.rule_id CROSS JOIN articles a ON a.id = n.article_id "
              "CROSS JOIN feeds f ON f.id = a.feed_id WHERE f.account_id = ? GROUP BY n.article_id ORDER BY n.article_id");
    q.addBindValue(accountId);
    if (!exec(q, "runArrivalRules")) return fail();
    RuleActions done;
    QList<qint64> matched;
    QList<ArticleRecord> links;
    while (q.next()) {
        if (remoteFeeds && !remoteFeeds->contains(q.value(1).toString())) continue;
        const auto id = q.value(0).toLongLong();
        matched << id;
        if (q.value(2).toBool()) done.read << id;
        if (q.value(3).toBool()) done.starred << id;
        if (q.value(4).toBool()) {
            ArticleRecord link;
            link.url = q.value(5).toString(); link.title = q.value(6).toString(); link.author = q.value(7).toString();
            link.feedId = q.value(8).toLongLong();
            links << link;
        }
        if (q.value(9).toBool()) done.notify.append({id, q.value(10).toBool()});
    }
    if (q.lastError().isValid()) return fail();
    q.finish();
    for (auto id : std::as_const(done.read)) setRead(id, true);
    for (auto id : std::as_const(done.starred)) setStarred(id, true);
    for (const auto& link : std::as_const(links)) if (!saveForRule(link, done.saved)) return fail();
    constexpr int kChunk = 500;
    for (qsizetype i = 0; i < matched.size(); i += kChunk) {
        QSqlQuery clear(m_db);
        clear.prepare("DELETE FROM rule_matches WHERE article_id IN (" + articleIds(matched.mid(i, kChunk)) + ')');
        if (!exec(clear, "runArrivalRules/clear")) return fail();
    }
    if (!endBulk()) return std::nullopt;
    return done;
}

// Writes and re-evaluates in one reserved transaction, so a rejected rule
// leaves the stored rules and every article as they were.
QString Store::changeFilterRules(const std::function<QString()>& write, bool enforceBudget) {
    if (!beginBulk(/*reserveWriter=*/true)) return busy();
    const auto hiding = [this] {
        auto rules = loadFilterRules();
        if (rules) rules->removeIf([](const FilterRule& rule) { return !hides(rule); });
        return rules;
    };
    const auto before = hiding();
    auto error = before ? write() : busy();
    // A rule that acts, or is off, hides nothing.
    if (error.isEmpty() && hiding() != before) error = applyFilterRules(enforceBudget);
    if (error.isEmpty()) m_pendingRulesChanged = true;
    if (!endBulk(error.isEmpty()) && error.isEmpty()) error = busy();
    m_filterSerial = 0;
    return error;
}

FilterSaveResult Store::saveFilterRule(const FilterRule& input) {
    const auto rule = normalized(input);
    if (auto error = ContentFilter::validate(rule); !error.isEmpty()) return {0, error};
    qint64 id = rule.id;
    const auto error = changeFilterRules([&]() -> QString {
        QSqlQuery q(m_db);
        q.prepare("SELECT (? IS NULL OR EXISTS (SELECT 1 FROM accounts WHERE id = ?)) "
                  "AND (? IS NULL OR EXISTS (SELECT 1 FROM folders WHERE id = ?)) "
                  "AND (? IS NULL OR EXISTS (SELECT 1 FROM feeds WHERE id = ?))");
        const auto target = [](qint64 id) { return id ? QVariant(id) : QVariant(); };
        for (auto limit : {rule.accountId, rule.folderId, rule.feedId}) { q.addBindValue(target(limit)); q.addBindValue(target(limit)); }
        if (!exec(q, "saveFilterRule/limit") || !q.next()) return busy();
        if (!q.value(0).toBool()) return QStringLiteral("The account, folder or feed of this rule was removed.");
        q.finish();
        if (rule.enabled && rule.kind == FilterRule::Kind::Act)
            if (auto slow = scanFilterRule(rule, 0).error; !slow.isEmpty()) return slow;
        if (id) {
            // What waits for an edited rule matched the old one, unless only its actions changed.
            const auto rules = loadFilterRules();
            if (!rules) return busy();
            for (auto old : *rules) {
                old.markRead = rule.markRead; old.star = rule.star; old.saveLater = rule.saveLater; old.notify = rule.notify; old.enabled = rule.enabled;
                if (old.id != id || old == rule) continue;
                q.prepare("DELETE FROM rule_matches WHERE rule_id = ?");
                q.addBindValue(id);
                if (!exec(q, "saveFilterRule/matches")) return busy();
            }
        }
        const std::pair<const char*, QVariant> values[] = {
            {"pattern", notNullText(rule.pattern)}, {"is_regex", int(rule.regex)}, {"match_title", int(rule.title)},
            {"match_summary", int(rule.summary)}, {"match_author", int(rule.author)}, {"match_text", int(rule.text)},
            {"match_link", int(rule.link)}, {"enabled", int(rule.enabled)}, {"acts", int(rule.kind == FilterRule::Kind::Act)},
            {"mark_read", int(rule.markRead)}, {"star", int(rule.star)}, {"save_later", int(rule.saveLater)}, {"notify", int(rule.notify)}, {"account_id", target(rule.accountId)},
            {"folder_id", target(rule.folderId)}, {"feed_id", target(rule.feedId)}};
        QStringList names, marks;
        for (const auto& [name, value] : values) { names << QString::fromLatin1(name); marks << QStringLiteral("?"); }
        if (id) q.prepare("UPDATE filter_rules SET " + names.join(" = ?, ") + " = ? WHERE id = ?");
        else q.prepare("INSERT INTO filter_rules(" + names.join(", ") + ") VALUES (" + marks.join(", ") + ')');
        for (const auto& [name, value] : values) q.addBindValue(value);
        if (id) q.addBindValue(id);
        if (!exec(q, "saveFilterRule")) return busy();
        if (id && q.numRowsAffected() != 1) return QStringLiteral("This rule was removed.");
        if (!id) id = q.lastInsertId().toLongLong();
        return {};
    }, rule.enabled);
    if (!error.isEmpty()) return {0, error};
    return {id, {}};
}

QString Store::setFilterRuleEnabled(qint64 id, bool enabled) {
    return changeFilterRules([&]() -> QString {
        if (enabled) {
            const auto rules = loadFilterRules();
            if (!rules) return busy();
            const auto it = std::find_if(rules->cbegin(), rules->cend(), [id](const FilterRule& r) { return r.id == id; });
            if (it == rules->cend()) return QStringLiteral("This rule was removed.");
            if (auto error = ContentFilter::validate(*it); !error.isEmpty()) return error;
            if (it->kind == FilterRule::Kind::Act)
                if (auto slow = scanFilterRule(*it, 0).error; !slow.isEmpty()) return slow;
        }
        QSqlQuery q(m_db);
        q.prepare("UPDATE filter_rules SET enabled = ? WHERE id = ?");
        q.addBindValue(enabled ? 1 : 0); q.addBindValue(id);
        if (!exec(q, "setFilterRuleEnabled")) return busy();
        if (q.numRowsAffected() != 1) return QStringLiteral("This rule was removed.");
        return {};
    }, enabled);   // disabling only reveals articles
}

bool Store::removeFilterRule(qint64 id) {
    return changeFilterRules([&]() -> QString {
        QSqlQuery q(m_db);
        q.prepare("DELETE FROM filter_rules WHERE id = ?");
        q.addBindValue(id);
        if (!exec(q, "removeFilterRule")) return busy();
        return q.numRowsAffected() == 1 ? QString() : QStringLiteral("This rule was removed.");
    }, false).isEmpty();
}

FilterPreview Store::previewFilterRule(const FilterRule& input, int samples) const {
    const auto rule = normalized(input);
    if (const auto error = ContentFilter::validate(rule); !error.isEmpty()) return {0, 0, {}, error};
    return scanFilterRule(rule, samples);
}

FilterPreview Store::scanFilterRule(FilterRule rule, int samples) const {
    rule.enabled = true;
    FilterPreview preview;
    ContentFilter filter({rule});
    QString where = QStringLiteral("ac.kind <> 'readlater'");
    if (rule.kind == FilterRule::Kind::Hide) where += QStringLiteral(" AND a.is_starred = 0");
    if (rule.limited()) {
        const auto feeds = ruleFeeds(rule);
        if (!feeds) return {0, 0, {}, busy()};
        filter.limitTo(rule.id, *feeds);
        where += " AND a.feed_id IN (" + articleIds(*feeds) + ')';
    }
    const auto budget = s_filterBudget;
    ContentFilter::Stats stats;
    QSqlQuery q(m_db);
    q.setForwardOnly(true);
    // Starred and Read Later articles are never hidden.
    const auto reads = filter.reads();
    int row = 0;
    if (!q.exec("SELECT a.is_read, " + inputColumns(reads) + " FROM articles a JOIN feeds f ON f.id = a.feed_id "
                "JOIN accounts ac ON ac.id = f.account_id WHERE " + where + " ORDER BY a.published_at DESC, a.id DESC")) {
        preview.error = busy();
        return preview;
    }
    while (q.next()) {
        const auto article = inputFrom(q, 1, reads);
        if (filter.matchingRule(article, &stats)) {
            ++preview.count;
            if (!q.value(0).toBool()) ++preview.unread;
            if (preview.titles.size() < samples) preview.titles << article.title;
        }
        if ((reads.text || ++row % 32 == 0) && overBudget(stats, budget)) return {0, 0, {}, tooSlow(rule)};
    }
    if (q.lastError().isValid()) return {0, 0, {}, busy()};
    if (overBudget(stats, budget)) return {0, 0, {}, tooSlow(rule)};
    return preview;
}

// ---- pending actions ---------------------------------------------------

namespace {
PendingAction actionFrom(const QSqlQuery& q) {
    PendingAction p;
    p.id = q.value("id").toLongLong();
    p.accountId = q.value("account_id").toLongLong();
    if (!q.value("article_id").isNull()) p.articleId = q.value("article_id").toLongLong();
    p.action = q.value("action").toString();
    p.scope = q.value("scope").toString();
    p.createdAt = q.value("created_at").toLongLong();
    p.attempts = q.value("attempts").toInt();
    p.deliveryStarted = q.value("delivery_started").toBool();
    return p;
}
}

qint64 Store::enqueueAction(const PendingAction& a) {
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO pending_actions(account_id, article_id, action, scope, created_at, attempts) "
              "SELECT ?, ?, ?, ?, ?, ? WHERE ? IS NULL OR EXISTS ("
              "SELECT 1 FROM articles a JOIN feeds f ON f.id = a.feed_id WHERE a.id = ? AND f.account_id = ?)");
    q.addBindValue(a.accountId); q.addBindValue(optId(a.articleId)); q.addBindValue(a.action);
    q.addBindValue(nullIfEmpty(a.scope)); q.addBindValue(a.createdAt); q.addBindValue(a.attempts);
    q.addBindValue(optId(a.articleId)); q.addBindValue(optId(a.articleId)); q.addBindValue(a.accountId);
    if (!exec(q, "enqueueAction") || q.numRowsAffected() != 1) return 0;
    signalPendingActionsChanged();
    return q.lastInsertId().toLongLong();
}

bool Store::enqueueReads(qint64 accountId, const QList<qint64>& articleIds, qint64 now, bool read) {
    if (articleIds.isEmpty()) return true;
    if (!beginBulk()) return false;
    constexpr int chunkSize = 500;
    for (qsizetype i = 0; i < articleIds.size(); i += chunkSize) {
        const auto chunk = articleIds.mid(i, chunkSize);
        QSqlQuery q(m_db);
        q.prepare(QStringLiteral("INSERT INTO pending_actions(account_id, article_id, action, created_at) "
                                 "SELECT f.account_id, a.id, ?, ? FROM articles a JOIN feeds f ON f.id=a.feed_id "
                                 "WHERE f.account_id=? AND a.id IN (%1) ORDER BY a.id")
                      .arg(QStringList(chunk.size(), QStringLiteral("?")).join(',')));
        q.addBindValue(read ? "read" : "unread"); q.addBindValue(now); q.addBindValue(accountId);
        for (auto id : chunk) q.addBindValue(id);
        if (!exec(q, "enqueueReads") || q.numRowsAffected() != chunk.size()) return endBulk(false);
    }
    signalPendingActionsChanged();
    return endBulk();
}

QList<QPair<qint64, QString>> Store::pendingReads(qint64 accountId, qint64 first, qint64 last, int limit,
                                                  const QString& action) const {
    // Limit before checking the action type. An intervening edit is an ordering
    // barrier, even if a later read targets another article.
    QSqlQuery q(m_db);
    q.prepare("SELECT p.id, p.action, a.remote_id, f.account_id FROM pending_actions p "
              "LEFT JOIN articles a ON a.id=p.article_id LEFT JOIN feeds f ON f.id=a.feed_id "
              "WHERE p.account_id=? AND p.id BETWEEN ? AND ? ORDER BY p.id LIMIT ?");
    q.addBindValue(accountId); q.addBindValue(first); q.addBindValue(last); q.addBindValue(limit);
    if (!exec(q, "pendingReads")) return {};
    QList<QPair<qint64, QString>> out;
    while (q.next()) {
        const auto remoteId = q.value(2).toString();
        if (q.value(1).toString() != action || remoteId.isEmpty() || q.value(3).toLongLong() != accountId) break;
        out.append({q.value(0).toLongLong(), remoteId});
    }
    return out;
}

QSet<qint64> Store::pendingFeedIds(qint64 accountId, bool includeArticleEdits) const {
    // Feed-scoped reads always depend on the stream. Single edits also do
    // when the provider assigns article IDs within a feed.
    QSqlQuery q(m_db);
    q.prepare("SELECT p.scope, a.feed_id FROM pending_actions p LEFT JOIN articles a ON a.id = p.article_id "
              "WHERE p.account_id = ? AND (p.action = 'mark_all_read' OR ?)");
    q.addBindValue(accountId);
    q.addBindValue(includeArticleEdits);
    QSet<qint64> ids;
    if (!exec(q, "pendingFeedIds")) return ids;
    while (q.next()) {
        const auto scope = q.value(0).toString();
        if (scope.startsWith("feed:")) ids.insert(scope.section('|', 0, 0).mid(5).toLongLong());
        if (!q.isNull(1)) ids.insert(q.value(1).toLongLong());
    }
    return ids;
}

QList<PendingAction> Store::pendingActions(qint64 accountId) const {
    QList<PendingAction> out;
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM pending_actions WHERE account_id = ? ORDER BY id");
    q.addBindValue(accountId);
    exec(q, "pendingActions");
    while (q.next()) out.append(actionFrom(q));
    return out;
}

QList<PendingAction> Store::pendingActionsFor(qint64 accountId, qint64 articleId) const {
    QList<PendingAction> out;
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM pending_actions WHERE account_id = ? AND article_id = ? ORDER BY id");
    q.addBindValue(accountId); q.addBindValue(articleId);
    exec(q, "pendingActionsFor");
    while (q.next()) out.append(actionFrom(q));
    return out;
}

std::optional<PendingAction> Store::pendingAction(qint64 id) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM pending_actions WHERE id = ?");
    q.addBindValue(id);
    if (exec(q, "pendingAction") && q.next()) return actionFrom(q);
    return std::nullopt;
}

bool Store::hasBulkReadAfter(qint64 accountId, qint64 actionId) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT 1 FROM pending_actions WHERE id > ? AND account_id = ? AND action = 'mark_all_read' LIMIT 1");
    q.addBindValue(actionId);
    q.addBindValue(accountId);
    return exec(q, "hasBulkReadAfter") && q.next();
}

qint64 Store::lastPendingActionId() const {
    QSqlQuery q(m_db);
    q.prepare("SELECT MAX(id) FROM pending_actions");
    return exec(q, "lastPendingActionId") && q.next() ? q.value(0).toLongLong() : 0;
}

int Store::pendingActionCount() const {
    QSqlQuery q(m_db);
    q.prepare("SELECT COUNT(*) FROM pending_actions");
    exec(q, "pendingActionCount");
    return q.next() ? q.value(0).toInt() : 0;
}

// Commit the claim before calling a provider. If undo removed even one
// selected row since the drain read it, no part of this batch may go out.
bool Store::claimActions(qint64 accountId, const QList<qint64>& ids) {
    if (m_bulkDepth || ids.isEmpty() || !beginBulk(/*reserveWriter=*/true)) return false;
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE pending_actions SET delivery_started=1 WHERE account_id=? AND id IN (%1)")
                  .arg(QStringList(ids.size(), QStringLiteral("?")).join(',')));
    q.addBindValue(accountId);
    for (auto id : ids) q.addBindValue(id);
    return endBulk(exec(q, "claimActions") && q.numRowsAffected() == ids.size());
}

void Store::removeAction(qint64 id) {
    removeActions({id});
}

bool Store::removeActions(const QList<qint64>& ids) {
    if (ids.isEmpty()) return true;
    if (!beginBulk()) return false;
    constexpr int chunkSize = 500;
    for (qsizetype i = 0; i < ids.size(); i += chunkSize) {
        const auto chunk = ids.mid(i, chunkSize);
        QSqlQuery q(m_db);
        q.prepare(QStringLiteral("DELETE FROM pending_actions WHERE id IN (%1)")
                      .arg(QStringList(chunk.size(), QStringLiteral("?")).join(',')));
        for (auto id : chunk) q.addBindValue(id);
        if (!exec(q, "removeActions")) return endBulk(false);
        if (q.numRowsAffected() > 0) m_removedActions.append(chunk);
    }
    return endBulk();
}

bool Store::bumpActionAttempts(qint64 id, bool clearClaim) {
    QSqlQuery q(m_db);
    q.prepare(clearClaim ? "UPDATE pending_actions SET attempts=attempts+1, delivery_started=0 WHERE id=?"
                         : "UPDATE pending_actions SET attempts=attempts+1 WHERE id=?");
    q.addBindValue(id);
    return exec(q, "bumpActionAttempts");
}

int Store::dropPoisonedActions(qint64 accountId, int maxAttempts) {
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM pending_actions WHERE account_id = ? AND attempts >= ?");
    q.addBindValue(accountId); q.addBindValue(maxAttempts);
    const int n = exec(q, "dropPoisonedActions") ? q.numRowsAffected() : 0;
    if (n > 0) signalPendingActionsChanged();
    return n;
}

}
