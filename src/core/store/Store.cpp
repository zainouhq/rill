#include "Store.h"
#include "Schema.h"
#include "Log.h"
#include "parse/HtmlText.h"
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>

namespace rill {

namespace {

bool exec(QSqlQuery& q, const char* what) {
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
    f.alwaysReaderView = q.value("always_reader_view").toBool();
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

bool Store::open(const QString& path, QString* error) {
    static int counter = 0;
    m_connectionName = QStringLiteral("rill_%1").arg(++counter);
    m_db = QSqlDatabase::addDatabase("QSQLITE", m_connectionName);
    m_db.setDatabaseName(path);
    if (!m_db.open()) {
        if (error) *error = m_db.lastError().text();
        return false;
    }
    QSqlQuery q(m_db);
    q.exec("PRAGMA foreign_keys = ON");
    if (path != ":memory:") q.exec("PRAGMA journal_mode = WAL");
    return migrate(error);
}

bool Store::isOpen() const { return m_db.isOpen(); }

int Store::schemaVersion() const {
    QSqlQuery q(m_db);
    if (!q.exec("SELECT version FROM schema_version") || !q.next()) return 0;
    return q.value(0).toInt();
}

bool Store::migrate(QString* error) {
    int version = 0;
    {
        QSqlQuery q(m_db);
        if (q.exec("SELECT name FROM sqlite_master WHERE type='table' AND name='schema_version'") && q.next())
            version = schemaVersion();
    }
    for (int i = version; i < schema::kMigrationCount; ++i) {
        m_db.transaction();
        for (const QString& stmt : splitStatements(QString::fromUtf8(schema::kMigrations[i]))) {
            QSqlQuery q(m_db);
            if (!q.exec(stmt)) {
                if (error) *error = QStringLiteral("migration %1 failed: %2 in: %3").arg(i + 1).arg(q.lastError().text(), stmt.left(80));
                m_db.rollback();
                return false;
            }
        }
        if (i > 0) {
            QSqlQuery q(m_db);
            q.prepare("UPDATE schema_version SET version = ?");
            q.addBindValue(i + 1);
            q.exec();
        }
        m_db.commit();
    }
    return true;
}

// ---- accounts ----------------------------------------------------------

qint64 Store::addAccount(const AccountRecord& a) {
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO accounts(kind, name, endpoint, username, auth_token, mark_read_on_scroll, last_sync_at, last_error) "
              "VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
    q.addBindValue(a.kind); q.addBindValue(a.name); q.addBindValue(nullIfEmpty(a.endpoint));
    q.addBindValue(nullIfEmpty(a.username)); q.addBindValue(nullIfEmpty(a.authToken));
    q.addBindValue(a.markReadOnScroll ? 1 : 0); q.addBindValue(a.lastSyncAt); q.addBindValue(nullIfEmpty(a.lastError));
    if (!exec(q, "addAccount")) return 0;
    emit feedsChanged();
    return q.lastInsertId().toLongLong();
}

QList<AccountRecord> Store::accounts() const {
    QList<AccountRecord> out;
    QSqlQuery q(m_db);
    q.exec("SELECT * FROM accounts ORDER BY id");
    while (q.next()) out.append(accountFrom(q));
    return out;
}

std::optional<AccountRecord> Store::account(qint64 id) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM accounts WHERE id = ?");
    q.addBindValue(id);
    if (q.exec() && q.next()) return accountFrom(q);
    return std::nullopt;
}

std::optional<AccountRecord> Store::accountByKind(const QString& kind) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM accounts WHERE kind = ? ORDER BY id LIMIT 1");
    q.addBindValue(kind);
    if (q.exec() && q.next()) return accountFrom(q);
    return std::nullopt;
}

void Store::updateAccount(const AccountRecord& a) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE accounts SET kind=?, name=?, endpoint=?, username=?, auth_token=?, mark_read_on_scroll=?, last_sync_at=?, last_error=? WHERE id=?");
    q.addBindValue(a.kind); q.addBindValue(a.name); q.addBindValue(nullIfEmpty(a.endpoint));
    q.addBindValue(nullIfEmpty(a.username)); q.addBindValue(nullIfEmpty(a.authToken));
    q.addBindValue(a.markReadOnScroll ? 1 : 0); q.addBindValue(a.lastSyncAt); q.addBindValue(nullIfEmpty(a.lastError));
    q.addBindValue(a.id);
    exec(q, "updateAccount");
}

void Store::removeAccount(qint64 id) {
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM accounts WHERE id = ?");
    q.addBindValue(id);
    if (exec(q, "removeAccount")) { emit feedsChanged(); emit articlesChanged(); }
}

// ---- folders -----------------------------------------------------------

