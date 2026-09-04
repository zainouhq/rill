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
};

inline constexpr int kMigrationCount = sizeof(kMigrations) / sizeof(kMigrations[0]);

}
