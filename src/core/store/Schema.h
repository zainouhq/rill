#pragma once

namespace rill::schema {

inline constexpr int kVersion = 12;
// The oldest version the read-only query commands read. Version 5 only adds an
// index and version 6 only Read Later's items and tags, which no query command
// reads, version 7 only highlights, versions 8 and 9 only Read Later sync, and version 10 only what
// rules need while Rill runs, so a library an older window still holds at version 4 reads the same.
// Raise it with any change that queries depend on.
inline constexpr int kOldestReadable = 4;
// Keep the pre-release v1 baseline intact. New databases take the same
// migration path as existing libraries.
inline constexpr char kSchema[] = R"SQL(
CREATE TABLE accounts (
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
CREATE TABLE folders (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,
  remote_id TEXT,
  title TEXT NOT NULL,
  sort_order INTEGER NOT NULL DEFAULT 0,
  parent_id INTEGER REFERENCES folders(id) ON DELETE SET NULL,
  UNIQUE(account_id, remote_id)
);
CREATE TABLE feeds (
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
  address_revision INTEGER NOT NULL DEFAULT 0,
  resolved_url_hash BLOB,
  UNIQUE(account_id, url)
);
CREATE TABLE articles (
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
  address_revision INTEGER NOT NULL DEFAULT 0,
  source_guid TEXT,
  unread_revision INTEGER NOT NULL DEFAULT 0,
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
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,
  article_id INTEGER REFERENCES articles(id) ON DELETE CASCADE,
  action TEXT NOT NULL,
  scope TEXT,
  created_at INTEGER NOT NULL,
  attempts INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX pending_actions_article ON pending_actions(article_id);
CREATE INDEX folders_children ON folders(account_id, parent_id, title);
CREATE INDEX feeds_folder ON feeds(account_id, folder_id);
CREATE INDEX articles_source_guid ON articles(feed_id, source_guid) WHERE source_guid IS NOT NULL;
CREATE TRIGGER articles_unread_revision AFTER UPDATE OF is_read ON articles WHEN new.is_read = 0 BEGIN
  UPDATE articles SET unread_revision = old.unread_revision + 1 WHERE id = new.id;
END;
CREATE TABLE pruned_articles (
  feed_id INTEGER NOT NULL REFERENCES feeds(id) ON DELETE CASCADE,
  guid TEXT NOT NULL,
  seen_at INTEGER NOT NULL,
  address_revision INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY(feed_id, guid)
) WITHOUT ROWID;
CREATE TABLE schema_version (version INTEGER NOT NULL);
INSERT INTO schema_version(version) VALUES (1);
)SQL";

// A v1 client may have sent any queued edit before closing or losing a reply.
inline constexpr char kUpgradeToV2[] = R"SQL(
ALTER TABLE pending_actions ADD COLUMN delivery_started INTEGER NOT NULL DEFAULT 0;
UPDATE pending_actions SET delivery_started = 1;
UPDATE schema_version SET version = 2;
)SQL";

// Never interpret a noncanonical legacy true value as permission to open a live page.
inline constexpr char kUpgradeToV3[] = R"SQL(
ALTER TABLE feeds RENAME COLUMN always_reader_view TO reading_mode;
UPDATE feeds SET reading_mode = 1 WHERE reading_mode NOT IN (0, 1);
UPDATE schema_version SET version = 3;
)SQL";

// Rules that hide articles, and each article's result. Visibility is
// computed in C++ when an article or a rule changes, so every query, the
// headless CLI included, filters with the same column.
inline constexpr char kUpgradeToV4[] = R"SQL(
CREATE TABLE filter_rules (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  pattern TEXT NOT NULL,
  is_regex INTEGER NOT NULL DEFAULT 0,
  match_title INTEGER NOT NULL DEFAULT 1,
  match_summary INTEGER NOT NULL DEFAULT 1,
  enabled INTEGER NOT NULL DEFAULT 1
);
ALTER TABLE articles ADD COLUMN filtered INTEGER NOT NULL DEFAULT 0;
UPDATE schema_version SET version = 4;
)SQL";