qint64 Store::upsertFolder(const FolderRecord& f) {
    QSqlQuery find(m_db);
    if (!f.remoteId.isEmpty()) {
        find.prepare("SELECT id FROM folders WHERE account_id = ? AND remote_id = ?");
        find.addBindValue(f.accountId); find.addBindValue(f.remoteId);
    } else {
        find.prepare("SELECT id FROM folders WHERE account_id = ? AND remote_id IS NULL AND title = ?");
        find.addBindValue(f.accountId); find.addBindValue(f.title);
    }
    if (find.exec() && find.next()) {
        const qint64 id = find.value(0).toLongLong();
        QSqlQuery q(m_db);
        q.prepare("UPDATE folders SET title = ?, sort_order = ? WHERE id = ?");
        q.addBindValue(f.title); q.addBindValue(f.sortOrder); q.addBindValue(id);
        exec(q, "updateFolder");
        emit feedsChanged();
        return id;
    }
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO folders(account_id, remote_id, title, sort_order) VALUES (?, ?, ?, ?)");
    q.addBindValue(f.accountId); q.addBindValue(nullIfEmpty(f.remoteId)); q.addBindValue(f.title); q.addBindValue(f.sortOrder);
    if (!exec(q, "insertFolder")) return 0;
    emit feedsChanged();
    return q.lastInsertId().toLongLong();
}

QList<FolderRecord> Store::folders(qint64 accountId) const {
    QList<FolderRecord> out;
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM folders WHERE account_id = ? ORDER BY sort_order, id");
    q.addBindValue(accountId);
    q.exec();
    while (q.next()) out.append(folderFrom(q));
    return out;
}

void Store::removeFolder(qint64 id) {
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM folders WHERE id = ?");
    q.addBindValue(id);
    if (exec(q, "removeFolder")) emit feedsChanged();
}

// ---- feeds -------------------------------------------------------------

qint64 Store::upsertFeed(const FeedRecord& f) {
    QSqlQuery find(m_db);
    find.prepare("SELECT id FROM feeds WHERE account_id = ? AND url = ?");
    find.addBindValue(f.accountId); find.addBindValue(f.url);
    if (find.exec() && find.next()) {
        const qint64 id = find.value(0).toLongLong();
        QSqlQuery q(m_db);
        q.prepare("UPDATE feeds SET folder_id = ?, remote_id = ?, site_url = ?, title = ?, sort_order = ? WHERE id = ?");
        q.addBindValue(optId(f.folderId)); q.addBindValue(nullIfEmpty(f.remoteId)); q.addBindValue(nullIfEmpty(f.siteUrl));
        q.addBindValue(f.title); q.addBindValue(f.sortOrder); q.addBindValue(id);
        exec(q, "upsertFeed/update");
        emit feedsChanged();
        return id;
    }
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO feeds(account_id, folder_id, remote_id, url, site_url, title, icon_path, always_reader_view, sort_order) "
              "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)");
    q.addBindValue(f.accountId); q.addBindValue(optId(f.folderId)); q.addBindValue(nullIfEmpty(f.remoteId));
    q.addBindValue(f.url); q.addBindValue(nullIfEmpty(f.siteUrl)); q.addBindValue(f.title);
    q.addBindValue(nullIfEmpty(f.iconPath)); q.addBindValue(f.alwaysReaderView ? 1 : 0); q.addBindValue(f.sortOrder);
    if (!exec(q, "upsertFeed/insert")) return 0;
    emit feedsChanged();
    return q.lastInsertId().toLongLong();
}

QList<FeedRecord> Store::feeds(std::optional<qint64> accountId) const {
    QList<FeedRecord> out;
    QSqlQuery q(m_db);
    if (accountId) {
        q.prepare("SELECT * FROM feeds WHERE account_id = ? ORDER BY sort_order, title COLLATE NOCASE");
        q.addBindValue(*accountId);
    } else {
        q.prepare("SELECT * FROM feeds ORDER BY account_id, sort_order, title COLLATE NOCASE");
    }
    q.exec();
    while (q.next()) out.append(feedFrom(q));
    return out;
}

std::optional<FeedRecord> Store::feed(qint64 id) const {
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM feeds WHERE id = ?");
    q.addBindValue(id);
    if (q.exec() && q.next()) return feedFrom(q);
    return std::nullopt;
}

void Store::updateFeed(const FeedRecord& f) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE feeds SET folder_id=?, remote_id=?, url=?, site_url=?, title=?, icon_path=?, etag=?, last_modified=?, "
              "always_reader_view=?, fail_count=?, last_error=?, next_refresh_at=?, sort_order=? WHERE id=?");
    q.addBindValue(optId(f.folderId)); q.addBindValue(nullIfEmpty(f.remoteId)); q.addBindValue(f.url);
    q.addBindValue(nullIfEmpty(f.siteUrl)); q.addBindValue(f.title); q.addBindValue(nullIfEmpty(f.iconPath));
    q.addBindValue(nullIfEmpty(f.etag)); q.addBindValue(nullIfEmpty(f.lastModified));
    q.addBindValue(f.alwaysReaderView ? 1 : 0); q.addBindValue(f.failCount); q.addBindValue(nullIfEmpty(f.lastError));
    q.addBindValue(f.nextRefreshAt); q.addBindValue(f.sortOrder); q.addBindValue(f.id);
    if (exec(q, "updateFeed")) emit feedsChanged();
}

void Store::removeFeed(qint64 id) {
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM feeds WHERE id = ?");
    q.addBindValue(id);
    if (exec(q, "removeFeed")) { emit feedsChanged(); emit articlesChanged(); }
}

}
