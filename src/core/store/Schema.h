#pragma once

namespace rill::schema {

// Each entry is one migration; index + 1 is the resulting schema version.
inline const char* const kMigrations[] = {
    R"SQL(
CREATE TABLE accounts (
  id INTEGER PRIMARY KEY,
  kind TEXT NOT NULL,
  name TEXT NOT NULL,
  endpoint TEXT,
  username TEXT,
  auth_token TEXT,
  mark_read_on_scroll INTEGER NOT NULL DEFAULT 0,
  last_sync_at INTEGER,
  last_error TEXT
);
CREATE TABLE folders (
  id INTEGER PRIMARY KEY,
  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,
  remote_id TEXT,
  title TEXT NOT NULL,
  sort_order INTEGER NOT NULL DEFAULT 0,
  UNIQUE(account_id, remote_id)
);
CREATE TABLE feeds (
  id INTEGER PRIMARY KEY,
  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,
  folder_id INTEGER REFERENCES folders(id) ON DELETE SET NULL,
  remote_id TEXT,
  url TEXT NOT NULL,
  site_url TEXT,
  title TEXT NOT NULL,
  icon_path TEXT,
  etag TEXT,
  last_modified TEXT,
  always_reader_view INTEGER NOT NULL DEFAULT 0,
  fail_count INTEGER NOT NULL DEFAULT 0,
  last_error TEXT,
  next_refresh_at INTEGER,
  sort_order INTEGER NOT NULL DEFAULT 0,
  UNIQUE(account_id, url)
);
CREATE TABLE articles (
  id INTEGER PRIMARY KEY,
  feed_id INTEGER NOT NULL REFERENCES feeds(id) ON DELETE CASCADE,
  remote_id TEXT,
  guid TEXT NOT NULL,
  url TEXT,
  title TEXT NOT NULL,
  author TEXT,
  published_at INTEGER NOT NULL,
  summary TEXT,
  content_html TEXT,
  body_text TEXT,
  reader_html TEXT,
  is_read INTEGER NOT NULL DEFAULT 0,
  is_starred INTEGER NOT NULL DEFAULT 0,
  fetched_at INTEGER NOT NULL,
  UNIQUE(feed_id, guid)
);
CREATE INDEX articles_feed_pub ON articles(feed_id, published_at DESC);
CREATE INDEX articles_unread ON articles(is_read, published_at DESC);
CREATE INDEX articles_starred ON articles(is_starred, published_at DESC);
CREATE INDEX articles_remote ON articles(remote_id);
CREATE VIRTUAL TABLE articles_fts USING fts5(
  title, author, body_text, content='articles', content_rowid='id', tokenize='unicode61'
);
CREATE TRIGGER articles_ai AFTER INSERT ON articles BEGIN
  INSERT INTO articles_fts(rowid, title, author, body_text) VALUES (new.id, new.title, new.author, new.body_text);
END;
CREATE TRIGGER articles_ad AFTER DELETE ON articles BEGIN
  INSERT INTO articles_fts(articles_fts, rowid, title, author, body_text) VALUES ('delete', old.id, old.title, old.author, old.body_text);
END;
CREATE TRIGGER articles_au AFTER UPDATE OF title, author, body_text ON articles BEGIN
  INSERT INTO articles_fts(articles_fts, rowid, title, author, body_text) VALUES ('delete', old.id, old.title, old.author, old.body_text);
  INSERT INTO articles_fts(rowid, title, author, body_text) VALUES (new.id, new.title, new.author, new.body_text);
END;
CREATE TABLE pending_actions (
  id INTEGER PRIMARY KEY,
  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,
  article_id INTEGER REFERENCES articles(id) ON DELETE CASCADE,
  action TEXT NOT NULL,
  scope TEXT,
  created_at INTEGER NOT NULL,
  attempts INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE schema_version (version INTEGER NOT NULL);
INSERT INTO schema_version(version) VALUES (1);
)SQL",
    // 2: AUTOINCREMENT on every id, so a deleted row's id is never handed out again: in-flight async
    // work (a sync, a feed fetch, a Reader View extraction) for a removed row must find nothing, not
    // write into the row that took its id. Rebuilt the SQLite way (new table, copy, drop, rename) with
    // foreign keys off (Store::migrate); ids are copied verbatim, so the external-content FTS index
    // keyed by article id stays valid, and copying explicit ids seeds sqlite_sequence to each old max.
    R"SQL(
CREATE TABLE accounts_new (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  kind TEXT NOT NULL,
  name TEXT NOT NULL,
  endpoint TEXT,
  username TEXT,
  auth_token TEXT,
  mark_read_on_scroll INTEGER NOT NULL DEFAULT 0,
  last_sync_at INTEGER,
  last_error TEXT
);
INSERT INTO accounts_new(id, kind, name, endpoint, username, auth_token, mark_read_on_scroll, last_sync_at, last_error)
  SELECT id, kind, name, endpoint, username, auth_token, mark_read_on_scroll, last_sync_at, last_error FROM accounts;
DROP TABLE accounts;
ALTER TABLE accounts_new RENAME TO accounts;
CREATE TABLE folders_new (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,
  remote_id TEXT,
  title TEXT NOT NULL,
  sort_order INTEGER NOT NULL DEFAULT 0,
  UNIQUE(account_id, remote_id)
);
INSERT INTO folders_new(id, account_id, remote_id, title, sort_order)
  SELECT id, account_id, remote_id, title, sort_order FROM folders;
DROP TABLE folders;
ALTER TABLE folders_new RENAME TO folders;
CREATE TABLE feeds_new (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,
  folder_id INTEGER REFERENCES folders(id) ON DELETE SET NULL,
  remote_id TEXT,
  url TEXT NOT NULL,
  site_url TEXT,
  title TEXT NOT NULL,
  icon_path TEXT,
  etag TEXT,
  last_modified TEXT,
  always_reader_view INTEGER NOT NULL DEFAULT 0,
  fail_count INTEGER NOT NULL DEFAULT 0,
  last_error TEXT,
  next_refresh_at INTEGER,
  sort_order INTEGER NOT NULL DEFAULT 0,
  UNIQUE(account_id, url)
);
INSERT INTO feeds_new(id, account_id, folder_id, remote_id, url, site_url, title, icon_path, etag, last_modified,
                      always_reader_view, fail_count, last_error, next_refresh_at, sort_order)
  SELECT id, account_id, folder_id, remote_id, url, site_url, title, icon_path, etag, last_modified,
         always_reader_view, fail_count, last_error, next_refresh_at, sort_order FROM feeds;
DROP TABLE feeds;
ALTER TABLE feeds_new RENAME TO feeds;
CREATE TABLE articles_new (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  feed_id INTEGER NOT NULL REFERENCES feeds(id) ON DELETE CASCADE,
  remote_id TEXT,
  guid TEXT NOT NULL,
  url TEXT,
  title TEXT NOT NULL,
  author TEXT,
  published_at INTEGER NOT NULL,
  summary TEXT,
  content_html TEXT,
  body_text TEXT,
  reader_html TEXT,
  is_read INTEGER NOT NULL DEFAULT 0,
  is_starred INTEGER NOT NULL DEFAULT 0,
  fetched_at INTEGER NOT NULL,
  UNIQUE(feed_id, guid)
);
INSERT INTO articles_new(id, feed_id, remote_id, guid, url, title, author, published_at, summary, content_html,
                         body_text, reader_html, is_read, is_starred, fetched_at)
  SELECT id, feed_id, remote_id, guid, url, title, author, published_at, summary, content_html,
         body_text, reader_html, is_read, is_starred, fetched_at FROM articles;
DROP TABLE articles;
ALTER TABLE articles_new RENAME TO articles;
CREATE INDEX articles_feed_pub ON articles(feed_id, published_at DESC);
CREATE INDEX articles_unread ON articles(is_read, published_at DESC);
CREATE INDEX articles_starred ON articles(is_starred, published_at DESC);
CREATE INDEX articles_remote ON articles(remote_id);
CREATE TRIGGER articles_ai AFTER INSERT ON articles BEGIN
  INSERT INTO articles_fts(rowid, title, author, body_text) VALUES (new.id, new.title, new.author, new.body_text);
END;
CREATE TRIGGER articles_ad AFTER DELETE ON articles BEGIN
  INSERT INTO articles_fts(articles_fts, rowid, title, author, body_text) VALUES ('delete', old.id, old.title, old.author, old.body_text);
END;
CREATE TRIGGER articles_au AFTER UPDATE OF title, author, body_text ON articles BEGIN
  INSERT INTO articles_fts(articles_fts, rowid, title, author, body_text) VALUES ('delete', old.id, old.title, old.author, old.body_text);
  INSERT INTO articles_fts(rowid, title, author, body_text) VALUES (new.id, new.title, new.author, new.body_text);
END;
CREATE TABLE pending_actions_new (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,
  article_id INTEGER REFERENCES articles(id) ON DELETE CASCADE,
  action TEXT NOT NULL,
  scope TEXT,
  created_at INTEGER NOT NULL,
  attempts INTEGER NOT NULL DEFAULT 0
);
INSERT INTO pending_actions_new(id, account_id, article_id, action, scope, created_at, attempts)
  SELECT id, account_id, article_id, action, scope, created_at, attempts FROM pending_actions;
DROP TABLE pending_actions;
ALTER TABLE pending_actions_new RENAME TO pending_actions;
CREATE INDEX pending_actions_article ON pending_actions(article_id);
)SQL",
    // 3: tombstones for articles prune() deleted, so a feed that still carries them can't re-insert
    // them as unread (see upsertArticles). Also drops mark_all_read actions whose feed or folder is
    // already gone: they can never be pushed and only hold back applyRemoteState.
    R"SQL(
CREATE TABLE pruned_articles (
  feed_id INTEGER NOT NULL REFERENCES feeds(id) ON DELETE CASCADE,
  guid TEXT NOT NULL,
  seen_at INTEGER NOT NULL,
  PRIMARY KEY(feed_id, guid)
) WITHOUT ROWID;
DELETE FROM pending_actions WHERE action = 'mark_all_read' AND (
  (scope LIKE 'feed:%' AND CAST(substr(scope, 6) AS INTEGER) NOT IN (SELECT id FROM feeds)) OR
  (scope LIKE 'folder:%' AND CAST(substr(scope, 8) AS INTEGER) NOT IN (SELECT id FROM folders)));
)SQL",
    // 4: existing names (including literal slashes) remain root folder titles.
    R"SQL(
ALTER TABLE folders ADD COLUMN parent_id INTEGER REFERENCES folders(id) ON DELETE SET NULL;
CREATE INDEX folders_children ON folders(account_id, parent_id, title);
CREATE INDEX feeds_folder ON feeds(account_id, folder_id);
)SQL",
    // 5: detect superseded requests even when the URL has changed back. Retain the
    // publisher GUID separately only where two addresses used it for different items.
    R"SQL(
ALTER TABLE feeds ADD COLUMN address_revision INTEGER NOT NULL DEFAULT 0;
ALTER TABLE feeds ADD COLUMN resolved_url_hash BLOB;
ALTER TABLE articles ADD COLUMN address_revision INTEGER NOT NULL DEFAULT 0;
ALTER TABLE articles ADD COLUMN source_guid TEXT;
ALTER TABLE pruned_articles ADD COLUMN address_revision INTEGER NOT NULL DEFAULT 0;
CREATE INDEX articles_source_guid ON articles(feed_id, source_guid) WHERE source_guid IS NOT NULL;
)SQL",
};

inline constexpr int kMigrationCount = sizeof(kMigrations) / sizeof(kMigrations[0]);

}