// All and Today list newest first, breaking ties by id. Without an index on
// that order every first page sorts the whole library.
inline constexpr char kUpgradeToV5[] = R"SQL(
CREATE INDEX IF NOT EXISTS articles_published ON articles(published_at DESC, id DESC);
UPDATE schema_version SET version = 5;
)SQL";

// Read Later's saved items and their tags. Each save keeps its article row for
// good (saving the link again revives it), so the article id is the item's
// local id; uid identifies it beyond this library. Tags are one per key: the
// label folded for case, width and composition, without invisible characters,
// whitespace collapsed (Store::tagKey).
// saved_at is when the link was first saved, or for a library saved into
// before this version, when it was last saved.
inline constexpr char kUpgradeToV6[] = R"SQL(
CREATE TABLE saved_items (
  article_id INTEGER PRIMARY KEY REFERENCES articles(id) ON DELETE CASCADE,
  uid TEXT NOT NULL UNIQUE,
  saved_at INTEGER NOT NULL
);
INSERT INTO saved_items(article_id, uid, saved_at)
  SELECT a.id, lower(hex(randomblob(16))), a.fetched_at FROM articles a
  JOIN feeds f ON f.id = a.feed_id JOIN accounts ac ON ac.id = f.account_id WHERE ac.kind = 'readlater';
CREATE TABLE tags (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  label TEXT NOT NULL,
  key TEXT NOT NULL UNIQUE
);
CREATE TABLE saved_item_tags (
  article_id INTEGER NOT NULL REFERENCES saved_items(article_id) ON DELETE CASCADE,
  tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,
  PRIMARY KEY(article_id, tag_id)
) WITHOUT ROWID;
CREATE INDEX saved_item_tags_tag ON saved_item_tags(tag_id, article_id);
UPDATE schema_version SET version = 6;
)SQL";

// Highlights and notes on saved articles (HighlightRecord). They go with their saved item.
// prefix and suffix are the context in the text the highlight was made in, and stay so. The
// offsets and text_hash (the SHA-1 of the normalized text) are where it was last placed: while the
// shown text hashes the same, the offsets are exact; otherwise the quote and that original context
// place it again.
inline constexpr char kUpgradeToV7[] = R"SQL(
CREATE TABLE highlights (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  uid TEXT NOT NULL UNIQUE,
  article_id INTEGER NOT NULL REFERENCES saved_items(article_id) ON DELETE CASCADE,
  quote TEXT NOT NULL,
  prefix TEXT NOT NULL DEFAULT '',
  suffix TEXT NOT NULL DEFAULT '',
  start_offset INTEGER NOT NULL,
  end_offset INTEGER NOT NULL,
  text_hash TEXT NOT NULL,
  note TEXT NOT NULL DEFAULT '',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE INDEX highlights_article ON highlights(article_id, start_offset);
UPDATE schema_version SET version = 7;
)SQL";

// Read Later sync's journal and merge state (RILL-57, docs/superpowers/specs/read-later-sync.md).
// Sync is off while readlater_sync_device is empty, and the triggers then do nothing.
// - readlater_sync_device: this library's device id, its last op (seq), the last op that left the
//   outbox (published) and its hybrid logical clock.
// - readlater_sync_records: the merge's record per saved link, as JSON (ReadLaterMerge::recordToJson):
//   every save, value, tag, delete, highlight, note version and removal with the dot and clock of
//   the op that made it. Deleted items, conflicting note copies and recovered notes live here.
// - readlater_sync_labels: the tag label per key, as JSON [label, clock, dot].
// - readlater_sync_context: the highest op applied per device.
// - readlater_sync_outbox: ops made here and not yet published, as canonical JSON.
// - readlater_sync_snapshots: the snapshot joined last from each device.
// - readlater_sync_dirty: links whose saved item, tags or highlights changed locally since the
//   journal last looked. The triggers fill it on any connection; the change becomes ops in the same
//   transaction when Store wrote it, or at the next one.
inline constexpr char kUpgradeToV8[] = R"SQL(
CREATE TABLE readlater_sync_device (
  id INTEGER PRIMARY KEY CHECK (id = 1),
  device TEXT NOT NULL,
  seq INTEGER NOT NULL DEFAULT 0,
  published INTEGER NOT NULL DEFAULT 0,
  hlc_ms INTEGER NOT NULL DEFAULT 0,
  hlc_counter INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE readlater_sync_records (url TEXT PRIMARY KEY, record TEXT NOT NULL) WITHOUT ROWID;
CREATE TABLE readlater_sync_labels (key TEXT PRIMARY KEY, label TEXT NOT NULL) WITHOUT ROWID;
CREATE TABLE readlater_sync_context (device TEXT PRIMARY KEY, seq INTEGER NOT NULL) WITHOUT ROWID;
CREATE TABLE readlater_sync_outbox (seq INTEGER PRIMARY KEY, op TEXT NOT NULL);
CREATE TABLE readlater_sync_snapshots (device TEXT PRIMARY KEY, name TEXT NOT NULL) WITHOUT ROWID;
CREATE TABLE readlater_sync_dirty (url TEXT PRIMARY KEY) WITHOUT ROWID;
CREATE TRIGGER readlater_sync_article AFTER UPDATE OF is_read, is_starred, title, published_at ON articles
  WHEN EXISTS (SELECT 1 FROM readlater_sync_device) AND EXISTS (SELECT 1 FROM saved_items WHERE article_id = new.id) BEGIN
  INSERT OR IGNORE INTO readlater_sync_dirty(url) VALUES (new.guid);
END;
CREATE TRIGGER readlater_sync_article_removed AFTER DELETE ON articles
  WHEN EXISTS (SELECT 1 FROM readlater_sync_device) AND old.feed_id IN
    (SELECT f.id FROM feeds f JOIN accounts a ON a.id = f.account_id WHERE a.kind = 'readlater') BEGIN
  INSERT OR IGNORE INTO readlater_sync_dirty(url) VALUES (old.guid);
END;
CREATE TRIGGER readlater_sync_saved AFTER INSERT ON saved_items WHEN EXISTS (SELECT 1 FROM readlater_sync_device) BEGIN
  INSERT OR IGNORE INTO readlater_sync_dirty(url) SELECT guid FROM articles WHERE id = new.article_id;
END;
CREATE TRIGGER readlater_sync_unsaved AFTER DELETE ON saved_items WHEN EXISTS (SELECT 1 FROM readlater_sync_device) BEGIN
  INSERT OR IGNORE INTO readlater_sync_dirty(url) SELECT guid FROM articles WHERE id = old.article_id;
END;
CREATE TRIGGER readlater_sync_tagged AFTER INSERT ON saved_item_tags WHEN EXISTS (SELECT 1 FROM readlater_sync_device) BEGIN
  INSERT OR IGNORE INTO readlater_sync_dirty(url) SELECT guid FROM articles WHERE id = new.article_id;
END;
CREATE TRIGGER readlater_sync_untagged AFTER DELETE ON saved_item_tags WHEN EXISTS (SELECT 1 FROM readlater_sync_device) BEGIN
  INSERT OR IGNORE INTO readlater_sync_dirty(url) SELECT guid FROM articles WHERE id = old.article_id;
END;
CREATE TRIGGER readlater_sync_tag_renamed AFTER UPDATE OF label, key ON tags WHEN EXISTS (SELECT 1 FROM readlater_sync_device) BEGIN
  INSERT OR IGNORE INTO readlater_sync_dirty(url)
    SELECT a.guid FROM saved_item_tags l JOIN articles a ON a.id = l.article_id WHERE l.tag_id = new.id;
END;
CREATE TRIGGER readlater_sync_highlighted AFTER INSERT ON highlights WHEN EXISTS (SELECT 1 FROM readlater_sync_device) BEGIN
  INSERT OR IGNORE INTO readlater_sync_dirty(url) SELECT guid FROM articles WHERE id = new.article_id;
END;
CREATE TRIGGER readlater_sync_noted AFTER UPDATE OF note ON highlights WHEN EXISTS (SELECT 1 FROM readlater_sync_device) BEGIN
  INSERT OR IGNORE INTO readlater_sync_dirty(url) SELECT guid FROM articles WHERE id = new.article_id;
END;
CREATE TRIGGER readlater_sync_unhighlighted AFTER DELETE ON highlights WHEN EXISTS (SELECT 1 FROM readlater_sync_device) BEGIN
  INSERT OR IGNORE INTO readlater_sync_dirty(url) SELECT guid FROM articles WHERE id = old.article_id;
END;
UPDATE schema_version SET version = 8;
)SQL";

// What exchanging Read Later's files with a WebDAV location needs (RILL-58). Sync runs only while
// readlater_sync_location has its row; without it the journal above still records local changes, so
// connecting again goes on where it stopped.
// On readlater_sync_device:
// - installation: a hash of the machine and the library's path when the device id was made. A copy of
//   the library elsewhere does not match it and takes a new id.
// - snapshot: the snapshot this device announces. pending_snapshot: one recorded before its upload,
//   adopted or forgotten when the next sync finds out whether it landed.
// - head_dirty: the head on the storage lacks something recorded here. head_written: a head was
//   written at some time, so its absence means the location lost files. head_etag: the head's ETag.
// - snapshot_due: the location lost files of this device; a fresh snapshot replaces them.
// readlater_sync_heads: per other device, the ETag of the head whose whole content is applied.
// readlater_sync_location: the address, the user name and a random reference into the system keyring.
// The password is never here.
inline constexpr char kUpgradeToV9[] = R"SQL(
ALTER TABLE readlater_sync_device ADD COLUMN installation TEXT NOT NULL DEFAULT '';
ALTER TABLE readlater_sync_device ADD COLUMN snapshot TEXT NOT NULL DEFAULT '';
ALTER TABLE readlater_sync_device ADD COLUMN pending_snapshot TEXT NOT NULL DEFAULT '';
ALTER TABLE readlater_sync_device ADD COLUMN head_dirty INTEGER NOT NULL DEFAULT 0;
ALTER TABLE readlater_sync_device ADD COLUMN head_written INTEGER NOT NULL DEFAULT 0;
ALTER TABLE readlater_sync_device ADD COLUMN head_etag TEXT NOT NULL DEFAULT '';
ALTER TABLE readlater_sync_device ADD COLUMN snapshot_due INTEGER NOT NULL DEFAULT 0;
CREATE TABLE readlater_sync_heads (device TEXT PRIMARY KEY, etag TEXT NOT NULL) WITHOUT ROWID;
CREATE TABLE readlater_sync_location (
  id INTEGER PRIMARY KEY CHECK (id = 1),
  endpoint TEXT NOT NULL,
  username TEXT NOT NULL,
  secret_ref TEXT NOT NULL,
  connected_at INTEGER NOT NULL,
  last_success INTEGER NOT NULL DEFAULT 0
);
UPDATE schema_version SET version = 9;
)SQL";

// Rules that act on new articles, and rules limited to an account, folder or feed (RILL-120).
// Existing rules keep hiding, everywhere, by title and summary.
// feeds.backlog_revision: NULL until a feed's first articles are stored. Rules act only on what it
// brings after that. For a local feed it is then the address_revision they came from. For a server's
// feed only the sign counts: -1 while the sync that brought them is not complete.
// pruned_articles.gone: the feed no longer carries the article, so it may be stored again if it
// returns, but it is still not new. Its link and date find it when its identifier changed.
// rule_matches: the acting rules that matched an article when it arrived, until they have acted.
// refilter_feeds: feeds that moved while a rule was limited to a folder, so their articles may have to
// be hidden or shown. Moving a folder moves every feed below it; naming the whole account is enough.
inline constexpr char kUpgradeToV10[] = R"SQL(
ALTER TABLE filter_rules ADD COLUMN match_author INTEGER NOT NULL DEFAULT 0;
ALTER TABLE filter_rules ADD COLUMN match_text INTEGER NOT NULL DEFAULT 0;
ALTER TABLE filter_rules ADD COLUMN match_link INTEGER NOT NULL DEFAULT 0;
ALTER TABLE filter_rules ADD COLUMN acts INTEGER NOT NULL DEFAULT 0;
ALTER TABLE filter_rules ADD COLUMN mark_read INTEGER NOT NULL DEFAULT 0;
ALTER TABLE filter_rules ADD COLUMN star INTEGER NOT NULL DEFAULT 0;
ALTER TABLE filter_rules ADD COLUMN account_id INTEGER REFERENCES accounts(id) ON DELETE CASCADE;
ALTER TABLE filter_rules ADD COLUMN folder_id INTEGER REFERENCES folders(id) ON DELETE CASCADE;
ALTER TABLE filter_rules ADD COLUMN feed_id INTEGER REFERENCES feeds(id) ON DELETE CASCADE;
ALTER TABLE feeds ADD COLUMN backlog_revision INTEGER;
UPDATE feeds SET backlog_revision = address_revision WHERE EXISTS (
  SELECT 1 FROM accounts ac WHERE ac.id = feeds.account_id AND ac.kind <> 'readlater'
    AND (ac.kind = 'local' OR ac.last_sync_at > 0))
  AND (resolved_url_hash IS NOT NULL
    OR EXISTS (SELECT 1 FROM articles a WHERE a.feed_id = feeds.id)
    OR EXISTS (SELECT 1 FROM pruned_articles p WHERE p.feed_id = feeds.id));
ALTER TABLE pruned_articles ADD COLUMN gone INTEGER NOT NULL DEFAULT 0;
ALTER TABLE pruned_articles ADD COLUMN url TEXT;
ALTER TABLE pruned_articles ADD COLUMN published_at INTEGER;
CREATE INDEX pruned_articles_published ON pruned_articles(feed_id, published_at);
CREATE INDEX pruned_articles_seen ON pruned_articles(feed_id, seen_at) WHERE gone = 0;
CREATE TABLE rule_matches (
  article_id INTEGER NOT NULL REFERENCES articles(id) ON DELETE CASCADE,
  rule_id INTEGER NOT NULL REFERENCES filter_rules(id) ON DELETE CASCADE,
  PRIMARY KEY(article_id, rule_id)
) WITHOUT ROWID;
CREATE TABLE refilter_feeds (feed_id INTEGER PRIMARY KEY REFERENCES feeds(id) ON DELETE CASCADE);
CREATE TRIGGER refilter_moved_feed AFTER UPDATE OF folder_id ON feeds
  WHEN new.folder_id IS NOT old.folder_id AND EXISTS (SELECT 1 FROM filter_rules WHERE folder_id IS NOT NULL) BEGIN
  INSERT OR IGNORE INTO refilter_feeds(feed_id) VALUES (new.id);
END;
CREATE TRIGGER refilter_moved_folder AFTER UPDATE OF parent_id ON folders
  WHEN new.parent_id IS NOT old.parent_id AND EXISTS (SELECT 1 FROM filter_rules WHERE folder_id IS NOT NULL) BEGIN
  INSERT OR IGNORE INTO refilter_feeds(feed_id) SELECT id FROM feeds WHERE account_id = new.account_id;
END;
UPDATE schema_version SET version = 10;
)SQL";

// Rules that save new articles to Read Later (RILL-122).
// saved_items.text_wanted: a rule stored the link. It has its article's title, and its page is fetched while there is
// no text. The flag stays for good.
inline constexpr char kUpgradeToV11[] = R"SQL(
ALTER TABLE filter_rules ADD COLUMN save_later INTEGER NOT NULL DEFAULT 0;
ALTER TABLE saved_items ADD COLUMN text_wanted INTEGER NOT NULL DEFAULT 0;
UPDATE schema_version SET version = 11;
)SQL";

// Rules that announce new articles (RILL-123).
inline constexpr char kUpgradeToV12[] = R"SQL(
ALTER TABLE filter_rules ADD COLUMN notify INTEGER NOT NULL DEFAULT 0;
UPDATE schema_version SET version = 12;
)SQL";

}
